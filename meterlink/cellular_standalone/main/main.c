/* Standalone ML307R cellular Modbus logger. No PC, Wi-Fi or NVS dependency.
 * UART1 sampler and UART2 modem have independent owners. FIFO commits require
 * a matching QoS1 broker PUBACK; an independent subscriber is used for testing.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "batch_core.h"
#include "mqtt_credentials.local.h"
#include "bench_modbus.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define SENSOR_UART UART_NUM_1
#define MODEM_UART UART_NUM_2
#define PERIOD_MS 51
#define CACHE_CAPACITY 2048
#define BATCH_MAX 40
#define BROKER METERLINK_MQTT_HOST
static const char *TAG="ml_standalone";
static char device_id[32],boot_id[9],topic[100],client_id[80];
static cb_sample_t storage[CACHE_CAPACITY];
static cb_fifo_t cache;
static QueueHandle_t sensor_events;
static portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
static struct {
    uint64_t queries,valid,failures,batches,publish_failures,last_acked;
    unsigned high_water;
    int64_t first_capture_us,last_capture_us,pause_until_us,utc_offset_us,clock_error_us;
    bool network,mqtt,time_valid;
} stats;
static struct {
    char reply[4096],command[1280],payload[1025];
    cb_sample_t samples[BATCH_MAX];
    size_t prepared_count;
    unsigned attempts,session;
    bool allocated,connected;
} modem;

static void status(void)
{
    portENTER_CRITICAL(&lock);
    uint64_t q=stats.queries,v=stats.valid,f=stats.failures,b=stats.batches,
             pf=stats.publish_failures,ack=stats.last_acked,dropped=cache.dropped;
    size_t pending=cache.count;unsigned water=stats.high_water;
    bool network=stats.network,mqtt=stats.mqtt,timed=stats.time_valid;
    int64_t first=stats.first_capture_us,last=stats.last_capture_us,until=stats.pause_until_us;
    portEXIT_CRITICAL(&lock);
    printf("METERLINK_STATUS {\"device_id\":\"%s\",\"boot_id\":\"%s\",\"fw\":\"1.1.0\",\"broker\":\"%s\",\"broker_port\":%d,\"mqtt_auth_configured\":true,\"uptime_ms\":%" PRId64 ","
           "\"period_ms\":%d,\"queries\":%" PRIu64 ",\"valid\":%" PRIu64 ",\"failures\":%" PRIu64 ","
           "\"pending\":%u,\"capacity\":%d,\"high_water\":%u,\"dropped_new\":%" PRIu64 ","
           "\"batches_acked\":%" PRIu64 ",\"last_acked_seq\":%" PRIu64 ",\"publish_failures\":%" PRIu64 ","
           "\"network_registered\":%s,\"mqtt_connected\":%s,\"time_valid\":%s,"
           "\"pause_until_us\":%" PRId64 ",\"first_capture_us\":%" PRId64 ",\"last_capture_us\":%" PRId64 ","
           "\"free_heap\":%u}\n",device_id,boot_id,BROKER,METERLINK_MQTT_PORT,esp_timer_get_time()/1000,
           PERIOD_MS,q,v,f,(unsigned)pending,CACHE_CAPACITY,water,dropped,b,ack,pf,
           network?"true":"false",mqtt?"true":"false",timed?"true":"false",until,first,last,
           (unsigned)esp_get_free_heap_size());
    fflush(stdout);
}

static void wait_until(int64_t target)
{
    for(;;) {
        int64_t left=target-esp_timer_get_time();if(left<=0)return;
        TickType_t ticks=pdMS_TO_TICKS(left/1000);
        if(ticks)vTaskDelay(ticks);
        else esp_rom_delay_us((uint32_t)(left>500?500:left));
    }
}

static void sampler_task(void *unused)
{
    (void)unused;
    const uint8_t request[8]={1,3,0,0,0,2,0xc4,0x0b};
    int64_t next=0;
    for(;;) {
        wait_until(next);
        cb_sample_t sample={0};
        portENTER_CRITICAL(&lock);sample.seq=++stats.queries;portEXIT_CRITICAL(&lock);
        ESP_ERROR_CHECK(uart_flush_input(SENSOR_UART));xQueueReset(sensor_events);
        int64_t start=esp_timer_get_time();
        int written=uart_write_bytes(SENSOR_UART,request,sizeof(request));
        esp_err_t sent=uart_wait_tx_done(SENSOR_UART,pdMS_TO_TICKS(1000));
        uint8_t raw[256];size_t used=0;bench_modbus_response_t response={0};bool found=false;
        while(esp_timer_get_time()<start+500000 && used<sizeof(raw)) {
            size_t wanted=used<9?9-used:sizeof(raw)-used;
            int n=uart_read_bytes(SENSOR_UART,raw+used,wanted,pdMS_TO_TICKS(10));
            if(n>0)used+=(size_t)n;
            found=bench_modbus_find_response(raw,used,1,3,&response);if(found)break;
        }
        sample.captured_us=esp_timer_get_time();
        unsigned errors=0;uart_event_t event;
        while(xQueueReceive(sensor_events,&event,0)==pdTRUE)
            if(event.type==UART_FIFO_OVF || event.type==UART_BUFFER_FULL ||
               event.type==UART_PARITY_ERR || event.type==UART_FRAME_ERR)++errors;
        bool ok=found && !response.exception && used==9 && written==8 && sent==ESP_OK && !errors;
        if(ok) {
            sample.r0=response.registers[0];sample.r1=response.registers[1];memcpy(sample.raw,raw,9);
        }
        portENTER_CRITICAL(&lock);
        if(ok) {
            ++stats.valid;
            if(!stats.first_capture_us)stats.first_capture_us=sample.captured_us;
            stats.last_capture_us=sample.captured_us;
            cb_fifo_push(&cache,&sample);
            if(cache.count>stats.high_water)stats.high_water=(unsigned)cache.count;
        } else ++stats.failures;
        portEXIT_CRITICAL(&lock);
        next=start+PERIOD_MS*1000;
        if(next<sample.captured_us+5000)next=sample.captured_us+5000;
    }
}

/* One modem UART owner. Late/foreign ACKs cannot commit a batch. */
static bool at(const char *command,const char *urc,unsigned timeout_ms,bool require_puback)
{
    ESP_ERROR_CHECK(uart_flush_input(MODEM_UART));
    bool sensitive=!strncmp(command,"AT+MQTTCONN=",12);
    ESP_LOGI(TAG,"MODEM_TX %s",require_puback?"AT+MQTTPUB":sensitive?"AT+MQTTCONN [credentials redacted]":command);
    size_t length=strlen(command);
    if(length>=1280)return false;
    if(uart_write_bytes(MODEM_UART,command,length)!=(int)length)return false;
    if(uart_write_bytes(MODEM_UART,"\r",1)!=1)return false;
    if(uart_wait_tx_done(MODEM_UART,pdMS_TO_TICKS(2000))!=ESP_OK)return false;
    size_t used=0;modem.reply[0]=0;
    int64_t deadline=esp_timer_get_time()+(int64_t)timeout_ms*1000;
    bool success=false;
    while(esp_timer_get_time()<deadline && used<sizeof(modem.reply)-1) {
        int n=uart_read_bytes(MODEM_UART,modem.reply+used,sizeof(modem.reply)-1-used,pdMS_TO_TICKS(20));
        if(n>0)used+=(size_t)n;
        modem.reply[used]=0;
        if(strstr(modem.reply,"\r\nERROR\r\n") || strstr(modem.reply,"+CME ERROR:"))break;
        if(strstr(modem.reply,"\r\nOK\r\n") && (!urc || strstr(modem.reply,urc)) &&
           (!require_puback || cb_puback(modem.reply,modem.session,NULL))) { success=true;break; }
    }
    ESP_LOGI(TAG,"MODEM_RX success=%s bytes=%u %s",success?"true":"false",(unsigned)used,sensitive?"[credentials redacted]":modem.reply);
    return success;
}

