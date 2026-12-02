#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "bench_modbus.h"
#include "bench_cell.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "nvs_flash.h"

#ifdef CONFIG_METERLINK_BENCH_PASSIVE_OBSERVER
#include "esp_private/periph_ctrl.h"
#include "hal/usb_serial_jtag_ll.h"
#include "soc/io_mux_reg.h"
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG || CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG
#error "GPIO19/20 observer requires the external UART0 console"
#endif
#endif

#define WIFI_READY BIT0
#define MQTT_READY BIT1
#ifdef CONFIG_METERLINK_BENCH_PASSIVE_OBSERVER
#define PAYLOAD_SIZE 2048
#define SAMPLE_TASK_STACK 8192
#define PUBLISHER_TASK_STACK 6144
#else
#define PAYLOAD_SIZE 1400
#define SAMPLE_TASK_STACK 6144
#define PUBLISHER_TASK_STACK 4096
#endif
#define UART_CHUNK 192
#define UART_EVENT_QUEUE 32
#define SAMPLE_QUEUE_SIZE 16
#define TEST_UART UART_NUM_1
#define MODBUS_FRAME_MAX 256
#define RAW_FRAME_MAX 64
#define RESPONSE_TIMEOUT_US 1000000LL

static const char *TAG = "meterlink_bench";
static EventGroupHandle_t s_events;
static QueueHandle_t s_uart_events;
static QueueHandle_t s_samples;
static QueueHandle_t s_query_settings;
static QueueHandle_t s_raw_tx_requests;
static esp_mqtt_client_handle_t s_mqtt;
static char s_device[32];
static char s_boot[9];
static char s_topic[96];
static uint32_t s_seq;
#ifdef CONFIG_METERLINK_BENCH_PASSIVE_OBSERVER
static bool s_observer_usb_pads_disabled;

static bool observer_input_only(int pin, gpio_io_config_t *io)
{
    return gpio_get_io_config(pin, io) == ESP_OK && io->fun_sel == PIN_FUNC_GPIO &&
           io->ie && !io->oe && !io->oe_ctrl_by_periph && !io->oe_inv;
}

static void observer_release_outputs(void)
{
    /* USB register readback is valid only after its clock/reset are enabled. */
    if (CONFIG_METERLINK_BENCH_RX_GPIO == 19 || CONFIG_METERLINK_BENCH_RX_GPIO == 20 ||
        CONFIG_METERLINK_BENCH_TX_GPIO == 19 || CONFIG_METERLINK_BENCH_TX_GPIO == 20) {
        PERIPH_RCC_ATOMIC() {
            bool enabled = usb_serial_jtag_ll_module_is_enabled();
            if (!enabled) {
                usb_serial_jtag_ll_enable_bus_clock(true);
                usb_serial_jtag_ll_reset_register();
            }
            usb_serial_jtag_ll_phy_enable_pad(false);
            s_observer_usb_pads_disabled = !usb_serial_jtag_ll_phy_is_pad_enabled();
            if (!enabled) {
                usb_serial_jtag_ll_enable_bus_clock(false);
            }
        }
        ESP_ERROR_CHECK(s_observer_usb_pads_disabled ? ESP_OK : ESP_FAIL);
    } else s_observer_usb_pads_disabled = true;
    ESP_ERROR_CHECK(gpio_reset_pin(CONFIG_METERLINK_BENCH_TX_GPIO));
    ESP_ERROR_CHECK(gpio_set_direction(CONFIG_METERLINK_BENCH_TX_GPIO, GPIO_MODE_INPUT));
    ESP_ERROR_CHECK(gpio_set_pull_mode(CONFIG_METERLINK_BENCH_TX_GPIO, GPIO_FLOATING));
}
#endif
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    uint32_t rx_bytes;
    uint32_t tx_bytes;
    uint32_t rx_chunks;
    uint32_t uart_errors;
    uint32_t dropped_samples;
    uint32_t queries;
    uint32_t responses;
    uint32_t exceptions;
    uint32_t timeouts;
} s_stats;

typedef struct {
    char json[PAYLOAD_SIZE];
} sample_t;

typedef bench_modbus_response_t sensor_result_t;
typedef struct {
    int baud;
    int slave;
    int start;
    int function;
    char parity;
    int count;
    int rx_gpio;
    int tx_gpio;
} query_config_t;

