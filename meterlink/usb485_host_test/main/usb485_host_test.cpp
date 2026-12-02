/* ESP32-S3 USB Host -> USB-RS485 -> Modbus sensor bench test.
 *
 * GPIO19/20 are the native USB D-/D+ pins.  The USB converter must be
 * powered from a real 5 V VBUS source; data wires alone are insufficient.
 * This image is intentionally a bench image and uses the existing CH340
 * UART0 for logs, UART2 (GPIO11/12) for ML307R AT commands, and the USB Host
 * VCP drivers for CH34x/CP210x/FTDI converters.
 */

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb/cdc_acm_host.h"
#include "usb/usb_host.h"
#include "usb/vcp.hpp"
#include "usb/vcp_ch34x.hpp"
#include "usb/vcp_cp210x.hpp"
#include "usb/vcp_ftdi.hpp"
#include "modem_parse.h"

using namespace esp_usb;

namespace {
static constexpr uart_port_t MODEM_UART = UART_NUM_2;
static constexpr int MODEM_RX = 11;  // ML307R TX -> ESP32 RX
static constexpr int MODEM_TX = 12;  // ESP32 TX -> ML307R RX
static constexpr int SENSOR_BAUD = 9600;
static constexpr int SENSOR_TIMEOUT_MS = 1200;
static const char *TAG = "usb485_test";

struct RxChunk {
    size_t len;
    uint8_t data[128];
};

struct Sample {
    uint32_t seq;
    uint64_t uptime_ms;
    uint16_t register0;
    uint16_t register1;
};
struct Diagnostic { char command[32]; };

static QueueHandle_t s_rx_queue;
static QueueHandle_t s_samples;
static QueueHandle_t s_diagnostics;
static SemaphoreHandle_t s_disconnected;
static CdcAcmDevice *s_vcp = nullptr;
static volatile bool s_usb_disconnected = false;
static bool s_mqtt_session_ready = false;
static uint32_t s_sample_seq = 0;
static uint32_t s_registration_failures = 0;
static int64_t s_registration_started_us = -1;
static bool s_reporting_configured = false;
static char s_device_id[32] = "usb485-unknown";
static char s_boot_id[9];

static uint16_t modbus_crc(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1) ? static_cast<uint16_t>((crc >> 1) ^ 0xa001) :
                              static_cast<uint16_t>(crc >> 1);
        }
    }
    return crc;
}

static bool rx_callback(const uint8_t *data, size_t len, void *)
{
    size_t offset = 0;
    while (offset < len) {
        RxChunk chunk{};
        chunk.len = std::min(sizeof(chunk.data), len - offset);
        memcpy(chunk.data, data + offset, chunk.len);
        if (xQueueSend(s_rx_queue, &chunk, 0) != pdTRUE) {
            ESP_LOGW(TAG, "USB RX queue full; dropped %u bytes", (unsigned)chunk.len);
        }
        offset += chunk.len;
    }
    return true;
}

static void usb_event_callback(const cdc_acm_host_dev_event_data_t *event, void *)
{
    if (event->type == CDC_ACM_HOST_DEVICE_DISCONNECTED) {
        ESP_LOGW(TAG, "USB-RS485 converter disconnected");
        s_usb_disconnected = true;
        xSemaphoreGive(s_disconnected);
    } else if (event->type == CDC_ACM_HOST_ERROR) {
        ESP_LOGE(TAG, "USB CDC error %d", event->data.error);
    } else if (event->type == CDC_ACM_HOST_SERIAL_STATE) {
        ESP_LOGI(TAG, "USB serial state 0x%04X", event->data.serial_state.val);
    }
}

static void usb_library_task(void *)
{
    while (true) {
        uint32_t flags = 0;
        ESP_ERROR_CHECK(usb_host_lib_handle_events(portMAX_DELAY, &flags));
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            ESP_ERROR_CHECK(usb_host_device_free_all());
        }
    }
}