static bool sync_network_time(void)
{
    /* This firmware's MNTP can leave a stale +32 tag on UTC digits. Disable
     * automatic timezone updates, normalize the RTC tag, then verify a second
     * NTP response at +00. Never silently subtract a stale eight-hour tag. */
    if(!at("AT+CTZU=0",NULL,3000,false))return false;
    for(unsigned attempt=0;attempt<2;++attempt) {
        int64_t started=esp_timer_get_time();
        if(!at("AT+MNTP=\"ntp1.aliyun.com\",123,1,15","+MNTP:",20000,false))return false;
        char *p=strstr(modem.reply,"+MNTP:");unsigned result;
        if(!p || sscanf(p,"+MNTP: %u",&result)!=1 || result!=0)return false;
        p=strchr(p,'"');if(!p)return false;++p;
        int64_t seconds;int zone;
        if(!cb_parse_clock(p,&seconds,&zone))return false;
        if(zone!=0) {
            snprintf(modem.command,sizeof(modem.command),"AT+CCLK=\"%.17s+00\"",p);
            if(!at(modem.command,NULL,3000,false))return false;
            continue;
        }
        int64_t offset=seconds*1000000-esp_timer_get_time();
        portENTER_CRITICAL(&lock);
        stats.utc_offset_us=offset;stats.clock_error_us=1000000+esp_timer_get_time()-started;
        stats.time_valid=true;
        portEXIT_CRITICAL(&lock);
        ESP_LOGI(TAG,"TIME_SYNC utc_seconds=%" PRId64 " timezone=+00 source=4g_ntp",seconds);
        return true;
    }
    return false;
}

