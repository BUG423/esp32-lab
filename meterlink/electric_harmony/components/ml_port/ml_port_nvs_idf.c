/* ESP-IDF storage backend, built unchanged by host fault-injection tests.
 * Owns eh_nvs. Call init and all storage operations from one serialized owner;
 * partition reinitialization invalidates any handles held outside this file. */
#include "ml_port.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <stdio.h>
#include <string.h>

/* Capture raw flash BEFORE get_blob can erase an inconsistent blob. Only the
 * first runs update per boot is observed; no unrelated NVS values are printed.
 * Printing happens after get_blob to avoid UART logging between write/read. */
typedef struct { unsigned address,state,child_state; uint8_t raw[32],child[4]; } raw_entry_t;
static raw_entry_t s_raw[2][16];
static unsigned s_raw_count[2];
static bool s_raw_captured,s_raw_printed;
static unsigned s_nvs_recovery_count;

#define ML_NVS_INIT_ATTEMPTS 3
#define ML_NVS_OPERATION_ATTEMPTS 3
#define ML_NVS_RETRY_DELAY_MS 75

static bool nvs_retryable(esp_err_t error)
{
    return error == ESP_FAIL || error == ESP_ERR_NVS_INVALID_STATE ||
           error == ESP_ERR_NVS_REMOVE_FAILED;
}

static void nvs_retry_delay(void)
{
    vTaskDelay(pdMS_TO_TICKS(ML_NVS_RETRY_DELAY_MS));
}

static esp_err_t deinit_for_retry(const char *label)
{
    esp_err_t error=label?nvs_flash_deinit_partition(label):nvs_flash_deinit();
    if (error==ESP_OK || error==ESP_ERR_NVS_NOT_INITIALIZED) return ESP_OK;
    ESP_LOGE("ml_port","%s deinit before retry failed=%s; stopping recovery",
             label?label:"default NVS",esp_err_to_name(error));
    return error;
}

static esp_err_t init_default_with_recovery(void)
{
    esp_err_t error = ESP_FAIL;
    for (unsigned attempt = 1; attempt <= ML_NVS_INIT_ATTEMPTS; ++attempt) {
        error = nvs_flash_init();
        if (error == ESP_OK) return ESP_OK;
        ESP_LOGW("ml_port", "default NVS init attempt=%u/%u error=%s; bounded retry without explicit erase",
                 attempt, ML_NVS_INIT_ATTEMPTS, esp_err_to_name(error));
        if (!nvs_retryable(error) || attempt == ML_NVS_INIT_ATTEMPTS) break;
        esp_err_t deinit_error=deinit_for_retry(NULL);
        if (deinit_error!=ESP_OK) return deinit_error;
        ++s_nvs_recovery_count;
        nvs_retry_delay();
    }
    return error;
}

static esp_err_t init_partition_with_recovery(const char *label)
{
    esp_err_t error = ESP_FAIL;
    for (unsigned attempt = 1; attempt <= ML_NVS_INIT_ATTEMPTS; ++attempt) {
        error = nvs_flash_init_partition(label);
        if (error == ESP_OK) return ESP_OK;
        ESP_LOGW("ml_port", "%s init attempt=%u/%u error=%s; bounded retry without explicit erase",
                 label, attempt, ML_NVS_INIT_ATTEMPTS, esp_err_to_name(error));
        if (!nvs_retryable(error) || attempt == ML_NVS_INIT_ATTEMPTS) break;
        esp_err_t deinit_error=deinit_for_retry(label);
        if (deinit_error!=ESP_OK) return deinit_error;
        ++s_nvs_recovery_count;
        nvs_retry_delay();
    }
    return error;
}

static esp_err_t reopen_partition_after_failure(const char *label)
{
    /* Never erase here. Deinitialization releases the in-memory NVS state;
     * the next init lets NVS inspect and recover any entry left by a failed
     * page program. This is deliberately bounded to avoid hiding a persistent
     * Flash fault. */
    esp_err_t deinit_error=deinit_for_retry(label);
    if (deinit_error!=ESP_OK) return deinit_error;
    ++s_nvs_recovery_count;
    nvs_retry_delay();
    return init_partition_with_recovery(label);
}

