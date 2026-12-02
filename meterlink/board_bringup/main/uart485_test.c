#include "uart485_test.h"
#include "sdkconfig.h"
#include <string.h>

#ifdef CONFIG_BRINGUP_UART485
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#error "GPIO19/20 UART test requires the external UART0 console, not native USB"
#endif
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"
#include <inttypes.h>
#include <stdio.h>

#define TEST_UART UART_NUM_1
#define TEST_TX 20
#define TEST_RX 19
#define BURST_FRAMES 20
#define BURST_INTERVAL_US 2000000

/* Read-only Modbus query: address 1, function 03, registers 0..1, CRC c4 0b.
 * An unconnected bus is not expected to answer. RX bytes are never labelled
 * valid meter/sensor data; some converters can echo their own transmission. */
static const uint8_t request[]={1,3,0,0,0,2,0xc4,0x0b};
static QueueHandle_t s_events;
static const char *s_mac,*s_boot;
static bool s_running,s_once;
static int64_t s_next_burst;
static uint32_t s_bursts,s_frames,s_tx_bytes,s_tx_errors,s_rx_bytes,s_rx_errors;
static uint32_t s_overflows,s_frame_errors,s_parity_errors;
static uint8_t s_last_rx[64];
static size_t s_last_rx_length;

static void collect_rx(void)
{
    uint8_t data[256]; int received;
    while ((received=uart_read_bytes(TEST_UART,data,sizeof(data),0))>0) {
        s_rx_bytes+=(unsigned)received;
        s_last_rx_length=(size_t)received<sizeof(s_last_rx)?(size_t)received:sizeof(s_last_rx);
        memcpy(s_last_rx,data,s_last_rx_length);
    }
    uart_event_t event;
    while (xQueueReceive(s_events,&event,0)==pdTRUE) {
        if (event.type==UART_FIFO_OVF || event.type==UART_BUFFER_FULL) ++s_overflows;
        else if (event.type==UART_FRAME_ERR || event.type==UART_BREAK) ++s_frame_errors;
        else if (event.type==UART_PARITY_ERR) ++s_parity_errors;
    }
    s_rx_errors=s_overflows+s_frame_errors+s_parity_errors;
}

static cJSON *status(void)
{
    cJSON *root=cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddBoolToObject(root,"enabled",true);
    cJSON_AddBoolToObject(root,"running",s_running);
    cJSON_AddNumberToObject(root,"esp_tx_gpio",TEST_TX);
    cJSON_AddNumberToObject(root,"esp_rx_gpio",TEST_RX);
    cJSON_AddStringToObject(root,"wiring","module TXD -> ESP19; module RXD <- ESP20");
    cJSON_AddNumberToObject(root,"baud",9600);
    cJSON_AddStringToObject(root,"format","8N1");
    cJSON_AddBoolToObject(root,"usb_pad_enabled",usb_serial_jtag_ll_phy_is_pad_enabled());
    cJSON_AddBoolToObject(root,"direction_pin_configured",false);
    cJSON_AddStringToObject(root,"direction_mode","requires_module_auto_direction");
    cJSON_AddNumberToObject(root,"burst_interval_ms",2000);
    cJSON_AddNumberToObject(root,"frames_per_burst",BURST_FRAMES);
    cJSON_AddStringToObject(root,"tx_frame_hex","010300000002c40b");
    cJSON_AddNumberToObject(root,"bursts",s_bursts);
    cJSON_AddNumberToObject(root,"tx_frames",s_frames);
    cJSON_AddNumberToObject(root,"tx_bytes",s_tx_bytes);
    cJSON_AddNumberToObject(root,"tx_errors",s_tx_errors);
    cJSON_AddNumberToObject(root,"rx_bytes",s_rx_bytes);
    cJSON_AddNumberToObject(root,"rx_errors",s_rx_errors);
    cJSON_AddNumberToObject(root,"rx_overflows",s_overflows);
    cJSON_AddNumberToObject(root,"rx_frame_errors",s_frame_errors);
    cJSON_AddNumberToObject(root,"rx_parity_errors",s_parity_errors);
    char encoded[sizeof(s_last_rx)*2+1]; static const char digits[]="0123456789abcdef";
    for (size_t i=0;i<s_last_rx_length;i++) {
        encoded[i*2]=digits[s_last_rx[i]>>4]; encoded[i*2+1]=digits[s_last_rx[i]&15];
    }
    encoded[s_last_rx_length*2]=0;
    cJSON_AddStringToObject(root,"last_rx_hex",encoded);
    cJSON_AddBoolToObject(root,"sensor_reading_valid",false);
    cJSON_AddBoolToObject(root,"rs485_electrical_verified",false);
    return root;
}