typedef struct {
    size_t length;
    uint8_t bytes[RAW_FRAME_MAX];
} raw_tx_request_t;
static query_config_t s_query_config = {
    .baud = CONFIG_METERLINK_BENCH_BAUD, .slave = CONFIG_METERLINK_BENCH_MODBUS_SLAVE,
    .start = CONFIG_METERLINK_BENCH_MODBUS_START_REG, .function = 3, .parity = 'N',
    .rx_gpio = CONFIG_METERLINK_BENCH_RX_GPIO, .tx_gpio = CONFIG_METERLINK_BENCH_TX_GPIO,
};

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_hex_bytes(const char *text, uint8_t *out, size_t capacity, size_t *written)
{
    size_t count = 0;
    int high = -1;
    for (const char *p = text; *p; ++p) {
        if (*p == ' ' || *p == '\t' || *p == ':' || *p == '-') continue;
        int nibble = hex_nibble(*p);
        if (nibble < 0) return false;
        if (high < 0) high = nibble;
        else {
            if (count >= capacity) return false;
            out[count++] = (uint8_t)((high << 4) | nibble);
            high = -1;
        }
    }
    if (high >= 0 || count == 0 || !written) return false;
    *written = count;
    return true;
}

static void count_drop(void)
{
    portENTER_CRITICAL(&s_lock);
    ++s_stats.dropped_samples;
    portEXIT_CRITICAL(&s_lock);
}

static cJSON *make_sample(const char *source, const uint8_t *bytes, size_t length,
                          const sensor_result_t *sensor)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "schema", "meterlink.bench.v1");
    cJSON_AddStringToObject(root, "device_id", s_device);
    cJSON_AddStringToObject(root, "boot_id", s_boot);
    portENTER_CRITICAL(&s_lock);
    query_config_t current = s_query_config;
    uint32_t seq = ++s_seq;
    uint32_t rx = s_stats.rx_bytes, tx = s_stats.tx_bytes;
    uint32_t chunks = s_stats.rx_chunks, errors = s_stats.uart_errors;
    uint32_t dropped = s_stats.dropped_samples;
    uint32_t queries = s_stats.queries, responses = s_stats.responses;
    uint32_t exceptions = s_stats.exceptions, timeouts = s_stats.timeouts;
    portEXIT_CRITICAL(&s_lock);
    cJSON_AddNumberToObject(root, "seq", seq);
    cJSON_AddNumberToObject(root, "uptime_ms", (double)(esp_timer_get_time() / 1000));
    cJSON_AddStringToObject(root, "source", source);
    cJSON_AddBoolToObject(root, "meter_reading_valid", false);
    cJSON_AddBoolToObject(root, "sensor_reading_valid", false);
    if (sensor) {
        cJSON_AddBoolToObject(root, "modbus_frame_valid", true);
        cJSON *reading = cJSON_AddObjectToObject(root, "modbus");
        if (!reading) { cJSON_Delete(root); return NULL; }
        cJSON_AddStringToObject(reading, "protocol", "modbus_rtu");
        cJSON_AddNumberToObject(reading, "slave", sensor->slave);
        cJSON_AddNumberToObject(reading, "function", sensor->function);
        cJSON_AddNumberToObject(reading, "start_register", current.start);
        if (sensor->function & 0x80) {
            cJSON_AddNumberToObject(reading, "exception_code", sensor->exception);
        } else {
            cJSON_AddNumberToObject(reading, "register0", sensor->registers[0]);
            cJSON_AddNumberToObject(reading, "register1", sensor->registers[1]);
            cJSON_AddStringToObject(reading, "mapping", "unconfirmed; raw register values only");
        }
    }
    cJSON_AddNumberToObject(root, "free_heap_bytes", esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "dropped_samples", dropped);
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        cJSON_AddNumberToObject(root, "wifi_rssi_dbm", ap.rssi);
    }
    cJSON *uart = cJSON_AddObjectToObject(root, "uart");
    if (!uart) { cJSON_Delete(root); return NULL; }
    cJSON_AddNumberToObject(uart, "port", TEST_UART);
    cJSON_AddNumberToObject(uart, "rx_gpio", current.rx_gpio);
#ifdef CONFIG_METERLINK_BENCH_TX_ENABLE
    cJSON_AddNumberToObject(uart, "tx_gpio", current.tx_gpio);
    cJSON_AddBoolToObject(uart, "tx_enabled", true);
