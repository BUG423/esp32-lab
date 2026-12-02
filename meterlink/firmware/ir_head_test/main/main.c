/*
 * MeterLink IR head bench test
 *
 * Wiring for this temporary image:
 *   ESP32-S3 GPIO18 -> transmitter DATA/IN
 *   ESP32-S3 GPIO8  <- receiver OUT
 *   ESP32-S3 GND    -> both module GND pins
 *
 * GPIO18 is driven by RMT. A high RMT envelope is modulated by the RMT
 * peripheral at 38 kHz (roughly 1/3 duty cycle), so a plain IR LED driver
 * board can be used without an external 38 kHz oscillator. The purchased
 * transmitter is the plain type and therefore always uses this carrier. The
 * receiver is assumed to be a common 38 kHz
 * demodulating module: its OUT is a baseband UART signal, not a 38 kHz wave.
 *
 * This is a read-only, temporary test image. It does not configure the 4G
 * module or RS485 UART, because GPIO18 would otherwise be driven by RS485.
 */
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "meter_protocol.h"

#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define IR_TX_GPIO          18
#define IR_RX_GPIO          8
#define IR_UART             UART_NUM_1
#define IR_RESOLUTION_HZ    1000000U
#define IR_BAUD             1200
#define IR_RX_BUFFER        4096
#define IR_TIMEOUT_MS       1800
#define IR_WAKE_BYTES       4
#define IR_MAX_TX_SYMBOLS  512

static const char *TAG = "ir_head_test";
static rmt_channel_handle_t s_tx;
static rmt_encoder_handle_t s_copy_encoder;
static bool s_polling = true;
static SemaphoreHandle_t s_io_lock;
static _Atomic uint32_t s_rx_edges;
static uint8_t s_meter_address[6] = { 0x02, 0x00, 0x00, 0x03, 0x13, 0x00 };
static bool s_have_meter_address = true;

static void dump_hex(const char *label, const uint8_t *data, size_t len)
{
    printf("%s", label);
    for (size_t i = 0; i < len; ++i) printf("%02X%s", data[i], i + 1 == len ? "" : " ");
    printf("\n");
}

static void IRAM_ATTR rx_edge_isr(void *arg)
{
    (void)arg;
    atomic_fetch_add_explicit(&s_rx_edges, 1, memory_order_relaxed);
}

static void print_meter_address(const uint8_t address[6], char out[13])
{
    /* DL/T645 transmits the address least significant byte first. */
    for (int i = 0; i < 6; ++i) snprintf(out + i * 2, 3, "%02X", address[5 - i]);
    out[12] = '\0';
}

static void configure_carrier(void)
{
    rmt_carrier_config_t cfg = {
        .frequency_hz = 38000,
        .duty_cycle = 0.33f,
        .flags = {
            .polarity_active_low = 0,
            .always_on = 0,
        },
    };
    ESP_ERROR_CHECK(rmt_apply_carrier(s_tx, &cfg));
    ESP_LOGI(TAG, "TX mode: fixed 38 kHz carrier + envelope");
}

/* Append one UART 8E1 bit. A logical 0 is represented by carrier during the
 * whole bit. A logical 1 is an unmodulated low envelope. The receiver's OUT
 * therefore becomes an ordinary 1200 8E1 UART stream. */
static size_t append_uart_bit(rmt_symbol_word_t *symbols, size_t at, bool bit)
{
    /* Keep both RMT half-symbol durations non-zero. A zero second duration
     * is accepted by the driver but can collapse the envelope boundary on
     * some receiver heads, especially for long runs of identical bits. */
    const uint32_t level = bit ? 0U : 1U;
    symbols[at++] = (rmt_symbol_word_t){
        .level0 = level, .duration0 = 416,
        .level1 = level, .duration1 = 417,
    };
    return at;
}