static void modem_init(void)
{
    uart_config_t config = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(MODEM_UART, &config));
    ESP_ERROR_CHECK(uart_set_pin(MODEM_UART, MODEM_TX, MODEM_RX,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(MODEM_UART, 4096, 0, 0, nullptr, 0));
    ESP_LOGI(TAG, "ML307R UART2 RX GPIO%d TX GPIO%d 115200 8N1", MODEM_RX, MODEM_TX);
}

static bool modem_command(const char *command, char *reply, size_t reply_size, int wait_ms)
{
    uart_flush_input(MODEM_UART);
    ESP_LOGI(TAG, "MODEM TX: %s", command);
    uart_write_bytes(MODEM_UART, command, strlen(command));
    uart_write_bytes(MODEM_UART, "\r", 1);
    uart_wait_tx_done(MODEM_UART, pdMS_TO_TICKS(1000));
    size_t used = 0;
    reply[0] = 0;
    int64_t deadline = esp_timer_get_time() + static_cast<int64_t>(wait_ms) * 1000;
    while (esp_timer_get_time() < deadline && used + 1 < reply_size) {
        int n = uart_read_bytes(MODEM_UART, reinterpret_cast<uint8_t *>(reply + used),
                                reply_size - used - 1, pdMS_TO_TICKS(50));
        if (n > 0) {
            used += static_cast<size_t>(n);
            reply[used] = 0;
            if (ml_at_terminal_result(reply) != 0) break;
        }
    }
    reply[used] = 0;
    ESP_LOGI(TAG, "MODEM RX: %s", reply[0] ? reply : "<timeout>");
    return ml_at_terminal_result(reply) == 1;
}

/* Some ML307R commands return an immediate OK and then a later URC.  MQTTCONN
 * and MQTTPUB must be considered complete only after their URC arrives. */
static bool modem_command_wait_urc(const char *command, const char *urc,
                                   char *reply, size_t reply_size, int wait_ms)
{
    uart_flush_input(MODEM_UART);
    ESP_LOGI(TAG, "MODEM TX: %s", command);
    uart_write_bytes(MODEM_UART, command, strlen(command));
    uart_write_bytes(MODEM_UART, "\r", 1);
    uart_wait_tx_done(MODEM_UART, pdMS_TO_TICKS(1000));
    size_t used = 0;
    reply[0] = 0;
    int64_t deadline = esp_timer_get_time() + static_cast<int64_t>(wait_ms) * 1000;
    while (esp_timer_get_time() < deadline && used + 1 < reply_size) {
        int n = uart_read_bytes(MODEM_UART, reinterpret_cast<uint8_t *>(reply + used),
                                reply_size - used - 1, pdMS_TO_TICKS(50));
        if (n > 0) {
            used += static_cast<size_t>(n);
            reply[used] = 0;
            if (ml_at_terminal_result(reply) < 0) break;
            if (strstr(reply, urc) &&
                (!strcmp(urc, "\"puback\",5,") ? ml_at_mqtt_puback(reply, 5) :
                 (ml_at_terminal_result(reply) == 1 &&
                  (strchr(strstr(reply, urc), '\r') || strchr(strstr(reply, urc), '\n'))))) break;
        }
    }
    reply[used] = 0;
    ESP_LOGI(TAG, "MODEM RX: %s", reply[0] ? reply : "<timeout>");
    if (ml_at_terminal_result(reply) < 0) return false;
    return !strcmp(urc, "\"puback\",5,") ? ml_at_mqtt_puback(reply, 5) :
           (ml_at_terminal_result(reply) == 1 && strstr(reply, urc) != nullptr);
}

static bool modem_is_registered(const char *reply)
{
    const int status = ml_at_registration_status(reply);
    return status == 1 || status == 5;
}

/* Bring up the packet service in the order required by the ML307R guide.
 * The old bench image attempted MIPCALL even while CEREG was 0,0, which only
 * produced ERROR forever and hid the actual radio-registration failure. */
