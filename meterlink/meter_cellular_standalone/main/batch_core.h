#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t seq;
    int64_t captured_us;
    int64_t energy_us,voltage_us;
    uint32_t energy_raw,voltage_raw,cycle_us,period_ms,gap_ms;
    uint8_t mask;
} cb_sample_t;
typedef struct {
    cb_sample_t *data;
    size_t capacity,head,count;
    uint64_t dropped,committed;
} cb_fifo_t;
void cb_fifo_init(cb_fifo_t *fifo,cb_sample_t *storage,size_t capacity);
bool cb_fifo_push(cb_fifo_t *fifo,const cb_sample_t *sample);
size_t cb_fifo_peek(const cb_fifo_t *fifo,cb_sample_t *out,size_t maximum);
bool cb_fifo_commit(cb_fifo_t *fifo,uint64_t first,uint64_t last,size_t count);
bool cb_registered(const char *reply);
bool cb_puback(const char *reply,unsigned session,unsigned *packet_id);
bool cb_parse_clock(const char *text,int64_t *epoch_seconds,int *zone_quarters);
size_t cb_make_payload(char *out,size_t capacity,const cb_sample_t *samples,size_t count,
                       const char *device,const char *boot,int64_t utc_offset_us,
                       int64_t clock_error_us);
