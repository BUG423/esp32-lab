#include "hctest.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdbool.h>
typedef struct { const char *suite,*name; MlCaseBody run; MlFixture setup,teardown; } Entry;
static Entry s_cases[32];
static unsigned s_count,s_failures;
static bool s_overflow;
void ml_register_case(const char *suite,const char *name,MlCaseBody run,MlFixture setup,MlFixture teardown)
{
    if (s_count>=32) { s_overflow=true; return; }
    s_cases[s_count++]=(Entry){suite,name,run,setup,teardown};
}
unsigned ml_run_upstream_cases(void)
{
    s_failures=s_overflow?1:0;
    for (unsigned i=0;i<s_count;i++) {
        Entry *entry=&s_cases[i];
        bool complete=entry->setup()==TRUE;
        if (complete) { entry->run(); complete=entry->teardown()==TRUE; }
        if (!complete) ++s_failures;
        printf("OH_API_CASE {\"kind\":\"upstream_compile_overlay\",\"suite\":\"%s\",\"name\":\"%s\",\"completed\":%s,\"functional_assertions\":0}\n",
               entry->suite,entry->name,complete?"true":"false");
        fflush(stdout);
        (void)uart_wait_tx_done(UART_NUM_0,pdMS_TO_TICKS(1000));
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return s_count;
}
unsigned ml_upstream_failures(void) { return s_failures; }
