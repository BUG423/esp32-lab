/* Bounded read-only sensor diagnostics. No NVS, Wi-Fi or modem initialization. */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "bench_modbus.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "hal/uart_ll.h"
#include "hal/usb_serial_jtag_ll.h"
#include "esp_private/periph_ctrl.h"

#define SENSOR_UART UART_NUM_1
#define CELL_UART UART_NUM_2
#define CELL_COMMAND_MAX 128
static QueueHandle_t events;
static char device_id[32];
static uint32_t boot_id;
static int cell_rx_gpio=11, cell_tx_gpio=12, cell_baud=115200, cell_ending=1;

static void hex(const uint8_t *data, size_t length)
{
    for (size_t i=0; i<length; ++i) printf("%02X",data[i]);
}

static void cell_init(void)
{
    const uart_config_t cfg={.baud_rate=115200,.data_bits=UART_DATA_8_BITS,
        .parity=UART_PARITY_DISABLE,.stop_bits=UART_STOP_BITS_1,
        .flow_ctrl=UART_HW_FLOWCTRL_DISABLE,.source_clk=UART_SCLK_DEFAULT};
    ESP_ERROR_CHECK(uart_param_config(CELL_UART,&cfg));
    ESP_ERROR_CHECK(uart_set_pin(CELL_UART,cell_tx_gpio,cell_rx_gpio,
        UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(CELL_UART,4096,0,0,NULL,0));
    puts("meterlink_cell: CELL_READY rx_gpio=11 tx_gpio=12 baud=115200");
    fflush(stdout);
}

static bool cell_read_only_command(const char *command)
{
    static const char *const allowed[]={
        "AT","ATI","AT+CGMM","AT+GMR","AT+CPIN?","AT+CSQ",
        "AT+CEREG?","AT+CGATT?","AT+CFUN?"
    };
    for(size_t i=0;i<sizeof(allowed)/sizeof(allowed[0]);++i)
        if(!strcmp(command,allowed[i])) return true;
    return false;
}

static bool cell_console_command(const char *line)
{
    int rx=0,tx=0,baud=0,end=0;
    if(!strncmp(line,"CELL_PINS ",10)) {
        if(sscanf(line,"CELL_PINS %d %d %n",&rx,&tx,&end)!=2 || line[end] || rx==tx ||
            !((rx==11&&tx==12)||(rx==12&&tx==11))) {
            puts("meterlink_cell: CELL_INVALID pins"); return true;
        }
        ESP_ERROR_CHECK(uart_set_pin(CELL_UART,tx,rx,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE));
        cell_rx_gpio=rx; cell_tx_gpio=tx;
        printf("meterlink_cell: CELL_PINS rx_gpio=%d tx_gpio=%d\n",rx,tx); fflush(stdout);
        return true;
    }
    if(!strncmp(line,"CELL_BAUD ",10)) {
        if(sscanf(line,"CELL_BAUD %d %n",&baud,&end)!=1 || line[end] || baud<1200 || baud>921600) {
            puts("meterlink_cell: CELL_INVALID baud"); return true;
        }
        ESP_ERROR_CHECK(uart_set_baudrate(CELL_UART,baud)); cell_baud=baud;
        printf("meterlink_cell: CELL_BAUD baud=%d\n",baud); fflush(stdout);
        return true;
    }
    if(!strcmp(line,"CELL_ENDING CR") || !strcmp(line,"CELL_ENDING CRLF")) {
        cell_ending=!strcmp(line,"CELL_ENDING CR")?1:2;
        printf("meterlink_cell: CELL_ENDING mode=%s\n",cell_ending==1?"CR":"CRLF"); fflush(stdout);
        return true;
    }
    if(!strncmp(line,"CELL ",5)) {
        const char *command=line+5;
        size_t size=strlen(command);
        if(size>=CELL_COMMAND_MAX || !cell_read_only_command(command)) {
            puts("meterlink_cell: CELL_INVALID read_only_command_required"); fflush(stdout); return true;
        }
        uart_flush_input(CELL_UART);
        int sent=uart_write_bytes(CELL_UART,command,size);
        int tail=uart_write_bytes(CELL_UART,cell_ending==1?"\r":"\r\n",cell_ending);
        esp_err_t tx_done=uart_wait_tx_done(CELL_UART,pdMS_TO_TICKS(1000));
        if(sent!=(int)size || tail!=cell_ending || tx_done!=ESP_OK) {
            printf("meterlink_cell: CELL_TX_ERROR data_bytes=%d ending_bytes=%d tx_done=%s\n",
                sent,tail,esp_err_to_name(tx_done)); fflush(stdout); return true;
        }
        printf("meterlink_cell: CELL_TX bytes=%d baud=%d rx_gpio=%d tx_gpio=%d ending=%s\n",
            sent+tail,cell_baud,cell_rx_gpio,cell_tx_gpio,cell_ending==1?"CR":"CRLF");
        fflush(stdout); return true;
    }
    return false;
}

static void cell_poll(void)
{
    uint8_t bytes[96];
    int size=uart_read_bytes(CELL_UART,bytes,sizeof(bytes),0);
    if(size>0) {
        printf("meterlink_cell: CELL_RX_HEX "); hex(bytes,(size_t)size); puts(""); fflush(stdout);
    }
}

static void probe(int rx, int tx, int baud, int slave, int function, int start, int attempts)
{
    /* Release the old GPIO matrix route before switching TX/RX. */
    ESP_ERROR_CHECK(gpio_reset_pin(CONFIG_UART485_PROBE_RX_GPIO));
    ESP_ERROR_CHECK(gpio_reset_pin(CONFIG_UART485_PROBE_TX_GPIO));
    ESP_ERROR_CHECK(uart_set_pin(SENSOR_UART,tx,rx,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(gpio_set_pull_mode(rx,GPIO_PULLUP_ONLY));
    ESP_ERROR_CHECK(uart_set_baudrate(SENSOR_UART,baud));
    bool usb_module_before;
    bool uses_usb_pins=(rx==19 || rx==20 || tx==19 || tx==20);
    PERIPH_RCC_ATOMIC() {
        usb_module_before=usb_serial_jtag_ll_module_is_enabled();
        if (uses_usb_pins && !usb_module_before) {
            /* Gated/reset USJ register reads are not valid pad-state evidence.
             * Match IDF sleep_console.c: enable/reset before changing pads. */
            usb_serial_jtag_ll_enable_bus_clock(true);
            usb_serial_jtag_ll_reset_register();
        }
    }
    if (uses_usb_pins)
        usb_serial_jtag_ll_phy_enable_pad(false);
    uart_dev_t *hw=UART_LL_GET_HW(SENSOR_UART);
    printf("UART485_IO rx=%d tx=%d internal_loopback=%u rs485tx_rx_en=%u usb_module_previously_enabled=%s usb_pad_read_valid=%s usb_pad_enabled=%s\n",
        rx,tx,(unsigned)hw->conf0.loopback,(unsigned)hw->rs485_conf.rs485tx_rx_en,
        usb_module_before?"true":"false",
        (uses_usb_pins||usb_module_before)?"true":"false",
        usb_serial_jtag_ll_phy_is_pad_enabled()?"true":"false");
    ESP_ERROR_CHECK(gpio_dump_io_configuration(stdout,(1ULL<<rx)|(1ULL<<tx)));
    uint8_t request[8]={(uint8_t)slave,(uint8_t)function,(uint8_t)(start>>8),(uint8_t)start,0,2,0,0};
    uint16_t crc=bench_modbus_crc16(request,6);
    request[6]=(uint8_t)crc; request[7]=(uint8_t)(crc>>8);
    unsigned good=0, exceptions=0, timeouts=0, echoes=0, errors=0;
    printf("UART485_BEGIN rx=%d tx=%d baud=%d format=8N1 slave=%d function=%d start=%d count=2 attempts=%d request=",
        rx,tx,baud,slave,function,start,attempts);
    hex(request,sizeof(request)); puts(""); fflush(stdout);
    for(int attempt=1; attempt<=attempts; ++attempt) {
        uint8_t received[256]; size_t used=0;
        ESP_ERROR_CHECK(uart_flush_input(SENSOR_UART));
        xQueueReset(events);
        int written=uart_write_bytes(SENSOR_UART,request,sizeof(request));
        esp_err_t sent=uart_wait_tx_done(SENSOR_UART,pdMS_TO_TICKS(1000));
        bench_modbus_response_t response={0}; bool valid=false,echo=false;
        int64_t deadline=esp_timer_get_time()+1200000;
        while(esp_timer_get_time()<deadline && used<sizeof(received)) {
            int n=uart_read_bytes(SENSOR_UART,received+used,sizeof(received)-used,pdMS_TO_TICKS(20));
            if(n>0) used+=(size_t)n;
            valid=bench_modbus_find_response(received,used,slave,function,&response);
            if(valid) break;
        }
        for(size_t i=0; i+sizeof(request)<=used; ++i) {
            if(!memcmp(received+i,request,sizeof(request))) { echo=true; break; }
        }
        unsigned uart_errors=0; uart_event_t event;
        while(xQueueReceive(events,&event,0)==pdTRUE) {
            if(event.type==UART_FIFO_OVF || event.type==UART_BUFFER_FULL ||
               event.type==UART_PARITY_ERR || event.type==UART_FRAME_ERR) ++uart_errors;
        }
        if(valid && !response.exception) ++good;
        else if(valid) ++exceptions;
        else ++timeouts;
        if(echo) ++echoes;
        errors+=uart_errors;
        printf("UART485_RESULT {\"device_id\":\"%s\",\"boot_id\":\"%08" PRIx32 "\","
            "\"attempt\":%d,\"rx_gpio\":%d,\"tx_gpio\":%d,\"baud\":%d,\"slave\":%d,"
            "\"function\":%d,\"start_register\":%d,\"tx_bytes\":%d,\"tx_done\":%s,\"rx_bytes\":%u,"
            "\"crc_valid\":%s,\"exception_code\":%u,\"request_echo\":%s,\"uart_errors\":%u,\"raw_hex\":\"",
            device_id,boot_id,attempt,rx,tx,baud,slave,function,start,written,
            sent==ESP_OK?"true":"false",(unsigned)used,valid?"true":"false",response.exception,
            echo?"true":"false",uart_errors);
        hex(received,used);
        printf("\",\"register0\":%u,\"register1\":%u,\"mapping_confirmed\":false}\n",
            response.registers[0],response.registers[1]);
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    printf("UART485_SUMMARY rx=%d tx=%d baud=%d slave=%d function=%d start=%d attempts=%d valid_data=%u exceptions=%u unanswered=%u echo_queries=%u uart_errors=%u\n",
        rx,tx,baud,slave,function,start,attempts,good,exceptions,timeouts,echoes,errors);
    fflush(stdout);
}

void app_main(void)
{
    uint8_t mac[6]; ESP_ERROR_CHECK(esp_read_mac(mac,ESP_MAC_WIFI_STA));
    snprintf(device_id,sizeof(device_id),"ml-%02x%02x%02x%02x%02x%02x",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    boot_id=esp_random();
    const uart_config_t cfg={.baud_rate=9600,.data_bits=UART_DATA_8_BITS,
        .parity=UART_PARITY_DISABLE,.stop_bits=UART_STOP_BITS_1,
        .flow_ctrl=UART_HW_FLOWCTRL_DISABLE,.source_clk=UART_SCLK_DEFAULT};
    ESP_ERROR_CHECK(uart_param_config(SENSOR_UART,&cfg));
    ESP_ERROR_CHECK(uart_driver_install(SENSOR_UART,1024,0,32,&events,0));
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0,1024,0,0,NULL,0));
    cell_init();
    printf("UART485_READY device_id=%s boot_id=%08" PRIx32 " no_runtime_flash_writes=true\n",device_id,boot_id);
    puts("PROBE <esp_rx_gpio> <esp_tx_gpio> <baud> <slave> <3_or_4> <start_register> <attempts>");
    puts("CELL AT | CELL_PINS 11 12 | CELL_BAUD 115200 | CELL_ENDING CR");
    fflush(stdout);
    char line[100]; size_t used=0; bool overflow=false;
    for(;;) {
        uint8_t ch;
        int received=uart_read_bytes(UART_NUM_0,&ch,1,pdMS_TO_TICKS(100));
        cell_poll();
        if(received!=1) continue;
        if(ch=='\r' || ch=='\n') {
            line[used]=0;
            int rx,tx,baud,slave,fn,start,attempts,end=0;
            if(!overflow && cell_console_command(line)) {
                /* handled by the read-only UART2 diagnostic */
            } else if(!overflow && sscanf(line,"PROBE %d %d %d %d %d %d %d %n",&rx,&tx,&baud,&slave,&fn,&start,&attempts,&end)==7 &&
                line[end]==0 && rx!=tx &&
                ((rx==CONFIG_UART485_PROBE_RX_GPIO && tx==CONFIG_UART485_PROBE_TX_GPIO)||
                 (rx==CONFIG_UART485_PROBE_TX_GPIO && tx==CONFIG_UART485_PROBE_RX_GPIO)) &&
                baud>=1200 && baud<=115200 && slave>=1 && slave<=247 &&
                (fn==3 || fn==4) && start>=0 && start<=65534 && attempts>=1 && attempts<=30) {
                probe(rx,tx,baud,slave,fn,start,attempts);
            } else if(used) puts("UART485_ERROR invalid_command");
            used=0; overflow=false;
        } else if(ch>=32 && ch<=126) {
            if(used<sizeof(line)-1) line[used++]=(char)ch; else overflow=true;
        }
    }
}