static void mark_mqtt(bool connected)
{
    modem.connected=connected;
    portENTER_CRITICAL(&lock);stats.mqtt=connected;portEXIT_CRITICAL(&lock);
}

static bool connect_network(void)
{
    mark_mqtt(false);
    portENTER_CRITICAL(&lock);stats.network=false;portEXIT_CRITICAL(&lock);
    if(!at("AT",NULL,2000,false) || !at("ATE0",NULL,2000,false))return false;
    if(!at("ATI",NULL,3000,false) || !strstr(modem.reply,"ML307R"))return false;
    if(!at("AT+CPIN?",NULL,3000,false) || !strstr(modem.reply,"+CPIN: READY"))return false;
    if(!at("AT+CFUN?",NULL,3000,false))return false;
    if(strstr(modem.reply,"+CFUN: 0") && !at("AT+CFUN=1",NULL,10000,false))return false;
    if(!at("AT+CEREG?",NULL,3000,false) || !cb_registered(modem.reply))return false;
    if(!at("AT+CGATT?",NULL,3000,false) || !strstr(modem.reply,"+CGATT: 1"))return false;
    portENTER_CRITICAL(&lock);stats.network=true;portEXIT_CRITICAL(&lock);
    (void)at("AT+CSQ",NULL,3000,false);
    if(!at("AT+MIPCALL?",NULL,3000,false))return false;
    if(!strstr(modem.reply,"+MIPCALL: 1,1,") &&
       !at("AT+MIPCALL=1,1","+MIPCALL: 1,1,",30000,false))return false;
    portENTER_CRITICAL(&lock);bool timed=stats.time_valid;portEXIT_CRITICAL(&lock);
    if(!timed && !sync_network_time())return false;
    /* Session 5 is reserved for this board's standalone application. The modem
     * can remain powered across ESP resets: explicitly end its previous owned
     * connection so its automatic reconnect cannot fight the new client. */
    modem.session=5;modem.allocated=true;
    snprintf(modem.command,sizeof(modem.command),"AT+MQTTDISC=%u",modem.session);
    (void)at(modem.command,NULL,4000,false);
    const char *settings[]={"version","ssl","cid","encoding"};
    const char *values[]={"4","0","1","0,0"};
    for(unsigned i=0;i<4;++i) {
        snprintf(modem.command,sizeof(modem.command),"AT+MQTTCFG=\"%s\",%u,%s",settings[i],modem.session,values[i]);
        if(!at(modem.command,NULL,3000,false))return false;
    }
    snprintf(modem.command,sizeof(modem.command),"AT+MQTTCONN=%u,\"%s\",%u,\"%s\",\"%s\",\"%s\"",modem.session,BROKER,(unsigned)METERLINK_MQTT_PORT,client_id,METERLINK_MQTT_USERNAME,METERLINK_MQTT_PASSWORD);
    char expected[50];snprintf(expected,sizeof(expected),"+MQTTURC: \"conn\",%u,0",modem.session);
    if(!at(modem.command,expected,45000,false))return false;
    mark_mqtt(true);ESP_LOGI(TAG,"MQTT_CONNECTED broker=%s topic=%s session=%u",BROKER,topic,modem.session);
    return true;
}

