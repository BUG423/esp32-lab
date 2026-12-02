/* Deterministic API doubles, not physical flash evidence. */
#include "flash_trace.h"
#include "esp_flash.h"
#include "esp_memory_utils.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned char memory[4096];
static bool fail_write;
static const esp_partition_t partition={.address=0xf00000,.size=sizeof(memory),.label="eh_nvs"};
esp_err_t __wrap_esp_partition_write(const esp_partition_t *,size_t,const void *,size_t);

const char *esp_err_to_name(esp_err_t error) { return error==ESP_OK?"ESP_OK":"ESP_FAIL"; }
bool esp_ptr_internal(const void *pointer) { return pointer!=NULL; }
const esp_partition_t *esp_partition_find_first(int type,int subtype,const char *label)
{ (void)type; (void)subtype; (void)label; return NULL; }
esp_err_t esp_partition_read(const esp_partition_t *p,size_t offset,void *out,size_t bytes)
{
    assert(p==&partition && offset+bytes<=sizeof(memory));
    memcpy(out,memory+offset,bytes); return ESP_OK;
}
esp_err_t __real_esp_partition_write(const esp_partition_t *p,size_t offset,const void *data,size_t bytes)
{
    assert(p==&partition && offset+bytes<=sizeof(memory));
    if (fail_write) return ESP_FAIL;
    memcpy(memory+offset,data,bytes); return ESP_OK;
}
esp_err_t esp_partition_write(const esp_partition_t *p,size_t offset,const void *data,size_t bytes)
{ return __real_esp_partition_write(p,offset,data,bytes); }
esp_err_t esp_flash_write(void *chip,const void *data,uint32_t address,size_t bytes)
{ (void)chip; (void)data; (void)address; (void)bytes; assert(false); return ESP_FAIL; }

int main(void)
{
    _Alignas(4) unsigned char source[32]={0};
    memcpy(source+8,"runs_u32",9);
    memset(memory,0xff,sizeof(memory));
    puts("SESSION failed");
    eh_flash_trace_reset(); fail_write=true;
    assert(__wrap_esp_partition_write(&partition,0,source,sizeof(source))==ESP_FAIL);
    eh_flash_trace_dump();

    puts("SESSION success_after_reset");
    eh_flash_trace_reset(); fail_write=false;
    assert(__wrap_esp_partition_write(&partition,64,source,sizeof(source))==ESP_OK);
    eh_flash_trace_dump();

    puts("SESSION failure_after_success");
    eh_flash_trace_reset(); fail_write=true;
    assert(__wrap_esp_partition_write(&partition,128,source,sizeof(source))==ESP_FAIL);
    eh_flash_trace_dump();
    return 0;
}
