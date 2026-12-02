/* Host checks with explicit IDF doubles. These exercise the real HAL source,
 * not a board or PHM kernel; no test result here is hardware evidence. */
#include "ml_iot_hal.h"
#include "iot_errno.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

static bool installed[UART_NUM_MAX],fail_params;
static unsigned driver_installs,driver_deletes,pin_writes,read_calls,wait_calls;
static unsigned source_cursor;
static TickType_t last_wait;
static int mapped_tx,mapped_rx;
static uart_config_t last_config;
static int pin_level[GPIO_NUM_MAX];
static bool irq_enabled[GPIO_NUM_MAX];
static unsigned irq_service_installs,callbacks;
static void (*irq_callback[GPIO_NUM_MAX])(void *);
static void *irq_arg[GPIO_NUM_MAX];

bool uart_is_driver_installed(uart_port_t id) { return installed[id]; }
esp_err_t uart_driver_install(uart_port_t id,int rx,int tx,int queue,void *handle,int flags)
{
    assert(rx==2048 && tx==0 && queue==0 && !handle && !flags);
    installed[id]=true; driver_installs++; return ESP_OK;
}
esp_err_t uart_driver_delete(uart_port_t id) { installed[id]=false; driver_deletes++; return ESP_OK; }
esp_err_t uart_param_config(uart_port_t id,const uart_config_t *config)
{ (void)id; last_config=*config; return fail_params?ESP_FAIL:ESP_OK; }
esp_err_t uart_set_pin(uart_port_t id,int tx,int rx,int rts,int cts)
{ (void)id; assert(rts==UART_PIN_NO_CHANGE && cts==UART_PIN_NO_CHANGE); mapped_tx=tx; mapped_rx=rx; pin_writes++; return ESP_OK; }
int uart_read_bytes(uart_port_t id,void *data,uint32_t length,TickType_t wait)
{
    (void)id; read_calls++; last_wait=wait;
    unsigned count=length<2?length:2;
    assert(source_cursor+count<=6); memcpy(data,"abcdef"+source_cursor,count); source_cursor+=count;
    return (int)count;
}
int uart_write_bytes(uart_port_t id,const void *data,size_t length)
{ (void)id; assert(data); return (int)length; }
int uart_tx_chars(uart_port_t id,const char *data,uint32_t length)
{ (void)id; assert(data); return length<2?(int)length:2; }
esp_err_t uart_wait_tx_done(uart_port_t id,TickType_t wait)
{ (void)id; assert(wait==portMAX_DELAY); wait_calls++; return ESP_OK; }
esp_err_t uart_set_hw_flow_ctrl(uart_port_t id,int flow,int threshold)
{ (void)id; assert(flow==UART_HW_FLOWCTRL_DISABLE && threshold==0); return ESP_OK; }
esp_err_t gpio_config(const gpio_config_t *config) { assert(config->mode==GPIO_MODE_INPUT); return ESP_OK; }
esp_err_t gpio_reset_pin(gpio_num_t id) { (void)id; return ESP_OK; }
esp_err_t gpio_set_direction(gpio_num_t id,gpio_mode_t mode) { (void)id; (void)mode; return ESP_OK; }
esp_err_t gpio_set_level(gpio_num_t id,uint32_t level) { pin_level[id]=(int)level; return ESP_OK; }
int gpio_get_level(gpio_num_t id) { return pin_level[id]; }
esp_err_t gpio_install_isr_service(int flags) { assert(!flags); irq_service_installs++; return ESP_OK; }
esp_err_t gpio_set_intr_type(gpio_num_t id,gpio_int_type_t type) { (void)id; assert(type!=GPIO_INTR_DISABLE); return ESP_OK; }
esp_err_t gpio_isr_handler_add(gpio_num_t id,void (*fn)(void *),void *arg)
{ irq_callback[id]=fn; irq_arg[id]=arg; return ESP_OK; }
esp_err_t gpio_isr_handler_remove(gpio_num_t id) { irq_callback[id]=NULL; return ESP_OK; }
esp_err_t gpio_intr_enable(gpio_num_t id) { irq_enabled[id]=true; return ESP_OK; }
esp_err_t gpio_intr_disable(gpio_num_t id) { irq_enabled[id]=false; return ESP_OK; }
static void callback(char *arg) { assert(!strcmp(arg,"irq")); callbacks++; }

