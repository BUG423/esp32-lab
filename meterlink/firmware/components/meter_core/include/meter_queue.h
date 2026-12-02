#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define METER_QUEUE_SLOT 512u
#define METER_QUEUE_PAYLOAD 480u
typedef struct {
    void *context;
    size_t size;
    size_t sector_size;
    bool (*read)(void *, size_t, void *, size_t);
    bool (*write)(void *, size_t, const void *, size_t);
    bool (*erase)(void *, size_t, size_t);
} meter_flash_t;
typedef enum { MQ_OK, MQ_EMPTY, MQ_FULL, MQ_IO, MQ_CORRUPT, MQ_INVALID } meter_queue_result_t;
typedef struct {
    meter_flash_t flash;
    uint64_t *sequences;
    uint8_t *states;
    size_t slots, cursor, pending;
    uint64_t highest;
} meter_queue_t;

meter_queue_result_t meter_queue_open(meter_queue_t *q, const meter_flash_t *flash);
void meter_queue_close(meter_queue_t *q);
meter_queue_result_t meter_queue_append(meter_queue_t *q, uint64_t seq,
                                       const void *payload, size_t len);
meter_queue_result_t meter_queue_peek(meter_queue_t *q, uint64_t *seq,
    void *payload, size_t cap, size_t *len);
/* Only a matching oldest in-flight record is acknowledged by the caller. */
meter_queue_result_t meter_queue_ack(meter_queue_t *q, uint64_t seq);
