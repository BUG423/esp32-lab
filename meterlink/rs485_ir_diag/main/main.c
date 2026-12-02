/* Local UART diagnostics only. No automatic polling or network tasks. */
#include <assert.h>
#include <ctype.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_err.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define BUS UART_NUM_1
#define MAX_BYTES 256
#ifdef CONFIG_APP_BUILD_TYPE_RAM
#define DIAG_RUNTIME "ram"
#else
#define DIAG_RUNTIME "flash"
#endif
typedef struct {
    char type, parity;
    int baud, rx, tx, stop_bits;
    unsigned length;
    uint8_t bytes[MAX_BYTES];
} command_t;
static QueueHandle_t commands, events;
static char device[24], boot[9];
static volatile uint32_t rx_edges;
static void IRAM_ATTR rx_edge(void *unused) { (void)unused;++rx_edges; }

static void status(const char *event, const command_t *c,
                   uint64_t tx, uint64_t rx, uint64_t errors)
{
    printf("{\"event\":\"%s\",\"device_id\":\"%s\",\"boot_id\":\"%s\","
           "\"mono_us\":%" PRId64 ",\"baud\":%d,\"parity\":\"%c\","
           "\"rx_gpio\":%d,\"tx_gpio\":%d,\"stop_bits\":%d,\"tx_bytes\":%" PRIu64 ","
           "\"rx_bytes\":%" PRIu64 ",\"uart_errors\":%" PRIu64 ",\"rx_level\":%d,\"rx_edges\":%" PRIu32 ",\"fw\":\"0.1.2\",\"runtime\":\"%s\"}\n",
           event, device, boot, esp_timer_get_time(), c->baud, c->parity,
           c->rx, c->tx, c->stop_bits, tx, rx, errors,gpio_get_level(c->rx),rx_edges,DIAG_RUNTIME);
}

static void hex_event(const char *event, const uint8_t *bytes, size_t length)
{
    static const char digits[] = "0123456789ABCDEF";
    char hex[MAX_BYTES * 2 + 1];
    for (size_t i = 0; i < length; ++i) {
        hex[2 * i] = digits[bytes[i] >> 4];
        hex[2 * i + 1] = digits[bytes[i] & 15];
    }
    hex[2 * length] = 0;
    printf("{\"event\":\"%s\",\"mono_us\":%" PRId64 ",\"length\":%u,\"hex\":\"%s\"}\n",
           event, esp_timer_get_time(), (unsigned)length, hex);
}

