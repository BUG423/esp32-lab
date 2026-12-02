/* Single-owner controller: sample -> durable append -> bounded PPP/MQTT window
 * -> power gates off -> timer deep sleep. Only read requests are generated. */
#include "meter_app.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include <inttypes.h>
#include <string.h>

static const char *TAG="meterlink";
static ml_profile_t s_profile;
static RTC_DATA_ATTR uint32_t s_upload_in_s;
static RTC_DATA_ATTR unsigned s_failures;
static const int s_gates[]={CONFIG_METERLINK_IR_EN_GPIO,
    CONFIG_METERLINK_RS485_POWER_GPIO, CONFIG_METERLINK_MODEM_POWER_GPIO,
    CONFIG_METERLINK_MODEM_PKEY_GPIO};

static esp_err_t validate_pins(void)
{
    int pins[16]; unsigned n=0;
#define ADD_PIN(pin,output) do { int p=(pin); if(p>=0) { \
    if(!GPIO_IS_VALID_GPIO(p) || ((output) && !GPIO_IS_VALID_OUTPUT_GPIO(p))) return ESP_ERR_INVALID_ARG; \
    if(p==19 || p==20 || (p>=26 && p<=37) || p==0 || p==3 || p==45 || p==46) return ESP_ERR_INVALID_ARG; \
    for(unsigned j=0;j<n;j++) if(pins[j]==p) return ESP_ERR_INVALID_ARG; \
    pins[n++]=p; } } while(0)
    /* Keep both physical interfaces independent even when only one is polled. */
    ADD_PIN(CONFIG_METERLINK_UART_TX_GPIO,true); ADD_PIN(CONFIG_METERLINK_UART_RX_GPIO,false);
    ADD_PIN(CONFIG_METERLINK_UART_RTS_GPIO,true); ADD_PIN(CONFIG_METERLINK_RS485_POWER_GPIO,true);
    ADD_PIN(CONFIG_METERLINK_IR_TX_GPIO,true); ADD_PIN(CONFIG_METERLINK_IR_RX_GPIO,false);
    ADD_PIN(CONFIG_METERLINK_IR_EN_GPIO,true);
    ADD_PIN(CONFIG_METERLINK_MODEM_TX_GPIO,true); ADD_PIN(CONFIG_METERLINK_MODEM_RX_GPIO,false);
    ADD_PIN(CONFIG_METERLINK_MODEM_POWER_GPIO,true); ADD_PIN(CONFIG_METERLINK_MODEM_PKEY_GPIO,true);
#if CONFIG_METERLINK_RTC_DS3231
    ADD_PIN(CONFIG_METERLINK_RTC_SDA,true); ADD_PIN(CONFIG_METERLINK_RTC_SCL,true);
