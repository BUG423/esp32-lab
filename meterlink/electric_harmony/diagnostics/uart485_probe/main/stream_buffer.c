/* Single UART1 sampling owner; retained RAM FIFO, peek, explicit confirmed ACK.
 * The USB console/modem can wait on a network without stopping acquisition. */
#include "stream_buffer.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bench_modbus.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "hal/uart_ll.h"
#include "sdkconfig.h"

#define CAPACITY 2048
#define PEEK_MAX 40
#define SENSOR_UART UART_NUM_1
typedef struct {
    int64_t start_us, captured_us;
    uint64_t seq;
    uint16_t registers[2];
    uint8_t raw[9];
} sample_t;
static sample_t *ring;
static portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t uart_events;
static const char *device;
static uint32_t boot;
static void (*release)(void);
static bool requested, active;
static unsigned head, pending, high_water, period_ms;
static uint64_t attempts, valid, failures, dropped, last_acked, lease_first, lease_last;
static int64_t first_capture_us, last_capture_us;

void stream_buffer_init(QueueHandle_t events,const char *id,uint32_t boot_id,void (*release_pins)(void))
{
    uart_events=events;device=id;boot=boot_id;release=release_pins;
}

bool stream_buffer_busy(void)
{
    portENTER_CRITICAL(&mux);bool result=active;portEXIT_CRITICAL(&mux);return result;
}

static void status(void)
{
    portENTER_CRITICAL(&mux);
    bool a=active;
    unsigned p=pending,h=high_water,ms=period_ms;
    uint64_t n=attempts,v=valid,f=failures,d=dropped,ack=last_acked;
    int64_t first=first_capture_us,last=last_capture_us;
    portEXIT_CRITICAL(&mux);
    printf("STREAM_STATUS {\"device_id\":\"%s\",\"boot_id\":\"%08" PRIx32 "\","
           "\"active\":%s,\"period_ms\":%u,\"capacity\":%d,\"pending\":%u,\"high_water\":%u,"
           "\"attempts\":%" PRIu64 ",\"valid\":%" PRIu64 ",\"failures\":%" PRIu64 ","
           "\"dropped_new\":%" PRIu64 ",\"last_acked\":%" PRIu64 ","
           "\"first_capture_us\":%" PRId64 ",\"last_capture_us\":%" PRId64 "}\n",
           device,boot,a?"true":"false",ms,CAPACITY,p,h,n,v,f,d,ack,first,last);
    fflush(stdout);
}

static void wait_until(int64_t target)
{
    for (;;) {
        int64_t remaining=target-esp_timer_get_time();
        if (remaining<=0) return;
        TickType_t ticks=pdMS_TO_TICKS(remaining/1000);
        if (ticks) vTaskDelay(ticks);
        else esp_rom_delay_us((uint32_t)(remaining>500?500:remaining));
    }
}

