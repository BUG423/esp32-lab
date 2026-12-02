/* Minimal board control. Business GPIO stay at SDK defaults except the explicit
 * GPIO19/20 UART profile when configured by the user.
 * NVSTEST writes only the dedicated bringup_nvs partition, on explicit command. */
#include "cJSON.h"
#include "driver/uart.h"
#include "driver/usb_serial_jtag.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_psram.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "uart485_test.h"
#include "network_probe.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static char s_mac[18],s_boot[12];
static uint32_t s_sequence;

static bool memory_test(unsigned caps,size_t bytes)
{
    volatile uint32_t *memory=heap_caps_malloc(bytes,caps);
    if (!memory) return false;
    for (size_t i=0;i<bytes/4;i++) memory[i]=(uint32_t)(i*2654435761u)^0xa55a13c7;
    bool ok=true;
    for (size_t i=0;i<bytes/4;i++)
        if (memory[i]!=((uint32_t)(i*2654435761u)^0xa55a13c7)) { ok=false; break; }
    heap_caps_free((void *)memory); return ok;
}

static cJSON *base_report(const char *command)
{
    esp_chip_info_t chip; esp_chip_info(&chip);
    uint32_t flash=0; esp_err_t error=esp_flash_get_size(NULL,&flash);
    cJSON *root=cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root,"schema","meterlink.bringup.v1");
    cJSON_AddStringToObject(root,"command",command);
    cJSON_AddStringToObject(root,"mac",s_mac);
    cJSON_AddStringToObject(root,"boot_id",s_boot);
    cJSON_AddNumberToObject(root,"seq",++s_sequence);
    cJSON_AddNumberToObject(root,"uptime_ms",esp_timer_get_time()/1000);
    cJSON_AddStringToObject(root,"app_version",esp_app_get_description()->version);
    cJSON_AddStringToObject(root,"idf_version",esp_get_idf_version());
    cJSON_AddNumberToObject(root,"chip_model",chip.model);
    cJSON_AddNumberToObject(root,"chip_revision",chip.revision);
    cJSON_AddNumberToObject(root,"cpu_cores",chip.cores);
    cJSON_AddNumberToObject(root,"reset_reason",esp_reset_reason());
    cJSON_AddBoolToObject(root,"flash_size_read_ok",error==ESP_OK);
    cJSON_AddNumberToObject(root,"flash_bytes",flash);
    cJSON_AddNumberToObject(root,"free_internal_heap",heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
#ifdef CONFIG_SPIRAM
    cJSON_AddBoolToObject(root,"psram_enabled",true);
    cJSON_AddNumberToObject(root,"psram_bytes",esp_psram_is_initialized()?esp_psram_get_size():0);
#else
    cJSON_AddBoolToObject(root,"psram_enabled",false);
    cJSON_AddNumberToObject(root,"psram_bytes",0);
#endif
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    cJSON_AddStringToObject(root,"console","native_usb_serial_jtag");
#else
    cJSON_AddStringToObject(root,"console","uart0_43_44");
#endif
    bringup_uart485_status(root);
    bringup_network_status(root);
    return root;
}

static void send_report(cJSON *root)
{
    if (!root) return;
    char *text=cJSON_PrintUnformatted(root);
    if (text) {
        printf("BOARD_REPORT %s\n",text); fflush(stdout); cJSON_free(text);
    }
    cJSON_Delete(root);
}

static void selftest(cJSON *root)
{
    bool ram=memory_test(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT,32768);
    int64_t start=esp_timer_get_time();
    while (esp_timer_get_time()-start<25000) vTaskDelay(1);
    int64_t elapsed=esp_timer_get_time()-start;
    bool timer=elapsed>=25000 && elapsed<1000000;
    cJSON_AddBoolToObject(root,"internal_ram_ok",ram);
    cJSON_AddNumberToObject(root,"internal_ram_tested_bytes",32768);
    cJSON_AddBoolToObject(root,"timer_ok",timer);
    cJSON_AddNumberToObject(root,"timer_elapsed_us",(double)elapsed);
    bool psram=true;
#ifdef CONFIG_SPIRAM
    psram=esp_psram_is_initialized() && memory_test(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT,262144);
    cJSON_AddBoolToObject(root,"psram_test_ok",psram);
    cJSON_AddNumberToObject(root,"psram_tested_bytes",262144);
#else
    cJSON_AddNullToObject(root,"psram_test_ok");
    cJSON_AddNumberToObject(root,"psram_tested_bytes",0);
#endif
    cJSON_AddBoolToObject(root,"ok",ram && timer && psram);
}

