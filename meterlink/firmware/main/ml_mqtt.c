#include "meter_app.h"
#include "mqtt_client.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "sdkconfig.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG="meter_mqtt";
extern const char mqtt_ca_start[] asm("_binary_mqtt_ca_pem_start");
static EventGroupHandle_t s_events;
static QueueHandle_t s_acks;
static char s_ack_topic[128],s_telemetry[128];
static char s_rx[512];
static size_t s_received,s_total;
static int s_sub_id;
static portMUX_TYPE s_ack_lock=portMUX_INITIALIZER_UNLOCKED;
static uint64_t s_inflight;
static void expect_ack(uint64_t seq)
{
    taskENTER_CRITICAL(&s_ack_lock); s_inflight=seq; taskEXIT_CRITICAL(&s_ack_lock);
}
#define READY BIT0
#define DOWN BIT1

static bool parse_seq(const char *s,uint64_t *seq)
{
    if(!s || !*s || strlen(s)>20) return false;
    uint64_t n=0;
    for(;*s;s++) {
        if(*s<'0' || *s>'9' || n>(UINT64_MAX-(unsigned)(*s-'0'))/10) return false;
        n=n*10+(unsigned)(*s-'0');
    }
    if(!n) return false;
    *seq=n; return true;
}
static void handle_ack(void)
{
    cJSON *o=cJSON_ParseWithOpts(s_rx,NULL,true);
    if(!o) return;
    const cJSON *d=cJSON_GetObjectItemCaseSensitive(o,"device_id");
    const cJSON *s=cJSON_GetObjectItemCaseSensitive(o,"stream_id");
    const cJSON *n=cJSON_GetObjectItemCaseSensitive(o,"seq");
    const cJSON *status=cJSON_GetObjectItemCaseSensitive(o,"status");
    uint64_t seq;
    if(cJSON_IsString(d) && !strcmp(d->valuestring,ml_device_id()) &&
       cJSON_IsString(s) && !strcmp(s->valuestring,ml_stream_id()) &&
       cJSON_IsString(status) && !strcmp(status->valuestring,"stored") &&
       cJSON_IsString(n) && parse_seq(n->valuestring,&seq)) {
        taskENTER_CRITICAL(&s_ack_lock); bool expected=seq==s_inflight; taskEXIT_CRITICAL(&s_ack_lock);
        if(expected) (void)xQueueSend(s_acks,&seq,0);
    }
    cJSON_Delete(o);
}
static void mqtt_event(void *arg,esp_event_base_t base,int32_t id,void *event_data)
{
    (void)arg; (void)base;
    esp_mqtt_event_handle_t e=event_data;
    switch((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        xEventGroupClearBits(s_events,DOWN|READY);
        s_sub_id=esp_mqtt_client_subscribe(e->client,s_ack_topic,1);
        break;
    case MQTT_EVENT_SUBSCRIBED:
        if(e->msg_id==s_sub_id) xEventGroupSetBits(s_events,READY);
        break;
    case MQTT_EVENT_DISCONNECTED:
        xEventGroupClearBits(s_events,READY); xEventGroupSetBits(s_events,DOWN);
        s_received=s_total=0;
        break;
    case MQTT_EVENT_DATA:
        if(e->current_data_offset==0) {
            s_received=s_total=0;
            if(e->retain || e->topic_len!=(int)strlen(s_ack_topic) ||
               memcmp(e->topic,s_ack_topic,(size_t)e->topic_len) ||
               e->total_data_len<=0 || e->total_data_len>=(int)sizeof(s_rx)) break;
            s_total=(size_t)e->total_data_len;
        }
        if(!s_total || e->current_data_offset!=(int)s_received || e->data_len<0 ||
           (size_t)e->data_len>s_total-s_received) { s_total=0; break; }
        memcpy(s_rx+s_received,e->data,(size_t)e->data_len); s_received+=(size_t)e->data_len;
        if(s_received==s_total) { s_rx[s_received]=0; handle_ack(); s_total=0; }
        break;
    default: break;
    }
}
static char *record_json(uint64_t seq,const ml_record_t *r)
{
    cJSON *o=cJSON_CreateObject(); if(!o) return NULL;
    char seq_text[24],value_text[24],raw[501];
    snprintf(seq_text,sizeof(seq_text),"%" PRIu64,seq);
    snprintf(value_text,sizeof(value_text),"%" PRIu64,r->value);
    static const char digits[]="0123456789abcdef";
    for(size_t i=0;i<r->raw_len;i++) { raw[2*i]=digits[r->raw[i]>>4]; raw[2*i+1]=digits[r->raw[i]&15]; }
    raw[2*r->raw_len]=0;
    bool ok=cJSON_AddNumberToObject(o,"schema_version",1) &&
        cJSON_AddStringToObject(o,"device_id",ml_device_id()) &&
        cJSON_AddStringToObject(o,"stream_id",ml_stream_id()) &&
        cJSON_AddStringToObject(o,"seq",seq_text) &&
        cJSON_AddStringToObject(o,"meter_id",r->meter_id) &&
        cJSON_AddStringToObject(o,"profile_version",r->profile_revision) &&
        cJSON_AddStringToObject(o,"point",r->point_name) &&
        cJSON_AddStringToObject(o,"unit",r->unit) &&
        cJSON_AddNumberToObject(o,"scale",r->scale) &&
        cJSON_AddNumberToObject(o,"status",r->status) &&
        cJSON_AddNumberToObject(o,"exception",r->exception) &&
        cJSON_AddNumberToObject(o,"protocol",r->protocol) &&
        cJSON_AddStringToObject(o,"interface",r->infrared?"ir":"rs485") &&
        cJSON_AddStringToObject(o,"raw_hex",raw) &&
        cJSON_AddStringToObject(o,"time_quality",r->time_quality==2?"sntp":r->time_quality==1?"holdover":"invalid");
    ok=ok && (r->sampled_at?cJSON_AddNumberToObject(o,"sampled_at",(double)r->sampled_at):
                          cJSON_AddNullToObject(o,"sampled_at"));
    ok=ok && (r->value_valid?cJSON_AddStringToObject(o,"value_scaled",value_text):
                           cJSON_AddNullToObject(o,"value_scaled"));
    char *json=ok?cJSON_PrintUnformatted(o):NULL;
    cJSON_Delete(o); return json;
}
esp_err_t ml_upload_window(unsigned timeout_s)
{
    if(!ml_store_pending()) return ESP_OK;
    if(!strncmp(CONFIG_METERLINK_MQTT_URI,"mqtts://",8)) {
        uint8_t quality;
        if(!ml_time_now(&quality)) return ESP_ERR_INVALID_STATE;
    } else {
#if !CONFIG_METERLINK_LAB_PLAINTEXT
        return ESP_ERR_INVALID_ARG;
#endif
    }
    int64_t deadline=esp_timer_get_time()+(int64_t)timeout_s*1000000;
    snprintf(s_ack_topic,sizeof(s_ack_topic),"meterlink/v1/devices/%s/ack",ml_device_id());
    snprintf(s_telemetry,sizeof(s_telemetry),"meterlink/v1/devices/%s/telemetry",ml_device_id());
    s_events=xEventGroupCreate(); s_acks=xQueueCreate(8,sizeof(uint64_t));
    if(!s_events || !s_acks) {
        if(s_events) vEventGroupDelete(s_events);
        if(s_acks) vQueueDelete(s_acks);
        return ESP_ERR_NO_MEM;
    }
    s_received=s_total=0; s_sub_id=-1;
    esp_mqtt_client_config_t cfg={
        .broker.address.uri=CONFIG_METERLINK_MQTT_URI,
        .credentials.client_id=ml_device_id(),
        .credentials.username=CONFIG_METERLINK_MQTT_USERNAME,
        .credentials.authentication.password=CONFIG_METERLINK_MQTT_PASSWORD,
        .network.timeout_ms=10000,
        .network.disable_auto_reconnect=true,
        .session.keepalive=30,
        .buffer.size=1536,
    };
    if(mqtt_ca_start[0]) cfg.broker.verification.certificate=mqtt_ca_start;
    else cfg.broker.verification.crt_bundle_attach=esp_crt_bundle_attach;
    esp_mqtt_client_handle_t client=esp_mqtt_client_init(&cfg);
    esp_err_t result=ESP_FAIL;
    if(!client) goto cleanup;
    if(esp_mqtt_client_register_event(client,ESP_EVENT_ANY_ID,mqtt_event,NULL)!=ESP_OK ||
       esp_mqtt_client_start(client)!=ESP_OK) goto destroy;
    EventBits_t bits=xEventGroupWaitBits(s_events,READY|DOWN,pdFALSE,pdFALSE,
                                        pdMS_TO_TICKS(timeout_s>20?20000:timeout_s*1000));
    if(!(bits&READY)) goto destroy;
    for(unsigned count=0;count<CONFIG_METERLINK_UPLOAD_MAX_RECORDS;count++) {
        if(esp_timer_get_time()>=deadline || !(xEventGroupGetBits(s_events)&READY)) break;
        ml_record_t record; uint64_t seq;
        meter_queue_result_t q=ml_store_peek(&seq,&record);
        if(q==MQ_EMPTY) { result=ESP_OK; break; }
        if(q!=MQ_OK) { result=ESP_ERR_INVALID_CRC; break; }
        char *json=record_json(seq,&record);
        if(!json) { result=ESP_ERR_NO_MEM; break; }
        xQueueReset(s_acks); expect_ack(seq);
        int msg=esp_mqtt_client_enqueue(client,s_telemetry,json,0,1,0,true);
        cJSON_free(json);
        if(msg<0) break;
        bool acked=false;
        int64_t ack_deadline=esp_timer_get_time()+(int64_t)CONFIG_METERLINK_ACK_TIMEOUT_S*1000000;
        if(ack_deadline>deadline) ack_deadline=deadline;
        while(esp_timer_get_time()<ack_deadline) {
            uint64_t received;
            if(xQueueReceive(s_acks,&received,pdMS_TO_TICKS(100))==pdTRUE && received==seq) {
                if(ml_store_ack(seq)!=ESP_OK) { result=ESP_ERR_INVALID_CRC; goto destroy; }
                acked=true; break;
            }
            if(xEventGroupGetBits(s_events)&DOWN) break;
        }
        if(!acked) { result=ESP_ERR_TIMEOUT; break; }
        result=ESP_OK;
    }
destroy:
    expect_ack(0);
    /* Stop joins the MQTT event task before queues and event groups are freed. */
    (void)esp_mqtt_client_stop(client);
    (void)esp_mqtt_client_destroy(client);
cleanup:
    vQueueDelete(s_acks); vEventGroupDelete(s_events); s_acks=NULL; s_events=NULL;
    ESP_LOGI(TAG,"upload result=%s pending=%u",esp_err_to_name(result),(unsigned)ml_store_pending());
    return result;
}
