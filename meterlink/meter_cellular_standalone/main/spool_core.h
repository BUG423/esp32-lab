#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define SP_SECTOR 4096u
#define SP_RECORD 64u
#define SP_SLOTS 63u
#define SP_META_SECTORS 32u
#define SP_MAX_SECTORS 2016u
#define SP_CAPACITY 104832u /* 1664 sectors; reserve physical spare space. */
typedef bool (*sp_read_fn)(void *,uint32_t,void *,size_t);
typedef bool (*sp_write_fn)(void *,uint32_t,const void *,size_t);
typedef bool (*sp_erase_fn)(void *,uint32_t,size_t);
typedef struct {void *ctx;sp_read_fn read;sp_write_fn write;sp_erase_fn erase;uint32_t size;} sp_io_t;
typedef struct {
 uint64_t seq;int64_t mono_us,utc_offset_us;
 uint32_t energy_raw,energy_age_us,voltage_age_us,cycle_us,clock_error_us;
 uint16_t voltage_raw,period_ms,gap_ms,mask;
} sp_record_t;
typedef struct {uint64_t generation,boot,valid;int64_t offset;uint32_t error;uint8_t occupied;} sp_sector_t;
typedef struct {
 sp_io_t io;sp_sector_t sectors[SP_MAX_SECTORS];
 uint64_t volume,meta_serial,durable_ack,ack,max_generation,dropped;
 uint32_t pending,capacity,data_sectors,erase_intent;int current,meta_sector,meta_slot;bool fault;
} sp_store_t;
typedef struct {uint64_t key,boot;sp_record_t record;} sp_item_t;
/* All calls require one external mutex. Format permitted only for all-FF media. */
bool sp_mount(sp_store_t *,sp_io_t,uint64_t new_volume,uint32_t capacity);
bool sp_anchor(sp_store_t *,uint64_t boot,int64_t offset,uint32_t error);
bool sp_append(sp_store_t *,uint64_t boot,const sp_record_t *);
size_t sp_peek(sp_store_t *,sp_item_t *,size_t);
bool sp_ack(sp_store_t *,uint64_t first,uint64_t last,size_t count);
bool sp_checkpoint(sp_store_t *);
void sp_boot_string(char out[33],uint64_t volume,uint64_t boot);
