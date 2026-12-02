#pragma once
#include "FreeRTOS.h"
typedef struct FakeQueue *QueueHandle_t;
QueueHandle_t xQueueCreate(unsigned count, unsigned size);
void vQueueDelete(QueueHandle_t queue);
int xQueueSend(QueueHandle_t queue, const void *data, TickType_t timeout);
int xQueueReceive(QueueHandle_t queue, void *data, TickType_t timeout);
unsigned uxQueueMessagesWaiting(QueueHandle_t queue);
unsigned uxQueueSpacesAvailable(QueueHandle_t queue);
