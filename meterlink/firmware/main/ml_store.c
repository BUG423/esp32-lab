#include "meter_app.h"
#include "esp_mac.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "nvs.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(ml_record_t)<=METER_QUEUE_PAYLOAD,"record must fit the flash slot");
static meter_queue_t s_queue;
static nvs_handle_t s_nvs;
static uint64_t s_next,s_end;
static char s_device[32],s_stream[33];
static bool flash_read(void *ctx,size_t off,void *out,size_t n)
{ return esp_partition_read(ctx,off,out,n)==ESP_OK; }
static bool flash_write(void *ctx,size_t off,const void *in,size_t n)
{ return esp_partition_write(ctx,off,in,n)==ESP_OK; }
static bool flash_erase(void *ctx,size_t off,size_t n)
{ return esp_partition_erase_range(ctx,off,n)==ESP_OK; }

esp_err_t ml_store_init(void)
{
    const esp_partition_t *part=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,0x40,"storage");
    if(!part) return ESP_ERR_NOT_FOUND;
    meter_flash_t flash={.context=(void *)part,.size=part->size,.sector_size=4096,
        .read=flash_read,.write=flash_write,.erase=flash_erase};
    meter_queue_result_t result=meter_queue_open(&s_queue,&flash);
    if(result!=MQ_OK) return ESP_FAIL;
    esp_err_t e=nvs_open("meterlink",NVS_READWRITE,&s_nvs);
    if(e!=ESP_OK) return e;
    size_t len=sizeof(s_stream);
    e=nvs_get_str(s_nvs,"stream",s_stream,&len);
    if(e==ESP_ERR_NVS_NOT_FOUND) {
        if(s_queue.highest) return ESP_ERR_INVALID_STATE; /* Do not relabel existing data. */
        uint32_t random[4]; esp_fill_random(random,sizeof(random));
        snprintf(s_stream,sizeof(s_stream),"%08" PRIx32 "%08" PRIx32 "%08" PRIx32 "%08" PRIx32,
                 random[0],random[1],random[2],random[3]);
        e=nvs_set_str(s_nvs,"stream",s_stream);
        if(e==ESP_OK) e=nvs_set_u64(s_nvs,"seq_end",1);
        if(e==ESP_OK) e=nvs_commit(s_nvs);
    }
    if(e!=ESP_OK || strlen(s_stream)!=32) return ESP_ERR_INVALID_STATE;
    uint8_t mac[6];
    if((e=esp_read_mac(mac,ESP_MAC_WIFI_STA))!=ESP_OK) return e;
    snprintf(s_device,sizeof(s_device),"ml-%02x%02x%02x%02x%02x%02x",
             mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    e=nvs_get_u64(s_nvs,"seq_end",&s_end);
    if(e!=ESP_OK) return e; /* Missing lease on an existing stream must not reuse identities. */
    if(s_end<=s_queue.highest) return ESP_ERR_INVALID_STATE;
    s_next=s_end; /* Burn the previous lease on every boot; gaps are expected. */
    return ESP_OK;
}
esp_err_t ml_store_append(const ml_record_t *r)
{
    if(!r) return ESP_ERR_INVALID_ARG;
    if(s_next==s_end) {
        if(s_end>UINT64_MAX-64) return ESP_ERR_INVALID_STATE;
        esp_err_t e=nvs_set_u64(s_nvs,"seq_end",s_end+64);
        if(e==ESP_OK) e=nvs_commit(s_nvs);
        if(e!=ESP_OK) return e;
        s_end+=64;
    }
    meter_queue_result_t e=meter_queue_append(&s_queue,s_next++,r,sizeof(*r));
    if(e==MQ_FULL) return ESP_ERR_NO_MEM;
    return e==MQ_OK?ESP_OK:ESP_FAIL;
}
meter_queue_result_t ml_store_peek(uint64_t *seq,ml_record_t *r)
{
    size_t n=0;
    meter_queue_result_t e=meter_queue_peek(&s_queue,seq,r,sizeof(*r),&n);
    if(e==MQ_OK && (n!=sizeof(*r) || r->version!=1 || r->raw_len>250 ||
       !memchr(r->meter_id,0,sizeof(r->meter_id)) ||
       !memchr(r->profile_revision,0,sizeof(r->profile_revision)) ||
       !memchr(r->point_name,0,sizeof(r->point_name)) || !memchr(r->unit,0,sizeof(r->unit))))
        return MQ_CORRUPT;
    return e;
}
esp_err_t ml_store_ack(uint64_t seq)
{ return meter_queue_ack(&s_queue,seq)==MQ_OK?ESP_OK:ESP_FAIL; }
size_t ml_store_pending(void) { return s_queue.pending; }
const char *ml_device_id(void) { return s_device; }
const char *ml_stream_id(void) { return s_stream; }
