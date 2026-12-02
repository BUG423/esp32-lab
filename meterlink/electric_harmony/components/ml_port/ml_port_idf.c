#include "ml_port.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <stdlib.h>

struct ml_port_mutex { SemaphoreHandle_t native; };
struct ml_port_task {
    TaskHandle_t native;
    ml_port_task_fn fn;
    void *arg;
};

static ml_port_result_t convert(esp_err_t e)
{
    if (e == ESP_OK) return ML_PORT_OK;
    if (e == ESP_ERR_NO_MEM) return ML_PORT_NO_MEMORY;
    return ML_PORT_IO;
}
ml_port_result_t ml_port_board_info(ml_port_board_info_t *out)
{
    if (!out) return ML_PORT_INVALID;
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    *out = (ml_port_board_info_t){ .backend="esp_idf", .sdk_version=esp_get_idf_version(),
#ifdef CONFIG_SPIRAM
        .psram_bytes=esp_psram_is_initialized()?esp_psram_get_size():0,
#else
        .psram_bytes=0,
#endif
        .silicon_revision=chip.revision, .reset_reason=(int)esp_reset_reason(),
        .official_phm_backend=false };
    return convert(esp_flash_get_size(NULL, &out->flash_bytes));
}
uint64_t ml_port_monotonic_us(void) { return (uint64_t)esp_timer_get_time(); }
void ml_port_sleep_ms(uint32_t ms)
{
    if (!ms) { taskYIELD(); return; }
    /* vTaskDelay rounds at the tick boundary. Wait until a monotonic deadline
     * so a 25 ms self-test cannot finish early with IDF's 100 Hz tick. */
    const uint64_t deadline=ml_port_monotonic_us()+(uint64_t)ms*1000;
    for (;;) {
        const uint64_t now=ml_port_monotonic_us();
        if (now>=deadline) break;
        const uint32_t remaining_ms=(uint32_t)((deadline-now+999)/1000);
        TickType_t ticks=pdMS_TO_TICKS(remaining_ms);
        vTaskDelay(ticks?ticks:1);
    }
}
ml_port_result_t ml_port_mutex_create(ml_port_mutex_t *out)
{
    if (!out) return ML_PORT_INVALID;
    *out = calloc(1, sizeof(**out));
    if (!*out) return ML_PORT_NO_MEMORY;
    (*out)->native=xSemaphoreCreateMutex();
    if (!(*out)->native) { free(*out); *out=NULL; return ML_PORT_NO_MEMORY; }
    return ML_PORT_OK;
}
bool ml_port_mutex_lock(ml_port_mutex_t m, uint32_t timeout_ms)
{ return m && xSemaphoreTake(m->native,pdMS_TO_TICKS(timeout_ms))==pdTRUE; }
void ml_port_mutex_unlock(ml_port_mutex_t m) { if (m) xSemaphoreGive(m->native); }
void ml_port_mutex_destroy(ml_port_mutex_t m)
{ if (m) { vSemaphoreDelete(m->native); free(m); } }
static void task_entry(void *arg)
{
    ml_port_task_t task=arg;
    task->fn(task->arg);
    /* The private worker suspends only when complete. Join waits for this
     * actual state before deletion; no completion semaphore can be freed
     * while its giver is still executing on the other CPU. */
    vTaskSuspend(NULL);
}
ml_port_result_t ml_port_task_start(ml_port_task_t *out, ml_port_task_fn fn, void *arg)
{
    if (!out || !fn) return ML_PORT_INVALID;
    *out=calloc(1,sizeof(**out));
    if (!*out) return ML_PORT_NO_MEMORY;
    (*out)->fn=fn; (*out)->arg=arg;
    if (xTaskCreate(task_entry,"ml_port_worker",3072,*out,4,&(*out)->native)!=pdPASS) {
        free(*out); *out=NULL; return ML_PORT_NO_MEMORY;
    }
    return ML_PORT_OK;
}
void ml_port_task_cancel(ml_port_task_t t)
{ if (t) { vTaskDelete(t->native); free(t); } }
bool ml_port_task_join(ml_port_task_t t,uint32_t timeout_ms)
{
    if (!t) return false;
    const uint64_t deadline=ml_port_monotonic_us()+(uint64_t)timeout_ms*1000;
    for (;;) {
        if (eTaskGetState(t->native)==eSuspended) { ml_port_task_cancel(t); return true; }
        if (ml_port_monotonic_us()>=deadline) return false;
        vTaskDelay(1);
    }
}
void *ml_port_psram_alloc(size_t size)
{ return heap_caps_malloc(size,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT); }
void ml_port_memory_free(void *ptr) { heap_caps_free(ptr); }