void bringup_uart485_init(const char *mac,const char *boot_id)
{
    s_mac=mac; s_boot=boot_id;
    /* gpio_reset_pin selects the GPIO IOMUX function. On ESP32-S3 the SDK
     * gpio_ll_func_sel also disables USB pad ownership for GPIO19/20. */
    ESP_ERROR_CHECK(gpio_reset_pin(TEST_RX));
    ESP_ERROR_CHECK(gpio_reset_pin(TEST_TX));
    uart_config_t config={.baud_rate=9600,.data_bits=UART_DATA_8_BITS,
        .parity=UART_PARITY_DISABLE,.stop_bits=UART_STOP_BITS_1,
        .flow_ctrl=UART_HW_FLOWCTRL_DISABLE,.source_clk=UART_SCLK_DEFAULT};
    ESP_ERROR_CHECK(uart_param_config(TEST_UART,&config));
    ESP_ERROR_CHECK(uart_driver_install(TEST_UART,2048,0,32,&s_events,0));
    ESP_ERROR_CHECK(uart_set_pin(TEST_UART,TEST_TX,TEST_RX,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(gpio_set_pull_mode(TEST_RX,GPIO_PULLUP_ONLY));
    s_running=true; s_next_burst=esp_timer_get_time();
}

void bringup_uart485_poll(void)
{
    collect_rx();
    int64_t now=esp_timer_get_time();
    if (!s_running || now<s_next_burst) return;
    for (unsigned i=0;i<BURST_FRAMES;i++) {
        int written=uart_write_bytes(TEST_UART,request,sizeof(request));
        esp_err_t done=uart_wait_tx_done(TEST_UART,pdMS_TO_TICKS(100));
        if (written>0) s_tx_bytes+=(unsigned)written;
        if (written==(int)sizeof(request) && done==ESP_OK) ++s_frames;
        else ++s_tx_errors;
        /* At least one tick; a 5 ms floor preserves the 9600-baud frame gap. */
        vTaskDelay((5+portTICK_PERIOD_MS-1)/portTICK_PERIOD_MS);
        collect_rx();
    }
    ++s_bursts;
    s_next_burst=now+BURST_INTERVAL_US;
    if (s_once) { s_running=false; s_once=false; }
    cJSON *root=status();
    if (root) {
        cJSON_AddStringToObject(root,"mac",s_mac);
        cJSON_AddStringToObject(root,"boot_id",s_boot);
        cJSON_AddNumberToObject(root,"uptime_ms",esp_timer_get_time()/1000);
        char *text=cJSON_PrintUnformatted(root);
        if (text) { printf("UART485_REPORT %s\n",text); fflush(stdout); cJSON_free(text); }
        cJSON_Delete(root);
    }
}

void bringup_uart485_status(cJSON *root)
{
    cJSON *item=status();
    if (item) cJSON_AddItemToObject(root,"uart485",item);
}

bool bringup_uart485_command(const char *line)
{
    if (!strcmp(line,"UARTSTOP")) { s_running=false; s_once=false; return true; }
    if (!strcmp(line,"UARTSTART") || !strcmp(line,"UARTONCE")) {
        s_running=true; s_once=!strcmp(line,"UARTONCE"); s_next_burst=esp_timer_get_time(); return true;
    }
    return false;
}
#else
void bringup_uart485_init(const char *mac,const char *boot_id) { (void)mac; (void)boot_id; }
void bringup_uart485_poll(void) {}
void bringup_uart485_status(cJSON *root) { (void)root; }
bool bringup_uart485_command(const char *line) { (void)line; return false; }
#endif
