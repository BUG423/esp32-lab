
/* Autonomous direct DL/T645 electric-meter reader and ML307R QoS1 uploader. */
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "batch_core.h"
#include "spool_core.h"
#include "spool_wire.h"
#include "esp_partition.h"
#include "mbedtls/sha256.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mqtt_credentials.local.h"
#include "meter_core.h"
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
#define CACHE_CAPACITY SP_CAPACITY
#define BATCH_MAX 20
#define BROKER METERLINK_MQTT_HOST
#define DEFAULT_PERIOD_MS 3000
#define DEFAULT_GAP_MS 50
static const char *TAG="ml_meter";
static char device_id[32],boot_id[33],topic[100],ack_topic[100],status_topic[100],client_id[80];
static uint8_t meter_address[6];
static sp_store_t spool;
static uint64_t boot_number;
static const esp_partition_t *spool_partition;
static SemaphoreHandle_t spool_mutex;
static QueueHandle_t staging;
static uint64_t staging_dropped,write_failures;
static QueueHandle_t sensor_events,settings;
static portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
typedef struct { unsigned period_ms,gap_ms,mask; } sample_config_t;
typedef struct {
 uint64_t queries,valid,failures,transactions,transaction_failures,batches,publish_failures,last_acked,overruns;
 unsigned high_water,phase;
 int64_t first_capture_us,last_capture_us,pause_until_us,utc_offset_us,clock_error_us;
 bool network,mqtt,time_valid,head_ready;
 sample_config_t config;
} meter_stats_t;
static meter_stats_t stats={.config={DEFAULT_PERIOD_MS,DEFAULT_GAP_MS,3}};
static struct {
 char reply[4096],command[1280],payload[1025];
 sp_item_t samples[BATCH_MAX];
 char expected_ack[180],line[768];size_t line_used,reply_used;bool line_overflow,app_acked;
 size_t prepared_count;
 unsigned attempts,session;
 bool allocated,connected;
} modem;
static void wait_until(int64_t target)
{
 for(;;) {
  int64_t left=target-esp_timer_get_time();if(left<=0)return;
  TickType_t ticks=pdMS_TO_TICKS(left/1000);
  if(ticks)vTaskDelay(ticks);else esp_rom_delay_us((uint32_t)(left>500?500:left));
 }
}
static void status(void)
{
 meter_stats_t s;size_t pending;uint64_t dropped;
 portENTER_CRITICAL(&lock);s=stats;portEXIT_CRITICAL(&lock);
 xSemaphoreTake(spool_mutex,portMAX_DELAY);pending=spool.pending;dropped=spool.dropped+staging_dropped;xSemaphoreGive(spool_mutex);
 printf("METERLINK_STATUS {\"device_id\":\"%s\",\"boot_id\":\"%s\",\"fw\":\"3.0.1\",\"broker\":\"%s\",\"broker_port\":%d,\"mqtt_auth_configured\":true,\"uptime_ms\":%" PRId64 ","
 "\"phase\":%u,\"period_ms\":%u,\"gap_ms\":%u,\"mask\":%u,\"queries\":%" PRIu64 ",\"valid\":%" PRIu64 ",\"failures\":%" PRIu64 ","
 "\"transactions\":%" PRIu64 ",\"transaction_failures\":%" PRIu64 ",\"overruns\":%" PRIu64 ",\"pending\":%u,\"capacity\":%u,\"high_water\":%u,\"dropped_new\":%" PRIu64 ","
 "\"batches_acked\":%" PRIu64 ",\"last_acked_seq\":%" PRIu64 ",\"publish_failures\":%" PRIu64 ",\"network_registered\":%s,\"mqtt_connected\":%s,\"time_valid\":%s,\"head_ready\":%s,"
 "\"clock_error_us\":%" PRId64 ",\"first_capture_us\":%" PRId64 ",\"last_capture_us\":%" PRId64 ",\"free_heap\":%u}\n",
 device_id,boot_id,BROKER,METERLINK_MQTT_PORT,esp_timer_get_time()/1000,s.phase,s.config.period_ms,s.config.gap_ms,s.config.mask,s.queries,s.valid,s.failures,
 s.transactions,s.transaction_failures,s.overruns,(unsigned)pending,CACHE_CAPACITY,s.high_water,dropped,s.batches,s.last_acked,s.publish_failures,
 s.network?"true":"false",s.mqtt?"true":"false",s.time_valid?"true":"false",s.head_ready?"true":"false",s.clock_error_us,s.first_capture_us,s.last_capture_us,(unsigned)esp_get_free_heap_size());fflush(stdout);
}
enum bus_kind { BUS_HEAD, BUS_UNLOCK, BUS_METER };
static int64_t last_head_io;
static meter_parse_status_t bus_exchange(const uint8_t *request,size_t length,
 enum bus_kind type,meter645_kind_t kind,unsigned timeout_ms,qyira_reply_t *qr,
 meter645_reply_t *mr,int64_t *captured,size_t *received,unsigned *uart_errors)
{
 uint8_t raw[512];size_t used=0;meter_parse_status_t result=METER_PARSE_NONE;
 ESP_ERROR_CHECK(uart_flush_input(SENSOR_UART));xQueueReset(sensor_events);
 int n=uart_write_bytes(SENSOR_UART,request,length);
 if(n!=(int)length || uart_wait_tx_done(SENSOR_UART,pdMS_TO_TICKS(1000))!=ESP_OK)return METER_PARSE_NONE;
 int64_t deadline=esp_timer_get_time()+(int64_t)timeout_ms*1000;
 while(esp_timer_get_time()<deadline && used<sizeof(raw)) {
  int got=uart_read_bytes(SENSOR_UART,raw+used,sizeof(raw)-used,pdMS_TO_TICKS(10));
  if(got>0)used+=got;
  if(type==BUS_UNLOCK)result=qyira_unlock_ok(raw,used)?METER_PARSE_OK:METER_PARSE_NONE;
  else if(type==BUS_HEAD)result=qyira_parse_response(raw,used,request,length,qr);
  else result=meter645_parse_response(raw,used,kind,meter_address,mr);
  if(result==METER_PARSE_OK || result==METER_PARSE_EXCEPTION ||
     (type==BUS_HEAD && request[1]==6 && result==METER_PARSE_ECHO))break;
 }
 int64_t end=esp_timer_get_time();unsigned errors=0;uart_event_t event;
 while(xQueueReceive(sensor_events,&event,0)==pdTRUE)
  if(event.type==UART_FIFO_OVF || event.type==UART_BUFFER_FULL || event.type==UART_PARITY_ERR || event.type==UART_FRAME_ERR)++errors;
 if(captured)*captured=end;
 if(received)*received=used;
 if(uart_errors)*uart_errors=errors;
 if(type!=BUS_METER)last_head_io=end;
 return errors?METER_PARSE_NONE:result;
}
static bool head_exchange(const uint8_t *request,size_t length,enum bus_kind type,qyira_reply_t *reply)
{
 if(!length)return false;
 wait_until(last_head_io+500000);
 meter_parse_status_t result=bus_exchange(request,length,type,METER645_ADDRESS,
  request[1]==6?1000:3000,reply,NULL,NULL,NULL,NULL);
 ESP_LOGI(TAG,"HEAD_TRANSACTION fn=%u result=%d",(unsigned)request[1],result);
 return result==METER_PARSE_OK || (type==BUS_HEAD && request[1]==6 && result==METER_PARSE_ECHO);
}
static bool head_unlock(void)
{ return head_exchange((const uint8_t*)QYIRA_UNLOCK_COMMAND,strlen(QYIRA_UNLOCK_COMMAND),BUS_UNLOCK,NULL); }
static bool head_read(uint16_t address,uint16_t count,qyira_reply_t *reply)
{
 uint8_t frame[16];size_t n=qyira_make_read(frame,sizeof(frame),address,count);
 return head_exchange(frame,n,BUS_HEAD,reply) && reply->register_count==count;
}
static bool head_reboot(void)
{
 uint8_t frame[16];qyira_reply_t reply={0};size_t n=qyira_make_reboot(frame,sizeof(frame));
 wait_until(last_head_io+500000);
 meter_parse_status_t result=bus_exchange(frame,n,BUS_HEAD,METER645_ADDRESS,1000,&reply,NULL,NULL,NULL,NULL);
 if(result==METER_PARSE_EXCEPTION)return false;
 vTaskDelay(pdMS_TO_TICKS(1200));return true;
}
static bool ensure_head_transparent(void)
{
 qyira_reply_t reply={0};uint16_t baseline[QYIRA_CONFIG_COUNT],expected[QYIRA_CONFIG_COUNT];
 if(!head_unlock() || !head_read(QYIRA_CONFIG_BASE,QYIRA_CONFIG_COUNT,&reply))return false;
 memcpy(baseline,reply.registers,sizeof(baseline));memcpy(expected,baseline,sizeof(expected));
 if(baseline[8]!=3 || (((uint32_t)baseline[2]<<16)|baseline[3])!=115200 || baseline[13]!=0 ||
    (((uint32_t)baseline[4]<<16)|baseline[5])!=1200 || baseline[14]!=1 || baseline[10]>2) {
  ESP_LOGE(TAG,"HEAD_PROFILE_UNVERIFIED no_configuration_write=true");return false;
 }
 if(!head_read(QYIRA_VERSION_REGISTER,1,&reply) || reply.registers[0]!=11) {
  ESP_LOGE(TAG,"HEAD_VERSION_UNVERIFIED no_configuration_write=true");return false;
 }
 printf("HEAD_BASELINE {\"mode\":%u,\"ir_timeout_ms\":%u,\"ir_char_timeout_ms\":%u,\"task_count\":%u}\n",
  baseline[10],baseline[6],baseline[7],baseline[16]);fflush(stdout);
 if(baseline[10]!=QYIRA_MODE_TRANSPARENT) {
  uint8_t frame[64];expected[10]=QYIRA_MODE_TRANSPARENT;
  size_t n=qyira_make_mode_write(frame,sizeof(frame),baseline,QYIRA_MODE_TRANSPARENT);
  if(!head_exchange(frame,n,BUS_HEAD,&reply) || !head_read(QYIRA_CONFIG_BASE,QYIRA_CONFIG_COUNT,&reply) ||
     memcmp(reply.registers,expected,sizeof(expected)))return false;
  if(!head_reboot())return false;
  if(!head_unlock() || !head_read(QYIRA_CONFIG_BASE,QYIRA_CONFIG_COUNT,&reply) ||
     memcmp(reply.registers,expected,sizeof(expected)))return false;
 }
 if(!head_reboot())return false; /* Leave configuration and resume transparent IO. */
 uint8_t request[32];meter645_reply_t meter={0};
 size_t n=meter645_make_request(request,sizeof(request),METER645_ADDRESS,NULL);
 if(bus_exchange(request,n,BUS_METER,METER645_ADDRESS,5000,NULL,&meter,NULL,NULL,NULL)!=METER_PARSE_OK)return false;
 ESP_LOGI(TAG,"HEAD_READY mode=transparent meter=001303000002 other_parameters_preserved=true");return true;
}
static bool read_measurement(meter645_kind_t kind,uint64_t seq,unsigned phase,uint32_t *value,int64_t *captured)
{
 uint8_t request[32];meter645_reply_t reply={0};size_t received=0;unsigned errors=0;
 size_t n=meter645_make_request(request,sizeof(request),kind,meter_address);
 int64_t start=esp_timer_get_time(),end=start;
 meter_parse_status_t result=bus_exchange(request,n,BUS_METER,kind,5000,NULL,&reply,&end,&received,&errors);
 bool ok=result==METER_PARSE_OK;
 portENTER_CRITICAL(&lock);++stats.transactions;if(!ok)++stats.transaction_failures;portEXIT_CRITICAL(&lock);
 printf("METER_TRANSACTION {\"seq\":%" PRIu64 ",\"phase\":%u,\"kind\":\"%s\",\"start_us\":%" PRId64 ",\"end_us\":%" PRId64 ",\"ok\":%s,\"bytes\":%u,\"error\":%u,\"uart_errors\":%u}\n",
 seq,phase,kind==METER645_ENERGY?"energy":"voltage",start,end,ok?"true":"false",(unsigned)received,
 result==METER_PARSE_EXCEPTION?(unsigned)reply.error_code:ok?0u:255u,errors);fflush(stdout);
 if(ok){*value=(uint32_t)reply.value_raw;*captured=end;}return ok;
}
static void sampler_task(void *unused)
{
 (void)unused;
 while(!ensure_head_transparent()){ESP_LOGW(TAG,"HEAD_RETRY no_measurements_fabricated=true");vTaskDelay(pdMS_TO_TICKS(3000));}
 portENTER_CRITICAL(&lock);stats.head_ready=true;portEXIT_CRITICAL(&lock);
 sample_config_t current={DEFAULT_PERIOD_MS,DEFAULT_GAP_MS,3};unsigned phase=0;int64_t next=0;
 for(;;) {
  wait_until(next);sample_config_t c;
  while(xQueueReceive(settings,&c,0)==pdTRUE) {
   current=c;++phase;
   portENTER_CRITICAL(&lock);stats.config=current;stats.phase=phase;portEXIT_CRITICAL(&lock);
   printf("SAMPLE_CONFIG_APPLIED {\"phase\":%u,\"period_ms\":%u,\"gap_ms\":%u,\"mask\":%u,\"mono_us\":%" PRId64 "}\n",
    phase,current.period_ms,current.gap_ms,current.mask,esp_timer_get_time());fflush(stdout);
  }
  cb_sample_t sample={.period_ms=current.period_ms,.gap_ms=current.gap_ms,.mask=current.mask};
  portENTER_CRITICAL(&lock);sample.seq=++stats.queries;portEXIT_CRITICAL(&lock);
  int64_t started=esp_timer_get_time();bool ok=true;
  if(current.mask&1)ok=read_measurement(METER645_ENERGY,sample.seq,phase,&sample.energy_raw,&sample.energy_us);
  if(current.mask==3)wait_until(esp_timer_get_time()+(int64_t)current.gap_ms*1000);
  if(current.mask&2){bool second=read_measurement(METER645_VOLTAGE,sample.seq,phase,&sample.voltage_raw,&sample.voltage_us);ok=ok&&second;}
  sample.captured_us=esp_timer_get_time();sample.cycle_us=(uint32_t)(sample.captured_us-started);
  portENTER_CRITICAL(&lock);
  if(ok){++stats.valid;if(!stats.first_capture_us)stats.first_capture_us=sample.captured_us;stats.last_capture_us=sample.captured_us;

  }else ++stats.failures;
  portEXIT_CRITICAL(&lock);
  if(ok) {
   if(xQueueSend(staging,&sample,0)!=pdTRUE){xSemaphoreTake(spool_mutex,portMAX_DELAY);++staging_dropped;xSemaphoreGive(spool_mutex);}
   char energy[24]="null",voltage[24]="null",eage[24]="null",vage[24]="null";
   if(current.mask&1){snprintf(energy,sizeof(energy),"%" PRIu32,sample.energy_raw);snprintf(eage,sizeof(eage),"%" PRId64,sample.captured_us-sample.energy_us);}
   if(current.mask&2){snprintf(voltage,sizeof(voltage),"%" PRIu32,sample.voltage_raw);snprintf(vage,sizeof(vage),"%" PRId64,sample.captured_us-sample.voltage_us);}
   printf("METER_SAMPLE {\"seq\":%" PRIu64 ",\"phase\":%u,\"captured_us\":%" PRId64 ",\"mask\":%u,\"period_ms\":%u,\"gap_ms\":%u,\"cycle_us\":%" PRIu32 ",\"energy_raw\":%s,\"voltage_raw\":%s,\"energy_age_us\":%s,\"voltage_age_us\":%s}\n",
    sample.seq,phase,sample.captured_us,current.mask,current.period_ms,current.gap_ms,sample.cycle_us,energy,voltage,eage,vage);fflush(stdout);
  }
  int64_t target=started+(int64_t)current.period_ms*1000;
  int64_t earliest=esp_timer_get_time()+(int64_t)current.gap_ms*1000;
  if(current.period_ms && target<earliest){portENTER_CRITICAL(&lock);++stats.overruns;portEXIT_CRITICAL(&lock);}
  next=target>earliest?target:earliest;
 }
}
/* Flash I/O never runs under a spinlock. One bounded RAM ingress queue keeps
 * sensor timing independent of reconnects; a record is durable at SPOOL_STORED. */
