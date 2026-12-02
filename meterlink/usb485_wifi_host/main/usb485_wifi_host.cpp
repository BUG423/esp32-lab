/* ESP32-S3 native USB Host (GPIO19 D-, GPIO20 D+) + Modbus RTU + Wi-Fi MQTT bench image.
 * SSID/password are intentionally fixed for this bench: G / goodlife.
 * This image replaces the 4G image when flashed; it is kept as a separate
 * project so the current ML307R recovery firmware remains untouched.
 */
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <cstdlib>

#include "cJSON.h"
#include "driver/uart.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "mqtt_client.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "nvs_flash.h"
#include "usb/cdc_acm_host.h"
#include "usb/usb_host.h"
#include "usb/vcp.hpp"
#include "usb/vcp_ch34x.hpp"
#include "usb/vcp_cp210x.hpp"
#include "usb/vcp_ftdi.hpp"

using namespace esp_usb;
namespace {
static const char *TAG = "usb485_wifi";
static constexpr EventBits_t WIFI_READY = BIT0;
static constexpr EventBits_t MQTT_READY = BIT1;
static constexpr int SENSOR_BAUD = 9600;
static constexpr int SENSOR_TIMEOUT_MS = 1200;
static constexpr char WIFI_SSID[] = "REPLACE_WITH_WIFI_SSID";
static constexpr char WIFI_PASSWORD[] = "REPLACE_WITH_WIFI_PASSWORD";
static constexpr char MQTT_URI[] = "mqtt://broker.emqx.io:1883";
static constexpr char MQTT_TOPIC[] = "meterlink/usb485/wifi";

typedef struct { size_t len; uint8_t data[128]; } RxChunk;
static QueueHandle_t s_rx_queue;
static SemaphoreHandle_t s_disconnected;
static volatile bool s_usb_disconnected = false;
static EventGroupHandle_t s_events;
static esp_mqtt_client_handle_t s_mqtt = nullptr;
static uint32_t s_seq = 0;
static char s_device_id[32] = "usb485-wifi-unknown";

static uint16_t modbus_crc(const uint8_t *data, size_t len) {
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 1) ? uint16_t((crc >> 1) ^ 0xa001) : uint16_t(crc >> 1);
    }
    return crc;
}
static bool find_modbus(const uint8_t *data, size_t len, uint16_t *r0, uint16_t *r1) {
    for (size_t i = 0; i + 9 <= len; ++i) {
        if (data[i] != 1 || data[i + 1] != 3 || data[i + 2] != 4) continue;
        if (modbus_crc(data + i, 7) != uint16_t(data[i + 7] | (data[i + 8] << 8))) continue;
        *r0 = uint16_t((data[i + 3] << 8) | data[i + 4]);
        *r1 = uint16_t((data[i + 5] << 8) | data[i + 6]);
        return true;
    }
    return false;
}
static bool rx_callback(const uint8_t *data, size_t len, void *) {
    while (len) {
        RxChunk chunk{};
        chunk.len = std::min(sizeof(chunk.data), len);
        memcpy(chunk.data, data, chunk.len);
        if (xQueueSend(s_rx_queue, &chunk, 0) != pdTRUE)
            ESP_LOGW(TAG, "USB RX queue full; dropped %u bytes", unsigned(chunk.len));
        data += chunk.len; len -= chunk.len;
    }
    return true;
}
static void usb_event_callback(const cdc_acm_host_dev_event_data_t *event, void *) {
    if (event->type == CDC_ACM_HOST_DEVICE_DISCONNECTED) {
        ESP_LOGW(TAG, "USB-RS485 converter disconnected");
        s_usb_disconnected = true;
        xSemaphoreGive(s_disconnected);
    } else if (event->type == CDC_ACM_HOST_ERROR) {
        ESP_LOGE(TAG, "USB CDC error %d", event->data.error);
    }
}
static void usb_library_task(void *) {
    while (true) {
        uint32_t flags = 0;
        ESP_ERROR_CHECK(usb_host_lib_handle_events(portMAX_DELAY, &flags));
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS)
            ESP_ERROR_CHECK(usb_host_device_free_all());
    }
}
static void wifi_event(void *, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_events, WIFI_READY | MQTT_READY);
        auto *reason = static_cast<wifi_event_sta_disconnected_t *>(data);
        ESP_LOGW(TAG, "Wi-Fi disconnected reason=%d; retrying", reason ? reason->reason : -1);
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        auto *event = static_cast<ip_event_got_ip_t *>(data);
        xEventGroupSetBits(s_events, WIFI_READY);
        ESP_LOGI(TAG, "Wi-Fi connected, IP=" IPSTR, IP2STR(&event->ip_info.ip));
    }
}
static void start_wifi(void) {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, nullptr));
    wifi_config_t cfg{};
    memcpy(cfg.sta.ssid, WIFI_SSID, strlen(WIFI_SSID));
    memcpy(cfg.sta.password, WIFI_PASSWORD, strlen(WIFI_PASSWORD));
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    cfg.sta.pmf_cfg.capable = true;
    cfg.sta.pmf_cfg.required = false;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Wi-Fi STA configured SSID=%s; MQTT=%s", WIFI_SSID, MQTT_URI);
}
static void mqtt_event(void *, esp_event_base_t, int32_t id, void *event_data) {
    auto *event = static_cast<esp_mqtt_event_handle_t>(event_data);
    if (id == MQTT_EVENT_CONNECTED) {
        xEventGroupSetBits(s_events, MQTT_READY);
        ESP_LOGI(TAG, "MQTT connected topic=%s", MQTT_TOPIC);
    } else if (id == MQTT_EVENT_DISCONNECTED) {
        xEventGroupClearBits(s_events, MQTT_READY);
        ESP_LOGW(TAG, "MQTT disconnected; client will retry");
    } else if (id == MQTT_EVENT_PUBLISHED) {
        ESP_LOGI(TAG, "MQTT PUBACK msg_id=%d", event ? event->msg_id : -1);
    } else if (id == MQTT_EVENT_ERROR) {
        ESP_LOGW(TAG, "MQTT error; check Wi-Fi/broker");
    }
}
static void start_mqtt(void) {
    esp_mqtt_client_config_t cfg{};
    cfg.broker.address.uri = MQTT_URI;
    cfg.credentials.client_id = s_device_id;
    cfg.session.keepalive = 30;
    cfg.network.reconnect_timeout_ms = 5000;
    s_mqtt = esp_mqtt_client_init(&cfg);
    assert(s_mqtt);
    ESP_ERROR_CHECK(esp_mqtt_client_register_event(
        s_mqtt, static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID), mqtt_event, nullptr));
    ESP_ERROR_CHECK(esp_mqtt_client_start(s_mqtt));
}
static void publish_sample(uint16_t r0, uint16_t r1) {
    if (!s_mqtt || !(xEventGroupGetBits(s_events) & MQTT_READY)) {
        ESP_LOGW(TAG, "MQTT not ready; Modbus sample remains local");
        return;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "schema", "meterlink.usb485.wifi.v1");
    cJSON_AddStringToObject(root, "device_id", s_device_id);
    cJSON_AddNumberToObject(root, "seq", ++s_seq);
    cJSON_AddNumberToObject(root, "uptime_ms", double(esp_timer_get_time() / 1000));
    cJSON_AddStringToObject(root, "source", "modbus_rtu");
    cJSON_AddNumberToObject(root, "slave", 1);
    cJSON_AddNumberToObject(root, "function", 3);
    cJSON_AddNumberToObject(root, "register0", r0);
    cJSON_AddNumberToObject(root, "register1", r1);
    wifi_ap_record_t ap{};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) cJSON_AddNumberToObject(root, "wifi_rssi_dbm", ap.rssi);
    char *json = cJSON_PrintUnformatted(root);
    if (json) {
        int id = esp_mqtt_client_enqueue(s_mqtt, MQTT_TOPIC, json, 0, 1, 0, true);
        ESP_LOGI(TAG, "MQTT enqueue id=%d payload=%s", id, json);
        free(json);
    }
    cJSON_Delete(root);
}
static void sensor_loop(CdcAcmDevice *vcp) {
    cdc_acm_line_coding_t coding{.dwDTERate=SENSOR_BAUD, .bCharFormat=0, .bParityType=0, .bDataBits=8};
    if (vcp->line_coding_set(&coding) != ESP_OK) { ESP_LOGW(TAG, "VCP line coding failed"); return; }
    ESP_LOGI(TAG, "USB VCP configured 9600 8N1; polling Modbus slave 1 register 0");
    const uint8_t request[] = {1,3,0,0,0,2,0xc4,0x0b};
    uint8_t frame[256];
    while (!s_usb_disconnected) {
        RxChunk stale{}; while (xQueueReceive(s_rx_queue, &stale, 0) == pdTRUE) {}
        if (vcp->tx_blocking(const_cast<uint8_t *>(request), sizeof(request), 1000) != ESP_OK) return;
        ESP_LOGI(TAG, "USB-RS485 TX Modbus 01 03 00 00 00 02 C4 0B");
        size_t used=0; bool valid=false;
        int64_t deadline=esp_timer_get_time()+SENSOR_TIMEOUT_MS*1000LL;
        while (esp_timer_get_time()<deadline && used<sizeof(frame)) {
            RxChunk chunk{};
            if (xQueueReceive(s_rx_queue,&chunk,pdMS_TO_TICKS(50)) != pdTRUE) continue;
            size_t n=std::min(chunk.len,sizeof(frame)-used); memcpy(frame+used,chunk.data,n); used+=n;
            uint16_t r0=0,r1=0;
            if (find_modbus(frame,used,&r0,&r1)) {
                ESP_LOGI(TAG,"*** MODBUS DATA VALID CRC: register0=%u register1=%u ***",r0,r1);
                publish_sample(r0,r1); valid=true; break;
            }
        }
        if (!valid) ESP_LOGW(TAG,"No valid Modbus response in %d ms",SENSOR_TIMEOUT_MS);
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
}
extern "C" void app_main(void) {
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) { ESP_ERROR_CHECK(nvs_flash_erase()); ESP_ERROR_CHECK(nvs_flash_init()); }
    ESP_ERROR_CHECK(nvs);
    s_events=xEventGroupCreate(); s_rx_queue=xQueueCreate(16,sizeof(RxChunk)); s_disconnected=xSemaphoreCreateBinary(); assert(s_events&&s_rx_queue&&s_disconnected);
    uint8_t mac[6]{}; ESP_ERROR_CHECK(esp_read_mac(mac,ESP_MAC_WIFI_STA)); snprintf(s_device_id,sizeof(s_device_id),"ml-wifi-%02x%02x%02x%02x%02x%02x",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    start_wifi(); start_mqtt();
    usb_host_config_t host{}; host.skip_phy_setup=false; host.intr_flags=ESP_INTR_FLAG_LEVEL1; ESP_ERROR_CHECK(usb_host_install(&host));
    xTaskCreate(usb_library_task,"usb_lib",4096,nullptr,10,nullptr); ESP_ERROR_CHECK(cdc_acm_host_install(nullptr));
    VCP::register_driver<FT23x>(); VCP::register_driver<CP210x>(); VCP::register_driver<CH34x>();
    ESP_LOGI(TAG,"USB Host ready GPIO19=D- GPIO20=D+; waiting USB-RS485");
    const cdc_acm_host_device_config_t dev={.connection_timeout_ms=5000,.out_buffer_size=512,.in_buffer_size=512,.event_cb=usb_event_callback,.data_cb=rx_callback,.user_arg=nullptr};
    while(true) {
        std::unique_ptr<CdcAcmDevice> vcp(VCP::open(&dev));
        if (!vcp) { ESP_LOGW(TAG,"No USB VCP; check 5V VBUS/D+/D-"); vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
        while(xSemaphoreTake(s_disconnected,0)==pdTRUE){} s_usb_disconnected=false; sensor_loop(vcp.get());
        while(xSemaphoreTake(s_disconnected,0)==pdTRUE){} vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