static void capture_runs(unsigned stage)
{
    const esp_partition_t *partition=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,ESP_PARTITION_SUBTYPE_DATA_NVS,"eh_nvs");
    if (!partition) return;
    uint8_t *page=heap_caps_malloc(4096,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    if (!page) return;
    for (unsigned offset=0;offset<partition->size;offset+=4096) {
        if (esp_partition_read(partition,offset,page,4096)!=ESP_OK) continue;
        for (unsigned entry=0;entry<126 && s_raw_count[stage]<16;entry++) {
            unsigned state=(page[32+entry/4]>>((entry%4)*2))&3;
            const uint8_t *raw=page+64+entry*32;
            if (state!=2 || memcmp(raw+8,"runs",5)) continue;
            raw_entry_t *copy=&s_raw[stage][s_raw_count[stage]++];
            copy->address=partition->address+offset+64+entry*32; copy->state=state;
            memcpy(copy->raw,raw,32);
            if (raw[2]>1 && entry<125) {
                memcpy(copy->child,raw+32,4);
                copy->child_state=(page[32+(entry+1)/4]>>(((entry+1)%4)*2))&3;
            }
        }
    }
    heap_caps_free(page);
}
static void print_runs_capture(void)
{
    if (!s_raw_captured || s_raw_printed) return;
    s_raw_printed=true;
    static const char hex[]="0123456789abcdef";
    for (unsigned stage=0;stage<2;stage++) {
        printf("ML_NVS_RAW stage=%s entries=%u\n",stage?"after_write":"before_write",s_raw_count[stage]);
        for (unsigned i=0;i<s_raw_count[stage];i++) {
            const raw_entry_t *row=&s_raw[stage][i]; char encoded[65];
            for (unsigned b=0;b<32;b++) { encoded[b*2]=hex[row->raw[b]>>4]; encoded[b*2+1]=hex[row->raw[b]&15]; }
            encoded[64]=0;
            printf("ML_NVS_RAW stage=%s offset=0x%x state=%u header=%s child_state=%u child=%02x%02x%02x%02x\n",
                stage?"after_write":"before_write",row->address,row->state,encoded,row->child_state,
                row->child[0],row->child[1],row->child[2],row->child[3]);
        }
    }
    fflush(stdout);
}

