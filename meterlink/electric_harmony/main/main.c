/* Engineering port baseline for future PHM integration. The running OS is
 * explicitly ESP-IDF/FreeRTOS; no official SDK, XTS or certification is implied. */
#include "ml_port.h"
#include "selftest.h"
#include "network.h"
#include "nvs_diagnostic.h"
#include "flash_trace.h"
#include "flash_chip_trace.h"
#include "cJSON.h"
#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char *TAG="eh_port";
static eh_selftest_t s_test;
static char s_device[32],s_boot[12];
static uint32_t s_seq;
static unsigned s_boot_failures;
static bool s_trace_installed;

static void report(const char *trigger)
{
    ml_port_board_info_t board={0};
    (void)ml_port_board_info(&board);
    const esp_app_desc_t *app=esp_app_get_description();
    cJSON *root=cJSON_CreateObject();
    if (!root) return;
    cJSON_AddStringToObject(root,"schema","meterlink.bench.v1");
    cJSON_AddStringToObject(root,"source","runtime_status");
    cJSON_AddBoolToObject(root,"meter_reading_valid",false);
    cJSON_AddBoolToObject(root,"sensor_reading_valid",false);
    cJSON_AddStringToObject(root,"device_id",s_device);
    cJSON_AddStringToObject(root,"boot_id",s_boot);
    cJSON_AddNumberToObject(root,"seq",++s_seq);
    cJSON_AddNumberToObject(root,"uptime_ms",ml_port_monotonic_us()/1000);
    cJSON_AddStringToObject(root,"trigger",trigger);
    cJSON_AddStringToObject(root,"backend",board.backend?board.backend:"unknown");
    cJSON_AddBoolToObject(root,"official_phm_backend",board.official_phm_backend);
    cJSON_AddStringToObject(root,"phm_status","official_sdk_not_integrated");
    cJSON_AddStringToObject(root,"iot_hal_headers","OpenHarmony-v3.2-Release");
    cJSON_AddStringToObject(root,"iot_hal_backend","esp_idf_uart_gpio");
    cJSON_AddStringToObject(root,"nvs_partition","eh_nvs");
    cJSON_AddStringToObject(root,"nvs_component",EH_NVS_COMPONENT_VERSION);
    cJSON_AddStringToObject(root,"flash_program_path",EH_USE_USER_PAGE_PROGRAM && s_trace_installed?
        "user_cmd02_diagnostic":"stock_dedicated_pp");
    cJSON_AddBoolToObject(root,"flash_program_override_requested",EH_USE_USER_PAGE_PROGRAM!=0);
    cJSON_AddBoolToObject(root,"diagnostic_flash_program_override",EH_USE_USER_PAGE_PROGRAM && s_trace_installed);
    cJSON_AddStringToObject(root,"nvs_test_type","u32");
    cJSON_AddNumberToObject(root,"nvs_recovery_count",ml_port_nvs_recovery_count());
    cJSON_AddBoolToObject(root,"generic_blob_storage_verified",false);
    cJSON_AddStringToObject(root,"generic_blob_status","known_failure_under_investigation");
    cJSON_AddStringToObject(root,"idf_version",board.sdk_version?board.sdk_version:"unknown");
    cJSON_AddStringToObject(root,"app_version",app->version);
    cJSON_AddNumberToObject(root,"boot_selftest_failures",s_boot_failures);
    cJSON_AddNumberToObject(root,"flash_bytes",board.flash_bytes);
    cJSON_AddNumberToObject(root,"psram_bytes",board.psram_bytes);
    cJSON_AddNumberToObject(root,"reset_reason",board.reset_reason);
    cJSON_AddNumberToObject(root,"free_heap_bytes",heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddBoolToObject(root,"mqtt_connected",eh_network_ready());
    cJSON_AddNumberToObject(root,"wifi_rssi_dbm",eh_network_rssi());
    cJSON *tests=cJSON_AddObjectToObject(root,"selftest");
#define FIELD(name) cJSON_AddBoolToObject(tests,#name,s_test.name)
    FIELD(flash_16mb); FIELD(psram_size_8mb); FIELD(psram_write_read); FIELD(monotonic_timer);
    FIELD(nvs_commit_reopen); FIELD(task_mutex); FIELD(modbus_codec); FIELD(dlt645_codec);
    FIELD(iot_hal_contract);
    FIELD(persisted_previous_run);
#undef FIELD
    cJSON_AddNumberToObject(tests,"persistent_runs",s_test.persistent_runs);
    cJSON_AddNumberToObject(tests,"psram_tested_bytes",s_test.psram_tested_bytes);
    cJSON_AddNumberToObject(tests,"failures",s_test.failures);
    cJSON *external=cJSON_AddObjectToObject(root,"external_devices");
    cJSON_AddStringToObject(external,"rs485","not_tested_on_this_board");
    cJSON_AddStringToObject(external,"infrared","not_tested_on_this_board");
    cJSON_AddStringToObject(external,"ml307r","not_attached_to_this_board");
    cJSON_AddStringToObject(external,"usb_vcp","not_enabled_in_port_baseline");
    char *json=cJSON_PrintUnformatted(root);
    if (json) {
        printf("ML_REPORT %s\n",json); fflush(stdout);
        int id=eh_network_publish(json);
        if (id>=0) ESP_LOGI(TAG,"MQTT enqueue id=%d",id);
        cJSON_free(json);
    }
    cJSON_Delete(root);
}
static void command(const char *line)
{
    if (!strcmp(line,"SELFTEST")) {
        eh_flash_trace_reset(); eh_flash_chip_trace_reset();
        eh_selftest_run(&s_test);
        eh_flash_trace_dump(); eh_flash_chip_trace_dump(); report("SELFTEST");
    }
    else if (!strcmp(line,"INFO") || !strcmp(line,"STATUS")) report(line);
    else if (!strcmp(line,"KVTEST")) eh_nvs_diagnostic();
    else if (!strcmp(line,"FLASHTEST")) eh_flash_probe_run();
    else if (!strcmp(line,"BLOBTEST")) {
        uint32_t previous=0,actual=0; size_t size=sizeof(previous);
        ml_port_result_t before=ml_port_kv_read("runs",&previous,&size),written=ML_PORT_IO,after=ML_PORT_IO;
        if (before==ML_PORT_OK || before==ML_PORT_NOT_FOUND) {
            uint32_t next=previous+1;
            written=ml_port_kv_write("runs",&next,sizeof(next)); size=sizeof(actual);
            if (written==ML_PORT_OK) after=ml_port_kv_read("runs",&actual,&size);
        }
        printf("ML_BLOB_DIAG previous_read=%d write=%d reopened_read=%d previous=%lu actual=%lu matches=%d\n",
            before,written,after,(unsigned long)previous,(unsigned long)actual,
            written==ML_PORT_OK && after==ML_PORT_OK && actual==previous+1);
    }
    else if (!strcmp(line,"COUNTERTEST")) {
        uint32_t initial=0,actual=0;
        ml_port_result_t read=ml_port_counter_read("stress_u32",&initial);
        unsigned completed=0;
        bool ok=read==ML_PORT_OK || read==ML_PORT_NOT_FOUND;
        for (unsigned step=1;ok && step<=1024;step++) {
            uint32_t expected=initial+step;
            ok=ml_port_counter_write("stress_u32",expected)==ML_PORT_OK &&
                ml_port_counter_read("stress_u32",&actual)==ML_PORT_OK && actual==expected;
            if (ok) completed++;
        }
        printf("ML_COUNTER_STRESS rounds=1024 completed=%u initial=%lu final=%lu ok=%d\n",
            completed,(unsigned long)initial,(unsigned long)actual,ok && completed==1024);
        fflush(stdout); report("COUNTERTEST");
    }
    else if (!strcmp(line,"HELP")) puts("ML_COMMANDS INFO STATUS SELFTEST KVTEST BLOBTEST COUNTERTEST FLASHTEST HELP");
    else if (*line) printf("ML_ERROR unknown_command=%s\n",line);
}
void app_main(void)
{
    ESP_LOGI(TAG,"MeterLink board port: ESP-IDF backend, official PHM not integrated");
    ml_port_result_t init=ml_port_init();
    if (init!=ML_PORT_OK) {
        ESP_LOGE(TAG,"NVS init failed (%d); stopped without explicit partition erase",init);
        return;
    }
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac,ESP_MAC_WIFI_STA));
    snprintf(s_device,sizeof(s_device),"ml-%02x%02x%02x%02x%02x%02x",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    snprintf(s_boot,sizeof(s_boot),"%08" PRIx32,esp_random());
    /* Install before Wi-Fi/concurrent writers. Preserve NVS as the first
     * diagnostic write; scratch remains an explicit later console command. */
    esp_err_t chip_trace=eh_flash_chip_trace_install();
    s_trace_installed=chip_trace==ESP_OK;
    eh_selftest_run(&s_test);
    s_boot_failures=s_test.failures;
    printf("ML_CHIP_TRACE_INSTALL result=%s\n",esp_err_to_name(chip_trace));
    eh_flash_trace_dump();
    eh_flash_chip_trace_dump();
    eh_network_start(s_device);
    report("boot");
    ESP_LOGI(TAG,"SELFTEST failures=%u persistent_runs=%" PRIu32,s_test.failures,s_test.persistent_runs);
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0,1024,0,0,NULL,0));
    char line[80]; size_t used=0; bool overflow=false;
    uint64_t next=ml_port_monotonic_us()+10000000;
    for (;;) {
        uint8_t byte;
        int got=uart_read_bytes(UART_NUM_0,&byte,1,100);
        if (got==1) {
            if (byte=='\r' || byte=='\n') {
                if (overflow) puts("ML_ERROR command_too_long");
                else { line[used]=0; command(line); }
                used=0; overflow=false;
            } else if (byte>=32 && byte<=126) {
                if (used<sizeof(line)-1) line[used++]=(char)byte; else overflow=true;
            }
        }
        uint64_t now=ml_port_monotonic_us();
        if (now>=next) { report("heartbeat"); next=now+10000000; }
    }
}
