/* Local adapters, Apache-2.0. Task context only. */
#pragma once
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
/* Candidates are allocated outside a critical section. Publish exactly one. */
static inline SemaphoreHandle_t adapter_mutex(_Atomic(SemaphoreHandle_t) *storage)
{
    if (xPortInIsrContext()) return NULL;
    SemaphoreHandle_t handle = atomic_load(storage);
    if (handle) return handle;
    SemaphoreHandle_t candidate = xSemaphoreCreateMutex();
    if (!candidate) return NULL;
    if (!atomic_compare_exchange_strong(storage, &handle, candidate)) vSemaphoreDelete(candidate);
    else handle = candidate;
    return handle;
}