static size_t build_uart_symbols(const uint8_t *data, size_t len,
                                 rmt_symbol_word_t *symbols, size_t capacity)
{
    size_t n = 0;
    for (size_t i = 0; i < len; ++i) {
        uint8_t value = data[i];
        bool parity = false;
        /* Start bit is zero. */
        if (n >= capacity) return 0;
        n = append_uart_bit(symbols, n, false);
        for (int bit = 0; bit < 8; ++bit) {
            bool one = (value >> bit) & 1u;
            parity ^= one;
            if (n >= capacity) return 0;
            n = append_uart_bit(symbols, n, one);
        }
        /* Even parity: parity bit is one when the data has odd popcount. */
        if (n >= capacity) return 0;
        n = append_uart_bit(symbols, n, parity);
        /* One stop bit. */
        if (n >= capacity) return 0;
        n = append_uart_bit(symbols, n, true);
    }
    return n;
}

static esp_err_t send_uart_bytes(const uint8_t *data, size_t len)
{
    if (!data || len == 0 || len * 10 > IR_MAX_TX_SYMBOLS) return ESP_ERR_INVALID_SIZE;
    static rmt_symbol_word_t symbols[IR_MAX_TX_SYMBOLS];
    size_t count = build_uart_symbols(data, len, symbols, IR_MAX_TX_SYMBOLS);
    if (count == 0) return ESP_ERR_INVALID_SIZE;
    rmt_transmit_config_t tx_cfg = {
        .loop_count = 0,
        .flags = { .eot_level = 0, .queue_nonblocking = 0 },
    };
    esp_err_t err = rmt_transmit(s_tx, s_copy_encoder, symbols,
                                 count * sizeof(symbols[0]), &tx_cfg);
    if (err != ESP_OK) return err;
    return rmt_tx_wait_all_done(s_tx, 2500);
}

static void carrier_burst_test(void)
{
    if (xSemaphoreTake(s_io_lock, pdMS_TO_TICKS(2500)) != pdTRUE) {
        ESP_LOGW(TAG, "IR transaction busy; carrier test skipped");
        return;
    }
    static const rmt_symbol_word_t carrier_symbol = {
        .level0 = 1, .duration0 = 1000,
        .level1 = 0, .duration1 = 1,
    };
    rmt_transmit_config_t tx_cfg = {
        .loop_count = -1,
        .flags = { .eot_level = 0, .queue_nonblocking = 0 },
    };
    int before = gpio_get_level(IR_RX_GPIO);
    uint32_t edges_before = atomic_load_explicit(&s_rx_edges, memory_order_relaxed);
    ESP_LOGI(TAG, "carrier test: GPIO8 before=%d, GPIO18 emits continuous 38 kHz for 500 ms", before);
    esp_err_t err = rmt_transmit(s_tx, s_copy_encoder, &carrier_symbol,
                                 sizeof(carrier_symbol), &tx_cfg);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(500));
        (void)rmt_disable(s_tx);
        (void)rmt_enable(s_tx);
        configure_carrier();
    }
    int after = gpio_get_level(IR_RX_GPIO);
    uint32_t edges = atomic_load_explicit(&s_rx_edges, memory_order_relaxed) - edges_before;
    ESP_LOGI(TAG, "carrier test: result=%s, GPIO8 after=%d, edges=%u",
             esp_err_to_name(err), after, (unsigned)edges);
    xSemaphoreGive(s_io_lock);
}

static bool build_request(bool wildcard, uint8_t control,
                          const uint8_t *di_wire, size_t di_len,
                          uint8_t *out, size_t capacity, size_t *written)
{
    if (capacity < IR_WAKE_BYTES + 267 || !out || !written) return false;
    memset(out, 0xFE, IR_WAKE_BYTES);
    uint8_t address[6];
    if (wildcard) memset(address, 0xAA, sizeof(address));
    else memcpy(address, s_meter_address, sizeof(address));
    size_t frame_len = 0;
    if (!meter_dlt645_encode(address, control, di_wire, di_len,
                             out + IR_WAKE_BYTES, capacity - IR_WAKE_BYTES,
                             &frame_len)) return false;
    *written = IR_WAKE_BYTES + frame_len;
    return true;
}

