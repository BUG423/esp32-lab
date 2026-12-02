#include "network.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "mqtt_client.h"
#include "sdkconfig.h"
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(CONFIG_EH_PORT_WIFI_SSID)-1<=sizeof(((wifi_sta_config_t *)0)->ssid),
               "Wi-Fi SSID exceeds 32 bytes");
_Static_assert(sizeof(CONFIG_EH_PORT_WIFI_PASSWORD)-1<=sizeof(((wifi_sta_config_t *)0)->password),
               "Wi-Fi password exceeds 64 bytes");

static const char *TAG="eh_network";
static EventGroupHandle_t s_ready;
static esp_mqtt_client_handle_t s_client;
static char s_topic[100];
static bool s_started;
static void network_event(void *arg,esp_event_base_t base,int32_t event,void *data)
{
    (void)arg;
    if (base==WIFI_EVENT && event==WIFI_EVENT_STA_START) esp_wifi_connect();
    else if (base==WIFI_EVENT && event==WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_ready,BIT0|BIT1);
        ESP_LOGW(TAG,"Wi-Fi disconnected; reconnecting"); esp_wifi_connect();
    } else if (base==IP_EVENT && event==IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ip=data;
        xEventGroupSetBits(s_ready,BIT0);
        ESP_LOGI(TAG,"Wi-Fi IP=" IPSTR,IP2STR(&ip->ip_info.ip));
        if (!s_started) {
            ESP_ERROR_CHECK(esp_mqtt_client_start(s_client)); s_started=true;
        }
    }
}
static void mqtt_event(void *arg,esp_event_base_t base,int32_t id,void *data)
{
    (void)arg; (void)base;
    esp_mqtt_event_handle_t event=data;
    if (id==MQTT_EVENT_CONNECTED) {
        xEventGroupSetBits(s_ready,BIT1);
        ESP_LOGI(TAG,"MQTT connected topic=%s",s_topic);
    } else if (id==MQTT_EVENT_DISCONNECTED) {
        xEventGroupClearBits(s_ready,BIT1); ESP_LOGW(TAG,"MQTT disconnected");
    } else if (id==MQTT_EVENT_PUBLISHED) ESP_LOGI(TAG,"MQTT PUBACK msg_id=%d",event->msg_id);
    else if (id==MQTT_EVENT_ERROR) ESP_LOGW(TAG,"MQTT transport error");
}
void eh_network_start(const char *device_id)
{
    snprintf(s_topic,sizeof(s_topic),"meterlink/eh-port/%s/status",device_id);
    s_ready=xEventGroupCreate();
    ESP_ERROR_CHECK(s_ready?ESP_OK:ESP_ERR_NO_MEM);
    esp_mqtt_client_config_t mqtt={
        .broker.address.uri="mqtt://broker.emqx.io:1883",
        .credentials.client_id=device_id, .session.keepalive=30,
        .network.reconnect_timeout_ms=5000,
        .outbox.limit=32768,
    };
    s_client=esp_mqtt_client_init(&mqtt);
    ESP_ERROR_CHECK(s_client?ESP_OK:ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_mqtt_client_register_event(s_client,ESP_EVENT_ANY_ID,mqtt_event,NULL));
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_netif_create_default_wifi_sta()?ESP_OK:ESP_ERR_NO_MEM);
    wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,network_event,NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,IP_EVENT_STA_GOT_IP,network_event,NULL));
    wifi_config_t cfg={0};
    memcpy(cfg.sta.ssid,CONFIG_EH_PORT_WIFI_SSID,strlen(CONFIG_EH_PORT_WIFI_SSID));
    memcpy(cfg.sta.password,CONFIG_EH_PORT_WIFI_PASSWORD,strlen(CONFIG_EH_PORT_WIFI_PASSWORD));
    cfg.sta.threshold.authmode=WIFI_AUTH_WPA2_PSK;
    cfg.sta.pmf_cfg.capable=true;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA,&cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG,"Wi-Fi starting SSID=%s (MQTT waits for IP)",CONFIG_EH_PORT_WIFI_SSID);
}
bool eh_network_ready(void)
{ return s_ready && (xEventGroupGetBits(s_ready)&(BIT0|BIT1))==(BIT0|BIT1); }
int eh_network_publish(const char *json)
{ return eh_network_ready()?esp_mqtt_client_enqueue(s_client,s_topic,json,0,1,0,true):-1; }
const char *eh_network_topic(void) { return s_topic; }
int eh_network_rssi(void)
{ wifi_ap_record_t ap; return esp_wifi_sta_get_ap_info(&ap)==ESP_OK?ap.rssi:0; }