static bool flash_read(void *ctx,uint32_t at,void *p,size_t n)
{ return esp_partition_read(ctx,at,p,n)==ESP_OK; }
static bool flash_write(void *ctx,uint32_t at,const void *p,size_t n)
{ return esp_partition_write(ctx,at,p,n)==ESP_OK; }
static bool flash_erase(void *ctx,uint32_t at,size_t n)
{ return esp_partition_erase_range(ctx,at,n)==ESP_OK; }
static void storage_task(void *unused)
{
 (void)unused;cb_sample_t a;
 for(;;){
  if(xQueueReceive(staging,&a,portMAX_DELAY)!=pdTRUE)continue;
  xSemaphoreTake(spool_mutex,portMAX_DELAY);
  portENTER_CRITICAL(&lock);int64_t offset=stats.time_valid?stats.utc_offset_us:0,error=stats.clock_error_us;portEXIT_CRITICAL(&lock);
  sp_record_t r={.seq=a.seq,.mono_us=a.captured_us,.utc_offset_us=offset,
   .energy_raw=a.energy_raw,.voltage_raw=(uint16_t)a.voltage_raw,.mask=a.mask,
   .period_ms=(uint16_t)a.period_ms,.gap_ms=(uint16_t)a.gap_ms,.cycle_us=a.cycle_us,
   .energy_age_us=(a.mask&1)?(uint32_t)(a.captured_us-a.energy_us):0,
   .voltage_age_us=(a.mask&2)?(uint32_t)(a.captured_us-a.voltage_us):0,
   .clock_error_us=(uint32_t)(error+a.captured_us/10000)};
  bool ok=sp_append(&spool,boot_number,&r);size_t count=spool.pending;
  if(!ok&&spool.fault)++write_failures;
  xSemaphoreGive(spool_mutex);
  portENTER_CRITICAL(&lock);if(count>stats.high_water)stats.high_water=(unsigned)count;portEXIT_CRITICAL(&lock);
  printf("SPOOL_%s {\"boot_id\":\"%s\",\"seq\":%" PRIu64 ",\"pending\":%u}\n",ok?"STORED":"REJECTED",boot_id,a.seq,(unsigned)count);fflush(stdout);
 }
}
/* Preserve unsolicited downlink ACKs across all AT commands and idle periods. */
static void modem_poll(unsigned wait_ms)
{
 uint8_t buf[256];int n=uart_read_bytes(MODEM_UART,buf,sizeof(buf),pdMS_TO_TICKS(wait_ms));
 for(int i=0;i<n;++i){char c=(char)buf[i];if(c=='\r')continue;
  if(c=='\n'){
   modem.line[modem.line_used]=0;
   if(!modem.line_overflow&&modem.line_used){
    if(modem.prepared_count&&sw_ack_line(modem.line,modem.session,ack_topic,modem.expected_ack))modem.app_acked=true;
    size_t len=modem.line_used;
    if(modem.reply_used+len+2<sizeof(modem.reply)){
     memcpy(modem.reply+modem.reply_used,modem.line,len);modem.reply_used+=len;
     memcpy(modem.reply+modem.reply_used,"\r\n",2);modem.reply_used+=2;modem.reply[modem.reply_used]=0;
    }
   }modem.line_used=0;modem.line_overflow=false;
  }else if(modem.line_used<sizeof(modem.line)-1)modem.line[modem.line_used++]=c;else modem.line_overflow=true;
 }
}
static bool at(const char *command,const char *urc,unsigned timeout_ms,bool require_puback)
{
 size_t buffered=0;for(unsigned i=0;i<40&&uart_get_buffered_data_len(MODEM_UART,&buffered)==ESP_OK&&buffered;++i)modem_poll(0);
 modem.reply_used=0;modem.reply[0]=0;
 bool sensitive=!strncmp(command,"AT+MQTTCONN=",12),pub=!strncmp(command,"AT+MQTTPUB=",11);
 ESP_LOGI(TAG,"MODEM_TX %s",pub?"AT+MQTTPUB":sensitive?"AT+MQTTCONN [credentials redacted]":command);
 size_t length=strlen(command);if(length>=1280)return false;
 if(uart_write_bytes(MODEM_UART,command,length)!=(int)length||uart_write_bytes(MODEM_UART,"\r",1)!=1||uart_wait_tx_done(MODEM_UART,pdMS_TO_TICKS(2000))!=ESP_OK)return false;
 int64_t deadline=esp_timer_get_time()+(int64_t)timeout_ms*1000;bool success=false;
 while(esp_timer_get_time()<deadline){
  modem_poll(20);
  if(strstr(modem.reply,"ERROR\r\n")||strstr(modem.reply,"+CME ERROR:"))break;
  if(strstr(modem.reply,"OK\r\n")&&(!urc||strstr(modem.reply,urc))&&(!require_puback||cb_puback(modem.reply,modem.session,NULL))){success=true;break;}
 }
 if(pub||sensitive)ESP_LOGI(TAG,"MODEM_RX success=%s bytes=%u",success?"true":"false",(unsigned)modem.reply_used);
 else ESP_LOGI(TAG,"MODEM_RX success=%s bytes=%u %s",success?"true":"false",(unsigned)modem.reply_used,modem.reply);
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
        xSemaphoreTake(spool_mutex,portMAX_DELAY);
        bool anchored=sp_anchor(&spool,boot_number,offset,(uint32_t)(1000000+esp_timer_get_time()-started+esp_timer_get_time()/10000));
        if(!anchored){xSemaphoreGive(spool_mutex);return false;}
        portENTER_CRITICAL(&lock);
        stats.utc_offset_us=offset;stats.clock_error_us=1000000+esp_timer_get_time()-started;
        stats.time_valid=true;
        portEXIT_CRITICAL(&lock);xSemaphoreGive(spool_mutex);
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
    snprintf(modem.command,sizeof(modem.command),"AT+MQTTSUB=%u,\"%s\",1",modem.session,ack_topic);
    if(!at(modem.command,"\"suback\"",10000,false)||!sw_suback(modem.reply,modem.session))return false;
    mark_mqtt(true);ESP_LOGI(TAG,"MQTT_CONNECTED broker=%s topic=%s session=%u",BROKER,topic,modem.session);
    return true;
}

