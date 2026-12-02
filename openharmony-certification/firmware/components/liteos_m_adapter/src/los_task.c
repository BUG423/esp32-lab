/*
 * Copyright (c) 2026 OpenHarmony Certification Project
 * Licensed under the Apache License, Version 2.0 (the "License");
 */

#include "los_task.h"
#include "adapter_lock.h"
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

typedef struct {
    TaskHandle_t   xTask;
    TSK_ENTRY_FUNC pfnEntry;
    UINT32         uwArg;
    UINT16         usPrio;
    CHAR           name[16];
    BOOL           inUse;
} LosTaskEntry;

static LosTaskEntry s_taskTable[LOSCFG_BASE_CORE_TSK_LIMIT];
static _Atomic(SemaphoreHandle_t) s_taskTableMutex;
static bool InitTaskTableIfNeeded(void)
{
    return adapter_mutex(&s_taskTableMutex) != NULL;
}

static UBaseType_t LosPrioToFreeRTOS(UINT16 losPrio)
{
    if (losPrio > LOS_TASK_PRIORITY_LOWEST) {
        losPrio = LOS_TASK_PRIORITY_LOWEST;
    }
    UBaseType_t maxPrio = configMAX_PRIORITIES - 1;
    return maxPrio - (losPrio * maxPrio / LOS_TASK_PRIORITY_LOWEST);
}

static void LosTaskWrapper(void *pvParameters)
{
    uint32_t taskId = (uint32_t)(uintptr_t)pvParameters;
    TSK_ENTRY_FUNC entry = NULL;
    UINT32 arg = 0;

    if (s_taskTableMutex) {
        xSemaphoreTake(s_taskTableMutex, portMAX_DELAY);
        if (taskId < LOSCFG_BASE_CORE_TSK_LIMIT && s_taskTable[taskId].inUse) {
            entry = s_taskTable[taskId].pfnEntry;
            arg = s_taskTable[taskId].uwArg;
        }
        xSemaphoreGive(s_taskTableMutex);
    }

    if (entry != NULL) {
        entry((VOID *)(uintptr_t)arg);
    }

    /* Auto cleanup if task exits */
    LOS_TaskDelete(taskId);
    vTaskDelete(NULL);
}

UINT32 LOS_TaskCreate(UINT32 *puwTaskID, TSK_INIT_PARAM_S *pstInitParam)
{
    if (puwTaskID == NULL || pstInitParam == NULL) {
        return LOS_ERRNO_TSK_PTR_NULL;
    }
    if (pstInitParam->pfnTaskEntry == NULL) {
        return LOS_ERRNO_TSK_ENTRY_NULL;
    }
    if (pstInitParam->usTaskPrio > LOS_TASK_PRIORITY_LOWEST) {
        return LOS_ERRNO_TSK_PRIOR_ERROR;
    }

    if (!InitTaskTableIfNeeded()) return LOS_ERRNO_TSK_NOT_CREATED;

    xSemaphoreTake(s_taskTableMutex, portMAX_DELAY);
    uint32_t allocatedId = 0xFFFFFFFF;
    for (uint32_t i = 1; i < LOSCFG_BASE_CORE_TSK_LIMIT; i++) {
        if (!s_taskTable[i].inUse) {
            allocatedId = i;
            s_taskTable[i].inUse = TRUE;
            break;
        }
    }
    if (allocatedId == 0xFFFFFFFF) {
        xSemaphoreGive(s_taskTableMutex);
        return LOS_ERRNO_TSK_NOT_CREATED;
    }

    uint32_t stackSize = pstInitParam->uwStackSize;
    if (stackSize < LOSCFG_BASE_CORE_TSK_MIN_STACK_SIZE) {
        stackSize = LOSCFG_BASE_CORE_TSK_MIN_STACK_SIZE;
    }

    const char *name = pstInitParam->pcName ? pstInitParam->pcName : "los_task";
    strncpy(s_taskTable[allocatedId].name, name, sizeof(s_taskTable[allocatedId].name) - 1);
    s_taskTable[allocatedId].pfnEntry = pstInitParam->pfnTaskEntry;
    s_taskTable[allocatedId].uwArg = pstInitParam->uwArg;
    s_taskTable[allocatedId].usPrio = pstInitParam->usTaskPrio;

    UBaseType_t frPrio = LosPrioToFreeRTOS(pstInitParam->usTaskPrio);
    BaseType_t ret = xTaskCreate(
        LosTaskWrapper,
        name,
        stackSize,
        (void *)(uintptr_t)allocatedId,
        frPrio,
        &s_taskTable[allocatedId].xTask
    );

    if (ret != pdPASS) {
        s_taskTable[allocatedId].inUse = FALSE;
        xSemaphoreGive(s_taskTableMutex);
        return LOS_ERRNO_TSK_NOT_CREATED;
    }

    *puwTaskID = allocatedId;
    xSemaphoreGive(s_taskTableMutex);
    return LOS_OK;
}