static void modem_task(void *unused)
{
    (void)unused;int64_t last_success=0;
    for(;;) {
        portENTER_CRITICAL(&lock);int64_t pause=stats.pause_until_us;portEXIT_CRITICAL(&lock);
        if(esp_timer_get_time()<pause) {
            if(modem.connected) {
                snprintf(modem.command,sizeof(modem.command),"AT+MQTTDISC=%u",modem.session);
                (void)at(modem.command,NULL,4000,false);mark_mqtt(false);
                ESP_LOGI(TAG,"NETWORK_TEST_PAUSED until_us=%" PRId64 " sampling_continues=true",pause);
            }
            vTaskDelay(pdMS_TO_TICKS(200));continue;
        }
        if(!modem.connected && !connect_network()) {
            ESP_LOGW(TAG,"NETWORK_RETRY pending_preserved=true retry_ms=3000");
            vTaskDelay(pdMS_TO_TICKS(3000));continue;
        }
        if(!modem.prepared_count) {
            portENTER_CRITICAL(&lock);size_t available=cache.count;portEXIT_CRITICAL(&lock);
            if(!available || (available<30 && esp_timer_get_time()-last_success<2000000)) {
                vTaskDelay(pdMS_TO_TICKS(100));continue;
            }
            portENTER_CRITICAL(&lock);
            size_t count=cb_fifo_peek(&cache,modem.samples,BATCH_MAX);
            int64_t offset=stats.utc_offset_us,error=stats.clock_error_us;
            portEXIT_CRITICAL(&lock);
            modem.prepared_count=cb_make_payload(modem.payload,sizeof(modem.payload),modem.samples,count,device_id,boot_id,offset,error);
            if(!modem.prepared_count) {
                ESP_LOGE(TAG,"BATCH_ENCODING_FAILED no_samples_removed=true");vTaskDelay(pdMS_TO_TICKS(1000));continue;
            }
            modem.attempts=0;
            printf("BATCH_PREPARED %s\n",modem.payload);fflush(stdout);
        }
        int len=snprintf(modem.command,sizeof(modem.command),
            "AT+MQTTPUB=%u,\"%s\",1,0,%u,%u,\"%s\"",modem.session,topic,
            modem.attempts?1:0,(unsigned)strlen(modem.payload),modem.payload);
        ++modem.attempts;
        int64_t started=esp_timer_get_time();
        bool ok=len>0 && (size_t)len<sizeof(modem.command) && at(modem.command,"\"puback\"",20000,true);
        unsigned packet_id=0;ok=ok && cb_puback(modem.reply,modem.session,&packet_id);
        if(!ok) {
            portENTER_CRITICAL(&lock);++stats.publish_failures;portEXIT_CRITICAL(&lock);
            mark_mqtt(false);ESP_LOGW(TAG,"BATCH_RETAINED retry=%u first_seq=%" PRIu64,modem.attempts,modem.samples[0].seq);
            vTaskDelay(pdMS_TO_TICKS(1000));continue;
        }
        uint64_t first=modem.samples[0].seq,last=modem.samples[modem.prepared_count-1].seq;
        portENTER_CRITICAL(&lock);
        bool committed=cb_fifo_commit(&cache,first,last,modem.prepared_count);
        if(committed) { ++stats.batches;stats.last_acked=last; }
        portEXIT_CRITICAL(&lock);
        if(!committed) {
            ESP_LOGE(TAG,"CACHE_COMMIT_REJECTED records_preserved=true");vTaskDelay(pdMS_TO_TICKS(1000));continue;
        }
        printf("BATCH_ACKED {\"boot_id\":\"%s\",\"first_seq\":%" PRIu64 ",\"last_seq\":%" PRIu64 ","
               "\"count\":%u,\"packet_id\":%u,\"publish_us\":%" PRId64 "}\n",
               boot_id,first,last,(unsigned)modem.prepared_count,packet_id,esp_timer_get_time()-started);
        fflush(stdout);modem.prepared_count=0;last_success=esp_timer_get_time();
    }
}