static bool parse_reply(const uint8_t *raw, size_t raw_len,
                        const uint8_t *tx_frame, size_t tx_frame_len,
                        uint8_t expected_control, const uint8_t *expected_di,
                        size_t expected_di_len, size_t expected_value_len)
{
    meter_dlt645_stream_t stream;
    meter_dlt645_stream_init(&stream);
    if (!meter_dlt645_stream_push(&stream, raw, raw_len)) return false;
    uint8_t frame[METER_DLT645_MAX_FRAME];
    size_t frame_len = 0;
    for (;;) {
        meter_dlt645_stream_result_t result = meter_dlt645_stream_next(
            &stream, frame, sizeof(frame), &frame_len);
        if (result == METER_DLT645_STREAM_EMPTY) return false;
        if (result != METER_DLT645_STREAM_FRAME) continue;

        uint8_t address[6], control, data[255];
        size_t data_len = 0;
        if (!meter_dlt645_decode(frame, frame_len, address, &control,
                                 data, sizeof(data), &data_len)) continue;
        char address_text[13];
        print_meter_address(address, address_text);
        dump_hex("RX frame: ", frame, frame_len);

        /* The transmitter and receiver are mounted in the same optical head,
         * so the receiver can see our own request before the meter answers.
         * Ignore an exact copy of the DLT645 frame that this transaction sent.
         * We deliberately filter only an exact frame; a partially corrupted
         * frame must still go through normal validation and must never be
         * mistaken for a valid meter reply. */
        if (tx_frame && tx_frame_len == frame_len &&
            memcmp(frame, tx_frame, tx_frame_len) == 0) {
            ESP_LOGI(TAG, "filtered local optical echo (control=0x%02X, %u bytes)",
                     control, (unsigned)frame_len);
            continue;
        }

        ESP_LOGI(TAG, "valid DL/T645 frame address=%s control=0x%02X data_len=%u",
                 address_text, control, (unsigned)data_len);

        if (expected_control == 0x93) {
            if (control != 0x93 || data_len != 6 || memcmp(data, address, 6) != 0) {
                ESP_LOGW(TAG, "address response has unexpected control/data");
                continue;
            }
            memcpy(s_meter_address, address, 6);
            s_have_meter_address = true;
            ESP_LOGW(TAG, "!!! VALID METER ADDRESS: %s !!!", address_text);
            return true;
        }
        if (control != expected_control || data_len != expected_di_len + expected_value_len ||
            memcmp(data, expected_di, expected_di_len) != 0) {
            ESP_LOGW(TAG, "valid frame but not the requested DI/control");
            continue;
        }
        if (expected_value_len > 4) return false;
        char digits[11];
        for (size_t i = 0; i < expected_value_len; ++i)
            snprintf(digits + i * 2, 3, "%02X", data[expected_di_len + expected_value_len - 1 - i]);
        digits[expected_value_len * 2] = '\0';
        double value = strtod(digits, NULL) / 100.0;
        ESP_LOGW(TAG, "!!! VALID METER READING: %s = %.2f (DI %02X%02X%02X%02X) !!!",
                 expected_di_len == 4 && expected_di[2] == 1 ? "正向有功总电能(kWh)" : "meter value",
                 value, expected_di[3], expected_di[2], expected_di[1], expected_di[0]);
        return true;
    }
}

