/* Copyright (c) 2026 OpenHarmony Certification Project. Apache-2.0.
 * Hardware adapter workbench on ESP-IDF/FreeRTOS; not an OpenHarmony image. */
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "hilog/log.h"
#include "los_kernel.h"
#include "samgr_lite.h"
#include "hdf_manager.h"
#include "gpio_if.h"
#include "uart_if.h"
#include "kvstore_env.h"

#define FIRMWARE_VERSION "0.2.0-adapter-workbench"
#define HILOG_MODULE "Workbench"
static bool kernel_ready, storage_ready, services_ready, drivers_ready;
static bool service_init(Service *service, Identity identity) { (void)service; (void)identity; return true; }
static const char *service_name(Service *service) { (void)service; return "Workbench"; }
static bool service_message(Service *service, Request *request) { (void)service; return request && request->msgId == 7; }
static Service workbench = {.GetName = service_name, .Initialize = service_init, .MessageHandle = service_message};
static IUnknown api;

typedef struct { unsigned passed, failed; } Checks;
static void check(Checks *checks, bool value) { if (value) checks->passed++; else checks->failed++; }
static bool report(const char *name, Checks checks)
{
    printf("[ADAPTER_RESULT] {\"subsystem\":\"%s\",\"passed\":%u,\"failed\":%u,\"status\":\"%s\",\"scope\":\"device_adapter_selfcheck\"}\n",
           name, checks.passed, checks.failed, checks.failed || !checks.passed ? "FAILED" : "PASSED");
    return checks.passed && !checks.failed;
}
static bool kernel_check(void)
{
    Checks checks = {0};
    check(&checks, kernel_ready);
    UINT32 id;
    TSK_INIT_PARAM_S invalid = {0};
    check(&checks, LOS_TaskCreate(&id, &invalid) != LOS_OK);
    if (LOS_MuxCreate(&id) == LOS_OK) {
        check(&checks, LOS_MuxPend(id, LOS_NO_WAIT) == LOS_OK);
        check(&checks, LOS_MuxDelete(id) != LOS_OK); /* Held objects cannot be deleted. */
        check(&checks, LOS_MuxPost(id) == LOS_OK);
        check(&checks, LOS_MuxDelete(id) == LOS_OK);
    } else check(&checks, false);
    check(&checks, LOS_BinarySemCreate(2, &id) != LOS_OK);
    if (LOS_SemCreate(1, &id) == LOS_OK) {
        check(&checks, LOS_SemPend(id, LOS_NO_WAIT) == LOS_OK);
        check(&checks, LOS_SemPend(id, LOS_NO_WAIT) != LOS_OK);
        check(&checks, LOS_SemPost(id) == LOS_OK);
        check(&checks, LOS_SemDelete(id) == LOS_OK);
    } else check(&checks, false);
    if (LOS_QueueCreate("probe", 2, &id, 0, 16) == LOS_OK) {
        const unsigned char sent[3] = {1, 2, 3};
        unsigned char received[16] = {0}; UINT32 length = sizeof(received);
        check(&checks, LOS_QueueWriteCopy(id, sent, sizeof(sent), LOS_NO_WAIT) == LOS_OK);
        check(&checks, LOS_QueueReadCopy(id, received, &length, LOS_NO_WAIT) == LOS_OK &&
                       length == sizeof(sent) && memcmp(sent, received, sizeof(sent)) == 0);
        check(&checks, LOS_QueueDelete(id) == LOS_OK);
        check(&checks, LOS_QueueDelete(id) != LOS_OK);
    } else check(&checks, false);
    void *memory = LOS_MemAlloc(NULL, 128);
    check(&checks, memory != NULL);
    if (memory) check(&checks, LOS_MemFree(NULL, memory) == LOS_OK);
    return report("kernel_lite", checks);
}
static bool service_check(void)
{
    Checks checks = {0};
    SamgrLite *samgr = SAMGR_GetInstance();
    check(&checks, services_ready && samgr);
    if (samgr) check(&checks, samgr->GetDefaultFeatureApi("Workbench") == &api);
    return report("samgr_lite", checks);
}
static bool driver_check(void)
{
    Checks checks = {0}; uint16_t direction;
    check(&checks, drivers_ready);
    check(&checks, GpioSetDir(2, GPIO_DIR_OUT) == HDF_SUCCESS);
    check(&checks, GpioGetDir(2, &direction) == HDF_SUCCESS && direction == GPIO_DIR_OUT);
    check(&checks, GpioWrite(2, GPIO_VAL_HIGH) == HDF_SUCCESS);
    check(&checks, GpioWrite(2, GPIO_VAL_LOW) == HDF_SUCCESS);
    DevHandle console = UartOpen(0); uint32_t baud;
    check(&checks, console && UartGetBaud(console, &baud) == HDF_SUCCESS && baud == 115200);
    /* Opening I2C/SPI without a peripheral is not a bus transfer test. */
    return report("hdf_drivers", checks);
}
static bool storage_check(void)
{
    Checks checks = {0};
    const char *key = "workbench.long_key_0123456789";
    const char *value = "adapter probe"; char buffer[32];
    check(&checks, storage_ready);
    check(&checks, UtilsSetValue(key, value) == EC_SUCCESS);
    check(&checks, UtilsGetValue(key, buffer, sizeof(buffer)) == (int)strlen(value) && strcmp(buffer, value) == 0);
    check(&checks, UtilsDeleteValue(key) == EC_SUCCESS);
    return report("littlefs_kvstore", checks); /* Historical command alias; backend is NVS. */
}
static void command(const char *line)
{
    if (strcmp(line, "AT+XTS=PING") == 0) puts("+XTS:PONG");
    else if (strcmp(line, "AT+XTS=VERSION") == 0) printf("+XTS:VERSION,%s\n", FIRMWARE_VERSION);
    else if (strcmp(line, "AT+XTS=STATUS") == 0)
        printf("+XTS:STATUS,ADAPTER_ONLY,KERNEL:%d,SAMGR:%d,HDF:%d,NVS:%d,HEAP:%lu\n",
               kernel_ready, services_ready, drivers_ready, storage_ready, (unsigned long)esp_get_free_heap_size());
    else if (strcmp(line, "AT+XTS=RUN,kernel_lite") == 0) kernel_check();
    else if (strcmp(line, "AT+XTS=RUN,samgr_lite") == 0) service_check();
    else if (strcmp(line, "AT+XTS=RUN,hdf_drivers") == 0) driver_check();
    else if (strcmp(line, "AT+XTS=RUN,littlefs_kvstore") == 0) storage_check();
    else if (strcmp(line, "AT+XTS=RUN,ALL") == 0) {
        bool kernel = kernel_check(), service = service_check(), driver = driver_check(), storage = storage_check();
        printf("[ADAPTER_SUITE_COMPLETE] {\"all_subsystems_passed\":%s,\"official_certification\":\"NOT_ASSESSED\"}\n",
               kernel && service && driver && storage ? "true" : "false");
    } else puts("+XTS:ERR,UNKNOWN_COMMAND");
}
static void agent(void *unused)
{
    (void)unused;
    char line[256]; size_t used = 0; bool overflow = false;
    puts("+XTS:READY,ADAPTER_WORKBENCH");
    for (;;) {
        unsigned char input[64];
        int count = uart_read_bytes(0, input, sizeof(input), pdMS_TO_TICKS(250));
        for (int i = 0; i < count; ++i) {
            unsigned char ch = input[i];
            if (ch == '\r' || ch == '\n') {
                if (overflow) puts("+XTS:ERR,LINE_TOO_LONG");
                else if (used) { line[used] = 0; command(line); }
                used = 0; overflow = false;
            } else if (ch < 32 || ch > 126) overflow = true;
            else if (used < sizeof(line) - 1 && !overflow) line[used++] = ch;
            else overflow = true;
        }
    }
}
void app_main(void)
{
    HiLogInit();
    printf("ESP32 hardware adapter workbench %s; CPU %d MHz; FreeRTOS %d priorities.\n",
           FIRMWARE_VERSION, CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, configMAX_PRIORITIES);
    puts("Local API subset. This firmware is not an OpenHarmony system or certification image.");
    kernel_ready = LOS_KernelInit() == LOS_OK;
    storage_ready = KVStoreInit() == EC_SUCCESS;
    SAMGR_Bootstrap();
    SamgrLite *samgr = SAMGR_GetInstance();
    services_ready = samgr && samgr->RegisterService(&workbench) && samgr->RegisterFeatureApi("Workbench", NULL, &api);
    drivers_ready = HdfDeviceManagerInit() == HDF_SUCCESS;
    if (!UartOpen(0)) { puts("Console RX initialization failed; command agent unavailable."); return; }
    if (xTaskCreate(agent, "adapter_agent", 6144, NULL, 5, NULL) != pdPASS)
        puts("Command agent allocation failed.");
}