static bool modem_prepare_pdp(char *state, size_t state_size)
{
    if (!modem_command("AT", state, state_size, 1000)) return false;
    if (!modem_command("AT+CPIN?", state, state_size, 1000) ||
        !strstr(state, "+CPIN: READY")) {
        ESP_LOGW(TAG, "ML307R SIM is not ready");
        return false;
    }

    if (!modem_command("AT+CFUN?", state, state_size, 1000)) return false;
    if (!strstr(state, "+CFUN: 1")) {
        ESP_LOGW(TAG, "ML307R radio is not in full-function mode; enabling it");
        if (!modem_command("AT+CFUN=1", state, state_size, 10000)) {
            ESP_LOGW(TAG, "ML307R AT+CFUN=1 failed");
            return false;
        }
        /* CFUN=1 can return before the protocol stack has restarted. */
        vTaskDelay(pdMS_TO_TICKS(3000));
    }

    /* n=3 asks ML307R for registration and reject-cause information when the
     * firmware provides it.  Older revisions may return plain OK; that is
     * harmless, so the command is diagnostic rather than a gate. */
    if (!s_reporting_configured) {
        s_reporting_configured = modem_command("AT+CEREG=3", state, state_size, 1000);
    }
    modem_command("AT+CSQ", state, state_size, 2000);
    if (!modem_command("AT+CEREG?", state, state_size, 2000) ||
        !modem_is_registered(state)) {
        ++s_registration_failures;
        const int status = ml_at_registration_status(state);
        ESP_LOGW(TAG, "REGISTRATION status=%d (0=idle 2=searching 3=denied 1/5=registered)", status);
        /* COPS? is read-only and helps distinguish no suitable cell from an
         * operator-selection problem without changing the user's SIM/APN. */
        modem_command("AT+COPS?", state, state_size, 2000);
        const int64_t now = esp_timer_get_time();
        if (s_registration_started_us < 0) s_registration_started_us = now;
        /* The LTE stack owns registration/backoff timers (T3402 can exceed
         * ten minutes; T3346 can survive a restart). Do not periodically
         * toggle CFUN or COPS simply because registration is still pending. */
        ESP_LOGW(TAG, "ML307R not registered yet; waiting for CEREG 1/5 (attempt %lu, uninterrupted wait %llu s; automatic RF restart disabled)",
                 (unsigned long)s_registration_failures,
                 (unsigned long long)((now - s_registration_started_us) / 1000000));
        return false;
    }
    s_registration_failures = 0;
    s_registration_started_us = -1;

    if (!modem_command("AT+CGATT?", state, state_size, 2000) ||
        !strstr(state, "+CGATT: 1")) {
        ESP_LOGW(TAG, "ML307R packet service is not attached; requesting attach");
        modem_command("AT+CGATT=1", state, state_size, 30000);
        if (!strstr(state, "+CGATT: 1")) {
            modem_command("AT+CGATT?", state, state_size, 2000);
        }
        if (!strstr(state, "+CGATT: 1")) {
            ESP_LOGW(TAG, "ML307R CGATT is still 0");
            return false;
        }
    }

    if (!modem_command("AT+MIPCALL?", state, state_size, 2000) ||
        !strstr(state, "+MIPCALL: 1,1,")) {
        if (!modem_command_wait_urc("AT+MIPCALL=1,1", "+MIPCALL: 1,1,",
                                    state, state_size, 30000)) {
            ESP_LOGW(TAG, "ML307R PDP activation failed after registration");
            return false;
        }
    }
    return true;
}

