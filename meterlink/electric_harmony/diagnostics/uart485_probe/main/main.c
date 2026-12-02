/* Bounded read-only sensor diagnostics. No NVS or Wi-Fi initialization.
 * An optional UART2 bridge executes host-issued modem AT diagnostics.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bench_modbus.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "stream_buffer.h"
#ifdef CONFIG_UART485_ENABLE_CELL_BRIDGE
#include "bench_cell.h"
#endif
#include "hal/uart_ll.h"
#include "hal/usb_serial_jtag_ll.h"
#include "esp_private/periph_ctrl.h"

#define SENSOR_UART UART_NUM_1
static QueueHandle_t events;
static char device_id[32];
static uint32_t boot_id;

static void release_probe_pins(void)
{
    const int a = CONFIG_UART485_PROBE_RX_GPIO;
    const int b = CONFIG_UART485_PROBE_TX_GPIO;
    ESP_ERROR_CHECK(gpio_reset_pin(a));
    ESP_ERROR_CHECK(gpio_reset_pin(b));
    const gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << a) | (1ULL << b),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
    gpio_io_config_t ia, ib;
    ESP_ERROR_CHECK(gpio_get_io_config(a, &ia));
    ESP_ERROR_CHECK(gpio_get_io_config(b, &ib));
    bool valid = ia.ie && ib.ie && !ia.oe && !ib.oe &&
                 !ia.oe_ctrl_by_periph && !ib.oe_ctrl_by_periph;
    printf("UART485_RELEASED pin_a=%d pin_b=%d output_a=%u output_b=%u "
           "peripheral_oe_a=%u peripheral_oe_b=%u input_only_verified=%s\n",
           a, b, (unsigned)ia.oe, (unsigned)ib.oe,
           (unsigned)ia.oe_ctrl_by_periph, (unsigned)ib.oe_ctrl_by_periph,
           valid ? "true" : "false");
    fflush(stdout);
    if (!valid) {
        puts("UART485_ERROR release_verification_failed");
        fflush(stdout);
        for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static void hex(const uint8_t *data, size_t length)
{
    for (size_t i=0; i<length; ++i) printf("%02X",data[i]);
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
    release_probe_pins();
    printf("UART485_SUMMARY rx=%d tx=%d baud=%d slave=%d function=%d start=%d attempts=%d valid_data=%u exceptions=%u unanswered=%u echo_queries=%u uart_errors=%u\n",
        rx,tx,baud,slave,function,start,attempts,good,exceptions,timeouts,echoes,errors);
    fflush(stdout);
}

typedef struct {
    int64_t start_us;
    uint32_t elapsed_us;
    uint16_t received;
    uint16_t errors;
    uint8_t valid, exception, echo, sent;
    uint8_t raw[32];
} rate_row_t;

static void wait_until_us(int64_t target)
{
    for (;;) {
        int64_t remaining = target - esp_timer_get_time();
        if (remaining <= 0) return;
        TickType_t ticks = pdMS_TO_TICKS(remaining / 1000);
        if (ticks) vTaskDelay(ticks);
        else esp_rom_delay_us((uint32_t)(remaining > 500 ? 500 : remaining));
    }
}

/* Buffer raw records in RAM during acquisition so console output cannot set
 * the measured sensor rate. Host-side batch throughput includes the later dump.
 * This command is restricted to the already verified 17/18 read-only setup. */
