/* Bench-only gateway. Credentials arrive over UART and stay in RAM. */
#include "network_probe.h"
#include "sdkconfig.h"

#ifdef CONFIG_BRINGUP_NETWORK_SENSOR
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "bench_modbus.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mqtt_client.h"

static esp_mqtt_client_handle_t s_mqtt;
static volatile bool s_wifi_online,s_mqtt_online;
static volatile unsigned s_acked;
static volatile int s_wifi_reason;
static bool s_configured;
static unsigned s_retries,s_sequence,s_valid,s_echoes;
static char s_uri[96],s_topic[128],s_id[32];
static int s_rx=19,s_tx=20,s_baud=9600,s_slave=1,s_function=3,s_start;
static int64_t s_next;

static void wifi_event(void *arg,esp_event_base_t base,int32_t id,void *data)
{
    (void)arg; (void)data;
    if (base==WIFI_EVENT && id==WIFI_EVENT_STA_START) esp_wifi_connect();
    if (base==WIFI_EVENT && id==WIFI_EVENT_STA_DISCONNECTED) {
        s_wifi_online=false;
        s_wifi_reason=((wifi_event_sta_disconnected_t *)data)->reason;
        if (++s_retries<=10) esp_wifi_connect();
    }
    if (base==IP_EVENT && id==IP_EVENT_STA_GOT_IP) {
        s_wifi_online=true; s_retries=0;
        if (s_mqtt) esp_mqtt_client_start(s_mqtt);
    }
}

static void mqtt_event(void *arg,esp_event_base_t base,int32_t id,void *data)
{
    (void)arg; (void)base; (void)data;
    if (id==MQTT_EVENT_CONNECTED) s_mqtt_online=true;
    if (id==MQTT_EVENT_DISCONNECTED || id==MQTT_EVENT_ERROR) s_mqtt_online=false;
    if (id==MQTT_EVENT_PUBLISHED) ++s_acked;
}

static bool configure(const char *text)
{
    if (s_configured) return false;
    cJSON *json=cJSON_Parse(text);
    const cJSON *ssid=cJSON_GetObjectItemCaseSensitive(json,"ssid");
    const cJSON *password=cJSON_GetObjectItemCaseSensitive(json,"password");
    const cJSON *broker=cJSON_GetObjectItemCaseSensitive(json,"broker");
    const cJSON *topic=cJSON_GetObjectItemCaseSensitive(json,"topic");
    bool ok=cJSON_IsString(ssid) && strlen(ssid->valuestring)>0 && strlen(ssid->valuestring)<32 &&
        cJSON_IsString(password) && strlen(password->valuestring)>=8 && strlen(password->valuestring)<64 &&
        cJSON_IsString(broker) && !strcmp(broker->valuestring,"mqtt://test.mosquitto.org:1883") &&
        cJSON_IsString(topic) && strlen(topic->valuestring)>0 && strlen(topic->valuestring)<sizeof(s_topic) &&
        !strpbrk(topic->valuestring,"+#");
    if (!ok) { cJSON_Delete(json); return false; }
    wifi_config_t station={0};
    memcpy(station.sta.ssid,ssid->valuestring,strlen(ssid->valuestring));
    memcpy(station.sta.password,password->valuestring,strlen(password->valuestring));
    strcpy(s_uri,broker->valuestring); strcpy(s_topic,topic->valuestring);
    cJSON_Delete(json);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT(); init.nvs_enable=0;
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,wifi_event,NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,IP_EVENT_STA_GOT_IP,wifi_event,NULL));
    esp_mqtt_client_config_t mqtt={.broker.address.uri=s_uri,.credentials.client_id=s_id};
    s_mqtt=esp_mqtt_client_init(&mqtt);
    if (!s_mqtt) return false;
    ESP_ERROR_CHECK(esp_mqtt_client_register_event(s_mqtt,ESP_EVENT_ANY_ID,mqtt_event,NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA,&station));
    memset(&station,0,sizeof(station));
    s_configured=true;
    ESP_ERROR_CHECK(esp_wifi_start());
    return true;
}