static bool publish_modem_sample(const Sample &sample)
{
    char response[1024];
    if (!s_mqtt_session_ready) {
        char state[256];
        if (!modem_prepare_pdp(state, sizeof(state))) {
            ESP_LOGW(TAG, "ML307R PDP not ready; pending RAM samples=%u (lost on power failure)",
                     unsigned(uxQueueMessagesWaiting(s_samples)));
            return false;
        }
        if (modem_command("AT+MQTTSTATE=5", state, sizeof(state), 2000) &&
            !strstr(state, "+MQTTSTATE: 3")) {
            /* A previous bench run can leave the modem session in CONNECTING
             * (state 2).  The ML307R rejects MQTTCFG with CME 607 until that
             * session is explicitly released. */
            modem_command("AT+MQTTDISC=5", state, sizeof(state), 5000);
            vTaskDelay(pdMS_TO_TICKS(2000));
            modem_command("AT+MQTTSTATE=5", state, sizeof(state), 2000);
        }
        modem_command("AT+MQTTCFG=\"version\",5,4", state, sizeof(state), 1000);
        modem_command("AT+MQTTCFG=\"ssl\",5,0", state, sizeof(state), 1000);
        modem_command("AT+MQTTCFG=\"cid\",5,1", state, sizeof(state), 1000);
        modem_command("AT+MQTTCFG=\"encoding\",5,0,0", state, sizeof(state), 1000);
        char connect[192];
        snprintf(connect, sizeof(connect),
                 "AT+MQTTCONN=5,\"broker.emqx.io\",1883,\"%s\",\"\",\"\"", s_device_id);
        if (!modem_command_wait_urc(connect,
                                    "\"conn\",5,0", state, sizeof(state), 45000)) {
            ESP_LOGW(TAG, "ML307R MQTT connection failed; sample retained in RAM queue");
            return false;
        }
        s_mqtt_session_ready = true;
    }
    const char *topic = "meterlink/usb485/test";
    int length = snprintf(response, sizeof(response),
                          "{\"schema\":\"meterlink.usb485.v1\",\"device_id\":\"%s\",\"boot_id\":\"%s\",\"seq\":%lu,\"uptime_ms\":%llu,\"source\":\"modbus_rtu\",\"slave\":1,\"function\":3,\"register0\":%u,\"register1\":%u}",
                          s_device_id, s_boot_id, (unsigned long)sample.seq,
                          (unsigned long long)sample.uptime_ms, sample.register0, sample.register1);
    char command[1400];
    snprintf(command, sizeof(command),
             "AT+MQTTPUB=5,\"%s\",1,0,0,%d,\"%s\"", topic, length, response);
    char reply[512];
    if (modem_command_wait_urc(command, "\"puback\",5,", reply, sizeof(reply), 20000)) {
        ESP_LOGI(TAG, "CELLULAR MQTT published Modbus sample seq=%lu boot=%s to %s",
                 (unsigned long)sample.seq, s_boot_id, topic);
        return true;
    } else {
        ESP_LOGW(TAG, "CELLULAR MQTT publish failed");
        s_mqtt_session_ready = false;
        modem_command("AT+MQTTDISC=5", reply, sizeof(reply), 5000);
        return false;
    }
}

/* A single task owns the modem UART, including diagnostics.  Sensor polling
 * must continue even during a 45s network timeout. */