static void nvs_test(cJSON *root)
{
    nvs_handle_t handle=0; uint32_t previous=0,actual=0;
    esp_err_t error=nvs_flash_init_partition("bringup_nvs");
    if (error==ESP_OK) error=nvs_open_from_partition("bringup_nvs","bringup",NVS_READWRITE,&handle);
    if (error==ESP_OK) {
        error=nvs_get_u32(handle,"counter",&previous);
        if (error==ESP_ERR_NVS_NOT_FOUND) error=ESP_OK;
        if (error==ESP_OK) error=nvs_set_u32(handle,"counter",previous+1);
        if (error==ESP_OK) error=nvs_commit(handle);
        nvs_close(handle); handle=0;
    }
    if (error==ESP_OK) error=nvs_open_from_partition("bringup_nvs","bringup",NVS_READONLY,&handle);
    if (error==ESP_OK) {
        error=nvs_get_u32(handle,"counter",&actual);
        nvs_close(handle);
    }
    cJSON_AddNumberToObject(root,"previous",previous);
    cJSON_AddNumberToObject(root,"actual",actual);
    cJSON_AddStringToObject(root,"error",esp_err_to_name(error));
    cJSON_AddBoolToObject(root,"ok",error==ESP_OK && actual==previous+1);
}

static void command(const char *line)
{
    const char *kind=line;
    if (!strncmp(line,"PING ",5)) kind="PING";
    if (!strncmp(line,"NETCFG ",7)) kind="NETCFG";
    if (!strncmp(line,"SENSOR ",7)) kind="SENSOR";
    cJSON *root=base_report(kind);
    if (!root) return;
    if (!strcmp(kind,"PING")) {
        cJSON_AddStringToObject(root,"token",line+5);
        cJSON_AddBoolToObject(root,"ok",true);
    } else if (!strcmp(line,"SELFTEST")) selftest(root);
    else if (!strcmp(line,"NVSTEST")) nvs_test(root);
    else if (!strcmp(line,"INFO") || !strcmp(line,"RESTART")) cJSON_AddBoolToObject(root,"ok",true);
    else if (bringup_network_command(line,root)) {}
    else if (bringup_uart485_command(line)) {
        /* Refresh the status captured before START/STOP changed the state. */
        cJSON_DeleteItemFromObject(root,"uart485"); bringup_uart485_status(root);
        cJSON_AddBoolToObject(root,"ok",true);
    }
    else {
        cJSON_AddBoolToObject(root,"ok",false);
        cJSON_AddStringToObject(root,"error","unknown command; INFO PING token SELFTEST NVSTEST RESTART; UART profile: UARTSTART UARTSTOP UARTONCE");
    }
    send_report(root);
    if (!strcmp(line,"RESTART")) { vTaskDelay(pdMS_TO_TICKS(150)); esp_restart(); }
}

void app_main(void)
{
    uint8_t mac[6]; ESP_ERROR_CHECK(esp_read_mac(mac,ESP_MAC_WIFI_STA));
    snprintf(s_mac,sizeof(s_mac),"%02x:%02x:%02x:%02x:%02x:%02x",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    snprintf(s_boot,sizeof(s_boot),"%08" PRIx32,esp_random());
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    usb_serial_jtag_driver_config_t config=USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&config));
#else
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0,1024,0,0,NULL,0));
#endif
    bringup_uart485_init(s_mac,s_boot);
    bringup_network_init();
    send_report(base_report("boot"));
    char line[512]; size_t used=0; bool overflow=false;
    for (;;) {
        bringup_uart485_poll();
        bringup_network_poll();
        unsigned char byte;
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
        int received=usb_serial_jtag_read_bytes(&byte,1,pdMS_TO_TICKS(50));
#else
        int received=uart_read_bytes(UART_NUM_0,&byte,1,pdMS_TO_TICKS(50));
#endif
        if (received!=1) continue;
        if (byte=='\r') continue;
        if (byte=='\n') {
            if (overflow) {
                cJSON *root=base_report("error");
                if (root) { cJSON_AddBoolToObject(root,"ok",false); cJSON_AddStringToObject(root,"error","line too long or non-ASCII input"); send_report(root); }
            } else if (used) { line[used]=0; command(line); }
            used=0; overflow=false;
        } else if (byte<32 || byte>126 || used>=sizeof(line)-1) overflow=true;
        else if (!overflow) line[used++]=(char)byte;
    }
}
