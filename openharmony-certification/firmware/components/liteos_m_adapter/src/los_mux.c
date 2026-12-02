/* Copyright (c) 2026 OpenHarmony Certification Project. Apache-2.0. */
#include "los_mux.h"
#include "los_config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "adapter_registry.h"
ADAPTER_REGISTRY(mutexes, LOSCFG_BASE_IPC_MUX_LIMIT);
UINT32 LOS_MuxCreate(UINT32 *id)
{
    if (!id) return LOS_ERRNO_MUX_PTR_NULL;
    if (xPortInIsrContext()) return LOS_ERRNO_MUX_INVALID;
    SemaphoreHandle_t h = xSemaphoreCreateRecursiveMutex();
    if (!h) return LOS_ERRNO_MUX_INVALID;
    *id = adapter_install(&mutexes, h, 0, 0);
    if (!*id) vSemaphoreDelete(h);
    return *id ? LOS_OK : LOS_ERRNO_MUX_INVALID;
}
UINT32 LOS_MuxDelete(UINT32 id)
{
    SemaphoreHandle_t h = adapter_remove(&mutexes, id);
    if (!h) return LOS_ERRNO_MUX_INVALID;
    vSemaphoreDelete(h);
    return LOS_OK;
}
UINT32 LOS_MuxPend(UINT32 id, UINT32 timeout)
{
    AdapterSlot *s = adapter_acquire(&mutexes, id);
    if (!s) return LOS_ERRNO_MUX_INVALID;
    if (xSemaphoreTakeRecursive(s->handle, timeout == LOS_WAIT_FOREVER ? portMAX_DELAY : timeout) == pdTRUE)
        return LOS_OK; /* Retain reference until its owning task posts. */
    adapter_release(&mutexes, s, 1);
    return LOS_ERRNO_MUX_TIMEOUT;
}
UINT32 LOS_MuxPost(UINT32 id)
{
    AdapterSlot *s = adapter_acquire(&mutexes, id);
    if (!s) return LOS_ERRNO_MUX_INVALID;
    BaseType_t result = xSemaphoreGiveRecursive(s->handle);
    adapter_release(&mutexes, s, result == pdTRUE ? 2 : 1);
    return result == pdTRUE ? LOS_OK : LOS_ERRNO_MUX_INVALID;
}