void bringup_network_status(cJSON *root)
{
    cJSON *state=cJSON_AddObjectToObject(root,"network_probe");
    cJSON_AddBoolToObject(state,"configured",s_configured);
    cJSON_AddBoolToObject(state,"wifi_online",s_wifi_online);
    cJSON_AddBoolToObject(state,"mqtt_online",s_mqtt_online);
    cJSON_AddNumberToObject(state,"mqtt_acked",s_acked);
    cJSON_AddNumberToObject(state,"wifi_disconnect_reason",s_wifi_reason);
    cJSON_AddNumberToObject(state,"queries",s_sequence);
    cJSON_AddNumberToObject(state,"valid_responses",s_valid);
    cJSON_AddNumberToObject(state,"query_echoes",s_echoes);
    cJSON_AddBoolToObject(state,"credentials_persisted",false);
}

void bringup_network_init(void)
{
    snprintf(s_id,sizeof(s_id),"bench-%08" PRIx32,esp_random());
    ESP_ERROR_CHECK(gpio_reset_pin(GPIO_NUM_19));
    ESP_ERROR_CHECK(gpio_reset_pin(GPIO_NUM_20));
    uart_config_t uart={.baud_rate=s_baud,.data_bits=UART_DATA_8_BITS,
        .parity=UART_PARITY_DISABLE,.stop_bits=UART_STOP_BITS_1,
        .flow_ctrl=UART_HW_FLOWCTRL_DISABLE,.source_clk=UART_SCLK_DEFAULT};
    ESP_ERROR_CHECK(uart_param_config(UART_NUM_1,&uart));
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_1,2048,0,0,NULL,0));
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM_1,s_tx,s_rx,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(gpio_set_pull_mode(s_rx,GPIO_PULLUP_ONLY));
}

bool bringup_network_command(const char *line,cJSON *root)
{
    if (!strncmp(line,"NETCFG ",7)) {
        bool ok=configure(line+7);
        cJSON_AddBoolToObject(root,"ok",ok);
        if (!ok) cJSON_AddStringToObject(root,"error","invalid or already configured; credentials not echoed");
    } else if (!strcmp(line,"NETSTATUS")) cJSON_AddBoolToObject(root,"ok",true);
    else if (!strncmp(line,"SENSOR ",7)) {
        int rx,tx,baud,slave,fn,start,end=0;
        bool ok=sscanf(line,"SENSOR %d %d %d %d %d %d %n",&rx,&tx,&baud,&slave,&fn,&start,&end)==6 &&
            !line[end] && ((rx==19 && tx==20)||(rx==20 && tx==19)) &&
            baud>=1200 && baud<=115200 && slave>=1 && slave<=247 && (fn==3 || fn==4) && start>=0 && start<=65534;
        if (ok) {
            ESP_ERROR_CHECK(gpio_reset_pin(GPIO_NUM_19)); ESP_ERROR_CHECK(gpio_reset_pin(GPIO_NUM_20));
            ESP_ERROR_CHECK(uart_set_pin(UART_NUM_1,tx,rx,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE));
            ESP_ERROR_CHECK(gpio_set_pull_mode(rx,GPIO_PULLUP_ONLY));
            ESP_ERROR_CHECK(uart_set_baudrate(UART_NUM_1,baud));
            s_rx=rx; s_tx=tx; s_baud=baud; s_slave=slave; s_function=fn; s_start=start;
        }
        cJSON_AddBoolToObject(root,"ok",ok);
    } else return false;
    cJSON_DeleteItemFromObject(root,"network_probe");
    bringup_network_status(root);
    return true;
}