static void sampling_task(void *arg)
{
    (void)arg;
    const uint8_t request[8]={1,3,0,0,0,2,0xc4,0x0b};
    ESP_ERROR_CHECK(gpio_reset_pin(18));ESP_ERROR_CHECK(gpio_reset_pin(17));
    ESP_ERROR_CHECK(uart_set_pin(SENSOR_UART,17,18,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(gpio_set_pull_mode(18,GPIO_PULLUP_ONLY));
    ESP_ERROR_CHECK(uart_set_baudrate(SENSOR_UART,9600));
    int64_t next_start=0;
    for (;;) {
        wait_until(next_start);
        portENTER_CRITICAL(&mux);
        bool go=requested;
        uint64_t seq=go?++attempts:attempts;
        unsigned ms=period_ms;
        portEXIT_CRITICAL(&mux);
        if (!go) break;
        sample_t sample={.seq=seq};
        ESP_ERROR_CHECK(uart_flush_input(SENSOR_UART));xQueueReset(uart_events);
        sample.start_us=esp_timer_get_time();
        int written=uart_write_bytes(SENSOR_UART,request,sizeof(request));
        esp_err_t sent=uart_wait_tx_done(SENSOR_UART,pdMS_TO_TICKS(1000));
        uint8_t received[256];size_t used=0;
        bench_modbus_response_t response={0};bool found=false;
        int64_t deadline=sample.start_us+500000;
        while (esp_timer_get_time()<deadline && used<sizeof(received)) {
            size_t wanted=used<9?9-used:sizeof(received)-used;
            int n=uart_read_bytes(SENSOR_UART,received+used,wanted,pdMS_TO_TICKS(10));
            if (n>0) used+=(size_t)n;
            found=bench_modbus_find_response(received,used,1,3,&response);
            if (found) break;
        }
        sample.captured_us=esp_timer_get_time();
        unsigned errors=0;uart_event_t event;
        while (xQueueReceive(uart_events,&event,0)==pdTRUE)
            if (event.type==UART_FIFO_OVF || event.type==UART_BUFFER_FULL ||
                event.type==UART_PARITY_ERR || event.type==UART_FRAME_ERR) ++errors;
        bool ok=found && !response.exception && used==9 && written==8 && sent==ESP_OK && !errors;
        if (ok) {
            memcpy(sample.raw,received,9);
            sample.registers[0]=response.registers[0];sample.registers[1]=response.registers[1];
        }
        portENTER_CRITICAL(&mux);
        if (ok) {
            ++valid;
            if (!first_capture_us) first_capture_us=sample.captured_us;
            last_capture_us=sample.captured_us;
            if (pending<CAPACITY) {
                ring[(head+pending)%CAPACITY]=sample;++pending;
                if (pending>high_water) high_water=pending;
            } else ++dropped; /* Preserve unacknowledged history; report every loss. */
        } else ++failures;
        portEXIT_CRITICAL(&mux);
        next_start=sample.start_us+(int64_t)ms*1000;
        if (next_start<sample.captured_us+5000) next_start=sample.captured_us+5000;
    }
    release();
    portENTER_CRITICAL(&mux);active=false;portEXIT_CRITICAL(&mux);
    vTaskDelete(NULL);
}

static void peek(unsigned wanted)
{
    sample_t snapshot[PEEK_MAX];
    portENTER_CRITICAL(&mux);
    unsigned count=pending<wanted?pending:wanted,total=pending;
    for (unsigned i=0;i<count;++i) snapshot[i]=ring[(head+i)%CAPACITY];
    lease_first=count?snapshot[0].seq:0;lease_last=count?snapshot[count-1].seq:0;
    portEXIT_CRITICAL(&mux);
    printf("STREAM_BATCH_BEGIN {\"device_id\":\"%s\",\"boot_id\":\"%08" PRIx32 "\",\"count\":%u,\"pending\":%u}\n",
           device,boot,count,total);
    for (unsigned i=0;i<count;++i) {
        sample_t *s=&snapshot[i];
        printf("STREAM_ROW %" PRIu64 " %" PRId64 " %" PRId64 " %u %u ",
               s->seq,s->start_us,s->captured_us,s->registers[0],s->registers[1]);
        for (unsigned j=0;j<9;++j) printf("%02X",s->raw[j]);
        puts("");
    }
    printf("STREAM_BATCH_END count=%u last_seq=%" PRIu64 "\n",count,count?snapshot[count-1].seq:0);
    fflush(stdout);
}

static void acknowledge(uint32_t ack_boot,uint64_t sequence)
{
    unsigned remove=0;bool ok=false;
    portENTER_CRITICAL(&mux);
    if (ack_boot==boot && sequence==last_acked && last_acked) ok=true;
    else if (ack_boot==boot && pending && lease_first==ring[head].seq &&
             sequence>=lease_first && sequence<=lease_last) {
        for (unsigned i=0;i<pending;++i) {
            if (ring[(head+i)%CAPACITY].seq==sequence) { remove=i+1;ok=true;break; }
            if (ring[(head+i)%CAPACITY].seq>sequence) break;
        }
        if (ok) {
            head=(head+remove)%CAPACITY;pending-=remove;last_acked=sequence;
            lease_first=lease_last=0;
        }
    }
    portEXIT_CRITICAL(&mux);
    if (ok) printf("STREAM_ACKED boot_id=%08" PRIx32 " last_seq=%" PRIu64 " removed=%u\n",boot,sequence,remove);
    else puts("STREAM_ERROR invalid_ack_no_records_removed");
    fflush(stdout);
}

bool stream_buffer_console(const char *line)
{
    if (strncmp(line,"STREAM_",7)) return false;
    int ms=0,count=0,end=0;uint32_t ack_boot;uint64_t seq;
    if (!strcmp(line,"STREAM_CLOCK")) {
        int64_t t=esp_timer_get_time();
        printf("STREAM_CLOCK device_id=%s boot_id=%08" PRIx32 " monotonic_us=%" PRId64 "\n",device,boot,t);
    } else if (!strcmp(line,"STREAM_STATUS")) status();
    else if (!strcmp(line,"STREAM_STOP")) {
        portENTER_CRITICAL(&mux);requested=false;portEXIT_CRITICAL(&mux);
        while (stream_buffer_busy()) vTaskDelay(pdMS_TO_TICKS(10));
        puts("STREAM_STOPPED cache_retained=true");status();
    } else if (sscanf(line,"STREAM_START %d %n",&ms,&end)==1 && !line[end] && ms>=40 && ms<=2000 &&
               CONFIG_UART485_PROBE_RX_GPIO==18 && CONFIG_UART485_PROBE_TX_GPIO==17) {
        if (stream_buffer_busy()) puts("STREAM_ERROR already_running");
        else {
            if (!ring) ring=calloc(CAPACITY,sizeof(*ring));
            if (!ring) puts("STREAM_ERROR allocation_failed");
            else {
                uart_dev_t *hw=UART_LL_GET_HW(SENSOR_UART);
                if (hw->conf0.loopback || hw->rs485_conf.rs485tx_rx_en)
                    puts("STREAM_ERROR internal_loopback_enabled");
                else {
                    portENTER_CRITICAL(&mux);period_ms=(unsigned)ms;requested=active=true;portEXIT_CRITICAL(&mux);
                    if (xTaskCreate(sampling_task,"sensor_buffer",4096,NULL,4,NULL)!=pdPASS) {
                        portENTER_CRITICAL(&mux);requested=active=false;portEXIT_CRITICAL(&mux);
                        puts("STREAM_ERROR task_creation_failed");
                    } else printf("STREAM_STARTED period_ms=%d capacity=%d\n",ms,CAPACITY);
                }
            }
        }
    } else if (sscanf(line,"STREAM_GET %d %n",&count,&end)==1 && !line[end] && count>=1 && count<=PEEK_MAX) peek((unsigned)count);
    else if (sscanf(line,"STREAM_ACK %" SCNx32 " %" SCNu64 " %n",&ack_boot,&seq,&end)==2 && !line[end]) acknowledge(ack_boot,seq);
    else puts("STREAM_ERROR invalid_command");
    fflush(stdout);return true;
}