int main(void)
{
    IotUartAttribute attr={.baudRate=9600,.dataBits=IOT_UART_DATA_BIT_8,
        .stopBits=IOT_UART_STOP_BIT_1,.parity=IOT_UART_PARITY_EVEN,
        .rxBlock=IOT_UART_BLOCK_STATE_BLOCK,.txBlock=IOT_UART_BLOCK_STATE_BLOCK};
    assert(ml_iot_hal_contract_selftest());
    assert(!driver_installs && !pin_writes); /* No protected call touched IDF. */
    assert(IoTUartInit(1,&attr)!=IOT_SUCCESS); /* Must configure board pins first. */
    assert(ml_iot_hal_configure_uart(1,12,11));
    assert(!ml_iot_hal_configure_uart(2,12,17));
    assert(!ml_iot_hal_allow_gpio(11));
    assert(IoTUartInit(1,&attr)==IOT_SUCCESS);
    assert(mapped_tx==12 && mapped_rx==11 && last_config.parity==UART_PARITY_EVEN);
    assert(last_config.data_bits==UART_DATA_8_BITS && last_config.stop_bits==UART_STOP_BITS_1);
    unsigned char data[6]={0};
    assert(IoTUartRead(1,data,sizeof(data))==6 && !memcmp(data,"abcdef",6));
    assert(read_calls==3 && last_wait==portMAX_DELAY); /* Partial driver reads accumulate once. */
    assert(IoTUartWrite(1,data,sizeof(data))==6 && wait_calls==1);
    assert(IoTUartSetFlowCtrl(1,IOT_FLOW_CTRL_RTS_CTS)!=IOT_SUCCESS);
    assert(IoTUartSetFlowCtrl(1,IOT_FLOW_CTRL_NONE)==IOT_SUCCESS);
    assert(IoTUartDeinit(1)==IOT_SUCCESS && !installed[1]);
    assert(IoTUartRead(1,data,1)==-1);

    attr.rxBlock=IOT_UART_BLOCK_STATE_NONE_BLOCK; attr.txBlock=IOT_UART_BLOCK_STATE_NONE_BLOCK;
    assert(IoTUartInit(1,&attr)==IOT_SUCCESS);
    read_calls=0; source_cursor=0;
    assert(IoTUartRead(1,data,sizeof(data))==2 && read_calls==1 && last_wait==0);
    assert(IoTUartWrite(1,data,sizeof(data))==2 && wait_calls==1); /* Partial FIFO write is visible. */
    assert(IoTUartRead(1,data,UINT_MAX)==-1 && IoTUartWrite(1,NULL,1)==-1);
    assert(IoTUartDeinit(1)==IOT_SUCCESS);
    fail_params=true;
    assert(IoTUartInit(1,&attr)!=IOT_SUCCESS && !installed[1]); /* Clean up on parameter failure. */
    fail_params=false;
    assert(driver_installs==driver_deletes);

    assert(ml_iot_hal_allow_gpio(16) && IoTGpioInit(16)==IOT_SUCCESS);
    assert(!ml_iot_hal_configure_uart(2,16,17));
    assert(IoTGpioSetOutputVal(16,IOT_GPIO_VALUE1)!=IOT_SUCCESS);
    assert(IoTGpioSetDir(16,IOT_GPIO_DIR_OUT)==IOT_SUCCESS);
    assert(IoTGpioSetOutputVal(16,IOT_GPIO_VALUE1)==IOT_SUCCESS);
    IotGpioValue value=IOT_GPIO_VALUE0;
    assert(IoTGpioGetOutputVal(16,&value)==IOT_SUCCESS && value==IOT_GPIO_VALUE1);
    assert(IoTGpioGetDir(16,NULL)!=IOT_SUCCESS);
    assert(IoTGpioSetDir(16,IOT_GPIO_DIR_IN)==IOT_SUCCESS);
    assert(IoTGpioRegisterIsrFunc(16,IOT_INT_TYPE_EDGE,IOT_GPIO_EDGE_RISE_LEVEL_HIGH,callback,"irq")==IOT_SUCCESS);
    assert(irq_enabled[16] && irq_service_installs==1);
    irq_callback[16](irq_arg[16]); assert(callbacks==1);
    assert(IoTGpioSetIsrMask(16,1)==IOT_SUCCESS && !irq_enabled[16]);
    assert(IoTGpioSetIsrMode(16,IOT_INT_TYPE_EDGE,IOT_GPIO_EDGE_FALL_LEVEL_LOW)==IOT_SUCCESS && !irq_enabled[16]);
    assert(IoTGpioSetIsrMask(16,0)==IOT_SUCCESS && irq_enabled[16]);
    assert(IoTGpioSetIsrMask(16,2)!=IOT_SUCCESS);
    assert(IoTGpioDeinit(16)==IOT_SUCCESS && !irq_enabled[16] && !irq_callback[16]);
    assert(IoTGpioGetInputVal(16,&value)!=IOT_SUCCESS);
    puts("IoT HAL host checks passed: UART partial reads/writes, cleanup, pin ownership, GPIO IRQ mask/unmask (IDF doubles, not hardware)");
    return 0;
}
