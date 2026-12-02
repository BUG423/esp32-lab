/** Optical communication starts independently of router availability. */
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "wifi_manager.h"
static const char *s_ip = "192.168.4.1";
static void network_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)) {
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = data;
        char address[16];
        snprintf(address, sizeof(address), IPSTR, IP2STR(&event->ip_info.ip));
        ESP_LOGI("wifi", "LAN address %s (configuration AP remains available)", address);
    }
}
esp_err_t wifi_manager_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();
    bool station = CONFIG_GLOWLINK_WIFI_SSID[0] && strcmp(CONFIG_GLOWLINK_WIFI_SSID, "your-ssid") != 0;
    if (station) esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, network_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, network_event, NULL));
    wifi_config_t ap = {0}; uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP));
    snprintf((char *)ap.ap.ssid, sizeof(ap.ap.ssid), "glowlink-%02X%02X", mac[4], mac[5]);
    ap.ap.ssid_len = strlen((char *)ap.ap.ssid); ap.ap.channel = 6; ap.ap.max_connection = 4;
    size_t length = strlen(CONFIG_GLOWLINK_AP_PASSWORD);
    if (length && (length < 8 || length > 63)) return ESP_ERR_INVALID_ARG;
    strlcpy((char *)ap.ap.password, CONFIG_GLOWLINK_AP_PASSWORD, sizeof(ap.ap.password));
    ap.ap.authmode = length ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_mode(station ? WIFI_MODE_APSTA : WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    if (station) {
        wifi_config_t sta = {0};
        strlcpy((char *)sta.sta.ssid, CONFIG_GLOWLINK_WIFI_SSID, sizeof(sta.sta.ssid));
        strlcpy((char *)sta.sta.password, CONFIG_GLOWLINK_WIFI_PASSWORD, sizeof(sta.sta.password));
        sta.sta.threshold.authmode = CONFIG_GLOWLINK_WIFI_PASSWORD[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI("wifi", "Configuration AP %s at 192.168.4.1", ap.ap.ssid);
    return ESP_OK;
}
const char *wifi_manager_get_ip(void) { return s_ip; }