static bool exchange(const uint8_t *request, size_t request_len,
                     uint8_t expected_control, const uint8_t *di,
                     size_t di_len, size_t value_len)
{
    if (xSemaphoreTake(s_io_lock, pdMS_TO_TICKS(2500)) != pdTRUE) {
        ESP_LOGW(TAG, "IR transaction busy; command skipped");
        return false;
    }
    uart_flush_input(IR_UART);
    uint32_t edges_before = atomic_load_explicit(&s_rx_edges, memory_order_relaxed);
    int idle_before = gpio_get_level(IR_RX_GPIO);
    ESP_LOGI(TAG, "TX mode=38k, baud=1200 8E1");
    dump_hex("TX frame: ", request, request_len);
    esp_err_t err = send_uart_bytes(request, request_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RMT transmit failed: %s", esp_err_to_name(err));
        xSemaphoreGive(s_io_lock);
        return false;
    }

    uint8_t raw[512];
    size_t raw_len = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)IR_TIMEOUT_MS * 1000;
    while (esp_timer_get_time() < deadline && raw_len < sizeof(raw)) {
        int n = uart_read_bytes(IR_UART, raw + raw_len, sizeof(raw) - raw_len,
                                pdMS_TO_TICKS(60));
        if (n > 0) raw_len += (size_t)n;
    }
    if (raw_len == 0) {
        uint32_t edges = atomic_load_explicit(&s_rx_edges, memory_order_relaxed) - edges_before;
        ESP_LOGW(TAG, "RX timeout: no UART bytes (GPIO8 idle=%d, edges=%u); check module power, GND, optical alignment, OUT polarity, and whether OUT is a demodulated signal",
                 idle_before, (unsigned)edges);
        xSemaphoreGive(s_io_lock);
        return false;
    }
    uint32_t edges = atomic_load_explicit(&s_rx_edges, memory_order_relaxed) - edges_before;
    ESP_LOGI(TAG, "GPIO8 edge count during transaction: %u", (unsigned)edges);
    dump_hex("RX raw: ", raw, raw_len);
    /* request contains four FE wake-up bytes followed by the DLT645 frame. */
    const uint8_t *tx_frame = request_len > IR_WAKE_BYTES
                            ? request + IR_WAKE_BYTES : NULL;
    size_t tx_frame_len = request_len > IR_WAKE_BYTES
                        ? request_len - IR_WAKE_BYTES : 0;
    bool valid = parse_reply(raw, raw_len, tx_frame, tx_frame_len,
                             expected_control, di, di_len, value_len);
    xSemaphoreGive(s_io_lock);
    return valid;
}

static void read_address(void)
{
    uint8_t request[300];
    size_t len = 0;
    if (!build_request(true, 0x13, NULL, 0, request, sizeof(request), &len)) return;
    (void)exchange(request, len, 0x93, NULL, 0, 6);
}

static void read_energy(void)
{
    static const uint8_t di_wire[4] = { 0x00, 0x00, 0x01, 0x00 };
    uint8_t request[300];
    size_t len = 0;
    if (!s_have_meter_address) {
        read_address();
        if (!s_have_meter_address) return;
    }
    if (!build_request(false, 0x11, di_wire, sizeof(di_wire), request, sizeof(request), &len)) return;
    (void)exchange(request, len, 0x91, di_wire, sizeof(di_wire), 4);
}

static void read_voltage(void)
{
    static const uint8_t di_wire[4] = { 0x00, 0x01, 0x01, 0x02 };
    uint8_t request[300];
    size_t len = 0;
    if (!s_have_meter_address) {
        read_address();
        if (!s_have_meter_address) return;
    }
    if (!build_request(false, 0x11, di_wire, sizeof(di_wire), request, sizeof(request), &len)) return;
    (void)exchange(request, len, 0x91, di_wire, sizeof(di_wire), 2);
}

static void test_pattern(void)
{
    static const uint8_t pattern[] = { 0x00, 0xFF, 0x55, 0xAA, 0x68 };
    if (xSemaphoreTake(s_io_lock, pdMS_TO_TICKS(2500)) != pdTRUE) {
        ESP_LOGW(TAG, "IR transaction busy; pattern skipped");
        return;
    }
    uart_flush_input(IR_UART);
    dump_hex("TX pattern: ", pattern, sizeof(pattern));
    if (send_uart_bytes(pattern, sizeof(pattern)) != ESP_OK) {
        xSemaphoreGive(s_io_lock);
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(120));
    uint8_t raw[64];
    int n = uart_read_bytes(IR_UART, raw, sizeof(raw), pdMS_TO_TICKS(300));
    if (n > 0) dump_hex("RX loopback: ", raw, (size_t)n);
    else ESP_LOGW(TAG, "loopback returned no bytes");
    xSemaphoreGive(s_io_lock);
}