static void initialize_uart(uart_port_t uart,int tx,int rx,int baud,int rx_buffer,QueueHandle_t *events)
{
    const uart_config_t config={.baud_rate=baud,.data_bits=UART_DATA_8_BITS,.parity=UART_PARITY_DISABLE,
        .stop_bits=UART_STOP_BITS_1,.flow_ctrl=UART_HW_FLOWCTRL_DISABLE,.source_clk=UART_SCLK_DEFAULT};
    ESP_ERROR_CHECK(uart_param_config(uart,&config));
    ESP_ERROR_CHECK(uart_set_pin(uart,tx,rx,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(gpio_set_pull_mode(rx,GPIO_PULLUP_ONLY));
    ESP_ERROR_CHECK(uart_driver_install(uart,rx_buffer,0,events?32:0,events,0));
}

void app_main(void)
{
    uint8_t mac[6];ESP_ERROR_CHECK(esp_read_mac(mac,ESP_MAC_WIFI_STA));
    snprintf(device_id,sizeof(device_id),"ml-%02x%02x%02x%02x%02x%02x",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    if(strcmp(device_id,METERLINK_MQTT_DEVICE_ID)) {
        ESP_LOGE(TAG,"Credentials belong to a different device; no sensor or modem initialized");
        for(;;)vTaskDelay(pdMS_TO_TICKS(1000));
    }
    snprintf(boot_id,sizeof(boot_id),"%08" PRIx32,esp_random());
    snprintf(topic,sizeof(topic),"meterlink/standalone/%s/telemetry",device_id);
    snprintf(client_id,sizeof(client_id),"ml-standalone-v1-%s",device_id);
    cb_fifo_init(&cache,storage,CACHE_CAPACITY);
    initialize_uart(SENSOR_UART,17,18,9600,1024,&sensor_events);
    initialize_uart(MODEM_UART,12,11,115200,8192,NULL);
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0,1024,0,0,NULL,0));
    ESP_LOGI(TAG,"AUTONOMOUS_READY device=%s boot=%s sensor_tx=17 sensor_rx=18 cell_rx=11 cell_tx=12 period_ms=%d topic=%s",
             device_id,boot_id,PERIOD_MS,topic);
    ESP_ERROR_CHECK(xTaskCreate(sampler_task,"modbus_sampler",4096,NULL,4,NULL)==pdPASS?ESP_OK:ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(modem_task,"cellular_publisher",8192,NULL,4,NULL)==pdPASS?ESP_OK:ESP_ERR_NO_MEM);
    char line[100];size_t used=0;bool overflow=false;int64_t next_status=0;
    for(;;) {
        if(esp_timer_get_time()>=next_status) { status();next_status=esp_timer_get_time()+5000000; }
        uint8_t ch;
        if(uart_read_bytes(UART_NUM_0,&ch,1,pdMS_TO_TICKS(100))!=1)continue;
        if(ch=='\r' || ch=='\n') {
            line[used]=0;int seconds,end=0;
            if(!overflow && !strcmp(line,"STATUS"))status();
            else if(!overflow && !strcmp(line,"NET_RESUME")) {
                portENTER_CRITICAL(&lock);stats.pause_until_us=0;portEXIT_CRITICAL(&lock);
                puts("NETWORK_TEST_RESUME_REQUESTED");fflush(stdout);
            } else if(!overflow && sscanf(line,"NET_PAUSE %d %n",&seconds,&end)==1 && !line[end] && seconds>=1 && seconds<=600) {
                portENTER_CRITICAL(&lock);stats.pause_until_us=esp_timer_get_time()+(int64_t)seconds*1000000;portEXIT_CRITICAL(&lock);
                printf("NETWORK_TEST_PAUSE_REQUESTED seconds=%d sampling_continues=true\n",seconds);fflush(stdout);
            } else if(used) { puts("CONSOLE_ERROR commands=STATUS,NET_PAUSE_seconds,NET_RESUME");fflush(stdout); }
            used=0;overflow=false;
        } else if(ch>=32 && ch<=126) {
            if(used<sizeof(line)-1)line[used++]=(char)ch;else overflow=true;
        }
    }
}
