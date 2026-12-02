#pragma once
#include "FreeRTOS.h"
typedef struct FakeSem *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateMutex(void);
SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void);
SemaphoreHandle_t xSemaphoreCreateCounting(unsigned maximum, unsigned count);
void vSemaphoreDelete(SemaphoreHandle_t sem);
int xSemaphoreTake(SemaphoreHandle_t sem, TickType_t timeout);
int xSemaphoreGive(SemaphoreHandle_t sem);
int xSemaphoreTakeRecursive(SemaphoreHandle_t sem, TickType_t timeout);
int xSemaphoreGiveRecursive(SemaphoreHandle_t sem);