static void rate_probe(int period_ms, int attempts)
{
    rate_row_t *rows = calloc((size_t)attempts, sizeof(*rows));
    if (!rows) { puts("UART485_ERROR rate_allocation_failed"); return; }
    const uint8_t request[8] = {1,3,0,0,0,2,0xc4,0x0b};
    ESP_ERROR_CHECK(gpio_reset_pin(18));
    ESP_ERROR_CHECK(gpio_reset_pin(17));
    ESP_ERROR_CHECK(uart_set_pin(SENSOR_UART,17,18,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(gpio_set_pull_mode(18,GPIO_PULLUP_ONLY));
    ESP_ERROR_CHECK(uart_set_baudrate(SENSOR_UART,9600));
    uart_dev_t *hw = UART_LL_GET_HW(SENSOR_UART);
    if (hw->conf0.loopback || hw->rs485_conf.rs485tx_rx_en) {
        release_probe_pins(); free(rows);
        puts("UART485_ERROR rate_internal_loopback_enabled"); return;
    }
    printf("UART485_RATE_BEGIN device_id=%s boot_id=%08" PRIx32 " rx=18 tx=17 baud=9600 period_ms=%d attempts=%d timeout_ms=500 silence_us=5000\n",
           device_id,boot_id,period_ms,attempts);
    fflush(stdout);
    unsigned good=0, unanswered=0, exceptions=0, errors=0, echoes=0;
    int64_t next_start=0, end_us=0;
    for (int i=0; i<attempts; ++i) {
        rate_row_t *r=&rows[i];
        wait_until_us(next_start);
        ESP_ERROR_CHECK(uart_flush_input(SENSOR_UART));
        xQueueReset(events);
        r->start_us=esp_timer_get_time();
        int written=uart_write_bytes(SENSOR_UART,request,sizeof(request));
        esp_err_t sent=uart_wait_tx_done(SENSOR_UART,pdMS_TO_TICKS(1000));
        r->sent=(written==sizeof(request) && sent==ESP_OK);
        uint8_t received[256]; size_t used=0;
        bench_modbus_response_t response={0};
        int64_t deadline=r->start_us+500000;
        while (esp_timer_get_time()<deadline && used<sizeof(received)) {
            size_t wanted=used<9 ? 9-used : sizeof(received)-used;
            int n=uart_read_bytes(SENSOR_UART,received+used,wanted,pdMS_TO_TICKS(10));
            if (n>0) used+=(size_t)n;
            r->valid=bench_modbus_find_response(received,used,1,3,&response);
            if (r->valid) break;
        }
        end_us=esp_timer_get_time();
        r->elapsed_us=(uint32_t)(end_us-r->start_us);
        r->received=(uint16_t)used;
        r->exception=response.exception;
        memcpy(r->raw,received,used<sizeof(r->raw)?used:sizeof(r->raw));
        for (size_t j=0;j+sizeof(request)<=used;++j)
            if (!memcmp(received+j,request,sizeof(request))) r->echo=1;
        uart_event_t event;
        while (xQueueReceive(events,&event,0)==pdTRUE)
            if (event.type==UART_FIFO_OVF || event.type==UART_BUFFER_FULL ||
                event.type==UART_PARITY_ERR || event.type==UART_FRAME_ERR) ++r->errors;
        if (r->valid && !r->exception && !r->echo && !r->errors && r->sent && used==9) ++good;
        else if (r->valid && r->exception) ++exceptions;
        else ++unanswered;
        errors+=r->errors; echoes+=r->echo;
        next_start=r->start_us+(int64_t)period_ms*1000;
        if (next_start<end_us+5000) next_start=end_us+5000;
    }
    release_probe_pins();
    /* Fields: index start_us elapsed_us tx_done rx_bytes crc_valid exception
     *         echo uart_errors raw_hex (at most 32 bytes, rx_bytes is full size). */
    for (int i=0;i<attempts;++i) {
        rate_row_t *r=&rows[i];
        printf("UART485_RATE %d %" PRId64 " %" PRIu32 " %u %u %u %u %u %u ",
               i+1,r->start_us,r->elapsed_us,r->sent,r->received,r->valid,
               r->exception,r->echo,r->errors);
        hex(r->raw,r->received<sizeof(r->raw)?r->received:sizeof(r->raw));
        puts("");
    }
    printf("UART485_RATE_SUMMARY {\"device_id\":\"%s\",\"boot_id\":\"%08" PRIx32 "\","
           "\"period_ms\":%d,\"attempts\":%d,\"valid_data\":%u,\"unanswered\":%u,"
           "\"exceptions\":%u,\"echoes\":%u,\"uart_errors\":%u,"
           "\"first_start_us\":%" PRId64 ",\"last_start_us\":%" PRId64 ",\"end_us\":%" PRId64 "}\n",
           device_id,boot_id,period_ms,attempts,good,unanswered,exceptions,echoes,errors,
           rows[0].start_us,rows[attempts-1].start_us,end_us);
    free(rows); fflush(stdout);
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
    stream_buffer_init(events,device_id,boot_id,release_probe_pins);
#ifdef CONFIG_UART485_ENABLE_CELL_BRIDGE
    bench_cell_start();
    puts("CELL_BRIDGE enabled uart=2 rx_gpio=11 tx_gpio=12; host-issued AT only");
#endif
    release_probe_pins();
    printf("UART485_READY device_id=%s boot_id=%08" PRIx32 " no_runtime_flash_writes=true\n",device_id,boot_id);
    puts("PROBE <esp_rx_gpio> <esp_tx_gpio> <baud> <slave> <3_or_4> <start_register> <attempts>");
    puts("BENCH <start_to_start_period_ms_0_to_2000> <attempts_1_to_1000>; fixed RX18 TX17 9600 slave1 fn03 start0 count2");
    puts("STREAM_START <period_ms_40_to_2000>; STREAM_STATUS; STREAM_GET <1_to_40>; STREAM_ACK <boot_hex> <last_seq>; STREAM_STOP; STREAM_CLOCK");
    fflush(stdout);
    char line[1536]; size_t used=0; bool overflow=false;
    for(;;) {
        uint8_t ch;
        if(uart_read_bytes(UART_NUM_0,&ch,1,pdMS_TO_TICKS(100))!=1) continue;
        if(ch=='\r' || ch=='\n') {
            line[used]=0;
            int rx,tx,baud,slave,fn,start,attempts,period_ms,end=0;
            bool cell_handled = false;
#ifdef CONFIG_UART485_ENABLE_CELL_BRIDGE
            if (!overflow) cell_handled = bench_cell_console(line);
#endif
            if (cell_handled) {
                /* Sensor and modem UARTs have independent owners. */
            } else if (!overflow && stream_buffer_console(line)) {
                /* Sampling continues independently of host-issued modem AT. */
            } else if (used && stream_buffer_busy()) {
                puts("UART485_ERROR stream_owns_uart_stop_stream_before_legacy_probe");
            } else if (!overflow && !strcmp(line, "RELEASE")) {
                release_probe_pins();
            } else if (!overflow && sscanf(line,"BENCH %d %d %n",&period_ms,&attempts,&end)==2 &&
                       line[end]==0 && CONFIG_UART485_PROBE_RX_GPIO==18 && CONFIG_UART485_PROBE_TX_GPIO==17 &&
                       period_ms>=0 && period_ms<=2000 && attempts>=1 && attempts<=1000) {
                rate_probe(period_ms,attempts);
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
