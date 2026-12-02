#ifndef ML_PORT_H
#define ML_PORT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* MeterLink-owned interfaces. These are not official PHM APIs. No ESP-IDF
 * headers appear here: protocol/application code can use a future real SDK
 * backend without changing its OS, storage or board assumptions. */
typedef enum { ML_PORT_OK, ML_PORT_NOT_FOUND, ML_PORT_INVALID,
               ML_PORT_NO_MEMORY, ML_PORT_IO, ML_PORT_UNSUPPORTED } ml_port_result_t;
typedef struct ml_port_mutex *ml_port_mutex_t;
typedef struct ml_port_task *ml_port_task_t;
typedef void (*ml_port_task_fn)(void *);
typedef struct {
    const char *backend;
    const char *sdk_version;
    uint32_t flash_bytes;
    size_t psram_bytes;
    unsigned silicon_revision;
    int reset_reason;
    bool official_phm_backend;
} ml_port_board_info_t;

ml_port_result_t ml_port_init(void);
/* Storage uses a single serialized owner. Recovery reinitializes eh_nvs, so
 * callers must not access that partition concurrently or hold raw NVS handles.
 * No explicit partition erase; SDK recovery may still discard damaged items.
 * Counter below counts reinitializations attempted since boot. */
unsigned ml_port_nvs_recovery_count(void);
ml_port_result_t ml_port_board_info(ml_port_board_info_t *out);
uint64_t ml_port_monotonic_us(void);
void ml_port_sleep_ms(uint32_t ms);
ml_port_result_t ml_port_mutex_create(ml_port_mutex_t *out);
bool ml_port_mutex_lock(ml_port_mutex_t mutex, uint32_t timeout_ms);
void ml_port_mutex_unlock(ml_port_mutex_t mutex);
void ml_port_mutex_destroy(ml_port_mutex_t mutex);
ml_port_result_t ml_port_task_start(ml_port_task_t *out, ml_port_task_fn fn, void *arg);
/* join consumes a completed handle on success; never call join/cancel from
 * different owners concurrently. cancel stops the worker before freeing it. */
bool ml_port_task_join(ml_port_task_t task, uint32_t timeout_ms);
void ml_port_task_cancel(ml_port_task_t task);
/* Explicitly typed counter operations; no blob-length special cases. */
ml_port_result_t ml_port_counter_read(const char *key, uint32_t *out);
ml_port_result_t ml_port_counter_write(const char *key, uint32_t value);
/* Diagnostic blob API with the same bounded retry policy as counters. It is
 * still not a validated storage path on the current board; hardware failures
 * remain separately reported. out=NULL queries length. Otherwise *size is
 * capacity on input and length on output; do not use buffer data on failure. */
ml_port_result_t ml_port_kv_read(const char *key, void *out, size_t *size);
ml_port_result_t ml_port_kv_write(const char *key, const void *data, size_t size);
void *ml_port_psram_alloc(size_t size);
void ml_port_memory_free(void *ptr);
#endif
