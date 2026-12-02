/* Runs upstream API-call overlay bodies on the real ESP-IDF HAL adapter.
 * This is deliberately not labelled native OpenHarmony or official XTS. */
#include "hctest.h"
#include "ml_iot_hal.h"
#include "iot_uart.h"
#include "iot_gpio.h"
#include "iot_errno.h"
#include "cJSON.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_psram.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static char s_mac[18],s_boot[12];
static unsigned s_local_total,s_local_failed,s_upstream_total;

static void check(const char *name,bool ok)
{
    ++s_local_total; if (!ok) ++s_local_failed;
    printf("OH_API_CASE {\"kind\":\"project_return_contract\",\"name\":\"%s\",\"completed\":true,\"passed\":%s}\n",name,ok?"true":"false");
    fflush(stdout);
    (void)uart_wait_tx_done(UART_NUM_0,pdMS_TO_TICKS(1000));
    vTaskDelay(pdMS_TO_TICKS(10));
}
static void contracts(void)
{
    IotUartAttribute attr={.baudRate=115200,.dataBits=IOT_UART_DATA_BIT_8,
        .stopBits=IOT_UART_STOP_BIT_1,.parity=IOT_UART_PARITY_NONE,
        .rxBlock=IOT_UART_BLOCK_STATE_NONE_BLOCK,.txBlock=IOT_UART_BLOCK_STATE_NONE_BLOCK};
    unsigned char byte=0;
    IotGpioDir direction=IOT_GPIO_DIR_IN;
    check("uart_invalid_init",IoTUartInit(UINT32_MAX,&attr)==IOT_FAILURE);
    check("uart_invalid_read",IoTUartRead(UINT32_MAX,&byte,1)==-1);
    check("uart_invalid_write",IoTUartWrite(UINT32_MAX,&byte,1)==-1);
    check("uart_invalid_flow",IoTUartSetFlowCtrl(UINT32_MAX,IOT_FLOW_CTRL_NONE)==IOT_FAILURE);
    check("uart_invalid_deinit",IoTUartDeinit(UINT32_MAX)==IOT_FAILURE);
    check("gpio_invalid_init",IoTGpioInit(UINT32_MAX)==IOT_FAILURE);
    check("gpio_invalid_direction",IoTGpioSetDir(UINT32_MAX,IOT_GPIO_DIR_OUT)==IOT_FAILURE);
    check("gpio_invalid_read_direction",IoTGpioGetDir(UINT32_MAX,&direction)==IOT_FAILURE);
    check("gpio_invalid_deinit",IoTGpioDeinit(UINT32_MAX)==IOT_FAILURE);
    check("project_console_protected",IoTUartInit(0,&attr)==IOT_FAILURE);
    check("project_usb_pins_protected",!ml_iot_hal_allow_gpio(19) && !ml_iot_hal_allow_gpio(20));
    check("project_memory_pins_protected",!ml_iot_hal_allow_gpio(26) && !ml_iot_hal_allow_gpio(35));
}
static void summary(void)
{
    uint32_t flash=0; esp_err_t result=esp_flash_get_size(NULL,&flash);
    cJSON *root=cJSON_CreateObject();
    if (!root) return;
    cJSON_AddStringToObject(root,"schema","meterlink.oh.api-preflight.v1");
    cJSON_AddStringToObject(root,"mac",s_mac);
    cJSON_AddStringToObject(root,"boot_id",s_boot);
    cJSON_AddStringToObject(root,"backend","esp_idf");
    cJSON_AddStringToObject(root,"framework","project_case_body_bridge");
    cJSON_AddStringToObject(root,"upstream_release","OpenHarmony-v4.0-Release");
    cJSON_AddStringToObject(root,"upstream_acts_commit","c77464766736dd01da3db368e503983c03032073");
    cJSON_AddBoolToObject(root,"official_xts_run",false);
    cJSON_AddBoolToObject(root,"official_phm_backend",false);
    cJSON_AddBoolToObject(root,"native_openharmony_runtime",false);
    cJSON_AddBoolToObject(root,"external_io_driven",false);
    cJSON_AddBoolToObject(root,"storage_writes_requested",false);
    cJSON_AddNumberToObject(root,"upstream_case_count",s_upstream_total);
    cJSON_AddNumberToObject(root,"upstream_functional_assertions",0);
    cJSON_AddNumberToObject(root,"upstream_execution_failures",ml_upstream_failures());
    cJSON_AddNumberToObject(root,"local_contract_count",s_local_total);
    cJSON_AddNumberToObject(root,"local_contract_failures",s_local_failed);
    cJSON_AddBoolToObject(root,"completed",s_upstream_total==16 && s_local_total==12);
    cJSON_AddNumberToObject(root,"flash_bytes",result==ESP_OK?flash:0);
    cJSON_AddNumberToObject(root,"psram_bytes",esp_psram_is_initialized()?esp_psram_get_size():0);
    cJSON_AddNumberToObject(root,"free_internal_heap",heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(root,"uptime_ms",esp_timer_get_time()/1000);
    char *text=cJSON_PrintUnformatted(root);
    if (text) { printf("OH_API_SUMMARY %s\n",text); fflush(stdout); cJSON_free(text); }
    cJSON_Delete(root);
}
void app_main(void)
{
    uint8_t mac[6]; ESP_ERROR_CHECK(esp_read_mac(mac,ESP_MAC_WIFI_STA));
    snprintf(s_mac,sizeof(s_mac),"%02x:%02x:%02x:%02x:%02x:%02x",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    snprintf(s_boot,sizeof(s_boot),"%08" PRIx32,esp_random());
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0,1024,4096,0,NULL,0));
    uart_vfs_dev_use_driver(UART_NUM_0);
    printf("OH_API_BOOT mac=%s boot_id=%s backend=esp_idf native_openharmony=false\n",s_mac,s_boot);
    s_upstream_total=ml_run_upstream_cases();
    contracts(); summary();
    char command[32];size_t used=0;bool overflow=false;
    for (;;) {
        unsigned char byte;
        if (uart_read_bytes(UART_NUM_0,&byte,1,pdMS_TO_TICKS(100))!=1) continue;
        if (byte=='\r') continue;
        if (byte=='\n') {
            command[used]=0;
            if (!overflow && !strcmp(command,"INFO")) summary();
            used=0;overflow=false;
        } else if (byte<32 || byte>126 || used>=sizeof(command)-1) overflow=true;
        else if (!overflow) command[used++]=(char)byte;
    }
}