static void modem_task(void *)
{
    vTaskDelay(pdMS_TO_TICKS(2000));
    char reply[1024];
    modem_command("AT+CGSN=1", reply, sizeof(reply), 2000);
    modem_command("AT+MCCID", reply, sizeof(reply), 2000);
    int64_t retry_after = 0;
    for (;;) {
        Diagnostic diagnostic{};
        if (xQueueReceive(s_diagnostics, &diagnostic, 0) == pdTRUE) {
            ESP_LOGI(TAG, "DIAGNOSTIC BEGIN %s", diagnostic.command);
            modem_command(diagnostic.command, reply, sizeof(reply), 3000);
            ESP_LOGI(TAG, "DIAGNOSTIC END %s", diagnostic.command);
        }
        if (esp_timer_get_time() >= retry_after) {
            Sample sample{};
            if (xQueuePeek(s_samples, &sample, 0) == pdTRUE) {
                if (publish_modem_sample(sample)) {
                    xQueueReceive(s_samples, &sample, 0);
                    retry_after = 0;
                } else {
                    retry_after = esp_timer_get_time() + 10LL * 1000000;
                }
            } else if (!s_mqtt_session_ready) {
                modem_prepare_pdp(reply, sizeof(reply));
                retry_after = esp_timer_get_time() + 10LL * 1000000;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static void console_task(void *)
{
    /* UART0 is the existing CH340 download/log console, separate from UART2. */
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 1024, 0, 0, nullptr, 0));
    static const char *const queries[] = {
        "AT", "ATI", "AT+CGSN=1", "AT+MCCID", "AT+CPIN?", "AT+CFUN?",
        "AT+CSQ", "AT+CEREG?", "AT+CGATT?", "AT+COPS?", "AT+MIPCALL?",
        /* Verified against ML307R AT V1.8.1 / extended AT V1.5.0. */
        "AT+CEER", "AT+CESQ", "AT+MUESTATS=\"radio\"", "AT+MUESTATS=\"cell\"",
        "AT+MUESTATS=\"sband\"", "AT+MLOCKFREQ?", "AT+MBAND?", "AT+MBAND=?",
        "AT+MUECONFIG=\"autoconn\"", "AT+CEER=?", "AT+CRSM=?",
    };
    char line[96]{};
    size_t used = 0;
    bool overflow = false;
    for (;;) {
        uint8_t byte;
        if (uart_read_bytes(UART_NUM_0, &byte, 1, pdMS_TO_TICKS(100)) != 1) continue;
        if (byte == '\r' || byte == '\n') {
            if (used && !overflow) {
                line[used] = 0;
                bool accepted = false;
                for (const char *query : queries) {
                    if (!strncmp(line, "MODEM ", 6) && !strcmp(line + 6, query)) {
                        Diagnostic command{};
                        snprintf(command.command, sizeof(command.command), "%s", query);
                        accepted = xQueueSend(s_diagnostics, &command, 0) == pdTRUE;
                        break;
                    }
                }
                ESP_LOGI(TAG, "DIAGNOSTIC %s", accepted ? "QUEUED" : "REJECTED (read-only MODEM AT... queries)");
            }
            used = 0; overflow = false;
        } else if (used + 1 < sizeof(line)) {
            line[used++] = char(byte);
        } else { overflow = true; }
    }
}

static bool find_modbus_response(const uint8_t *data, size_t len, uint16_t *r0, uint16_t *r1)
{
    for (size_t i = 0; i + 9 <= len; ++i) {
        if (data[i] != 1 || data[i + 1] != 3 || data[i + 2] != 4) continue;
        if (modbus_crc(data + i, 7) != static_cast<uint16_t>(data[i + 7] | (data[i + 8] << 8))) continue;
        *r0 = static_cast<uint16_t>((data[i + 3] << 8) | data[i + 4]);
        *r1 = static_cast<uint16_t>((data[i + 5] << 8) | data[i + 6]);
        return true;
    }
    return false;
}

static bool run_sensor_loop(CdcAcmDevice *vcp)
{
    cdc_acm_line_coding_t coding = {
        .dwDTERate = SENSOR_BAUD, .bCharFormat = 0, .bParityType = 0, .bDataBits = 8,
    };
    if (vcp->line_coding_set(&coding) != ESP_OK) {
        ESP_LOGW(TAG, "USB VCP line coding failed");
        return false;
    }
    ESP_LOGI(TAG, "USB VCP configured 9600 8N1; waiting for Modbus sensor");
    const uint8_t request[] = {0x01, 0x03, 0x00, 0x00, 0x00, 0x02, 0xC4, 0x0B};
    uint8_t frame[256];
    while (true) {
        if (s_usb_disconnected) return false;
        RxChunk stale{};
        while (xQueueReceive(s_rx_queue, &stale, 0) == pdTRUE) {}
        if (vcp->tx_blocking(const_cast<uint8_t *>(request), sizeof(request), 1000) != ESP_OK) {
            ESP_LOGW(TAG, "USB-RS485 request failed");
            return false;
        }
        ESP_LOGI(TAG, "USB-RS485 TX Modbus 01 03 00 00 00 02 C4 0B");
        size_t used = 0;
        bool valid = false;
        int64_t deadline = esp_timer_get_time() + SENSOR_TIMEOUT_MS * 1000LL;
        while (esp_timer_get_time() < deadline && used < sizeof(frame)) {
            if (s_usb_disconnected) return false;
            RxChunk chunk{};
            if (xQueueReceive(s_rx_queue, &chunk, pdMS_TO_TICKS(50)) != pdTRUE) continue;
            size_t copy = std::min(chunk.len, sizeof(frame) - used);
            memcpy(frame + used, chunk.data, copy);
            used += copy;
            uint16_t r0 = 0, r1 = 0;
            if (find_modbus_response(frame, used, &r0, &r1)) {
                ESP_LOGI(TAG, "*** MODBUS DATA VALID CRC: register0=%u register1=%u ***", r0, r1);
                Sample sample{++s_sample_seq, uint64_t(esp_timer_get_time() / 1000), r0, r1};
                if (xQueueSend(s_samples, &sample, 0) != pdTRUE) {
                    ESP_LOGW(TAG, "RAM sample queue full: dropped new seq=%lu; pending samples retained",
                             (unsigned long)sample.seq);
                }
                valid = true;
                used = 0;
                break;
            }
        }
        if (!valid && used == 0) {
            ESP_LOGW(TAG, "No valid Modbus response in %d ms", SENSOR_TIMEOUT_MS);
        } else if (!valid) {
            ESP_LOGW(TAG, "Received %u bytes but no valid Modbus CRC frame", (unsigned)used);
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
}

extern "C" void app_main(void)
{
    s_rx_queue = xQueueCreate(16, sizeof(RxChunk));
    s_samples = xQueueCreate(128, sizeof(Sample));
    s_diagnostics = xQueueCreate(8, sizeof(Diagnostic));
    s_disconnected = xSemaphoreCreateBinary();
    assert(s_rx_queue && s_disconnected && s_samples && s_diagnostics);
    uint8_t mac[6] = {};
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    snprintf(s_device_id, sizeof(s_device_id), "ml-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    modem_init();
    snprintf(s_boot_id, sizeof(s_boot_id), "%08lx", (unsigned long)esp_random());
    ESP_LOGI(TAG, "boot_id=%s; RAM queue=128; automatic RF restarts=disabled", s_boot_id);
    ESP_ERROR_CHECK(xTaskCreate(modem_task, "modem", 8192, nullptr, 5, nullptr) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(console_task, "diag_console", 4096, nullptr, 4, nullptr) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);

    usb_host_config_t host_config = {};
    host_config.skip_phy_setup = false;
    host_config.intr_flags = ESP_INTR_FLAG_LEVEL1;
    ESP_ERROR_CHECK(usb_host_install(&host_config));
    xTaskCreate(usb_library_task, "usb_lib", 4096, nullptr, 10, nullptr);
    ESP_ERROR_CHECK(cdc_acm_host_install(nullptr));
    VCP::register_driver<FT23x>();
    VCP::register_driver<CP210x>();
    VCP::register_driver<CH34x>();
    ESP_LOGI(TAG, "USB Host ready on GPIO19=D-, GPIO20=D+; waiting for USB-RS485 VCP");

    const cdc_acm_host_device_config_t dev_config = {
        .connection_timeout_ms = 5000,
        .out_buffer_size = 512,
        .in_buffer_size = 512,
        .event_cb = usb_event_callback,
        .data_cb = rx_callback,
        .user_arg = nullptr,
    };
    while (true) {
        ESP_LOGI(TAG, "Opening CH340/CP210x/FTDI USB-RS485 converter...");
        std::unique_ptr<CdcAcmDevice> vcp(VCP::open(&dev_config));
        if (!vcp) {
            ESP_LOGW(TAG, "No supported USB VCP device; check 5V VBUS, D+/D- and USB host wiring");
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        while (xSemaphoreTake(s_disconnected, 0) == pdTRUE) {}
        s_usb_disconnected = false;
        s_vcp = vcp.get();
        run_sensor_loop(s_vcp);
        s_vcp = nullptr;
        while (xSemaphoreTake(s_disconnected, 0) == pdTRUE) {}
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
