#include <stdlib.h>
#include <string.h>
#include "freertos/queue.h"
#include "freertos/semphr.h"
int64_t fake_time;
struct FakeQueue { unsigned size, capacity, count, head, tail; char bytes[]; };
struct FakeSem { unsigned maximum, count; bool recursive; };
QueueHandle_t xQueueCreate(unsigned count, unsigned size)
{
    QueueHandle_t q=calloc(1,sizeof(*q)+count*size);
    if(q) { q->size=size; q->capacity=count; }
    return q;
}
void vQueueDelete(QueueHandle_t q) { free(q); }
int xQueueSend(QueueHandle_t q,const void *data,TickType_t timeout)
{
    (void)timeout;
    if(q->count==q->capacity) return 0;
    memcpy(q->bytes+q->tail*q->size,data,q->size);
    q->tail=(q->tail+1)%q->capacity; q->count++; return 1;
}
int xQueueReceive(QueueHandle_t q,void *data,TickType_t timeout)
{
    (void)timeout;
    if(!q->count) return 0;
    memcpy(data,q->bytes+q->head*q->size,q->size);
    q->head=(q->head+1)%q->capacity; q->count--; return 1;
}
unsigned uxQueueMessagesWaiting(QueueHandle_t q) { return q->count; }
unsigned uxQueueSpacesAvailable(QueueHandle_t q) { return q->capacity-q->count; }
SemaphoreHandle_t xSemaphoreCreateCounting(unsigned maximum,unsigned count)
{
    SemaphoreHandle_t s=calloc(1,sizeof(*s));
    if(s) { s->maximum=maximum; s->count=count; }
    return s;
}
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return xSemaphoreCreateCounting(1,1); }
SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void)
{
    SemaphoreHandle_t s=xSemaphoreCreateMutex(); if(s) s->recursive=true; return s;
}
void vSemaphoreDelete(SemaphoreHandle_t s) { free(s); }
int xSemaphoreTake(SemaphoreHandle_t s,TickType_t timeout) { (void)timeout; if(!s->count) return 0; s->count--; return 1; }
int xSemaphoreGive(SemaphoreHandle_t s) { if(s->count==s->maximum) return 0; s->count++; return 1; }
int xSemaphoreTakeRecursive(SemaphoreHandle_t s,TickType_t timeout) { return xSemaphoreTake(s,timeout); }
int xSemaphoreGiveRecursive(SemaphoreHandle_t s) { return xSemaphoreGive(s); }