static void print_help(void)
{
    printf("Commands: a=wildcard address, e=energy 00010000, v=voltage 02010100, "
           "x=local pattern, c=500ms continuous 38k test, r=toggle periodic polling, ?=help\n");
}

static void console_task(void *arg)
{
    (void)arg;
    print_help();
    for (;;) {
        int c = getchar();
        if (c == EOF) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        switch (c) {
        case 'a': case 'A': read_address(); break;
        case 'e': case 'E': read_energy(); break;
        case 'v': case 'V': read_voltage(); break;
        case 'x': case 'X': test_pattern(); break;
        case 'c': case 'C': carrier_burst_test(); break;
        case 'r': case 'R':
            s_polling = !s_polling;
            ESP_LOGI(TAG, "periodic polling %s", s_polling ? "enabled" : "disabled");
            break;
        case '?': print_help(); break;
        default: break;
        }
    }
}

static void poll_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1200));
    for (;;) {
        if (s_polling) {
            /* Address discovery first is useful when a different meter is
             * attached. It is read-only and does not assume the old address. */
            read_address();
            read_energy();
        }
        vTaskDelay(pdMS_TO_TICKS(6000));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "ESP32-S3 IR head test: TX GPIO%d, RX GPIO%d", IR_TX_GPIO, IR_RX_GPIO);
    ESP_LOGW(TAG, "GPIO18 is temporarily NOT RS485 in this image; do not run it with the RS485 wiring active");

    uart_config_t uart_cfg = {
        .baud_rate = IR_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_EVEN,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(IR_UART, &uart_cfg));
    ESP_ERROR_CHECK(uart_set_pin(IR_UART, UART_PIN_NO_CHANGE, IR_RX_GPIO,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(IR_UART, IR_RX_BUFFER, 0, 0, NULL, 0));

    gpio_config_t rx_gpio_cfg = {
        .pin_bit_mask = 1ULL << IR_RX_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&rx_gpio_cfg));
    ESP_ERROR_CHECK(gpio_install_isr_service(ESP_INTR_FLAG_IRAM));
    ESP_ERROR_CHECK(gpio_isr_handler_add(IR_RX_GPIO, rx_edge_isr, NULL));

    rmt_tx_channel_config_t tx_cfg = {
        .gpio_num = IR_TX_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = IR_RESOLUTION_HZ,
        .mem_block_symbols = 128,
        .trans_queue_depth = 2,
        .flags = { .invert_out = 0, .with_dma = 0, .io_loop_back = 0,
                   .io_od_mode = 0, .allow_pd = 0 },
    };
    ESP_ERROR_CHECK(rmt_new_tx_channel(&tx_cfg, &s_tx));
    rmt_copy_encoder_config_t copy_cfg = { };
    ESP_ERROR_CHECK(rmt_new_copy_encoder(&copy_cfg, &s_copy_encoder));
    ESP_ERROR_CHECK(rmt_enable(s_tx));
    configure_carrier();

    s_io_lock = xSemaphoreCreateMutex();
    configASSERT(s_io_lock);

    /* parse_reply() keeps a maximum-size DLT645 frame on its call stack.
     * Address/energy commands are also used interactively, so leave enough
     * headroom for the console task instead of allowing a stack overflow
     * after a command sequence. */
    xTaskCreate(console_task, "ir_console", 8192, NULL, 4, NULL);
    xTaskCreate(poll_task, "ir_poll", 6144, NULL, 5, NULL);
}
