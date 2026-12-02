#ifndef EH_SELFTEST_H
#define EH_SELFTEST_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct {
    bool flash_16mb, psram_size_8mb, psram_write_read, monotonic_timer;
    bool nvs_commit_reopen, task_mutex, modbus_codec, dlt645_codec;
    bool iot_hal_contract;
    bool persisted_previous_run;
    uint32_t persistent_runs;
    size_t psram_tested_bytes;
    unsigned failures;
} eh_selftest_t;
void eh_selftest_run(eh_selftest_t *out);
#endif
