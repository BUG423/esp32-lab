#include "meter_app.h"
#include "meter_ir.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <string.h>

static int s_uart;
static bool s_ir;
static const char *TAG="meter_bus";

static esp_err_t output(int pin,int level)
{
    if(pin<0) return ESP_OK;
    if(!GPIO_IS_VALID_OUTPUT_GPIO(pin)) return ESP_ERR_INVALID_ARG;
    esp_err_t e=gpio_set_level(pin,level);
    if(e!=ESP_OK) return e;
    return gpio_set_direction(pin,GPIO_MODE_OUTPUT);
}
void ml_bus_power(bool on)
{
    if(s_ir) (void)meter_ir_set_enabled(on);
    else {
#if CONFIG_METERLINK_RS485_POWER_GPIO >= 0
        (void)gpio_set_level(CONFIG_METERLINK_RS485_POWER_GPIO,on);
#endif
    }
}
esp_err_t ml_bus_init(const ml_profile_t *p)
{
    s_ir=p->infrared;
    s_uart=s_ir?CONFIG_METERLINK_IR_UART_PORT:CONFIG_METERLINK_UART_PORT;
    uart_config_t c={.baud_rate=p->baud,.data_bits=UART_DATA_8_BITS,
        .stop_bits=p->stop_bits==2?UART_STOP_BITS_2:UART_STOP_BITS_1,
        .parity=p->parity=='E'?UART_PARITY_EVEN:p->parity=='O'?UART_PARITY_ODD:UART_PARITY_DISABLE,
        .flow_ctrl=UART_HW_FLOWCTRL_DISABLE,.source_clk=UART_SCLK_DEFAULT};
    esp_err_t e;
    if(s_ir) {
        if((e=meter_ir_init())!=ESP_OK) return e;
        if((e=uart_param_config(s_uart,&c))!=ESP_OK) return e;
    } else {
        if((e=output(CONFIG_METERLINK_RS485_POWER_GPIO,0))!=ESP_OK) return e;
        if((e=uart_param_config(s_uart,&c))!=ESP_OK) return e;
        if((e=uart_set_pin(s_uart,CONFIG_METERLINK_UART_TX_GPIO,
            CONFIG_METERLINK_UART_RX_GPIO,CONFIG_METERLINK_UART_RTS_GPIO<0?
                UART_PIN_NO_CHANGE:CONFIG_METERLINK_UART_RTS_GPIO,UART_PIN_NO_CHANGE))!=ESP_OK) return e;
        if((e=uart_driver_install(s_uart,CONFIG_METERLINK_UART_RX_BUFFER,0,0,NULL,0))!=ESP_OK) return e;
        if(CONFIG_METERLINK_UART_RTS_GPIO>=0 &&
           (e=uart_set_mode(s_uart,UART_MODE_RS485_HALF_DUPLEX))!=ESP_OK) return e;
    }
    return ESP_OK;
}

