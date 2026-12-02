/* Diagnostic wrapper: preserves the write source and return code, then reads
 * the actual flash before the NVS layer can remove an invalid entry. */
#include "flash_trace.h"
#include "esp_partition.h"
#include "esp_flash.h"
#include "esp_attr.h"
#include "esp_memory_utils.h"
#include "esp_err.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uintptr_t source;
    size_t offset;
    bool internal;
    esp_err_t prior_read,written,read,tail_read;
    esp_err_t recheck_read[2],recheck_tail_read[2];
    uint8_t prior[32],before[32],after[32],actual[32],tail[4];
    uint8_t recheck[2][32],recheck_tail[2][4];
    unsigned rechecks;
} write_trace_t;
static write_trace_t s_records[32];
static unsigned s_count;
static bool s_enabled=true;
esp_err_t __real_esp_partition_write(const esp_partition_t *,size_t,const void *,size_t);
esp_err_t __wrap_esp_partition_write(const esp_partition_t *partition,size_t offset,const void *data,size_t size)
{
    write_trace_t *record=NULL;
    if (s_enabled && s_count<32 && partition && !strcmp(partition->label,"eh_nvs") &&
        data && size==32 && !memcmp((const uint8_t *)data+8,"runs",4)) {
        record=&s_records[s_count++];
        /* reset() reuses slots. Clear optional rechecks before a later success
         * can print a previous failure's bytes under the new write address. */
        *record=(write_trace_t){0};
        record->source=(uintptr_t)data; record->offset=partition->address+offset;
        record->internal=esp_ptr_internal(data); memcpy(record->before,data,32);
        record->prior_read=esp_partition_read(partition,offset,record->prior,32);
    }
    esp_err_t error=__real_esp_partition_write(partition,offset,data,size);
    if (record) {
        record->written=error; memcpy(record->after,data,32);
        record->read=esp_partition_read(partition,offset,record->actual,32);
        record->tail_read=esp_partition_read(partition,offset+28,record->tail,4);
        if (record->read!=ESP_OK || memcmp(record->before,record->actual,32)) {
            record->rechecks=2;
            for (unsigned i=0;i<2;i++) {
                record->recheck_read[i]=esp_partition_read(partition,offset,record->recheck[i],32);
                record->recheck_tail_read[i]=esp_partition_read(partition,offset+28,record->recheck_tail[i],4);
            }
        }
    }
    return error;
}
void eh_flash_trace_reset(void) { s_count=0; s_enabled=true; }
static void hex32(const uint8_t *source,char out[65])
{
    static const char digits[]="0123456789abcdef";
    for (unsigned i=0;i<32;i++) { out[i*2]=digits[source[i]>>4]; out[i*2+1]=digits[source[i]&15]; }
    out[64]=0;
}
void eh_flash_trace_dump(void)
{
    s_enabled=false;
    for (unsigned i=0;i<s_count;i++) {
        const write_trace_t *record=&s_records[i]; char prior[65],before[65],after[65],actual[65];
        hex32(record->prior,prior);
        hex32(record->before,before); hex32(record->after,after); hex32(record->actual,actual);
        printf("ML_FLASH_TRACE source=0x%lx internal=%d align4=%u offset=0x%x prior_read=%s write=%s read=%s source_changed=%d flash_matches=%d prior=%s before=%s after=%s actual=%s tail_read=%s tail=%02x%02x%02x%02x\n",
            (unsigned long)record->source,record->internal,(unsigned)(record->source&3),
            (unsigned)record->offset,esp_err_to_name(record->prior_read),esp_err_to_name(record->written),esp_err_to_name(record->read),
            memcmp(record->before,record->after,32)!=0,
            record->read==ESP_OK && !memcmp(record->before,record->actual,32),prior,before,after,actual,
            esp_err_to_name(record->tail_read),record->tail[0],record->tail[1],record->tail[2],record->tail[3]);
        for (unsigned j=0;j<record->rechecks;j++) {
            hex32(record->recheck[j],actual);
            printf("ML_FLASH_RECHECK offset=0x%x attempt=%u read=%s actual=%s tail_read=%s tail=%02x%02x%02x%02x\n",
                (unsigned)record->offset,j+2,esp_err_to_name(record->recheck_read[j]),actual,
                esp_err_to_name(record->recheck_tail_read[j]),record->recheck_tail[j][0],record->recheck_tail[j][1],
                record->recheck_tail[j][2],record->recheck_tail[j][3]);
        }
    }
    fflush(stdout);
}

