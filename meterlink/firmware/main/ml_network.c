/* Uses the public ESP-MODEM C API; SIM7600 is the reference PPP adapter.
 * Other modems require a verified PPP/AT profile before hardware selection. */
#include "meter_app.h"
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_modem_api.h"
#include "esp_netif.h"
#include "esp_netif_ppp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG="cellular";
static esp_netif_t *s_netif;
static esp_modem_dce_t *s_modem;
static EventGroupHandle_t s_events;
static bool s_data;
#define GOT_IP BIT0
#define LOST_IP BIT1

static void ip_event(void *arg,esp_event_base_t base,int32_t id,void *data)
{
    (void)arg; (void)base; (void)data;
    if(id==IP_EVENT_PPP_GOT_IP) {
        xEventGroupClearBits(s_events,LOST_IP);
        xEventGroupSetBits(s_events,GOT_IP);
    } else if(id==IP_EVENT_PPP_LOST_IP) {
        xEventGroupClearBits(s_events,GOT_IP);
        xEventGroupSetBits(s_events,LOST_IP);
    }
}
static esp_err_t set_output(int gpio,int level)
{
    if(gpio<0) return ESP_OK;
    if(!GPIO_IS_VALID_OUTPUT_GPIO(gpio)) return ESP_ERR_INVALID_ARG;
    esp_err_t e=gpio_set_level(gpio,level);
    return e==ESP_OK?gpio_set_direction(gpio,GPIO_MODE_OUTPUT):e;
}
esp_err_t ml_network_init(void)
{
    esp_err_t e=esp_netif_init(); if(e!=ESP_OK) return e;
    if((e=esp_event_loop_create_default())!=ESP_OK) return e;
    s_events=xEventGroupCreate(); if(!s_events) return ESP_ERR_NO_MEM;
    if((e=esp_event_handler_register(IP_EVENT,ESP_EVENT_ANY_ID,ip_event,NULL))!=ESP_OK) return e;
    esp_netif_config_t config=ESP_NETIF_DEFAULT_PPP();
    s_netif=esp_netif_new(&config); if(!s_netif) return ESP_ERR_NO_MEM;
    if((e=set_output(CONFIG_METERLINK_MODEM_POWER_GPIO,0))!=ESP_OK) return e;
    return set_output(CONFIG_METERLINK_MODEM_PKEY_GPIO,0);
}
esp_err_t ml_network_connect(unsigned timeout_s)
{
    int64_t deadline=esp_timer_get_time()+(int64_t)timeout_s*1000000;
    xEventGroupClearBits(s_events,GOT_IP|LOST_IP);
    if(CONFIG_METERLINK_MODEM_POWER_GPIO>=0)
        gpio_set_level(CONFIG_METERLINK_MODEM_POWER_GPIO,1);
    vTaskDelay(pdMS_TO_TICKS(100));
    if(CONFIG_METERLINK_MODEM_PKEY_GPIO>=0) {
        /* Active-high ESP32 signal drives a transistor; transistor pulls the
         * modem's active-low PWRKEY. Never wire a 1.8 V PWRKEY to 3.3 V GPIO. */
        gpio_set_level(CONFIG_METERLINK_MODEM_PKEY_GPIO,1);
        vTaskDelay(pdMS_TO_TICKS(CONFIG_METERLINK_MODEM_PKEY_MS));
        gpio_set_level(CONFIG_METERLINK_MODEM_PKEY_GPIO,0);
    }
    vTaskDelay(pdMS_TO_TICKS(CONFIG_METERLINK_MODEM_BOOT_MS));
    esp_modem_dte_config_t dte=ESP_MODEM_DTE_DEFAULT_CONFIG();
    dte.uart_config.port_num=CONFIG_METERLINK_MODEM_UART;
    dte.uart_config.tx_io_num=CONFIG_METERLINK_MODEM_TX_GPIO;
    dte.uart_config.rx_io_num=CONFIG_METERLINK_MODEM_RX_GPIO;
    dte.uart_config.rts_io_num=-1; dte.uart_config.cts_io_num=-1;
    dte.uart_config.baud_rate=CONFIG_METERLINK_MODEM_BAUD;
    dte.uart_config.flow_control=ESP_MODEM_FLOW_CONTROL_NONE;
    esp_modem_dce_config_t dce=ESP_MODEM_DCE_DEFAULT_CONFIG(CONFIG_METERLINK_MODEM_APN);
#if CONFIG_METERLINK_MODEM_SIM7600
    esp_modem_dce_device_t model=ESP_MODEM_DCE_SIM7600;
#else
    esp_modem_dce_device_t model=ESP_MODEM_DCE_GENERIC;
#endif
    s_modem=esp_modem_new_dev(model,&dte,&dce,s_netif);
    if(!s_modem) return ESP_ERR_NO_MEM;
    bool synced=false;
    while(esp_timer_get_time()<deadline) {
        if(esp_modem_sync(s_modem)==ESP_OK) { synced=true; break; }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    if(!synced) return ESP_ERR_TIMEOUT;
    bool pin_ready=false;
    if(esp_modem_read_pin(s_modem,&pin_ready)!=ESP_OK || !pin_ready) {
        ESP_LOGE(TAG,"SIM unavailable or PIN locked; automatic PIN entry is disabled");
        return ESP_ERR_INVALID_STATE;
    }
    if(esp_modem_set_flow_control(s_modem,0,0)!=ESP_OK) return ESP_FAIL;
    int attached=0;
    while(esp_timer_get_time()<deadline) {
        if(esp_modem_get_network_attachment_state(s_modem,&attached)==ESP_OK && attached==1) break;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    if(attached!=1 || esp_timer_get_time()>=deadline) return ESP_ERR_TIMEOUT;
    int rssi,ber;
    if(esp_modem_get_signal_quality(s_modem,&rssi,&ber)==ESP_OK)
        ESP_LOGI(TAG,"signal CSQ=%d BER=%d",rssi,ber);
    if(esp_modem_set_mode(s_modem,ESP_MODEM_MODE_DATA)!=ESP_OK) return ESP_FAIL;
    s_data=true;
    int64_t remain=deadline-esp_timer_get_time();
    if(remain<=0) return ESP_ERR_TIMEOUT;
    EventBits_t bits=xEventGroupWaitBits(s_events,GOT_IP|LOST_IP,pdFALSE,pdFALSE,
                                       pdMS_TO_TICKS((uint32_t)(remain/1000)));
    return (bits&GOT_IP)?ESP_OK:ESP_ERR_TIMEOUT;
}
void ml_network_disconnect(void)
{
    if(s_modem) {
        if(s_data) (void)esp_modem_set_mode(s_modem,ESP_MODEM_MODE_COMMAND);
        (void)esp_modem_power_down(s_modem);
        esp_modem_destroy(s_modem); s_modem=NULL; s_data=false;
    }
    if(CONFIG_METERLINK_MODEM_POWER_GPIO>=0) {
        vTaskDelay(pdMS_TO_TICKS(CONFIG_METERLINK_MODEM_SHUTDOWN_MS));
        gpio_set_level(CONFIG_METERLINK_MODEM_POWER_GPIO,0);
    }
    xEventGroupClearBits(s_events,GOT_IP|LOST_IP);
}