#else
    cJSON_AddBoolToObject(uart, "tx_enabled", false);
#endif
#ifdef CONFIG_METERLINK_BENCH_PASSIVE_OBSERVER
    gpio_io_config_t released = {0}, receiver = {0};
    bool tx_released = observer_input_only(CONFIG_METERLINK_BENCH_TX_GPIO, &released);
    bool rx_released = observer_input_only(current.rx_gpio, &receiver);
    cJSON_AddStringToObject(uart, "mode", "passive_observer");
    cJSON_AddNumberToObject(uart, "released_tx_gpio", CONFIG_METERLINK_BENCH_TX_GPIO);
    cJSON_AddBoolToObject(uart, "tx_high_impedance", tx_released && !released.pu && !released.pd);
    cJSON_AddBoolToObject(uart, "rx_output_disabled", rx_released);
    cJSON_AddBoolToObject(uart, "usb_pads_disabled_by_observer", s_observer_usb_pads_disabled);
    cJSON_AddBoolToObject(uart, "gpio_release_verified", tx_released && rx_released &&
                          !released.pu && !released.pd && s_observer_usb_pads_disabled);
#endif
    cJSON_AddNumberToObject(uart, "baud", current.baud);
    char format[] = "8N1";
    format[1] = current.parity;
    cJSON_AddStringToObject(uart, "format", format);
    cJSON_AddNumberToObject(uart, "slave", current.slave);
    cJSON_AddNumberToObject(uart, "start_register", current.start);
    cJSON_AddNumberToObject(uart, "function", current.function);
    cJSON_AddNumberToObject(uart, "rx_bytes_total", rx);
    cJSON_AddNumberToObject(uart, "rx_chunks_total", chunks);
    cJSON_AddNumberToObject(uart, "tx_bytes_total", tx);
    cJSON_AddNumberToObject(uart, "errors_total", errors);
    cJSON_AddNumberToObject(uart, "queries_total", queries);
    cJSON_AddNumberToObject(uart, "responses_total", responses);
    cJSON_AddNumberToObject(uart, "exceptions_total", exceptions);
    cJSON_AddNumberToObject(uart, "timeouts_total", timeouts);
    cJSON_AddStringToObject(uart, "status", responses ? "modbus_responses_received" :
                           (rx ? "raw_bytes_received_unvalidated" : "no_rx_yet"));
    if (bytes && length) {
        char hex[UART_CHUNK * 2 + 1];
        static const char digits[] = "0123456789ABCDEF";
        if (length > UART_CHUNK) length = UART_CHUNK;
        for (size_t i = 0; i < length; ++i) {
            hex[i * 2] = digits[bytes[i] >> 4];
            hex[i * 2 + 1] = digits[bytes[i] & 15];
        }
        hex[length * 2] = 0;
        cJSON_AddStringToObject(root, "raw_hex", hex);
        cJSON_AddNumberToObject(root, "raw_length", length);
        cJSON_AddStringToObject(root, "framing", sensor ? "crc_valid_modbus_frame" : "uart_chunk_not_protocol_frame");
    }
    return root;
}

static void queue_sample(const char *source, const uint8_t *bytes, size_t length,
                         const sensor_result_t *sensor)
{
    cJSON *root = make_sample(source, bytes, length, sensor);
    sample_t sample;
    if (!root) { count_drop(); return; }
    bool ok = cJSON_PrintPreallocated(root, sample.json, sizeof(sample.json), false);
    cJSON_Delete(root);
    if (!ok || xQueueSend(s_samples, &sample, 0) != pdTRUE) count_drop();
}

#ifdef CONFIG_METERLINK_BENCH_TX_ENABLE
static bool send_modbus_query(const query_config_t *config)
{
    uint8_t request[8] = {
        config->slave, config->function,
        (uint8_t)(config->start >> 8),
        (uint8_t)config->start,
        0x00, 0x02, 0x00, 0x00,
    };
    uint16_t crc = bench_modbus_crc16(request, 6);
    request[6] = (uint8_t)crc;
    request[7] = (uint8_t)(crc >> 8);
    ESP_ERROR_CHECK(uart_flush_input(TEST_UART));
    xQueueReset(s_uart_events);
    int n = uart_write_bytes(TEST_UART, request, sizeof(request));
    portENTER_CRITICAL(&s_lock);
    if (n > 0) s_stats.tx_bytes += n;
    ++s_stats.queries;
    portEXIT_CRITICAL(&s_lock);
    if (n == sizeof(request) && uart_wait_tx_done(TEST_UART, pdMS_TO_TICKS(1000)) == ESP_OK) {
        ESP_LOGI(TAG, "Modbus TX baud=%d 8%c1 slave=%d function=%02x start=%d count=2",
                 config->baud, config->parity, config->slave, config->function, config->start);
        return true;
    }
    ESP_LOGW(TAG, "Modbus query TX failed");
    return false;
}
#endif

