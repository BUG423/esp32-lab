/* Fault injection against the actual storage backend, not a copied retry
 * model. The doubles model handles, init state, pending/committed values and
 * length-in/out semantics. They do not model physical flash or power loss. */
#include "ml_port.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_partition.h"
#include "freertos/task.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { INIT_DEFAULT, DEINIT_DEFAULT, INIT_PART, DEINIT_PART, OPEN,
               GET_U32, SET_U32, GET_BLOB, SET_BLOB, COMMIT, CLOSE, API_COUNT } api_t;
typedef struct {
    api_t api;
    unsigned call; /* zero means persistent failure */
    esp_err_t error;
    size_t failed_length;
} fault_t;
static struct {
    unsigned calls[API_COUNT], total, delays, erase_calls, scenarios;
    unsigned before_recoveries;
    bool default_ready, ready, live, has_u32, has_blob, staged_u32, staged_blob;
    nvs_handle_t handle;
    nvs_open_mode_t mode;
    uint32_t value, pending_value;
    unsigned char blob[64], pending_blob[64];
    size_t blob_size, pending_size, read_capacity[8];
    fault_t faults[4];
    unsigned fault_count;
} bench;

static esp_err_t step(api_t api)
{
    /* Fail fast if a retry regression becomes unbounded. */
    assert(++bench.total < 128);
    unsigned call=++bench.calls[api];
    for (unsigned i=0; i<bench.fault_count; ++i) {
        const fault_t *fault=&bench.faults[i];
        if (fault->api==api && (!fault->call || fault->call==call)) return fault->error;
    }
    return ESP_OK;
}
static void inject(api_t api, unsigned call, esp_err_t error)
{
    assert(bench.fault_count<4);
    bench.faults[bench.fault_count++]=(fault_t){api,call,error,0};
}
static void begin(void)
{
    unsigned scenarios=bench.scenarios+1;
    memset(&bench,0,sizeof(bench));
    bench.scenarios=scenarios;
    bench.default_ready=bench.ready=true;
    bench.before_recoveries=ml_port_nvs_recovery_count();
}
static void finish(unsigned expected_recoveries)
{
    assert(!bench.live && !bench.erase_calls);
    assert(ml_port_nvs_recovery_count()-bench.before_recoveries==expected_recoveries);
    assert(bench.delays==expected_recoveries);
}
static void label_ok(const char *label) { assert(!strcmp(label,"eh_nvs")); }
static void handle_ok(nvs_handle_t handle)
{ assert(bench.ready && bench.live && handle==bench.handle); }

