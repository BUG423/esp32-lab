#ifndef TEST_UART_H
#define TEST_UART_H
#include "idf_types.h"
#define UART_NUM_MAX 3
#define UART_PIN_NO_CHANGE (-1)
typedef int uart_port_t;
typedef enum { UART_DATA_5_BITS,UART_DATA_6_BITS,UART_DATA_7_BITS,UART_DATA_8_BITS } uart_word_length_t;
typedef enum { UART_PARITY_DISABLE,UART_PARITY_ODD,UART_PARITY_EVEN } uart_parity_t;
typedef enum { UART_STOP_BITS_1=1,UART_STOP_BITS_2=3 } uart_stop_bits_t;
enum { UART_HW_FLOWCTRL_DISABLE,UART_SCLK_DEFAULT=0 };
typedef struct { int baud_rate; uart_word_length_t data_bits; uart_parity_t parity; uart_stop_bits_t stop_bits; int flow_ctrl,source_clk; } uart_config_t;
bool uart_is_driver_installed(uart_port_t id);
esp_err_t uart_driver_install(uart_port_t id,int rx,int tx,int queue,void *handle,int flags);
esp_err_t uart_driver_delete(uart_port_t id);
esp_err_t uart_param_config(uart_port_t id,const uart_config_t *config);
esp_err_t uart_set_pin(uart_port_t id,int tx,int rx,int rts,int cts);
int uart_read_bytes(uart_port_t id,void *data,uint32_t length,TickType_t wait);
int uart_write_bytes(uart_port_t id,const void *data,size_t length);
int uart_tx_chars(uart_port_t id,const char *data,uint32_t length);
esp_err_t uart_wait_tx_done(uart_port_t id,TickType_t wait);
esp_err_t uart_set_hw_flow_ctrl(uart_port_t id,int flow,int threshold);
#endif