static void mqtt_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    esp_mqtt_event_handle_t event = data;
    if (id == MQTT_EVENT_CONNECTED) {
        xEventGroupSetBits(s_events, MQTT_READY);
        ESP_LOGI(TAG, "MQTT connected; telemetry topic: %s", s_topic);
    } else if (id == MQTT_EVENT_DISCONNECTED) {
        xEventGroupClearBits(s_events, MQTT_READY);
        ESP_LOGW(TAG, "MQTT disconnected; waiting for reconnect");
    } else if (id == MQTT_EVENT_ERROR) {
        ESP_LOGW(TAG, "MQTT error; see Wi-Fi and broker connectivity");
    } else if (id == MQTT_EVENT_PUBLISHED) {
        ESP_LOGI(TAG, "MQTT PUBACK msg_id=%d (broker receipt, not cloud database ACK)", event->msg_id);
    }
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_events, WIFI_READY | MQTT_READY);
        wifi_event_sta_disconnected_t *event = data;
        ESP_LOGW(TAG, "Bench Wi-Fi disconnected (reason=%u); retrying", event->reason);
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = data;
        xEventGroupSetBits(s_events, WIFI_READY);
        ESP_LOGI(TAG, "Bench Wi-Fi connected, IP=" IPSTR, IP2STR(&event->ip_info.ip));
    }
}

static void start_wifi(void)
{
    const char *ssid = CONFIG_METERLINK_BENCH_WIFI_SSID;
    const char *password = CONFIG_METERLINK_BENCH_WIFI_PASSWORD;
    ESP_ERROR_CHECK(strlen(ssid) > 0 && strlen(ssid) <= 32 && strlen(password) <= 63
                    ? ESP_OK : ESP_ERR_INVALID_ARG);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL));
    wifi_config_t sta = {0};
    memcpy(sta.sta.ssid, ssid, strlen(ssid));
    memcpy(sta.sta.password, password, strlen(password));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Connecting to the configured temporary bench Wi-Fi");
}

/* Host console accepts read-only queries and remapping of the two configured
 * UART pins. Sensor writes, broadcasts and configuration changes are excluded. */