static bool publish_status(void)
{
 char body[850];meter_stats_t st;portENTER_CRITICAL(&lock);st=stats;portEXIT_CRITICAL(&lock);
 xSemaphoreTake(spool_mutex,portMAX_DELAY);
 int len=snprintf(body,sizeof(body),"{\"schema\":\"meterlink.status.v1\",\"device_id\":\"%s\",\"boot_id\":\"%s\",\"fw\":\"3.0.1\",\"spool_id\":\"%016" PRIx64 "\",\"pending\":%u,\"capacity\":%u,\"durable_ack\":%" PRIu64 ",\"dropped_new\":%" PRIu64 ",\"staging_pending\":%u,\"write_failures\":%" PRIu64 ",\"period_ms\":%u,\"remaining_seconds\":%" PRIu64 ",\"storage_fault\":%s,\"time_valid\":%s,\"uptime_ms\":%" PRId64 "}",device_id,boot_id,spool.volume,(unsigned)spool.pending,(unsigned)spool.capacity,spool.durable_ack,spool.dropped+staging_dropped,(unsigned)uxQueueMessagesWaiting(staging),write_failures,st.config.period_ms,(uint64_t)(spool.capacity-spool.pending)*st.config.period_ms/1000,spool.fault?"true":"false",st.time_valid?"true":"false",esp_timer_get_time()/1000);
 xSemaphoreGive(spool_mutex);
 if(len<=0||(size_t)len>=sizeof(body))return false;
 printf("SPOOL_STATUS %s\n",body);fflush(stdout);
 len=snprintf(modem.command,sizeof(modem.command),"AT+MQTTPUB=%u,\"%s\",1,0,0,%u,\"%s\"",modem.session,status_topic,(unsigned)strlen(body),body);
 return len>0&&(size_t)len<sizeof(modem.command)&&at(modem.command,"\"puback\"",15000,true);
}
static void modem_task(void *unused)
{
 (void)unused;int64_t last_success=0,last_status=-30000000;
 for(;;){
  modem_poll(0);
  portENTER_CRITICAL(&lock);int64_t pause=stats.pause_until_us;portEXIT_CRITICAL(&lock);
  if(esp_timer_get_time()<pause){
   if(modem.connected){snprintf(modem.command,sizeof(modem.command),"AT+MQTTDISC=%u",modem.session);(void)at(modem.command,NULL,4000,false);mark_mqtt(false);}
   vTaskDelay(pdMS_TO_TICKS(200));continue;
  }
  if(!modem.connected&&!connect_network()){ESP_LOGW(TAG,"NETWORK_RETRY persistent_samples_preserved=true");vTaskDelay(pdMS_TO_TICKS(3000));continue;}
  if(esp_timer_get_time()-last_status>=30000000){if(!publish_status()){mark_mqtt(false);continue;}last_status=esp_timer_get_time();}
  if(!modem.prepared_count){
   xSemaphoreTake(spool_mutex,portMAX_DELAY);size_t available=spool.pending;size_t count=sp_peek(&spool,modem.samples,BATCH_MAX);xSemaphoreGive(spool_mutex);
   if(!available||(available<8&&esp_timer_get_time()-last_success<2000000)){vTaskDelay(pdMS_TO_TICKS(50));continue;}
   modem.prepared_count=sw_payload(modem.payload,sizeof(modem.payload),modem.samples,count,device_id,spool.volume);
   if(!modem.prepared_count){ESP_LOGE(TAG,"SPOOL_ENCODING_FAILED no_removal=true");vTaskDelay(pdMS_TO_TICKS(1000));continue;}
   unsigned char digest[32];char hash[65];ESP_ERROR_CHECK(mbedtls_sha256((unsigned char*)modem.payload,strlen(modem.payload),digest,0)==0?ESP_OK:ESP_FAIL);
   for(unsigned i=0;i<32;++i)snprintf(hash+i*2,3,"%02x",digest[i]);
   snprintf(modem.expected_ack,sizeof(modem.expected_ack),"v1,%016" PRIx64 ",%" PRIu64 ",%" PRIu64 ",%s",spool.volume,modem.samples[0].key,modem.samples[modem.prepared_count-1].key,hash);
   modem.app_acked=false;modem.attempts=0;
   printf("BATCH_PREPARED {\"first_seq\":%" PRIu64 ",\"count\":%u,\"bytes\":%u,\"first_key\":%" PRIu64 "}\n",modem.samples[0].record.seq,(unsigned)modem.prepared_count,(unsigned)strlen(modem.payload),modem.samples[0].key);fflush(stdout);
  }
  int len=snprintf(modem.command,sizeof(modem.command),"AT+MQTTPUB=%u,\"%s\",1,0,%u,%u,\"%s\"",modem.session,topic,modem.attempts?1:0,(unsigned)strlen(modem.payload),modem.payload);++modem.attempts;
  int64_t started=esp_timer_get_time();bool broker_ok=len>0&&(size_t)len<sizeof(modem.command)&&at(modem.command,"\"puback\"",20000,true);
  int64_t deadline=esp_timer_get_time()+10000000;
  while(!modem.app_acked&&broker_ok&&esp_timer_get_time()<deadline)modem_poll(20);
  if(!modem.app_acked){portENTER_CRITICAL(&lock);++stats.publish_failures;portEXIT_CRITICAL(&lock);mark_mqtt(false);ESP_LOGW(TAG,"APP_ACK_MISSING records_retained=true attempt=%u",modem.attempts);vTaskDelay(pdMS_TO_TICKS(1000));continue;}
  uint64_t first=modem.samples[0].record.seq,last=modem.samples[modem.prepared_count-1].record.seq;
  xSemaphoreTake(spool_mutex,portMAX_DELAY);bool committed=sp_ack(&spool,modem.samples[0].key,modem.samples[modem.prepared_count-1].key,modem.prepared_count);xSemaphoreGive(spool_mutex);
  if(!committed){ESP_LOGE(TAG,"SPOOL_ACK_COMMIT_REJECTED no_erase=true");vTaskDelay(pdMS_TO_TICKS(1000));continue;}
  portENTER_CRITICAL(&lock);++stats.batches;stats.last_acked=last;portEXIT_CRITICAL(&lock);
  char source_boot[33];sp_boot_string(source_boot,spool.volume,modem.samples[0].boot);
  printf("BATCH_ACKED {\"boot_id\":\"%s\",\"first_seq\":%" PRIu64 ",\"last_seq\":%" PRIu64 ",\"count\":%u,\"application_durable\":true,\"publish_us\":%" PRId64 "}\n",source_boot,first,last,(unsigned)modem.prepared_count,esp_timer_get_time()-started);fflush(stdout);
  modem.prepared_count=0;modem.app_acked=false;last_success=esp_timer_get_time();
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
 boot_number=((uint64_t)esp_random()<<32)|esp_random();if(!boot_number)boot_number=1;
 snprintf(topic,sizeof(topic),"meterlink/standalone/%s/telemetry",device_id);
 snprintf(client_id,sizeof(client_id),"ml-meter-v3-%s",device_id);
 snprintf(ack_topic,sizeof(ack_topic),"meterlink/standalone/%s/ack",device_id);
 snprintf(status_topic,sizeof(status_topic),"meterlink/standalone/%s/status",device_id);
 assert(meter645_address_parse("001303000002",meter_address));
 spool_partition=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,0x41,"ml_spool");
 spool_mutex=xSemaphoreCreateMutex();staging=xQueueCreate(32,sizeof(cb_sample_t));assert(spool_mutex&&staging);
 uint64_t volume=((uint64_t)esp_random()<<32)|esp_random();
 if(!spool_partition||spool_partition->address!=0x300000||spool_partition->size!=0x800000||
    !sp_mount(&spool,(sp_io_t){(void*)spool_partition,flash_read,flash_write,flash_erase,spool_partition?spool_partition->size:0},volume?volume:1,SP_CAPACITY)){
  ESP_LOGE(TAG,"SPOOL_MOUNT_FAILED existing_flash_preserved=true manual_recovery_required=true");for(;;)vTaskDelay(pdMS_TO_TICKS(1000));
 }
 sp_boot_string(boot_id,spool.volume,boot_number);
 settings=xQueueCreate(4,sizeof(sample_config_t));assert(settings);
 initialize_uart(SENSOR_UART,17,18,115200,2048,&sensor_events);
 initialize_uart(MODEM_UART,12,11,115200,8192,NULL);
 ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0,2048,0,0,NULL,0));
 ESP_ERROR_CHECK(xTaskCreate(storage_task,"flash_spool",6144,NULL,4,NULL)==pdPASS?ESP_OK:ESP_ERR_NO_MEM);
 ESP_ERROR_CHECK(xTaskCreate(sampler_task,"meter_sampler",8192,NULL,5,NULL)==pdPASS?ESP_OK:ESP_ERR_NO_MEM);
 ESP_ERROR_CHECK(xTaskCreate(modem_task,"cellular_publisher",8192,NULL,4,NULL)==pdPASS?ESP_OK:ESP_ERR_NO_MEM);
 ESP_LOGI(TAG,"METER_AUTONOMOUS_READY device=%s boot=%s meter=001303000002 topic=%s",device_id,boot_id,topic);
 char line[160];size_t used=0;bool overflow=false;int64_t next_status=0;
 for(;;) {
  if(esp_timer_get_time()>=next_status){status();next_status=esp_timer_get_time()+5000000;}
  uint8_t ch;if(uart_read_bytes(UART_NUM_0,&ch,1,pdMS_TO_TICKS(100))!=1)continue;
  if(ch=='\r'||ch=='\n') {
   line[used]=0;int seconds,end=0;unsigned period,gap,mask;
   if(!overflow&&!strcmp(line,"STATUS"))status();
   else if(!overflow&&!strcmp(line,"TEST_REBOOT")){puts("TEST_REBOOT_REQUESTED");fflush(stdout);vTaskDelay(pdMS_TO_TICKS(100));esp_restart();}
   else if(!overflow&&sscanf(line,"SAMPLE_CFG %u %u %u %n",&period,&gap,&mask,&end)==3&&!line[end]&&period<=60000&&gap<=2000&&mask>=1&&mask<=3) {
    sample_config_t c={period,gap,mask};if(xQueueSend(settings,&c,pdMS_TO_TICKS(100))!=pdTRUE)puts("SAMPLE_CONFIG_QUEUE_FULL");
   } else if(!overflow&&!strcmp(line,"NET_RESUME")){portENTER_CRITICAL(&lock);stats.pause_until_us=0;portEXIT_CRITICAL(&lock);puts("NETWORK_TEST_RESUME_REQUESTED");}
   else if(!overflow&&sscanf(line,"NET_PAUSE %d %n",&seconds,&end)==1&&!line[end]&&seconds>=1&&seconds<=600){portENTER_CRITICAL(&lock);stats.pause_until_us=esp_timer_get_time()+(int64_t)seconds*1000000;portEXIT_CRITICAL(&lock);printf("NETWORK_TEST_PAUSE_REQUESTED seconds=%d\n",seconds);}
   else if(used)puts("CONSOLE_ERROR commands=STATUS,SAMPLE_CFG_period_gap_mask,NET_PAUSE_seconds,NET_RESUME");
   fflush(stdout);used=0;overflow=false;
  } else if(ch>=32&&ch<=126){if(used<sizeof(line)-1)line[used++]=ch;else overflow=true;}
 }
}