static ml_port_result_t convert(esp_err_t e)
{
    if (e == ESP_OK) return ML_PORT_OK;
    if (e == ESP_ERR_NVS_NOT_FOUND) return ML_PORT_NOT_FOUND;
    if (e == ESP_ERR_NO_MEM) return ML_PORT_NO_MEMORY;
    return ML_PORT_IO;
}
ml_port_result_t ml_port_init(void)
{
    /* Never silently erase a user's full NVS partition on an init failure. */
    esp_err_t result=init_default_with_recovery();
    if (result!=ESP_OK) return convert(result);
    result=init_partition_with_recovery("eh_nvs");
    if (result!=ESP_OK) return convert(result);
    nvs_stats_t stats={0};
    if (nvs_get_stats("eh_nvs",&stats)==ESP_OK)
        ESP_LOGI("ml_port","eh_nvs used=%u free=%u available=%u",
            (unsigned)stats.used_entries,(unsigned)stats.free_entries,(unsigned)stats.available_entries);
    return ML_PORT_OK;
}
unsigned ml_port_nvs_recovery_count(void) { return s_nvs_recovery_count; }
ml_port_result_t ml_port_counter_read(const char *key,uint32_t *out)
{
    if (!key || !out) return ML_PORT_INVALID;
    esp_err_t error=ESP_FAIL;
    for (unsigned attempt=1; attempt<=ML_NVS_OPERATION_ATTEMPTS; ++attempt) {
        nvs_handle_t handle=0;
        /* Opening shares the operation budget; no nested open-retry loop. */
        error=nvs_open_from_partition("eh_nvs","eh_port",NVS_READONLY,&handle);
        if (error==ESP_OK) {
            error=nvs_get_u32(handle,key,out);
            nvs_close(handle);
        }
        if (error==ESP_OK || error==ESP_ERR_NVS_NOT_FOUND || !nvs_retryable(error) ||
            attempt==ML_NVS_OPERATION_ATTEMPTS) break;
        ESP_LOGW("ml_port","NVS u32 read key=%s attempt=%u/%u error=%s; retrying",
                 key,attempt,ML_NVS_OPERATION_ATTEMPTS,esp_err_to_name(error));
        error=reopen_partition_after_failure("eh_nvs");
        if (error!=ESP_OK) break;
    }
    if (error!=ESP_OK && error!=ESP_ERR_NVS_NOT_FOUND)
        ESP_LOGE("ml_port","NVS u32 read key=%s error=%s",key,esp_err_to_name(error));
    return convert(error);
}
ml_port_result_t ml_port_counter_write(const char *key,uint32_t value)
{
    if (!key) return ML_PORT_INVALID;
    esp_err_t error=ESP_FAIL;
    for (unsigned attempt=1; attempt<=ML_NVS_OPERATION_ATTEMPTS; ++attempt) {
        nvs_handle_t handle=0;
        error=nvs_open_from_partition("eh_nvs","eh_port",NVS_READWRITE,&handle);
        if (error==ESP_OK) {
            error=nvs_set_u32(handle,key,value);
            if (error==ESP_OK) error=nvs_commit(handle);
            nvs_close(handle);
        }
        if (error==ESP_OK || !nvs_retryable(error) || attempt==ML_NVS_OPERATION_ATTEMPTS) break;
        ESP_LOGW("ml_port","NVS u32 write key=%s attempt=%u/%u error=%s; retrying",
                 key,attempt,ML_NVS_OPERATION_ATTEMPTS,esp_err_to_name(error));
        error=reopen_partition_after_failure("eh_nvs");
        if (error!=ESP_OK) break;
    }
    if (error!=ESP_OK) ESP_LOGE("ml_port","NVS u32 write key=%s error=%s",key,esp_err_to_name(error));
    return convert(error);
}
ml_port_result_t ml_port_kv_read(const char *key,void *out,size_t *size)
{
    if (!key || !size) return ML_PORT_INVALID;
    const size_t capacity=*size;
    esp_err_t e=ESP_FAIL;
    for (unsigned attempt=1; attempt<=ML_NVS_OPERATION_ATTEMPTS; ++attempt) {
        nvs_handle_t nvs=0;
        e=nvs_open_from_partition("eh_nvs","eh_port",NVS_READONLY,&nvs);
        if (e==ESP_OK) {
            /* IDF treats length as input capacity and output size, including
             * some error paths. Always retry with the caller's capacity. */
            *size=capacity;
            e=nvs_get_blob(nvs,key,out,size);
            nvs_close(nvs);
        }
        if (e==ESP_OK || e==ESP_ERR_NVS_NOT_FOUND || !nvs_retryable(e) ||
            attempt==ML_NVS_OPERATION_ATTEMPTS) break;
        ESP_LOGW("ml_port","NVS blob read key=%s attempt=%u/%u error=%s; retrying",
                 key,attempt,ML_NVS_OPERATION_ATTEMPTS,esp_err_to_name(e));
        e=reopen_partition_after_failure("eh_nvs");
        if (e!=ESP_OK) break;
    }
    if (!strcmp(key,"runs")) print_runs_capture();
    if (e!=ESP_OK && e!=ESP_ERR_NVS_NOT_FOUND)
        ESP_LOGE("ml_port","NVS read key=%s error=%s size=%u",key,esp_err_to_name(e),(unsigned)*size);
    return convert(e);
}
ml_port_result_t ml_port_kv_write(const char *key,const void *data,size_t size)
{
    if (!key || !data || !size) return ML_PORT_INVALID;
    esp_err_t e=ESP_FAIL;
    for (unsigned attempt=1; attempt<=ML_NVS_OPERATION_ATTEMPTS; ++attempt) {
        nvs_handle_t nvs=0;
        e=nvs_open_from_partition("eh_nvs","eh_port",NVS_READWRITE,&nvs);
        if (e==ESP_OK) {
            const bool observe=!s_raw_captured && !strcmp(key,"runs");
            if (observe) capture_runs(0);
            e=nvs_set_blob(nvs,key,data,size);
            if (e==ESP_OK) e=nvs_commit(nvs);
            if (observe) { capture_runs(1); s_raw_captured=true; }
            nvs_close(nvs);
        }
        if (e==ESP_OK || !nvs_retryable(e) || attempt==ML_NVS_OPERATION_ATTEMPTS) break;
        ESP_LOGW("ml_port","NVS blob write key=%s attempt=%u/%u error=%s; retrying",
                 key,attempt,ML_NVS_OPERATION_ATTEMPTS,esp_err_to_name(e));
        e=reopen_partition_after_failure("eh_nvs");
        if (e!=ESP_OK) break;
    }
    if (e!=ESP_OK) {
        nvs_stats_t stats={0}; (void)nvs_get_stats("eh_nvs",&stats);
        ESP_LOGE("ml_port","NVS write key=%s error=%s used=%u free=%u available=%u",
            key,esp_err_to_name(e),(unsigned)stats.used_entries,(unsigned)stats.free_entries,
            (unsigned)stats.available_entries);
    }
    return convert(e);
}