static void query_console_task(void *arg)
{
    (void)arg;
    char line[768];
    size_t used = 0;
    bool overflow = false;
    for (;;) {
        int ch = getchar();
        if (ch == EOF) { clearerr(stdin); vTaskDelay(pdMS_TO_TICKS(20)); continue; }
        if (ch == '\r' || ch == '\n') {
            if (used && !overflow) {
                line[used] = 0;
#ifdef CONFIG_METERLINK_BENCH_CELL_ENABLE
                if (bench_cell_console(line)) {
                    used = 0;
                    overflow = false;
                    continue;
                }
#endif
#ifdef CONFIG_METERLINK_BENCH_PASSIVE_OBSERVER
                if (!strncmp(line, "RAW ", 4) || !strncmp(line, "MB ", 3) || !strncmp(line, "PINS ", 5)) {
                    ESP_LOGW(TAG, "UART_OBSERVER_LOCKED transmit/remapping commands disabled");
                    used = 0;
                    overflow = false;
                    continue;
                }
#endif
                portENTER_CRITICAL(&s_lock);
                query_config_t config = s_query_config;
                portEXIT_CRITICAL(&s_lock);
                int end = 0;
                int rx = -1, tx = -1;
                if (strncmp(line, "PINS ", 5) == 0) {
                    int pins = sscanf(line, "PINS %d %d %n", &rx, &tx, &end);
                    if (pins == 2 && line[end] == 0 && rx != tx &&
                        (((rx == CONFIG_METERLINK_BENCH_RX_GPIO && tx == CONFIG_METERLINK_BENCH_TX_GPIO) ||
                          (rx == CONFIG_METERLINK_BENCH_TX_GPIO && tx == CONFIG_METERLINK_BENCH_RX_GPIO)) ||
                         ((rx == 8 && tx == 3) || (rx == 3 && tx == 8)))) {
                        config.rx_gpio = rx;
                        config.tx_gpio = tx;
                        /* Changing direction pauses queries until the next MB command. */
                        config.count = -1;
                        if (xQueueSend(s_query_settings, &config, 0) != pdTRUE)
                            ESP_LOGW(TAG, "UART_PINS queue full");
                    } else ESP_LOGW(TAG, "UART_PINS invalid; use PINS rx tx with the configured UART pair");
                    used = 0;
                    overflow = false;
                    continue;
                }
                if (strncmp(line, "RAW ", 4) == 0) {
                    raw_tx_request_t raw = {0};
                    if (!parse_hex_bytes(line + 4, raw.bytes, sizeof(raw.bytes), &raw.length) ||
                        xQueueSend(s_raw_tx_requests, &raw, 0) != pdTRUE) {
                        ESP_LOGW(TAG, "RAW invalid or queue full; use RAW 00 11 AA ... (max %d bytes)",
                                 RAW_FRAME_MAX);
                    } else {
                        ESP_LOGI(TAG, "RAW queued length=%u", (unsigned)raw.length);
                    }
                    used = 0;
                    overflow = false;
                    continue;
                }
                int fields = sscanf(line, "MB %d %d %d %d %c %d %n", &config.baud,
                                    &config.slave, &config.start, &config.function,
                                    &config.parity, &config.count, &end);
                if (fields == 6 && line[end] == 0 && config.baud >= 300 && config.baud <= 115200 &&
                    config.slave >= 1 && config.slave <= 247 && config.start >= 0 && config.start <= 65534 &&
                    (config.function == 3 || config.function == 4) &&
                    (config.parity == 'N' || config.parity == 'E' || config.parity == 'O') &&
                    config.count >= 0 && config.count <= 20) {
                    if (xQueueSend(s_query_settings, &config, 0) != pdTRUE)
                        ESP_LOGW(TAG, "MB_CONFIG queue full");
                } else ESP_LOGW(TAG, "MB_CONFIG invalid; expected MB baud slave register function parity count");
            }
            used = 0;
            overflow = false;
        } else if (used < sizeof(line) - 1) line[used++] = (char)ch;
        else overflow = true;
    }
}

