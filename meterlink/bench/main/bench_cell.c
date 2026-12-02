#include "bench_cell.h"
#include "sdkconfig.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define CELL_UART UART_NUM_2
#ifdef CONFIG_UART485_ENABLE_CELL_BRIDGE
/* ML307R MQTT payload <=1024 bytes plus AT framing/topic. */
#define CELL_COMMAND_MAX 1280
#else
#define CELL_COMMAND_MAX 600
#endif
static const char *TAG = "meterlink_cell";
static QueueHandle_t s_commands;
typedef struct {
    int baud;
    int rx;
    int tx;
    int ending;
    bool escape;
    char command[CELL_COMMAND_MAX];
} cell_command_t;

static void cell_task(void *arg)
{
    (void)arg;
    int rx = 11, tx = 12, baud = 115200, ending = 1;
    uart_config_t cfg = {
        .baud_rate = baud, .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(CELL_UART, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(CELL_UART, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(gpio_set_pull_mode(rx, GPIO_PULLUP_ONLY));
    ESP_ERROR_CHECK(uart_driver_install(CELL_UART, 4096, 0, 0, NULL, 0));
    ESP_LOGI(TAG, "CELL_READY rx_gpio=%d tx_gpio=%d baud=%d", rx, tx, baud);
    for (;;) {
        cell_command_t command;
        if (xQueueReceive(s_commands, &command, 0) == pdTRUE) {
            ESP_ERROR_CHECK(uart_wait_tx_done(CELL_UART, pdMS_TO_TICKS(1000)));
            if (command.baud) {
                baud = command.baud;
                ESP_ERROR_CHECK(uart_set_baudrate(CELL_UART, baud));
                ESP_LOGI(TAG, "CELL_BAUD baud=%d", baud);
            } else if (command.rx) {
                ESP_ERROR_CHECK(gpio_reset_pin(tx));
                ESP_ERROR_CHECK(gpio_reset_pin(rx));
                rx = command.rx; tx = command.tx;
                ESP_ERROR_CHECK(uart_set_pin(CELL_UART, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
                ESP_ERROR_CHECK(gpio_set_pull_mode(rx, GPIO_PULLUP_ONLY));
                ESP_LOGI(TAG, "CELL_PINS rx_gpio=%d tx_gpio=%d", rx, tx);
            } else if (command.ending) {
                ending = command.ending;
                ESP_LOGI(TAG, "CELL_ENDING mode=%s", ending == 1 ? "CR" : "CRLF");
            } else if (command.escape) {
                /* TCP/IP manual V5.0.0 section 3.13: isolated +++, no AT or CR. */
                ESP_LOGI(TAG, "CELL_ESCAPE_BEGIN guard_ms=1500");
                vTaskDelay(pdMS_TO_TICKS(1500));
                int sent = uart_write_bytes(CELL_UART, "+++", 3);
                ESP_ERROR_CHECK(uart_wait_tx_done(CELL_UART, pdMS_TO_TICKS(1000)));
                ESP_LOGI(TAG, "CELL_TX bytes=%d baud=%d rx_gpio=%d tx_gpio=%d kind=escape", sent, baud, rx, tx);
                vTaskDelay(pdMS_TO_TICKS(1500));
                ESP_LOGI(TAG, "CELL_ESCAPE_END guard_ms=1500");
            } else {
                size_t size = strlen(command.command);
                int sent = uart_write_bytes(CELL_UART, command.command, size);
                int tail = uart_write_bytes(CELL_UART, ending == 1 ? "\r" : "\r\n", ending);
                ESP_LOGI(TAG, "CELL_TX bytes=%d baud=%d rx_gpio=%d tx_gpio=%d ending=%s",
                         sent + tail, baud, rx, tx, ending == 1 ? "CR" : "CRLF");
            }
        }
        uint8_t bytes[96];
        int size = uart_read_bytes(CELL_UART, bytes, sizeof(bytes), pdMS_TO_TICKS(20));
        if (size > 0) {
            char hex[sizeof(bytes) * 2 + 1];
            static const char digits[] = "0123456789ABCDEF";
            for (int i = 0; i < size; ++i) {
                hex[i * 2] = digits[bytes[i] >> 4];
                hex[i * 2 + 1] = digits[bytes[i] & 15];
            }
            hex[size * 2] = 0;
            ESP_LOGI(TAG, "CELL_RX_HEX %s", hex);
        }
    }
}

bool bench_cell_console(const char *line)
{
    cell_command_t command = {0};
    int end = 0;
    if (strncmp(line, "CELL_BAUD ", 10) == 0) {
        if (sscanf(line, "CELL_BAUD %d %n", &command.baud, &end) != 1 || line[end] ||
            command.baud < 1200 || command.baud > 921600) {
            ESP_LOGW(TAG, "CELL_INVALID baud"); return true;
        }
    } else if (strncmp(line, "CELL_PINS ", 10) == 0) {
        if (sscanf(line, "CELL_PINS %d %d %n", &command.rx, &command.tx, &end) != 2 || line[end] ||
            !((command.rx == 11 && command.tx == 12) || (command.rx == 12 && command.tx == 11))) {
            ESP_LOGW(TAG, "CELL_INVALID pins"); return true;
        }
    } else if (strcmp(line, "CELL_ENDING CR") == 0) {
        command.ending = 1;
    } else if (strcmp(line, "CELL_ENDING CRLF") == 0) {
        command.ending = 2;
    } else if (strcmp(line, "CELL_ESCAPE") == 0) {
        command.escape = true;
    } else if (strncmp(line, "CELL AT", 7) == 0) {
        if (strlen(line + 5) >= sizeof(command.command)) {
            ESP_LOGW(TAG, "CELL_INVALID length"); return true;
        }
        strcpy(command.command, line + 5);
    } else return false;
    if (xQueueSend(s_commands, &command, 0) != pdTRUE) ESP_LOGW(TAG, "CELL_QUEUE_FULL");
    return true;
}

void bench_cell_start(void)
{
    s_commands = xQueueCreate(4, sizeof(cell_command_t));
    assert(s_commands);
    ESP_ERROR_CHECK(xTaskCreate(cell_task, "cell_uart", 4096, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