#endif
#undef ADD_PIN
    if(CONFIG_METERLINK_UART_PORT==CONFIG_METERLINK_IR_UART_PORT ||
       CONFIG_METERLINK_MODEM_UART==CONFIG_METERLINK_UART_PORT ||
       CONFIG_METERLINK_MODEM_UART==CONFIG_METERLINK_IR_UART_PORT) return ESP_ERR_INVALID_ARG;
    return ESP_OK;
}
static void gates_off(void)
{
    for(unsigned i=0;i<sizeof(s_gates)/sizeof(s_gates[0]);i++) {
        if(s_gates[i]<0) continue;
        (void)gpio_hold_dis(s_gates[i]);
        (void)gpio_set_level(s_gates[i],0);
        (void)gpio_set_direction(s_gates[i],GPIO_MODE_OUTPUT);
    }
}
static void fatal(esp_err_t err,const char *stage)
{
    gates_off();
    ESP_LOGE(TAG,"%s: %s; halted, no automatic erase/reboot",stage,esp_err_to_name(err));
    for(;;) vTaskDelay(pdMS_TO_TICKS(1000));
}
static bool configured(void)
{
    return CONFIG_METERLINK_MODEM_APN[0] &&
        (!strncmp(CONFIG_METERLINK_MQTT_URI,"mqtts://",8)
#if CONFIG_METERLINK_LAB_PLAINTEXT
         || !strncmp(CONFIG_METERLINK_MQTT_URI,"mqtt://",7)
#endif
        );
}
void app_main(void)
{
    esp_err_t e=validate_pins();
    if(e!=ESP_OK) { ESP_LOGE(TAG,"invalid/conflicting/reserved GPIO or UART configuration"); return; }
    gates_off(); gpio_deep_sleep_hold_dis();
    if(esp_sleep_get_wakeup_cause()!=ESP_SLEEP_WAKEUP_TIMER) { s_upload_in_s=0; s_failures=0; }
    if((e=nvs_flash_init())!=ESP_OK) fatal(e,"NVS init");
    if((e=ml_profile_load(&s_profile))!=ESP_OK) fatal(e,"meter profile");
    if((e=ml_time_init())!=ESP_OK) ESP_LOGW(TAG,"RTC unavailable: %s",esp_err_to_name(e));
    if((e=ml_bus_init(&s_profile))!=ESP_OK) fatal(e,"meter UART");
    if(!s_profile.enabled) ml_bus_monitor();
    if((e=ml_store_init())!=ESP_OK) fatal(e,"storage scan/identity");
    bool online=configured();
    if(online && (e=ml_network_init())!=ESP_OK) fatal(e,"network init");
    if(!online) ESP_LOGW(TAG,"APN/broker not configured: sampling and local buffering only");
    ESP_LOGI(TAG,"device=%s stream=%s points=%u pending=%u",ml_device_id(),ml_stream_id(),
             (unsigned)s_profile.count,(unsigned)ml_store_pending());
    for(;;) {
        int64_t start=esp_timer_get_time();
        ml_bus_power(true);
        vTaskDelay(pdMS_TO_TICKS(CONFIG_METERLINK_BUS_SETTLE_MS));
        for(size_t point=0;point<s_profile.count;point++) {
            ml_record_t record;
            e=ml_bus_poll(&s_profile,point,&record);
            ESP_LOGI(TAG,"point=%s read=%s",record.point_name,esp_err_to_name(e));
            e=ml_store_append(&record); /* Persist failed reads too; never fabricate a value. */
            if(e==ESP_ERR_NO_MEM) { ESP_LOGE(TAG,"queue full; new samples dropped, pending records preserved"); break; }
            if(e!=ESP_OK) fatal(e,"durable append");
        }
        ml_bus_power(false);
        int64_t due=(int64_t)s_upload_in_s*1000000;
        if(online && due<=esp_timer_get_time()-start && ml_store_pending()) {
            e=ml_network_connect(CONFIG_METERLINK_CONNECT_TIMEOUT_S);
            if(e==ESP_OK) { ml_time_sync(); e=ml_upload_window(CONFIG_METERLINK_UPLOAD_WINDOW_S); }
            ml_network_disconnect();
            if(e==ESP_ERR_INVALID_CRC) fatal(e,"queue integrity/ACK write");
            if(e==ESP_OK) { s_failures=0; due=(int64_t)CONFIG_METERLINK_UPLOAD_PERIOD_S*1000000; }
            else {
                if(s_failures<6) s_failures++;
                uint32_t backoff=CONFIG_METERLINK_SAMPLE_PERIOD_S*(1u<<s_failures);
                if(backoff>CONFIG_METERLINK_UPLOAD_PERIOD_S) backoff=CONFIG_METERLINK_UPLOAD_PERIOD_S;
                due=(int64_t)backoff*1000000;
                ESP_LOGW(TAG,"upload failed: %s; retry in %" PRIu32 " s",esp_err_to_name(e),backoff);
            }
            /* The next upload interval starts after this bounded window. */
            due+=esp_timer_get_time()-start;
        }
        int64_t active=esp_timer_get_time()-start;
        int64_t idle=(int64_t)CONFIG_METERLINK_SAMPLE_PERIOD_S*1000000-active;
        if(idle<1000000) { idle=1000000; ESP_LOGW(TAG,"cycle overran sampling period"); }
        int64_t remaining=due-active-idle;
        s_upload_in_s=remaining>0?(uint32_t)((remaining+999999)/1000000):0;
        gates_off();
#if CONFIG_METERLINK_DEEP_SLEEP
        for(unsigned i=0;i<sizeof(s_gates)/sizeof(s_gates[0]);i++)
            if(s_gates[i]>=0) ESP_ERROR_CHECK(gpio_hold_en(s_gates[i]));
        gpio_deep_sleep_hold_en();
        ESP_LOGI(TAG,"sleep=%" PRId64 " ms, next upload in %" PRIu32 " s, pending=%u",
                 idle/1000,s_upload_in_s,(unsigned)ml_store_pending());
        ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup((uint64_t)idle));
        esp_deep_sleep_start();
#else
        vTaskDelay(pdMS_TO_TICKS((uint32_t)(idle/1000)));
#endif
    }
}