/* Explicit diagnostic command only. Fresh slots in a separate partition,
 * never an NVS value or a previously programmed slot. No automatic erase. */
static DRAM_ATTR _Alignas(16) uint32_t s_probe_words[8]={
    0x11223344,0x55667788,0x99aabbcc,0xddeeff00,
    0x13579bdf,0x2468ace0,0x0badf00d,0xc001cafe
};
void eh_flash_probe_run(void)
{
    const esp_partition_t *partition=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
        ESP_PARTITION_SUBTYPE_ANY,"eh_scratch");
    if (!partition || partition->address!=0xf10000 || partition->size!=0x2000 || partition->encrypted) {
        puts("ML_FLASH_PROBE error=scratch_partition_metadata_mismatch"); return;
    }
    for (unsigned lane=0;lane<2;lane++) {
        uint8_t prior[32],actual[32]={0},tail[4]={0},frozen[32];
        size_t offset=lane*0x1000;
        esp_err_t prior_error=ESP_FAIL;
        for (;offset<(lane+1)*0x1000;offset+=64) {
            prior_error=esp_partition_read(partition,offset,prior,sizeof(prior));
            if (prior_error!=ESP_OK) break;
            bool empty=true;
            for (unsigned i=0;i<sizeof(prior);i++) if (prior[i]!=0xff) { empty=false; break; }
            if (empty) break;
        }
        if (prior_error!=ESP_OK || offset>=(lane+1)*0x1000) {
            printf("ML_FLASH_PROBE lane=%u error=no_verified_erased_slot\n",lane); continue;
        }
        memcpy(frozen,s_probe_words,sizeof(frozen));
        esp_err_t written=lane==0 ? esp_partition_write(partition,offset,s_probe_words,sizeof(s_probe_words)) :
            esp_flash_write(partition->flash_chip,s_probe_words,partition->address+offset,sizeof(s_probe_words));
        esp_err_t read=esp_partition_read(partition,offset,actual,sizeof(actual));
        esp_err_t tail_read=esp_partition_read(partition,offset+28,tail,sizeof(tail));
        char before_hex[65],actual_hex[65];
        hex32(frozen,before_hex); hex32(actual,actual_hex);
        printf("ML_FLASH_PROBE lane=%u api=%s offset=0x%x source=0x%lx internal=%d align16=%u prior_all_ff=1 write=%s read=%s source_changed=%d expected=%s actual=%s tail_read=%s tail=%02x%02x%02x%02x matches=%d\n",
            lane,lane==0?"esp_partition_write":"esp_flash_write",(unsigned)(partition->address+offset),
            (unsigned long)(uintptr_t)s_probe_words,esp_ptr_internal(s_probe_words),(unsigned)((uintptr_t)s_probe_words&15),
            esp_err_to_name(written),esp_err_to_name(read),memcmp(frozen,s_probe_words,sizeof(frozen))!=0,
            before_hex,actual_hex,esp_err_to_name(tail_read),
            tail[0],tail[1],tail[2],tail[3],written==ESP_OK && read==ESP_OK && tail_read==ESP_OK &&
            !memcmp(frozen,s_probe_words,sizeof(frozen)) && !memcmp(frozen,actual,sizeof(actual)) && !memcmp(frozen+28,tail,sizeof(tail)));
    }
    fflush(stdout);
}