static void configure(const command_t *c)
{
    uart_config_t u = {.baud_rate = c->baud, .data_bits = UART_DATA_8_BITS,
        .parity = c->parity == 'E' ? UART_PARITY_EVEN :
                  c->parity == 'O' ? UART_PARITY_ODD : UART_PARITY_DISABLE,
        .stop_bits = c->stop_bits == 2 ? UART_STOP_BITS_2 : UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT};
    ESP_ERROR_CHECK(uart_wait_tx_done(BUS, pdMS_TO_TICKS(1500)));
    (void)gpio_isr_handler_remove(GPIO_NUM_17);
    (void)gpio_isr_handler_remove(GPIO_NUM_18);
    ESP_ERROR_CHECK(gpio_reset_pin(GPIO_NUM_17));
    ESP_ERROR_CHECK(gpio_reset_pin(GPIO_NUM_18));
    ESP_ERROR_CHECK(uart_param_config(BUS, &u));
    ESP_ERROR_CHECK(uart_set_pin(BUS, c->tx, c->rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(gpio_set_pull_mode(c->rx,GPIO_PULLUP_ONLY));
    rx_edges=0;
    ESP_ERROR_CHECK(gpio_set_intr_type(c->rx,GPIO_INTR_ANYEDGE));
    ESP_ERROR_CHECK(gpio_isr_handler_add(c->rx,rx_edge,NULL));
    ESP_ERROR_CHECK(uart_flush_input(BUS));
    xQueueReset(events);
}

static void bus_task(void *unused)
{
    (void)unused;
    command_t current = {.baud = 1200, .parity = 'E', .rx = 18, .tx = 17, .stop_bits = 1};
    uint64_t tx = 0, rx = 0, errors = 0;
    configure(&current);
    status("ready", &current, tx, rx, errors);
    for (;;) {
        command_t c;
        if (xQueueReceive(commands, &c, 0) == pdTRUE) {
            if (c.type == 'C') {
                configure(&c);
                current = c;
                status("configured", &current, tx, rx, errors);
            } else if (c.type == 'T') {
                /* Do not flush RX here: every received byte remains observable. */
                int written = uart_write_bytes(BUS, c.bytes, c.length);
                esp_err_t done = uart_wait_tx_done(BUS, pdMS_TO_TICKS(3000));
                if (written > 0) tx += written;
                if (written == (int)c.length && done == ESP_OK)
                    hex_event("tx", c.bytes, c.length);
                else printf("{\"event\":\"tx_error\",\"written\":%d,\"result\":%d}\n", written, done);
            } else status("status", &current, tx, rx, errors);
        }
        uart_event_t e;
        while (xQueueReceive(events, &e, 0) == pdTRUE) {
            if (e.type == UART_FIFO_OVF || e.type == UART_BUFFER_FULL ||
                e.type == UART_PARITY_ERR || e.type == UART_FRAME_ERR || e.type == UART_BREAK) {
                ++errors;
                printf("{\"event\":\"uart_error\",\"type\":%d,\"mono_us\":%" PRId64 "}\n",
                       e.type, esp_timer_get_time());
            }
        }
        uint8_t bytes[MAX_BYTES];
        int n = uart_read_bytes(BUS, bytes, sizeof(bytes), pdMS_TO_TICKS(20));
        if (n > 0) { rx += n; hex_event("rx", bytes, n); }
    }
}

static int nibble(unsigned char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static void handle_line(char *line)
{
    command_t c = {0};
    int end = 0;
    if (!strcmp(line, "STATUS")) c.type = 'S';
    else if (sscanf(line, "CFG %d %c %d %d %d %n", &c.baud, &c.parity, &c.rx, &c.tx, &c.stop_bits, &end) == 5 &&
             line[end] == 0 && c.baud >= 300 && c.baud <= 460800 &&
             (c.parity == 'N' || c.parity == 'E' || c.parity == 'O') &&
             (c.stop_bits == 1 || c.stop_bits == 2) &&
             ((c.rx == 18 && c.tx == 17) || (c.rx == 17 && c.tx == 18))) c.type = 'C';
    else if (!strncmp(line, "TX ", 3)) {
        int high = -1;
        for (const unsigned char *s = (unsigned char *)line + 3; *s; ++s) {
            if (isspace(*s)) continue;
            int n = nibble(*s);
            if (n < 0 || c.length >= MAX_BYTES) return;
            if (high < 0) high = n;
            else { c.bytes[c.length++] = (high << 4) | n; high = -1; }
        }
        if (high >= 0 || !c.length) return;
        c.type = 'T';
    } else { printf("{\"event\":\"command_error\"}\n"); return; }
    if (xQueueSend(commands, &c, pdMS_TO_TICKS(50)) != pdTRUE)
        printf("{\"event\":\"queue_full\"}\n");
}

void app_main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    snprintf(device, sizeof(device), "ml-%02x%02x%02x%02x%02x%02x", MAC2STR(mac));
    snprintf(boot, sizeof(boot), "%08" PRIx32, esp_random());
    commands = xQueueCreate(4, sizeof(command_t));
    assert(commands);
    ESP_ERROR_CHECK(uart_driver_install(BUS, 4096, 0, 64, &events, 0));
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 4096, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    BaseType_t created = xTaskCreate(bus_task, "rs485_bus", 8192, NULL, 5, NULL);
    assert(created == pdPASS);
    static char line[1024];
    size_t used = 0;
    bool overflow = false;
    for (;;) {
        uint8_t ch;
        if (uart_read_bytes(UART_NUM_0, &ch, 1, pdMS_TO_TICKS(100)) != 1) continue;
        if (ch == '\r' || ch == '\n') {
            if (used && !overflow) { line[used] = 0; handle_line(line); }
            used = 0; overflow = false;
        } else if (used < sizeof(line) - 1) line[used++] = ch;
        else overflow = true;
    }
}