static void uart_task(void *arg)
{
    (void)arg;
    uart_config_t config = {
        .baud_rate = CONFIG_METERLINK_BENCH_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(TEST_UART, &config));
    int tx = UART_PIN_NO_CHANGE, rts = UART_PIN_NO_CHANGE;
#ifdef CONFIG_METERLINK_BENCH_TX_ENABLE
    tx = CONFIG_METERLINK_BENCH_TX_GPIO;
    if (CONFIG_METERLINK_BENCH_DE_GPIO >= 0) rts = CONFIG_METERLINK_BENCH_DE_GPIO;
#endif
    /* Select the GPIO IOMUX first. On S3 this releases native USB ownership
     * when the configured UART uses GPIO19/20; UART0 remains the console. */
    ESP_ERROR_CHECK(gpio_reset_pin(CONFIG_METERLINK_BENCH_RX_GPIO));
    if (tx >= 0) ESP_ERROR_CHECK(gpio_reset_pin(tx));
    ESP_ERROR_CHECK(uart_set_pin(TEST_UART, tx, CONFIG_METERLINK_BENCH_RX_GPIO, rts, UART_PIN_NO_CHANGE));
    /* The test transceiver/peer may be absent: UART idle must not float. */
    ESP_ERROR_CHECK(gpio_set_pull_mode(CONFIG_METERLINK_BENCH_RX_GPIO, GPIO_PULLUP_ONLY));
    ESP_ERROR_CHECK(uart_driver_install(TEST_UART, 2048, 0, UART_EVENT_QUEUE, &s_uart_events, 0));
#ifdef CONFIG_METERLINK_BENCH_PASSIVE_OBSERVER
    gpio_io_config_t released = {0}, receiver = {0};
    bool tx_released = observer_input_only(CONFIG_METERLINK_BENCH_TX_GPIO, &released);
    bool rx_released = observer_input_only(CONFIG_METERLINK_BENCH_RX_GPIO, &receiver);
    ESP_ERROR_CHECK(tx_released && rx_released && !released.pu && !released.pd ? ESP_OK : ESP_FAIL);
    ESP_LOGI(TAG, "UART_OBSERVER_READY rx_gpio=%d released_tx_gpio=%d tx_output_enabled=%u tx_oe_peripheral=%u rx_output_enabled=%u usb_pads_disabled=%u",
             CONFIG_METERLINK_BENCH_RX_GPIO, CONFIG_METERLINK_BENCH_TX_GPIO,
             released.oe, released.oe_ctrl_by_periph, receiver.oe, s_observer_usb_pads_disabled);
    ESP_ERROR_CHECK(gpio_dump_io_configuration(stdout,
        (1ULL << CONFIG_METERLINK_BENCH_RX_GPIO) | (1ULL << CONFIG_METERLINK_BENCH_TX_GPIO)));
#endif
#ifdef CONFIG_METERLINK_BENCH_TX_ENABLE
    if (CONFIG_METERLINK_BENCH_DE_GPIO >= 0) {
        ESP_ERROR_CHECK(uart_set_mode(TEST_UART, UART_MODE_RS485_HALF_DUPLEX));
    }
    int64_t next_query = esp_timer_get_time() + 1000000;
#endif
    ESP_LOGI(TAG, "UART1 RX GPIO%d TX GPIO%d, %d 8N1; Modbus sensor polling=%s",
             CONFIG_METERLINK_BENCH_RX_GPIO, CONFIG_METERLINK_BENCH_TX_GPIO,
             CONFIG_METERLINK_BENCH_BAUD,
#ifdef CONFIG_METERLINK_BENCH_TX_ENABLE
             "enabled"
#else
             "disabled"
#endif
    );
    query_config_t current = s_query_config;
#ifdef CONFIG_METERLINK_BENCH_TX_ENABLE
    int remaining_queries = -1;
#endif
    uart_event_t event;
    uint8_t frame[MODBUS_FRAME_MAX];
    size_t frame_size = 0;
    int64_t response_deadline = 0;
    int64_t last_rx_us = 0;
    for (;;) {
        query_config_t updated;
        if (xQueueReceive(s_query_settings, &updated, 0) == pdTRUE) {
            ESP_ERROR_CHECK(uart_wait_tx_done(TEST_UART, pdMS_TO_TICKS(1000)));
            if (current.rx_gpio != updated.rx_gpio || current.tx_gpio != updated.tx_gpio) {
                /* Release both old directions before attaching the new UART routes. */
                ESP_ERROR_CHECK(gpio_reset_pin(current.tx_gpio));
                ESP_ERROR_CHECK(gpio_reset_pin(current.rx_gpio));
                int new_tx = UART_PIN_NO_CHANGE;
#ifdef CONFIG_METERLINK_BENCH_TX_ENABLE
                new_tx = updated.tx_gpio;
#endif
                ESP_ERROR_CHECK(uart_set_pin(TEST_UART, new_tx, updated.rx_gpio, rts, UART_PIN_NO_CHANGE));
                ESP_ERROR_CHECK(gpio_set_pull_mode(updated.rx_gpio, GPIO_PULLUP_ONLY));
            }
            ESP_ERROR_CHECK(uart_set_baudrate(TEST_UART, updated.baud));
            uart_parity_t parity = updated.parity == 'E' ? UART_PARITY_EVEN :
                                   updated.parity == 'O' ? UART_PARITY_ODD : UART_PARITY_DISABLE;
            ESP_ERROR_CHECK(uart_set_parity(TEST_UART, parity));
            ESP_ERROR_CHECK(uart_flush_input(TEST_UART));
            xQueueReset(s_uart_events);
            current = updated;
            portENTER_CRITICAL(&s_lock);
            s_query_config = updated;
            portEXIT_CRITICAL(&s_lock);
#ifdef CONFIG_METERLINK_BENCH_TX_ENABLE
            remaining_queries = updated.count < 0 ? 0 : (updated.count ? updated.count : -1);
#endif
            response_deadline = 0;
            frame_size = 0;
#ifdef CONFIG_METERLINK_BENCH_TX_ENABLE
            next_query = esp_timer_get_time() + 100000;
#endif
            ESP_LOGI(TAG, "MB_CONFIG baud=%d parity=%c slave=%d start=%d function=%d count=%d",
                     current.baud, current.parity, current.slave, current.start, current.function, current.count);
            if (current.count < 0)
                ESP_LOGI(TAG, "UART_PINS rx_gpio=%d tx_gpio=%d polling=paused", current.rx_gpio, current.tx_gpio);
        }
#ifndef CONFIG_METERLINK_BENCH_PASSIVE_OBSERVER
        raw_tx_request_t raw;
        if (xQueueReceive(s_raw_tx_requests, &raw, 0) == pdTRUE) {
            ESP_ERROR_CHECK(uart_wait_tx_done(TEST_UART, pdMS_TO_TICKS(1000)));
            ESP_ERROR_CHECK(uart_flush_input(TEST_UART));
            xQueueReset(s_uart_events);
            int n = uart_write_bytes(TEST_UART, raw.bytes, raw.length);
            portENTER_CRITICAL(&s_lock);
            if (n > 0) s_stats.tx_bytes += n;
            portEXIT_CRITICAL(&s_lock);
            if (n == (int)raw.length && uart_wait_tx_done(TEST_UART, pdMS_TO_TICKS(1000)) == ESP_OK) {
                ESP_LOGI(TAG, "RAW TX baud=%d 8%c1 length=%u", current.baud, current.parity,
                         (unsigned)raw.length);
                ESP_LOG_BUFFER_HEXDUMP(TAG, raw.bytes, raw.length, ESP_LOG_INFO);
                response_deadline = esp_timer_get_time() + RESPONSE_TIMEOUT_US;
                frame_size = 0;
            } else {
                ESP_LOGW(TAG, "RAW TX failed");
            }
        }
#endif
        if (xQueueReceive(s_uart_events, &event, pdMS_TO_TICKS(100)) == pdTRUE) {
            if (event.type == UART_DATA) {
                size_t remaining = event.size;
                while (remaining) {
                    uint8_t bytes[UART_CHUNK];
                    size_t length = remaining > sizeof(bytes) ? sizeof(bytes) : remaining;
                    int n = uart_read_bytes(TEST_UART, bytes, length, pdMS_TO_TICKS(50));
                    if (n <= 0) break;
                    remaining -= n;
                    portENTER_CRITICAL(&s_lock);
                    s_stats.rx_bytes += n;
                    ++s_stats.rx_chunks;
                    portEXIT_CRITICAL(&s_lock);
                    ESP_LOGI(TAG, "UART RX %d raw bytes (not yet a validated meter frame)", n);
                    ESP_LOG_BUFFER_HEXDUMP(TAG, bytes, (size_t)n, ESP_LOG_INFO);
                    const int64_t now = esp_timer_get_time();
                    if (!response_deadline || now > response_deadline) {
                        queue_sample("uart_rx", bytes, (size_t)n, NULL);
                        continue;
                    }
                    /* Discard stale partial responses instead of joining two polls. */
                    if (now - last_rx_us > 50000 || frame_size + (size_t)n > sizeof(frame)) frame_size = 0;
                    last_rx_us = now;
                    memcpy(frame + frame_size, bytes, (size_t)n);
                    frame_size += (size_t)n;
                    sensor_result_t sensor;
                    if (bench_modbus_find_response(frame, frame_size,
                                                   current.slave, current.function, &sensor)) {
                        portENTER_CRITICAL(&s_lock);
                        if (sensor.function & 0x80) ++s_stats.exceptions;
                        else ++s_stats.responses;
                        portEXIT_CRITICAL(&s_lock);
                        queue_sample("modbus_response", frame + sensor.offset, sensor.length, &sensor);
                        ESP_LOGI(TAG, "Modbus RX function=%02x CRC valid; registers=%u,%u exception=%u",
                                 sensor.function, sensor.registers[0], sensor.registers[1], sensor.exception);
                        frame_size = 0;
                        response_deadline = 0;
                    } else {
                        queue_sample("uart_rx", bytes, (size_t)n, NULL);
                    }
                }
            } else if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL ||
                       event.type == UART_PARITY_ERR || event.type == UART_FRAME_ERR || event.type == UART_BREAK) {
                portENTER_CRITICAL(&s_lock);
                ++s_stats.uart_errors;
                portEXIT_CRITICAL(&s_lock);
                ESP_LOGW(TAG, "UART event=%d; check level, wiring, baud and direction", event.type);
                if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL) {
                    uart_flush_input(TEST_UART);
                    xQueueReset(s_uart_events);
                }
                frame_size = 0;
            }
        }
