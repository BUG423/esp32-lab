/* Copyright (c) 2026 OpenHarmony Certification Project. Apache-2.0. */
#include "los_queue.h"
#include "los_config.h"
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "adapter_registry.h"
ADAPTER_REGISTRY(queues, LOSCFG_BASE_IPC_QUEUE_LIMIT);
UINT32 LOS_QueueCreate(CHAR *name, UINT16 length, UINT32 *id, UINT32 flags, UINT16 size)
{
    (void)name;
    if (!id) return LOS_ERRNO_QUEUE_PTR_NULL;
    if (!length || !size || flags || xPortInIsrContext()) return LOS_ERRNO_QUEUE_INVALID;
    QueueHandle_t q = xQueueCreate(length, size + sizeof(UINT16));
    if (!q) return LOS_ERRNO_QUEUE_INVALID;
    *id = adapter_install(&queues, q, size, length);
    if (!*id) vQueueDelete(q);
    return *id ? LOS_OK : LOS_ERRNO_QUEUE_INVALID;
}
UINT32 LOS_QueueDelete(UINT32 id)
{
    QueueHandle_t q = adapter_remove(&queues, id);
    if (!q) return LOS_ERRNO_QUEUE_INVALID; /* Includes active waiters. */
    vQueueDelete(q);
    return LOS_OK;
}
UINT32 LOS_QueueWriteCopy(UINT32 id, const VOID *data, UINT32 size, UINT32 timeout)
{
    AdapterSlot *s = adapter_acquire(&queues, id);
    if (!s) return LOS_ERRNO_QUEUE_INVALID;
    UINT32 result = LOS_ERRNO_QUEUE_INVALID;
    if (data && size && size <= s->size) {
        /* Fixed-size FreeRTOS items must never read past a short caller buffer. */
        unsigned char *item = calloc(1, s->size + sizeof(UINT16));
        if (item) {
            UINT16 actual = size;
            memcpy(item, &actual, sizeof(actual));
            memcpy(item + sizeof(actual), data, actual);
            result = xQueueSend(s->handle, item, timeout == LOS_WAIT_FOREVER ? portMAX_DELAY : timeout)
                == pdTRUE ? LOS_OK : LOS_ERRNO_QUEUE_TIMEOUT;
            free(item);
        }
    }
    adapter_release(&queues, s, 1);
    return result;
}
UINT32 LOS_QueueReadCopy(UINT32 id, VOID *data, UINT32 *size, UINT32 timeout)
{
    AdapterSlot *s = adapter_acquire(&queues, id);
    if (!s) return LOS_ERRNO_QUEUE_INVALID;
    UINT32 result = LOS_ERRNO_QUEUE_INVALID;
    if (data && size && *size >= s->size) {
        unsigned char *item = malloc(s->size + sizeof(UINT16));
        if (item) {
            result = LOS_ERRNO_QUEUE_TIMEOUT;
            if (xQueueReceive(s->handle, item, timeout == LOS_WAIT_FOREVER ? portMAX_DELAY : timeout) == pdTRUE) {
                UINT16 actual;
                memcpy(&actual, item, sizeof(actual));
                memcpy(data, item + sizeof(actual), actual);
                *size = actual;
                result = LOS_OK;
            }
            free(item);
        }
    }
    adapter_release(&queues, s, 1);
    return result;
}
UINT32 LOS_QueueInfoGet(UINT32 id, QUEUE_INFO_S *info)
{
    if (!info) return LOS_ERRNO_QUEUE_PTR_NULL;
    AdapterSlot *s = adapter_acquire(&queues, id);
    if (!s) return LOS_ERRNO_QUEUE_INVALID;
    memset(info, 0, sizeof(*info));
    info->uwQueueID = id; info->usQueueLen = s->capacity; info->usQueueSize = s->size;
    info->usReadableCnt = uxQueueMessagesWaiting(s->handle);
    info->usWritableCnt = uxQueueSpacesAvailable(s->handle);
    adapter_release(&queues, s, 1);
    return LOS_OK;
}
