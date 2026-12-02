/* Copyright (c) 2026 OpenHarmony Certification Project. Apache-2.0. */
#include "los_sem.h"
#include "los_config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "adapter_registry.h"
ADAPTER_REGISTRY(semaphores, LOSCFG_BASE_IPC_SEM_LIMIT);
static UINT32 create(UINT16 count, UINT32 *id, unsigned maximum)
{
    if (!id) return LOS_ERRNO_SEM_PTR_NULL;
    if (count > maximum || xPortInIsrContext()) return LOS_ERRNO_SEM_INVALID;
    SemaphoreHandle_t h = xSemaphoreCreateCounting(maximum, count);
    if (!h) return LOS_ERRNO_SEM_INVALID;
    *id = adapter_install(&semaphores, h, 0, maximum);
    if (!*id) vSemaphoreDelete(h);
    return *id ? LOS_OK : LOS_ERRNO_SEM_INVALID;
}
UINT32 LOS_SemCreate(UINT16 count, UINT32 *id) { return create(count, id, 65535); }
UINT32 LOS_BinarySemCreate(UINT16 count, UINT32 *id) { return create(count, id, 1); }
UINT32 LOS_SemDelete(UINT32 id)
{
    SemaphoreHandle_t h = adapter_remove(&semaphores, id);
    if (!h) return LOS_ERRNO_SEM_INVALID;
    vSemaphoreDelete(h);
    return LOS_OK;
}
UINT32 LOS_SemPend(UINT32 id, UINT32 timeout)
{
    AdapterSlot *s = adapter_acquire(&semaphores, id);
    if (!s) return LOS_ERRNO_SEM_INVALID;
    BaseType_t result = xSemaphoreTake(s->handle, timeout == LOS_WAIT_FOREVER ? portMAX_DELAY : timeout);
    adapter_release(&semaphores, s, 1);
    return result == pdTRUE ? LOS_OK : LOS_ERRNO_SEM_TIMEOUT;
}
UINT32 LOS_SemPost(UINT32 id)
{
    AdapterSlot *s = adapter_acquire(&semaphores, id);
    if (!s) return LOS_ERRNO_SEM_INVALID;
    BaseType_t result = xSemaphoreGive(s->handle);
    adapter_release(&semaphores, s, 1);
    return result == pdTRUE ? LOS_OK : LOS_ERRNO_SEM_INVALID;
}