static esp_err_t transact(const ml_profile_t *p,const meter_read_spec_t *s,ml_record_t *r)
{
    uint8_t request[32],response[METER_DLT645_MAX_FRAME],chunk[128];
    size_t n=0;
    if(!meter_read_build(s,request+4,sizeof(request)-4,&n)) return ESP_ERR_INVALID_ARG;
    unsigned wake=s->protocol==METER_PROTO_MODBUS?0:p->wake_bytes;
    memset(request,0xfe,4);
    /* At least t3.5; high baud rates use the Modbus 1.75 ms minimum. */
    unsigned bits=1+8+(p->parity!='N')+p->stop_bits;
    unsigned gap_us=p->baud>19200?1750:(3500000u*bits+(unsigned)p->baud-1)/(unsigned)p->baud;
    vTaskDelay(pdMS_TO_TICKS((gap_us+999)/1000+1));
    ESP_RETURN_ON_ERROR(uart_flush_input(s_uart),TAG,"flush");
    if(uart_write_bytes(s_uart,request+4-wake,n+wake)!=(int)(n+wake)) return ESP_FAIL;
    ESP_RETURN_ON_ERROR(uart_wait_tx_done(s_uart,pdMS_TO_TICKS(p->timeout_ms)),TAG,"TX");
    int64_t deadline=esp_timer_get_time()+(int64_t)p->timeout_ms*1000;
    int64_t last_rx=0;
    size_t used=0;
    meter_dlt645_stream_t stream;
    meter_dlt645_stream_init(&stream);
    while(esp_timer_get_time()<deadline) {
        int count=uart_read_bytes(s_uart,chunk,sizeof(chunk),pdMS_TO_TICKS(1));
        if(count<0) return ESP_FAIL;
        if(count>0) {
            last_rx=esp_timer_get_time();
            if(s->protocol==METER_PROTO_MODBUS) {
                if(used+(size_t)count>sizeof(response)) return ESP_ERR_INVALID_SIZE;
                memcpy(response+used,chunk,(size_t)count); used+=(size_t)count;
            } else {
                if(!meter_dlt645_stream_push(&stream,chunk,(size_t)count)) return ESP_ERR_INVALID_SIZE;
                for(;;) {
                    size_t len=0;
                    meter_dlt645_stream_result_t next=meter_dlt645_stream_next(&stream,response,sizeof(response),&len);
                    if(next==METER_DLT645_STREAM_EMPTY) break;
                    if(next!=METER_DLT645_STREAM_FRAME) continue;
                    size_t raw_len=0;
                    meter_read_result_t result=meter_read_parse(s,response,len,r->raw,sizeof(r->raw),&raw_len,&r->exception);
                    if(result==METER_READ_MORE) return ESP_ERR_NOT_SUPPORTED;
                    if(result==METER_READ_EXCEPTION) return ESP_ERR_INVALID_RESPONSE;
                    if(result==METER_READ_OK) { r->raw_len=(uint16_t)raw_len; return ESP_OK; }
                }
            }
        }
        if(s->protocol==METER_PROTO_MODBUS && used && esp_timer_get_time()-last_rx>gap_us) {
            size_t raw_len=0;
            meter_read_result_t result=meter_read_parse(s,response,used,r->raw,sizeof(r->raw),&raw_len,&r->exception);
            if(result==METER_READ_OK) { r->raw_len=(uint16_t)raw_len; return ESP_OK; }
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t ml_bus_poll(const ml_profile_t *p,size_t point,ml_record_t *r)
{
    if(!p || !r || point>=p->count || !p->enabled) return ESP_ERR_INVALID_ARG;
    memset(r,0,sizeof(*r)); r->version=1; r->point=(uint8_t)point;
    strcpy(r->profile_revision,p->revision); strcpy(r->meter_id,p->id);
    strcpy(r->point_name,p->points[point].name); strcpy(r->unit,p->points[point].unit);
    r->scale=p->points[point].scale;
    r->protocol=(uint8_t)p->points[point].spec.protocol; r->infrared=p->infrared;
    esp_err_t e=ESP_FAIL;
    for(int i=0;i<=p->retries;i++) {
        e=transact(p,&p->points[point].spec,r);
        if(e==ESP_OK || r->exception || e==ESP_ERR_NOT_SUPPORTED) break;
        if(i<p->retries) vTaskDelay(pdMS_TO_TICKS(100));
    }
    if(e==ESP_OK && p->points[point].spec.encoding!=METER_VALUE_RAW) {
        r->value_valid=meter_read_value(&p->points[point].spec,r->raw,r->raw_len,&r->value);
        if(!r->value_valid) e=ESP_ERR_INVALID_RESPONSE;
    }
    r->sampled_at=ml_time_now(&r->time_quality); r->status=e;
    return e;
}
void ml_bus_monitor(void)
{
    uint8_t data[128]; ml_bus_power(true);
    ESP_LOGW(TAG,"profile disabled: receive-only monitor on UART%d",s_uart);
    for(;;) {
        int n=uart_read_bytes(s_uart,data,sizeof(data),pdMS_TO_TICKS(250));
        if(n>0) ESP_LOG_BUFFER_HEX_LEVEL(TAG,data,n,ESP_LOG_INFO);
    }
}