UINT32 LOS_TaskDelete(UINT32 id)
{
    if (!InitTaskTableIfNeeded() || !id || id >= LOSCFG_BASE_CORE_TSK_LIMIT) return LOS_ERRNO_TSK_NOT_CREATED;
    xSemaphoreTake(s_taskTableMutex, portMAX_DELAY);
    if (!s_taskTable[id].inUse) { xSemaphoreGive(s_taskTableMutex); return LOS_ERRNO_TSK_NOT_CREATED; }
    TaskHandle_t handle = s_taskTable[id].xTask;
    bool self = handle == xTaskGetCurrentTaskHandle();
    if (!self) vTaskDelete(handle);
    s_taskTable[id].inUse = FALSE;
    s_taskTable[id].xTask = NULL;
    xSemaphoreGive(s_taskTableMutex);
    if (self) vTaskDelete(NULL); /* Must never return to the caller. */
    return LOS_OK;
}
UINT32 LOS_TaskDelay(UINT32 ticks)
{
    if (xPortInIsrContext()) return LOS_ERRNO_TSK_NOT_CREATED;
    vTaskDelay(ticks);
    return LOS_OK;
}
static UINT32 control_task(UINT32 id, unsigned operation, UINT16 priority)
{
    if (!InitTaskTableIfNeeded() || !id || id >= LOSCFG_BASE_CORE_TSK_LIMIT) return LOS_ERRNO_TSK_NOT_CREATED;
    if (priority > LOS_TASK_PRIORITY_LOWEST) return LOS_ERRNO_TSK_PRIOR_ERROR;
    xSemaphoreTake(s_taskTableMutex, portMAX_DELAY);
    if (!s_taskTable[id].inUse) { xSemaphoreGive(s_taskTableMutex); return LOS_ERRNO_TSK_NOT_CREATED; }
    TaskHandle_t handle = s_taskTable[id].xTask;
    bool suspend_self = operation == 0 && handle == xTaskGetCurrentTaskHandle();
    if (operation == 0 && !suspend_self) vTaskSuspend(handle);
    else if (operation == 1) vTaskResume(handle);
    else if (operation == 2) {
        s_taskTable[id].usPrio = priority;
        vTaskPrioritySet(handle, LosPrioToFreeRTOS(priority));
    }
    xSemaphoreGive(s_taskTableMutex);
    if (suspend_self) vTaskSuspend(NULL);
    return LOS_OK;
}
UINT32 LOS_TaskSuspend(UINT32 id) { return control_task(id, 0, 0); }
UINT32 LOS_TaskResume(UINT32 id) { return control_task(id, 1, 0); }
UINT32 LOS_TaskPriSet(UINT32 id, UINT16 priority) { return control_task(id, 2, priority); }
UINT16 LOS_TaskPriGet(UINT32 id)
{
    if (!InitTaskTableIfNeeded() || !id || id >= LOSCFG_BASE_CORE_TSK_LIMIT) return LOS_TASK_PRIORITY_LOWEST;
    xSemaphoreTake(s_taskTableMutex, portMAX_DELAY);
    UINT16 priority = s_taskTable[id].inUse ? s_taskTable[id].usPrio : LOS_TASK_PRIORITY_LOWEST;
    xSemaphoreGive(s_taskTableMutex);
    return priority; /* Requested priority, not an exact scheduler priority. */
}
UINT32 LOS_CurTaskIDGet(VOID)
{
    if (!InitTaskTableIfNeeded()) return 0;
    xSemaphoreTake(s_taskTableMutex, portMAX_DELAY);
    TaskHandle_t current = xTaskGetCurrentTaskHandle();
    UINT32 id = 0;
    for (unsigned i = 1; i < LOSCFG_BASE_CORE_TSK_LIMIT; ++i)
        if (s_taskTable[i].inUse && s_taskTable[i].xTask == current) { id = i; break; }
    xSemaphoreGive(s_taskTableMutex);
    return id;
}

UINT32 LOS_MS2Tick(UINT32 millisec)
{
    return (UINT32)pdMS_TO_TICKS(millisec);
}

UINT32 LOS_Tick2MS(UINT32 ticks)
{
    return (UINT32)(ticks * portTICK_PERIOD_MS);
}
