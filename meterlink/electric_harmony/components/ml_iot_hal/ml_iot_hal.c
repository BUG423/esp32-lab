/* ESP-IDF implementation of the actual OpenHarmony 3.2 public IoT HAL UART
 * and GPIO interfaces. Headers are imported unchanged from the official
 * iothardware_peripheral repository; this is not a PHM runtime backend. */
#include "ml_iot_hal.h"
#include "iot_errno.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include <limits.h>
#include <stddef.h>
#include <string.h>

typedef struct {
    bool configured, initialized, read_block, write_block;
    int tx,rx;
} port_state_t;
typedef struct {
    bool allowed, initialized, irq_registered, irq_masked;
    IotGpioDir direction;
    IotGpioValue output;
    gpio_int_type_t irq_type;
    GpioIsrCallbackFunc callback;
    char *callback_arg;
} pin_state_t;
static port_state_t s_uart[UART_NUM_MAX];
static pin_state_t s_gpio[GPIO_NUM_MAX];
static bool s_isr_service;

static bool safe_pin(unsigned int pin)
{
    if (pin>=GPIO_NUM_MAX || !GPIO_IS_VALID_OUTPUT_GPIO((int)pin)) return false;
    /* WROOM-1 N16R8: memory uses 26..37; also reserve boot/USB/console/JTAG. */
    if (pin==0 || pin==3 || pin==19 || pin==20 || (pin>=26 && pin<=37) ||
        (pin>=39 && pin<=46)) return false;
    return true;
}
static bool pin_used_by_uart(unsigned int pin)
{
    for (unsigned id=1;id<UART_NUM_MAX;id++) {
        if (s_uart[id].configured &&
            (s_uart[id].tx==(int)pin || s_uart[id].rx==(int)pin)) return true;
    }
    return false;
}
bool ml_iot_hal_allow_gpio(unsigned int pin)
{
    if (!safe_pin(pin) || pin_used_by_uart(pin)) return false;
    s_gpio[pin].allowed=true; return true;
}
bool ml_iot_hal_configure_uart(unsigned int id,int tx,int rx)
{
    if (id==0 || id>=UART_NUM_MAX || tx<0 || rx<0 || tx==rx ||
        !safe_pin((unsigned)tx) || !safe_pin((unsigned)rx)) return false;
    if (s_uart[id].initialized || s_gpio[tx].allowed || s_gpio[rx].allowed) return false;
    for (unsigned other=1;other<UART_NUM_MAX;other++) {
        if (other==id || !s_uart[other].configured) continue;
        if (s_uart[other].tx==tx || s_uart[other].tx==rx ||
            s_uart[other].rx==tx || s_uart[other].rx==rx) return false;
    }
    s_uart[id]=(port_state_t){.configured=true,.tx=tx,.rx=rx}; return true;
}
static bool valid_port(unsigned int id)
{ return id>0 && id<UART_NUM_MAX && s_uart[id].initialized; }
unsigned int IoTUartInit(unsigned int id,const IotUartAttribute *param)
{
    if (id==0 || id>=UART_NUM_MAX || !param || !s_uart[id].configured ||
        s_uart[id].initialized || uart_is_driver_installed((uart_port_t)id)) return IOT_FAILURE;
    if (param->baudRate==0 || param->baudRate>5000000 ||
        param->dataBits<IOT_UART_DATA_BIT_5 || param->dataBits>IOT_UART_DATA_BIT_8 ||
        (param->parity!=IOT_UART_PARITY_NONE && param->parity!=IOT_UART_PARITY_ODD &&
         param->parity!=IOT_UART_PARITY_EVEN) ||
        (param->stopBits!=IOT_UART_STOP_BIT_1 && param->stopBits!=IOT_UART_STOP_BIT_2) ||
        (param->rxBlock!=IOT_UART_BLOCK_STATE_NONE_BLOCK && param->rxBlock!=IOT_UART_BLOCK_STATE_BLOCK) ||
        (param->txBlock!=IOT_UART_BLOCK_STATE_NONE_BLOCK && param->txBlock!=IOT_UART_BLOCK_STATE_BLOCK))
        return IOT_FAILURE;
    uart_config_t config={
        .baud_rate=(int)param->baudRate,
        .data_bits=(uart_word_length_t)(UART_DATA_5_BITS+param->dataBits-IOT_UART_DATA_BIT_5),
        .parity=param->parity==IOT_UART_PARITY_NONE?UART_PARITY_DISABLE:
            (param->parity==IOT_UART_PARITY_ODD?UART_PARITY_ODD:UART_PARITY_EVEN),
        .stop_bits=param->stopBits==IOT_UART_STOP_BIT_1?UART_STOP_BITS_1:UART_STOP_BITS_2,
        .flow_ctrl=UART_HW_FLOWCTRL_DISABLE,.source_clk=UART_SCLK_DEFAULT,
    };
    /* No TX ring: uart_tx_chars can provide actual nonblocking partial writes. */
    esp_err_t result=uart_driver_install((uart_port_t)id,2048,0,0,NULL,0);
    if (result!=ESP_OK) return IOT_FAILURE;
    result=uart_param_config((uart_port_t)id,&config);
    if (result==ESP_OK) result=uart_set_pin((uart_port_t)id,s_uart[id].tx,s_uart[id].rx,
        UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE);
    if (result!=ESP_OK) { uart_driver_delete((uart_port_t)id); return IOT_FAILURE; }
    s_uart[id].initialized=true;
    s_uart[id].read_block=param->rxBlock==IOT_UART_BLOCK_STATE_BLOCK;
    s_uart[id].write_block=param->txBlock==IOT_UART_BLOCK_STATE_BLOCK;
    return IOT_SUCCESS;
}
int IoTUartRead(unsigned int id,unsigned char *data,unsigned int length)
{
    if (!valid_port(id) || !data || !length || length>INT_MAX) return -1;
    unsigned int received=0;
    do {
        int count=uart_read_bytes((uart_port_t)id,data+received,length-received,
            s_uart[id].read_block?portMAX_DELAY:0);
        if (count<0) return -1;
        received+=(unsigned)count;
        if (!s_uart[id].read_block) break;
    } while (received<length);
    return (int)received;
}
int IoTUartWrite(unsigned int id,const unsigned char *data,unsigned int length)
{
    if (!valid_port(id) || !data || !length || length>INT_MAX) return -1;
    if (!s_uart[id].write_block) return uart_tx_chars((uart_port_t)id,(const char *)data,length);
    int count=uart_write_bytes((uart_port_t)id,data,length);
    if (count<0 || uart_wait_tx_done((uart_port_t)id,portMAX_DELAY)!=ESP_OK) return -1;
    return count;
}
unsigned int IoTUartDeinit(unsigned int id)
{
    if (!valid_port(id) || uart_driver_delete((uart_port_t)id)!=ESP_OK) return IOT_FAILURE;
    gpio_reset_pin((gpio_num_t)s_uart[id].tx); gpio_reset_pin((gpio_num_t)s_uart[id].rx);
    s_uart[id].initialized=false; return IOT_SUCCESS;
}
unsigned int IoTUartSetFlowCtrl(unsigned int id,IotFlowCtrl flow)
{
    /* No RTS/CTS pins are mapped by this board profile. */
    if (!valid_port(id) || flow!=IOT_FLOW_CTRL_NONE) return IOT_FAILURE;
    return uart_set_hw_flow_ctrl((uart_port_t)id,UART_HW_FLOWCTRL_DISABLE,0)==ESP_OK?
        IOT_SUCCESS:IOT_FAILURE;
}
static bool valid_gpio(unsigned int id)
{ return id<GPIO_NUM_MAX && s_gpio[id].allowed && s_gpio[id].initialized; }
unsigned int IoTGpioInit(unsigned int id)
{
    if (id>=GPIO_NUM_MAX || !s_gpio[id].allowed || s_gpio[id].initialized) return IOT_FAILURE;
    const gpio_config_t config={.pin_bit_mask=1ULL<<id,.mode=GPIO_MODE_INPUT,
        .pull_up_en=GPIO_PULLUP_DISABLE,.pull_down_en=GPIO_PULLDOWN_DISABLE,.intr_type=GPIO_INTR_DISABLE};
    if (gpio_config(&config)!=ESP_OK) return IOT_FAILURE;
    s_gpio[id].initialized=true; s_gpio[id].direction=IOT_GPIO_DIR_IN; return IOT_SUCCESS;
}
unsigned int IoTGpioSetDir(unsigned int id,IotGpioDir dir)
{
    if (!valid_gpio(id) || (dir!=IOT_GPIO_DIR_IN && dir!=IOT_GPIO_DIR_OUT)) return IOT_FAILURE;
    if (gpio_set_direction((gpio_num_t)id,dir==IOT_GPIO_DIR_IN?GPIO_MODE_INPUT:GPIO_MODE_OUTPUT)!=ESP_OK)
        return IOT_FAILURE;
    s_gpio[id].direction=dir; return IOT_SUCCESS;
}
unsigned int IoTGpioGetDir(unsigned int id,IotGpioDir *dir)
{
    if (!valid_gpio(id) || !dir) return IOT_FAILURE;
    *dir=s_gpio[id].direction; return IOT_SUCCESS;
}
unsigned int IoTGpioSetOutputVal(unsigned int id,IotGpioValue value)
{
    if (!valid_gpio(id) || s_gpio[id].direction!=IOT_GPIO_DIR_OUT ||
        (value!=IOT_GPIO_VALUE0 && value!=IOT_GPIO_VALUE1)) return IOT_FAILURE;
    if (gpio_set_level((gpio_num_t)id,(uint32_t)value)!=ESP_OK) return IOT_FAILURE;
    s_gpio[id].output=value; return IOT_SUCCESS;
}
unsigned int IoTGpioGetOutputVal(unsigned int id,IotGpioValue *value)
{
    if (!valid_gpio(id) || !value || s_gpio[id].direction!=IOT_GPIO_DIR_OUT) return IOT_FAILURE;
    *value=s_gpio[id].output; return IOT_SUCCESS;
}
unsigned int IoTGpioGetInputVal(unsigned int id,IotGpioValue *value)
{
    if (!valid_gpio(id) || !value) return IOT_FAILURE;
    *value=gpio_get_level((gpio_num_t)id)?IOT_GPIO_VALUE1:IOT_GPIO_VALUE0; return IOT_SUCCESS;
}
static gpio_int_type_t interrupt_type(IotGpioIntType type,IotGpioIntPolarity polarity)
{
    if ((type!=IOT_INT_TYPE_EDGE && type!=IOT_INT_TYPE_LEVEL) ||
        (polarity!=IOT_GPIO_EDGE_FALL_LEVEL_LOW && polarity!=IOT_GPIO_EDGE_RISE_LEVEL_HIGH))
        return GPIO_INTR_DISABLE;
    if (type==IOT_INT_TYPE_EDGE) return polarity==IOT_GPIO_EDGE_FALL_LEVEL_LOW?GPIO_INTR_NEGEDGE:GPIO_INTR_POSEDGE;
    return polarity==IOT_GPIO_EDGE_FALL_LEVEL_LOW?GPIO_INTR_LOW_LEVEL:GPIO_INTR_HIGH_LEVEL;
}
static void gpio_callback(void *arg)
{
    const pin_state_t *state=arg;
    if (state->callback) state->callback(state->callback_arg);
}
unsigned int IoTGpioRegisterIsrFunc(unsigned int id,IotGpioIntType type,IotGpioIntPolarity polarity,
                                  GpioIsrCallbackFunc callback,char *arg)
{
    const gpio_int_type_t mode=interrupt_type(type,polarity);
    if (!valid_gpio(id) || !callback || s_gpio[id].irq_registered || mode==GPIO_INTR_DISABLE)
        return IOT_FAILURE;
    if (!s_isr_service) {
        esp_err_t result=gpio_install_isr_service(0);
        if (result!=ESP_OK && result!=ESP_ERR_INVALID_STATE) return IOT_FAILURE;
        s_isr_service=true;
    }
    s_gpio[id].callback=callback; s_gpio[id].callback_arg=arg;
    if (gpio_set_intr_type((gpio_num_t)id,mode)!=ESP_OK ||
        gpio_isr_handler_add((gpio_num_t)id,gpio_callback,&s_gpio[id])!=ESP_OK) {
        gpio_intr_disable((gpio_num_t)id); s_gpio[id].callback=NULL; return IOT_FAILURE;
    }
    s_gpio[id].irq_registered=true; s_gpio[id].irq_masked=false; s_gpio[id].irq_type=mode;
    if (gpio_intr_enable((gpio_num_t)id)!=ESP_OK) { IoTGpioUnregisterIsrFunc(id); return IOT_FAILURE; }
    return IOT_SUCCESS;
}
unsigned int IoTGpioUnregisterIsrFunc(unsigned int id)
{
    if (!valid_gpio(id) || !s_gpio[id].irq_registered) return IOT_FAILURE;
    gpio_intr_disable((gpio_num_t)id);
    if (gpio_isr_handler_remove((gpio_num_t)id)!=ESP_OK) return IOT_FAILURE;
    s_gpio[id].irq_registered=false; s_gpio[id].callback=NULL;
    /* The service is shared; never uninstall another driver's ISR service. */
    return IOT_SUCCESS;
}
unsigned int IoTGpioSetIsrMask(unsigned int id,unsigned char mask)
{
    if (!valid_gpio(id) || !s_gpio[id].irq_registered || mask>1) return IOT_FAILURE;
    esp_err_t result=mask?gpio_intr_disable((gpio_num_t)id):gpio_intr_enable((gpio_num_t)id);
    if (result!=ESP_OK) return IOT_FAILURE;
    s_gpio[id].irq_masked=mask!=0; return IOT_SUCCESS;
}
unsigned int IoTGpioSetIsrMode(unsigned int id,IotGpioIntType type,IotGpioIntPolarity polarity)
{
    const gpio_int_type_t mode=interrupt_type(type,polarity);
    if (!valid_gpio(id) || !s_gpio[id].irq_registered || mode==GPIO_INTR_DISABLE) return IOT_FAILURE;
    gpio_intr_disable((gpio_num_t)id);
    if (gpio_set_intr_type((gpio_num_t)id,mode)!=ESP_OK) return IOT_FAILURE;
    s_gpio[id].irq_type=mode;
    return s_gpio[id].irq_masked || gpio_intr_enable((gpio_num_t)id)==ESP_OK?IOT_SUCCESS:IOT_FAILURE;
}
unsigned int IoTGpioDeinit(unsigned int id)
{
    if (!valid_gpio(id)) return IOT_FAILURE;
    if (s_gpio[id].irq_registered && IoTGpioUnregisterIsrFunc(id)!=IOT_SUCCESS) return IOT_FAILURE;
    if (gpio_reset_pin((gpio_num_t)id)!=ESP_OK) return IOT_FAILURE;
    memset(&s_gpio[id],0,sizeof(s_gpio[id])); return IOT_SUCCESS;
}
bool ml_iot_hal_contract_selftest(void)
{
    const IotUartAttribute uart={.baudRate=9600,.dataBits=IOT_UART_DATA_BIT_8,
        .stopBits=IOT_UART_STOP_BIT_1,.parity=IOT_UART_PARITY_NONE};
    unsigned char byte=0;
    return IoTUartInit(0,&uart)!=IOT_SUCCESS &&
        IoTUartInit(UART_NUM_MAX,&uart)!=IOT_SUCCESS &&
        IoTUartInit(1,NULL)!=IOT_SUCCESS &&
        IoTUartRead(UART_NUM_MAX,&byte,1)==-1 &&
        IoTUartWrite(UART_NUM_MAX,&byte,1)==-1 &&
        !ml_iot_hal_configure_uart(1,19,20) &&
        !ml_iot_hal_allow_gpio(35) &&
        IoTGpioInit(GPIO_NUM_MAX)!=IOT_SUCCESS &&
        IoTGpioGetInputVal(GPIO_NUM_MAX,NULL)!=IOT_SUCCESS;
}
