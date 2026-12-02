/* Local adapter infrastructure, Apache-2.0. Not an OpenHarmony ABI. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
typedef struct {
    void *handle;
    uint32_t generation;
    unsigned references, size, capacity;
} AdapterSlot;
typedef struct { portMUX_TYPE lock; AdapterSlot *slots; unsigned count; } AdapterRegistry;
#define ADAPTER_REGISTRY(name, limit) \
    static AdapterSlot name##_slots[limit]; \
    static AdapterRegistry name = {portMUX_INITIALIZER_UNLOCKED, name##_slots, limit}
static inline AdapterSlot *adapter_lookup(AdapterRegistry *r, uint32_t id)
{
    unsigned i = id & 255;
    if (!i || i >= r->count) return NULL;
    AdapterSlot *s = &r->slots[i];
    return s->handle && s->generation == (id >> 8) ? s : NULL;
}
static inline uint32_t adapter_install(AdapterRegistry *r, void *handle, unsigned size, unsigned capacity)
{
    uint32_t id = 0;
    portENTER_CRITICAL(&r->lock);
    for (unsigned i = 1; i < r->count; ++i) {
        AdapterSlot *s = &r->slots[i];
        if (!s->handle) {
            s->generation = s->generation % 0xffffff + 1;
            s->handle = handle; s->size = size; s->capacity = capacity; s->references = 0;
            id = (s->generation << 8) | i;
            break;
        }
    }
    portEXIT_CRITICAL(&r->lock);
    return id;
}
static inline AdapterSlot *adapter_acquire(AdapterRegistry *r, uint32_t id)
{
    if (xPortInIsrContext()) return NULL;
    portENTER_CRITICAL(&r->lock);
    AdapterSlot *s = adapter_lookup(r, id);
    if (s) s->references++;
    portEXIT_CRITICAL(&r->lock);
    return s;
}
static inline void adapter_release(AdapterRegistry *r, AdapterSlot *s, unsigned count)
{
    portENTER_CRITICAL(&r->lock);
    s->references -= count;
    portEXIT_CRITICAL(&r->lock);
}
static inline void *adapter_remove(AdapterRegistry *r, uint32_t id)
{
    if (xPortInIsrContext()) return NULL;
    void *handle = NULL;
    portENTER_CRITICAL(&r->lock);
    AdapterSlot *s = adapter_lookup(r, id);
    if (s && !s->references) { handle = s->handle; s->handle = NULL; }
    portEXIT_CRITICAL(&r->lock);
    return handle;
}