#ifdef CONFIG_METERLINK_BENCH_TX_ENABLE
        if (response_deadline && esp_timer_get_time() > response_deadline) {
            response_deadline = 0;
            frame_size = 0;
            portENTER_CRITICAL(&s_lock);
            ++s_stats.timeouts;
            portEXIT_CRITICAL(&s_lock);
            ESP_LOGW(TAG, "Modbus response timeout (slave=%d)", current.slave);
        }
        if (remaining_queries != 0 && esp_timer_get_time() >= next_query) {
            frame_size = 0;
            if (remaining_queries > 0) --remaining_queries;
            response_deadline = send_modbus_query(&current) ? esp_timer_get_time() + RESPONSE_TIMEOUT_US : 0;
            next_query = esp_timer_get_time() + CONFIG_METERLINK_BENCH_QUERY_INTERVAL * 1000000LL;
        }
#endif
    }
}

static void status_task(void *arg)
{
    (void)arg;
    for (;;) {
        queue_sample("runtime_status", NULL, 0, NULL);
        vTaskDelay(pdMS_TO_TICKS(CONFIG_METERLINK_BENCH_INTERVAL * 1000));
    }
}

static void publisher_task(void *arg)
{
    (void)arg;
    sample_t pending;
    for (;;) {
        static bool started = false;
        xEventGroupWaitBits(s_events, WIFI_READY, pdFALSE, pdTRUE, portMAX_DELAY);
        if (!started) {
            ESP_ERROR_CHECK(esp_mqtt_client_start(s_mqtt));
            started = true;
        }
        xEventGroupWaitBits(s_events, WIFI_READY | MQTT_READY, pdFALSE, pdTRUE, portMAX_DELAY);
        if (xQueueReceive(s_samples, &pending, pdMS_TO_TICKS(1000)) != pdTRUE) continue;
        int id = esp_mqtt_client_enqueue(s_mqtt, s_topic, pending.json, 0, 1, 0, true);
        if (id < 0) {
            count_drop();
            ESP_LOGW(TAG, "MQTT outbox refused sample; drop counted");
        }
#ifdef CONFIG_METERLINK_BENCH_SAMPLE_CONSOLE
        else ESP_LOGI(TAG, "BENCH_SAMPLE %s", pending.json);
#endif
    }
}

