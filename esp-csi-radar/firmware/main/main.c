/**
 * ESP CSI Radar — main entry
 *
 * Flow:
 *   1. Connect to WiFi (STA)
 *   2. Start CSI capture (esp_wifi CSI API)
 *   3. Start web dashboard + WebSocket
 *   4. Publish processed frames periodically
 */

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "mdns.h"

#include "wifi_manager.h"
#include "csi_processor.h"
#include "ha_mqtt.h"
#include "web_server.h"

static const char *TAG = "main";

/* ------------------------------------------------------------------ */
/* CSI raw callback — feeds the processor                              */
/* ------------------------------------------------------------------ */
typedef struct { int8_t data[128]; uint32_t len; int8_t rssi; int64_t ts; } csi_sample_t;
static QueueHandle_t s_csi_queue;
static void csi_rx_cb(void *ctx, wifi_csi_info_t *info)
{
    (void)ctx;
    if (!info || !info->buf || info->len < 2) return;
    /* The Wi-Fi task never runs DSP, waits on a mutex, or retains SDK buffers. */
    csi_sample_t sample = {.rssi = info->rx_ctrl.rssi, .ts = esp_timer_get_time()};
    size_t skip = info->first_word_invalid ? 4 : 0;
    if (info->len <= skip) return;
    sample.len = info->len - skip;
    if (sample.len > sizeof(sample.data)) sample.len = sizeof(sample.data);
    memcpy(sample.data, info->buf + skip, sample.len);
    xQueueSend(s_csi_queue, &sample, 0);
}
static void csi_worker(void *arg)
{
    (void)arg;
    csi_sample_t sample;
    while (true) if (xQueueReceive(s_csi_queue, &sample, portMAX_DELAY) == pdTRUE)
        csi_processor_feed(sample.data, sample.len, sample.rssi, sample.ts);
}

static esp_err_t csi_capture_start(void)
{
    wifi_csi_config_t cfg = {
        .lltf_en            = true,
        .htltf_en           = true,
        .stbc_htltf2_en     = true,
        .ltf_merge_en       = true,
        .channel_filter_en  = true,
        .manu_scale         = false,
        .shift              = false,
    };

    ESP_ERROR_CHECK(esp_wifi_set_csi_config(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_csi_rx_cb(csi_rx_cb, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_csi(true));

    ESP_LOGI(TAG, "CSI capture started");
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/* Publish task — periodically hand frames to the web layer            */
/* ------------------------------------------------------------------ */
static void publish_task(void *arg)
{
    const TickType_t period = pdMS_TO_TICKS(CSI_PUBLISH_PERIOD_MS);
    int mqtt_div = 0;
    for (;;) {
        web_server_broadcast_csi();
        if (++mqtt_div >= 10) {
            mqtt_div = 0;
            csi_frame_t f;
            csi_processor_get_frame(&f);
            ha_mqtt_publish_frame(&f);
        }
        vTaskDelay(period);
    }
}

/* ------------------------------------------------------------------ */
/* mDNS so users can open http://csi-radar.local                       */
/* ------------------------------------------------------------------ */
static void mdns_start(void)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS init failed: %s", esp_err_to_name(err));
        return;
    }
    mdns_hostname_set(CONFIG_CSI_RADAR_HOSTNAME);
    mdns_instance_name_set("ESP CSI Radar");
    mdns_service_add("CSI Radar Web", "_http", "_tcp", 80, NULL, 0);
    ESP_LOGI(TAG, "mDNS: http://%s.local", CONFIG_CSI_RADAR_HOSTNAME);
}

void app_main(void)
{
    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "  ESP CSI Radar — WiFi presence sensing");
    ESP_LOGI(TAG, "========================================");

    /* NVS is required by WiFi */
    esp_err_t ret = nvs_flash_init();
    ESP_ERROR_CHECK(ret);

    /* WiFi STA */
    esp_err_t wifi = wifi_manager_start();
    if (wifi != ESP_OK) ESP_LOGW(TAG, "Wi-Fi pending; reconnect continues in background");
    ESP_LOGI(TAG, "Dashboard. Dashboard: http://%s / http://%s.local",
             wifi_manager_get_ip(), CONFIG_CSI_RADAR_HOSTNAME);

    /* CSI processing */
    ESP_ERROR_CHECK(csi_processor_init());

    s_csi_queue = xQueueCreate(16, sizeof(csi_sample_t));
    ESP_ERROR_CHECK(s_csi_queue ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(csi_worker, "csi_dsp", 4096, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);

    /* CSI hardware capture */
    ESP_ERROR_CHECK(csi_capture_start());

    /* Web dashboard + WebSocket */
    ESP_ERROR_CHECK(web_server_start());

    /* mDNS */
    mdns_start();

    /* Home Assistant MQTT (optional, menuconfig) */
    ha_mqtt_start();

    /* Periodic publisher */
    ESP_ERROR_CHECK(xTaskCreate(publish_task, "csi_pub", 4096, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);

    ESP_LOGI(TAG, "System up. Waiting for CSI frames...");
}
