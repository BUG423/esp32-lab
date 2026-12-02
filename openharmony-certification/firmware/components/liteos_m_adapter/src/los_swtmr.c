/* Copyright (c) 2026 OpenHarmony Certification Project. Apache-2.0. */
#include "los_swtmr.h"
#include "los_config.h"
#include "adapter_lock.h"
#include "freertos/timers.h"
typedef struct { TimerHandle_t timer; SWTMR_PROC_FUNC handler; UINT32 arg; unsigned callbacks; } Entry;
static Entry entries[LOSCFG_BASE_CORE_SWTMR_LIMIT];
static _Atomic(SemaphoreHandle_t) storage;
static void callback(TimerHandle_t timer)
{
    SemaphoreHandle_t lock = adapter_mutex(&storage);
    unsigned id = (uintptr_t)pvTimerGetTimerID(timer);
    SWTMR_PROC_FUNC handler = NULL;
    UINT32 arg = 0;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (id < LOSCFG_BASE_CORE_SWTMR_LIMIT && entries[id].timer == timer) {
        handler = entries[id].handler; arg = entries[id].arg; entries[id].callbacks++;
    }
    xSemaphoreGive(lock);
    if (handler) {
        handler(arg);
        xSemaphoreTake(lock, portMAX_DELAY);
        entries[id].callbacks--;
        xSemaphoreGive(lock);
    }
}
UINT32 LOS_SwtmrCreate(UINT32 interval, UINT8 mode, SWTMR_PROC_FUNC handler, UINT16 *id, UINT32 arg)
{
    if (!id) return LOS_ERRNO_SWTMR_PTR_NULL;
    /* Automatic deletion mode is unsupported. Explicit lifetime avoids lying
     * about deletion when the FreeRTOS daemon command queue is full. */
    if (!handler || !interval || (mode != LOS_SWTMR_MODE_PERIOD && mode != LOS_SWTMR_MODE_NO_SELFDELETE))
        return LOS_ERRNO_SWTMR_INVALID;
    SemaphoreHandle_t lock = adapter_mutex(&storage);
    if (!lock) return LOS_ERRNO_SWTMR_INVALID;
    xSemaphoreTake(lock, portMAX_DELAY);
    UINT32 result = LOS_ERRNO_SWTMR_INVALID;
    for (unsigned i = 1; i < LOSCFG_BASE_CORE_SWTMR_LIMIT; ++i) {
        if (entries[i].timer) continue;
        TimerHandle_t t = xTimerCreate("adapter", interval, mode == LOS_SWTMR_MODE_PERIOD,
                                      (void *)(uintptr_t)i, callback);
        if (t) { entries[i] = (Entry){t, handler, arg, 0}; *id = i; result = LOS_OK; }
        break;
    }
    xSemaphoreGive(lock);
    return result;
}
static UINT32 command(UINT16 id, unsigned operation)
{
    SemaphoreHandle_t lock = adapter_mutex(&storage);
    if (!lock || !id || id >= LOSCFG_BASE_CORE_SWTMR_LIMIT) return LOS_ERRNO_SWTMR_INVALID;
    xSemaphoreTake(lock, portMAX_DELAY);
    TimerHandle_t t = entries[id].timer;
    BaseType_t ok = pdFAIL;
    /* Never block on a timer command while holding a lock needed by daemon. */
    if (t) {
        if (operation == 0) ok = xTimerStart(t, 0);
        else if (operation == 1) ok = xTimerStop(t, 0);
        else if (!entries[id].callbacks) {
            ok = xTimerDelete(t, 0);
            if (ok == pdPASS) entries[id].timer = NULL;
        }
    }
    xSemaphoreGive(lock);
    return ok == pdPASS ? LOS_OK : LOS_ERRNO_SWTMR_INVALID;
}
UINT32 LOS_SwtmrStart(UINT16 id) { return command(id, 0); }
UINT32 LOS_SwtmrStop(UINT16 id) { return command(id, 1); }
UINT32 LOS_SwtmrDelete(UINT16 id) { return command(id, 2); }