void app_main(void)
{
#ifdef CONFIG_METERLINK_BENCH_PASSIVE_OBSERVER
    observer_release_outputs();
#endif
    /* Never erase user NVS automatically, even on an incompatible old layout. */
    ESP_ERROR_CHECK(nvs_flash_init());
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    snprintf(s_device, sizeof(s_device), "ml-%02x%02x%02x%02x%02x%02x", MAC2STR(mac));
    snprintf(s_topic, sizeof(s_topic), "meterlink/bench/%s/telemetry", s_device);
    s_events = xEventGroupCreate();
    s_samples = xQueueCreate(SAMPLE_QUEUE_SIZE, sizeof(sample_t));
    s_query_settings = xQueueCreate(4, sizeof(query_config_t));
    s_raw_tx_requests = xQueueCreate(4, sizeof(raw_tx_request_t));
    assert(s_events && s_samples && s_query_settings && s_raw_tx_requests);
#ifdef CONFIG_METERLINK_BENCH_CELL_ENABLE
    bench_cell_start();
#endif
    start_wifi();
    snprintf(s_boot, sizeof(s_boot), "%08" PRIx32, esp_random());
    esp_mqtt_client_config_t mqtt_config = {
        .broker.address.uri = CONFIG_METERLINK_BENCH_BROKER,
        .credentials.client_id = s_device,
        .session.keepalive = 30,
        .network.reconnect_timeout_ms = 5000,
        .outbox.limit = 32768,
    };
    s_mqtt = esp_mqtt_client_init(&mqtt_config);
    assert(s_mqtt);
    ESP_ERROR_CHECK(esp_mqtt_client_register_event(s_mqtt, ESP_EVENT_ANY_ID, mqtt_event, NULL));
    /* UART acquisition continues while the network task waits for Wi-Fi. */
    ESP_ERROR_CHECK(xTaskCreate(uart_task, "uart_rx", SAMPLE_TASK_STACK, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(status_task, "status", SAMPLE_TASK_STACK, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(publisher_task, "publisher", PUBLISHER_TASK_STACK, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(query_console_task, "query_console", 4096, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "Device %s boot %s topic %s", s_device, s_boot, s_topic);
}