void bringup_network_poll(void)
{
    if (esp_timer_get_time()<s_next) return;
    s_next=esp_timer_get_time()+2000000;
    uint8_t request[8]={(uint8_t)s_slave,(uint8_t)s_function,(uint8_t)(s_start>>8),(uint8_t)s_start,0,2,0,0};
    uint16_t crc=bench_modbus_crc16(request,6); request[6]=crc; request[7]=crc>>8;
    uart_flush_input(UART_NUM_1);
    int written=uart_write_bytes(UART_NUM_1,request,sizeof(request));
    esp_err_t sent=uart_wait_tx_done(UART_NUM_1,pdMS_TO_TICKS(100));
    uint8_t data[128]; size_t used=0; bench_modbus_response_t response={0}; bool found=false,echo=false;
    int64_t deadline=esp_timer_get_time()+800000;
    while (used<sizeof(data) && esp_timer_get_time()<deadline) {
        int count=uart_read_bytes(UART_NUM_1,data+used,sizeof(data)-used,pdMS_TO_TICKS(20));
        if (count>0) used+=count;
        if (bench_modbus_find_response(data,used,s_slave,s_function,&response)) { found=true; break; }
    }
    for (size_t i=0;i+8<=used;i++) if (!memcmp(data+i,request,8)) echo=true;
    bool valid=found && !response.exception;
    ++s_sequence; if (valid) ++s_valid; if (echo) ++s_echoes;
    char raw[sizeof(data)*2+1]; static const char hex[]="0123456789abcdef";
    for (size_t i=0;i<used;i++) { raw[i*2]=hex[data[i]>>4]; raw[i*2+1]=hex[data[i]&15]; }
    raw[used*2]=0;
    cJSON *out=cJSON_CreateObject();
    cJSON_AddStringToObject(out,"schema","meterlink.sensor-network.v1");
    cJSON_AddStringToObject(out,"run_id",s_id);
    cJSON_AddNumberToObject(out,"seq",s_sequence);
    cJSON_AddNumberToObject(out,"uptime_ms",esp_timer_get_time()/1000);
    cJSON_AddNumberToObject(out,"rx_gpio",s_rx); cJSON_AddNumberToObject(out,"tx_gpio",s_tx);
    cJSON_AddNumberToObject(out,"baud",s_baud); cJSON_AddNumberToObject(out,"slave",s_slave);
    cJSON_AddNumberToObject(out,"function",s_function); cJSON_AddNumberToObject(out,"start",s_start);
    cJSON_AddBoolToObject(out,"tx_done",written==8 && sent==ESP_OK);
    cJSON_AddBoolToObject(out,"valid",valid); cJSON_AddBoolToObject(out,"echo",echo);
    cJSON_AddNumberToObject(out,"exception",response.exception);
    cJSON_AddStringToObject(out,"raw_hex",raw);
    if (valid) {
        cJSON *registers=cJSON_AddArrayToObject(out,"registers");
        cJSON_AddItemToArray(registers,cJSON_CreateNumber(response.registers[0]));
        cJSON_AddItemToArray(registers,cJSON_CreateNumber(response.registers[1]));
    }
    cJSON_AddBoolToObject(out,"mapping_confirmed",false);
    cJSON_AddBoolToObject(out,"wifi_online",s_wifi_online);
    cJSON_AddBoolToObject(out,"mqtt_online",s_mqtt_online);
    char *text=cJSON_PrintUnformatted(out);
    if (text) {
        printf("SENSOR_REPORT %s\n",text); fflush(stdout);
        if (s_mqtt_online) esp_mqtt_client_publish(s_mqtt,s_topic,text,0,1,0);
        cJSON_free(text);
    }
    cJSON_Delete(out);
}

#else
void bringup_network_init(void) {}
void bringup_network_poll(void) {}
void bringup_network_status(cJSON *root) { (void)root; }
bool bringup_network_command(const char *line,cJSON *root) { (void)line; (void)root; return false; }
#endif
