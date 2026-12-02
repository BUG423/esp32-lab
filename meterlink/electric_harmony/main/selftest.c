#include "selftest.h"
#include "ml_port.h"
#include "ml_iot_hal.h"
#include "meter_protocol.h"
#include "esp_log.h"
#include <string.h>

typedef struct { ml_port_mutex_t mutex; unsigned count, errors; } contention_t;
static void counter_worker(void *arg)
{
    contention_t *state=arg;
    for (unsigned i=0;i<10000;i++) {
        if (!ml_port_mutex_lock(state->mutex,1000)) return;
        state->count++;
        ml_port_mutex_unlock(state->mutex);
        if ((i%256)==0) ml_port_sleep_ms(1);
    }
}
static bool task_test(void)
{
    contention_t state={0};
    ml_port_task_t a=NULL,b=NULL;
    if (ml_port_mutex_create(&state.mutex)!=ML_PORT_OK) return false;
    bool started=ml_port_task_start(&a,counter_worker,&state)==ML_PORT_OK &&
                 ml_port_task_start(&b,counter_worker,&state)==ML_PORT_OK;
    bool first=a && ml_port_task_join(a,4000);
    if (a && !first) ml_port_task_cancel(a);
    bool second=b && ml_port_task_join(b,4000);
    if (b && !second) ml_port_task_cancel(b);
    bool ok=started && first && second && state.count==20000;
    ml_port_mutex_destroy(state.mutex); return ok;
}
static uint32_t pattern(size_t i) { return (uint32_t)(i*2654435761u)^0xa55a13c7u; }
void eh_selftest_run(eh_selftest_t *out)
{
    memset(out,0,sizeof(*out));
    ml_port_board_info_t board={0};
    if (ml_port_board_info(&board)==ML_PORT_OK) {
        out->flash_16mb=board.flash_bytes==16u*1024u*1024u;
        out->psram_size_8mb=board.psram_bytes==8u*1024u*1024u;
    }
    const size_t bytes=256*1024;
    volatile uint32_t *ram=ml_port_psram_alloc(bytes);
    if (ram) {
        for (size_t i=0;i<bytes/sizeof(*ram);i++) ram[i]=pattern(i);
        bool ok=true;
        for (size_t i=0;i<bytes/sizeof(*ram);i++) if (ram[i]!=pattern(i)) {ok=false;break;}
        out->psram_tested_bytes=bytes; out->psram_write_read=ok;
        ml_port_memory_free((void *)ram);
    }
    uint64_t before=ml_port_monotonic_us(); ml_port_sleep_ms(25);
    uint64_t elapsed=ml_port_monotonic_us()-before;
    out->monotonic_timer=elapsed>=20000 && elapsed<1000000;

    uint32_t previous=0;
    ml_port_result_t read=ml_port_counter_read("runs_u32",&previous);
    out->persisted_previous_run=read==ML_PORT_OK && previous>0;
    if (read==ML_PORT_NOT_FOUND || read==ML_PORT_OK) {
        uint32_t next=previous+1,check=0;
        if (ml_port_counter_write("runs_u32",next)==ML_PORT_OK) {
            out->nvs_commit_reopen=ml_port_counter_read("runs_u32",&check)==ML_PORT_OK && check==next;
            out->persistent_runs=check;
            if (!out->nvs_commit_reopen)
                ESP_LOGE("eh_selftest","NVS u32 reopen mismatch previous=%lu next=%lu actual=%lu",
                    (unsigned long)previous,(unsigned long)next,(unsigned long)check);
        }
    }
    out->task_mutex=task_test();
    out->iot_hal_contract=ml_iot_hal_contract_selftest();
    uint8_t frame[64]; size_t n=0;
    const uint8_t mb[]={1,3,0,0,0,2,0xc4,0x0b};
    out->modbus_codec=meter_modbus_build_read_request(1,3,0,2,frame,sizeof(frame),&n) &&
        n==sizeof(mb) && !memcmp(frame,mb,n);
    const uint8_t address[]={1,2,3,4,5,6},di[]={0,0,1,0};
    const uint8_t dl[]={0x68,1,2,3,4,5,6,0x68,0x11,4,0x33,0x33,0x34,0x33,0xc7,0x16};
    out->dlt645_codec=meter_dlt645_build_read_request(address,METER_DLT645_VERSION_2007,
        di,frame,sizeof(frame),&n) && n==sizeof(dl) && !memcmp(frame,dl,n);
#define CHECK(field) if (!out->field) out->failures++;
    CHECK(flash_16mb); CHECK(psram_size_8mb); CHECK(psram_write_read); CHECK(monotonic_timer);
    CHECK(nvs_commit_reopen); CHECK(task_mutex); CHECK(modbus_codec); CHECK(dlt645_codec); CHECK(iot_hal_contract);
#undef CHECK
}