void ml_test_log(const char *tag,const char *format,...)
{ (void)tag; (void)format; }
const char *esp_err_to_name(esp_err_t error) { (void)error; return "injected-test-status"; }
void vTaskDelay(TickType_t ticks) { assert(ticks==75); ++bench.delays; }
esp_err_t nvs_flash_erase(void) { ++bench.erase_calls; abort(); }
esp_err_t nvs_flash_erase_partition(const char *label)
{ (void)label; ++bench.erase_calls; abort(); }
esp_err_t nvs_flash_init(void)
{ esp_err_t e=step(INIT_DEFAULT); bench.default_ready=e==ESP_OK; return e; }
esp_err_t nvs_flash_deinit(void)
{
    esp_err_t e=step(DEINIT_DEFAULT);
    if (e==ESP_OK || e==ESP_ERR_NVS_NOT_INITIALIZED) bench.default_ready=false;
    return e;
}
esp_err_t nvs_flash_init_partition(const char *label)
{
    label_ok(label); assert(!bench.live);
    esp_err_t e=step(INIT_PART); bench.ready=e==ESP_OK; return e;
}
esp_err_t nvs_flash_deinit_partition(const char *label)
{
    label_ok(label); assert(!bench.live); /* Every successful open must close first. */
    esp_err_t e=step(DEINIT_PART);
    if (e==ESP_OK || e==ESP_ERR_NVS_NOT_INITIALIZED) bench.ready=false;
    return e;
}
esp_err_t nvs_open_from_partition(const char *label,const char *space,
                                nvs_open_mode_t mode,nvs_handle_t *out)
{
    label_ok(label); assert(!strcmp(space,"eh_port") && out && !bench.live);
    esp_err_t e=step(OPEN);
    if (e!=ESP_OK) return e;
    if (!bench.ready) return ESP_ERR_NVS_NOT_INITIALIZED;
    bench.live=true; bench.mode=mode; *out=++bench.handle; return ESP_OK;
}
void nvs_close(nvs_handle_t handle)
{
    handle_ok(handle); (void)step(CLOSE);
    bench.live=false; bench.staged_blob=bench.staged_u32=false;
}
esp_err_t nvs_get_u32(nvs_handle_t handle,const char *key,uint32_t *out)
{
    handle_ok(handle); assert(key && out);
    esp_err_t e=step(GET_U32); if (e!=ESP_OK) return e;
    if (!bench.has_u32) return ESP_ERR_NVS_NOT_FOUND;
    *out=bench.value; return ESP_OK;
}
esp_err_t nvs_set_u32(nvs_handle_t handle,const char *key,uint32_t value)
{
    handle_ok(handle); assert(key && bench.mode==NVS_READWRITE);
    esp_err_t e=step(SET_U32); if (e!=ESP_OK) return e;
    bench.pending_value=value; bench.staged_u32=true; return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t handle,const char *key,void *out,size_t *size)
{
    handle_ok(handle); assert(key && size);
    unsigned attempt=bench.calls[GET_BLOB]; assert(attempt<8);
    bench.read_capacity[attempt]=*size;
    esp_err_t e=step(GET_BLOB);
    if (e!=ESP_OK) {
        for (unsigned i=0; i<bench.fault_count; ++i) {
            fault_t *f=&bench.faults[i];
            if (f->api==GET_BLOB && f->failed_length &&
                (!f->call || f->call==attempt+1)) *size=f->failed_length;
        }
        return e;
    }
    if (!bench.has_blob) return ESP_ERR_NVS_NOT_FOUND;
    size_t capacity=*size; *size=bench.blob_size;
    if (!out) return ESP_OK;
    if (capacity<bench.blob_size) return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(out,bench.blob,bench.blob_size); return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t handle,const char *key,const void *data,size_t size)
{
    handle_ok(handle); assert(key && data && size<=64 && bench.mode==NVS_READWRITE);
    esp_err_t e=step(SET_BLOB); if (e!=ESP_OK) return e;
    memcpy(bench.pending_blob,data,size); bench.pending_size=size;
    bench.staged_blob=true; return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t handle)
{
    handle_ok(handle); assert(bench.mode==NVS_READWRITE);
    esp_err_t e=step(COMMIT);
    /* Also exercise a lost-success outcome: retrying an explicit value must
     * be idempotent even when the previous attempt actually stored it. */
    if (e==ESP_OK || e==ESP_ERR_NVS_REMOVE_FAILED) {
        if (bench.staged_u32) { bench.value=bench.pending_value; bench.has_u32=true; }
        if (bench.staged_blob) {
            memcpy(bench.blob,bench.pending_blob,bench.pending_size);
            bench.blob_size=bench.pending_size; bench.has_blob=true;
        }
    }
    return e;
}
esp_err_t nvs_get_stats(const char *label,nvs_stats_t *stats)
{ label_ok(label); memset(stats,0,sizeof(*stats)); return ESP_OK; }
const esp_partition_t *esp_partition_find_first(int type,int subtype,const char *label)
{ (void)type; (void)subtype; label_ok(label); return NULL; }
esp_err_t esp_partition_read(const esp_partition_t *partition,size_t offset,void *out,size_t bytes)
{ (void)partition; (void)offset; (void)out; (void)bytes; abort(); }

static const unsigned char payload[]={0x53,0x33,0x00,0xff,0x17,0x18,0x7e,0x80};
static const api_t operations[]={GET_U32,SET_U32,GET_BLOB,SET_BLOB};
static const esp_err_t retryable[]={ESP_FAIL,ESP_ERR_NVS_INVALID_STATE,ESP_ERR_NVS_REMOVE_FAILED};
static ml_port_result_t run(api_t api)
{
    uint32_t value=0; unsigned char data[sizeof(payload)]; size_t size=sizeof(data);
    switch (api) {
    case GET_U32: return ml_port_counter_read("test_u32",&value);
    case SET_U32: return ml_port_counter_write("test_u32",42);
    case GET_BLOB: return ml_port_kv_read("test_blob",data,&size);
    case SET_BLOB: return ml_port_kv_write("test_blob",payload,sizeof(payload));
    default: abort();
    }
}
static void seed(void)
{
    bench.has_u32=bench.has_blob=true; bench.value=42;
    memcpy(bench.blob,payload,sizeof(payload)); bench.blob_size=sizeof(payload);
}
static void clean_roundtrip(void)
{
    begin();
    uint32_t value=99;
    assert(ml_port_counter_read("test_u32",&value)==ML_PORT_NOT_FOUND && value==99);
    assert(ml_port_counter_write("test_u32",42)==ML_PORT_OK);
    assert(ml_port_counter_read("test_u32",&value)==ML_PORT_OK && value==42);
    assert(ml_port_kv_write("test_blob",payload,sizeof(payload))==ML_PORT_OK);
    unsigned char data[sizeof(payload)]; size_t size=sizeof(data);
    assert(ml_port_kv_read("test_blob",data,&size)==ML_PORT_OK);
    assert(size==sizeof(payload) && !memcmp(data,payload,size));
    size=0;
    assert(ml_port_kv_read("test_blob",NULL,&size)==ML_PORT_OK && size==sizeof(payload));
    size=2;
    assert(ml_port_kv_read("test_blob",data,&size)==ML_PORT_IO && size==sizeof(payload));
    finish(0);
}
static void invalid_arguments(void)
{
    begin(); size_t size=1; uint32_t value=0;
    assert(ml_port_counter_read(NULL,&value)==ML_PORT_INVALID);
    assert(ml_port_counter_read("k",NULL)==ML_PORT_INVALID);
    assert(ml_port_counter_write(NULL,1)==ML_PORT_INVALID);
    assert(ml_port_kv_read(NULL,&value,&size)==ML_PORT_INVALID);
    assert(ml_port_kv_read("k",&value,NULL)==ML_PORT_INVALID);
    assert(ml_port_kv_write(NULL,&value,size)==ML_PORT_INVALID);
    assert(ml_port_kv_write("k",NULL,size)==ML_PORT_INVALID);
    assert(ml_port_kv_write("k",&value,0)==ML_PORT_INVALID);
    assert(bench.total==0); finish(0);
}
static void init_transient(void)
{
    for (unsigned i=0;i<3;++i) {
        begin(); inject(INIT_DEFAULT,1,retryable[i]); inject(INIT_PART,1,retryable[i]);
        assert(ml_port_init()==ML_PORT_OK);
        assert(bench.calls[INIT_DEFAULT]==2 && bench.calls[INIT_PART]==2);
        finish(2);
    }
}
static void init_terminal(void)
{
    const esp_err_t errors[]={ESP_ERR_NVS_NO_FREE_PAGES,ESP_ERR_NVS_NEW_VERSION_FOUND,ESP_ERR_NO_MEM};
    for (unsigned i=0;i<3;++i) for (unsigned part=0;part<2;++part) {
        begin(); inject(part?INIT_PART:INIT_DEFAULT,1,errors[i]);
        assert(ml_port_init()==(errors[i]==ESP_ERR_NO_MEM?ML_PORT_NO_MEMORY:ML_PORT_IO));
        assert(bench.calls[INIT_DEFAULT]==1 && bench.calls[INIT_PART]==part);
        finish(0);
    }
}
static void init_exhaustion(void)
{
    for (unsigned part=0;part<2;++part) {
        begin(); inject(part?INIT_PART:INIT_DEFAULT,0,ESP_FAIL);
        assert(ml_port_init()==ML_PORT_IO);
        assert(bench.calls[part?INIT_PART:INIT_DEFAULT]==3); finish(2);
    }
}
static void open_transient(void)
{
    for (unsigned i=0;i<4;++i) for (unsigned e=0;e<3;++e) {
        begin(); seed(); inject(OPEN,1,retryable[e]);
        assert(run(operations[i])==ML_PORT_OK);
        assert(bench.calls[OPEN]==2 && bench.calls[operations[i]]==1); finish(1);
    }
}
static void open_exhaustion(void)
{
    for (unsigned i=0;i<4;++i) {
        begin(); inject(OPEN,0,ESP_FAIL);
        assert(run(operations[i])==ML_PORT_IO);
        assert(bench.calls[OPEN]==3 && bench.calls[operations[i]]==0); finish(2);
    }
}
static void operation_transient(void)
{
    for (unsigned i=0;i<4;++i) for (unsigned e=0;e<3;++e) {
        begin(); seed(); inject(operations[i],1,retryable[e]);
        assert(run(operations[i])==ML_PORT_OK);
        assert(bench.calls[operations[i]]==2 && bench.calls[OPEN]==2 && bench.calls[CLOSE]==2);
        finish(1);
    }
}
static void operation_exhaustion(void)
{
    for (unsigned i=0;i<4;++i) {
        begin(); seed(); inject(operations[i],0,ESP_FAIL);
        assert(run(operations[i])==ML_PORT_IO);
        assert(bench.calls[operations[i]]==3 && bench.calls[CLOSE]==3); finish(2);
    }
}
static void commit_transient(void)
{
    const api_t writes[]={SET_U32,SET_BLOB};
    for (unsigned i=0;i<2;++i) for (unsigned e=0;e<3;++e) {
        begin(); inject(COMMIT,1,retryable[e]);
        assert(run(writes[i])==ML_PORT_OK);
        assert(bench.calls[COMMIT]==2 && bench.calls[writes[i]]==2);
        if (i==0) assert(bench.has_u32 && bench.value==42);
        else assert(bench.has_blob && !memcmp(bench.blob,payload,sizeof(payload)));
        finish(1);
    }
}
static void missing_and_terminal(void)
{
    for (unsigned i=0;i<4;++i) {
        begin(); inject(OPEN,1,ESP_ERR_NVS_NOT_FOUND);
        assert(run(operations[i])==ML_PORT_NOT_FOUND && bench.calls[OPEN]==1); finish(0);
        begin(); seed(); inject(operations[i],1,ESP_ERR_NVS_TYPE_MISMATCH);
        assert(run(operations[i])==ML_PORT_IO && bench.calls[OPEN]==1); finish(0);
    }
}
static void reinit_terminal(void)
{
    for (unsigned i=0;i<4;++i) {
        begin(); seed(); inject(operations[i],1,ESP_FAIL);
        inject(INIT_PART,1,ESP_ERR_NVS_NEW_VERSION_FOUND);
        assert(run(operations[i])==ML_PORT_IO);
        assert(bench.calls[OPEN]==1 && bench.calls[INIT_PART]==1); finish(1);
    }
}
static void reinit_exhaustion(void)
{
    for (unsigned i=0;i<4;++i) {
        begin(); seed(); inject(operations[i],1,ESP_FAIL); inject(INIT_PART,0,ESP_FAIL);
        assert(run(operations[i])==ML_PORT_IO);
        assert(bench.calls[OPEN]==1 && bench.calls[INIT_PART]==3); finish(3);
    }
}
static void deinit_terminal(void)
{
    for (unsigned i=0;i<4;++i) {
        begin(); seed(); inject(operations[i],1,ESP_FAIL); inject(DEINIT_PART,1,ESP_ERR_INVALID_ARG);
        assert(run(operations[i])==ML_PORT_IO);
        assert(bench.calls[OPEN]==1 && bench.calls[INIT_PART]==0); finish(0);
    }
}
static void init_deinit_terminal(void)
{
    for (unsigned part=0;part<2;++part) {
        begin(); inject(part?INIT_PART:INIT_DEFAULT,1,ESP_FAIL);
        inject(part?DEINIT_PART:DEINIT_DEFAULT,1,ESP_ERR_INVALID_ARG);
        assert(ml_port_init()==ML_PORT_IO);
        assert(bench.calls[part?INIT_PART:INIT_DEFAULT]==1); finish(0);
    }
}
static void blob_capacity_retry(void)
{
    begin(); seed(); inject(GET_BLOB,1,ESP_FAIL); bench.faults[0].failed_length=2;
    unsigned char data[sizeof(payload)+1]; memset(data,0xa5,sizeof(data));
    size_t size=sizeof(payload);
    assert(ml_port_kv_read("test_blob",data,&size)==ML_PORT_OK);
    assert(size==sizeof(payload) && !memcmp(data,payload,size) && data[size]==0xa5);
    assert(bench.read_capacity[0]==sizeof(payload) && bench.read_capacity[1]==sizeof(payload));
    finish(1);
}
static void shared_retry_budget(void)
{
    for (unsigned i=0;i<4;++i) {
        begin(); seed(); inject(OPEN,1,ESP_FAIL);
        inject(operations[i],1,ESP_ERR_NVS_INVALID_STATE);
        assert(run(operations[i])==ML_PORT_OK);
        assert(bench.calls[OPEN]==3 && bench.calls[operations[i]]==2); finish(2);
    }
}
static void slow_reinit_budget(void)
{
    begin(); seed(); inject(OPEN,1,ESP_FAIL); inject(OPEN,2,ESP_FAIL);
    inject(INIT_PART,1,ESP_FAIL); inject(INIT_PART,2,ESP_FAIL);
    assert(run(SET_U32)==ML_PORT_OK);
    assert(bench.calls[OPEN]==3 && bench.calls[INIT_PART]==4 && bench.calls[DEINIT_PART]==4);
    finish(4);
}
static void already_deinitialized(void)
{
    for (unsigned i=0;i<4;++i) {
        begin(); seed(); inject(operations[i],1,ESP_FAIL);
        inject(DEINIT_PART,1,ESP_ERR_NVS_NOT_INITIALIZED);
        assert(run(operations[i])==ML_PORT_OK && bench.calls[OPEN]==2); finish(1);
    }
}
int main(int argc,char **argv)
{
    const struct { const char *name; void (*run)(void); } cases[]={
        {"clean_roundtrip",clean_roundtrip},{"invalid_arguments",invalid_arguments},
        {"init_transient",init_transient},{"init_terminal",init_terminal},
        {"init_exhaustion",init_exhaustion},{"open_transient",open_transient},
        {"open_exhaustion",open_exhaustion},{"operation_transient",operation_transient},
        {"operation_exhaustion",operation_exhaustion},{"commit_transient",commit_transient},
        {"missing_and_terminal",missing_and_terminal},{"reinit_terminal",reinit_terminal},
        {"reinit_exhaustion",reinit_exhaustion},{"deinit_terminal",deinit_terminal},
        {"init_deinit_terminal",init_deinit_terminal},{"blob_capacity_retry",blob_capacity_retry},
        {"shared_retry_budget",shared_retry_budget},{"slow_reinit_budget",slow_reinit_budget},
        {"already_deinitialized",already_deinitialized}
    };
    unsigned groups=0;
    for (size_t i=0;i<sizeof(cases)/sizeof(cases[0]);++i) {
        if (argc>1 && strcmp(argv[1],cases[i].name)) continue;
        cases[i].run(); ++groups; printf("PASS %s\n",cases[i].name);
    }
    assert(groups);
    printf("NVS host fault checks passed: %u groups / %u scenarios (IDF doubles, not hardware or XTS)\n",
           groups,bench.scenarios);
    return 0;
}
