/* UART0 is the CH340 log console. UART1/UART2 only receive from GPIO19/20.
 * No sensor UART TX pin is ever assigned and no sensor bytes are transmitted.
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"
#include "esp_private/periph_ctrl.h"
#include "soc/io_mux_reg.h"

typedef struct {
    uart_port_t uart;
    gpio_num_t gpio;
    QueueHandle_t events;
    uint8_t pending[256];
    size_t used;
    int64_t first_read_us;
    int64_t last_read_us;
    uint32_t bytes;
    uint32_t chunks;
    uint32_t errors;
} channel_t;

static channel_t request_line = {.uart = UART_NUM_2, .gpio = GPIO_NUM_20};
static channel_t response_line = {.uart = UART_NUM_1, .gpio = GPIO_NUM_19};
static char device_id[32];
static uint32_t boot_id;
static uint32_t sequence;

static void release_inputs(void)
{
    ESP_ERROR_CHECK(gpio_reset_pin(GPIO_NUM_19));
    ESP_ERROR_CHECK(gpio_reset_pin(GPIO_NUM_20));
    const gpio_config_t pins = {
        .pin_bit_mask = (1ULL << GPIO_NUM_19) | (1ULL << GPIO_NUM_20),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&pins));
}

static bool inputs_verified(void)
{
    gpio_io_config_t a, b;
    return gpio_get_io_config(GPIO_NUM_19, &a) == ESP_OK &&
           gpio_get_io_config(GPIO_NUM_20, &b) == ESP_OK &&
           a.fun_sel == PIN_FUNC_GPIO && b.fun_sel == PIN_FUNC_GPIO &&
           a.ie && b.ie && !a.oe && !b.oe &&
           !a.oe_ctrl_by_periph && !b.oe_ctrl_by_periph &&
           !a.oe_inv && !b.oe_inv &&
           !usb_serial_jtag_ll_phy_is_pad_enabled();
}

static void fail_closed(void)
{
    release_inputs();
    puts("SNIFFER_ERROR input_only_verification_failed; sensor TX remains unassigned");
    fflush(stdout);
    /* Do not reboot into a different pin state after a verification failure. */
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}

static void init_channel(channel_t *channel)
{
    const uart_config_t cfg = {
        .baud_rate = 9600, .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(channel->uart, &cfg));
    ESP_ERROR_CHECK(uart_driver_install(channel->uart, 2048, 0, 32, &channel->events, 0));
    /* UART_PIN_NO_CHANGE leaves TX unrouted; only the receiver is attached. */
    ESP_ERROR_CHECK(uart_set_pin(channel->uart, UART_PIN_NO_CHANGE, channel->gpio,
                                  UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
}

static void flush_chunk(channel_t *channel)
{
    if (!channel->used) return;
    if (!inputs_verified()) fail_closed();
    ++channel->chunks;
    printf("SNIFFER_RX {\"device_id\":\"%s\",\"boot_id\":\"%08" PRIx32
           "\",\"seq\":%" PRIu32 ",\"gpio\":%d,\"uart\":%d,"
           "\"first_read_us\":%" PRId64 ",\"last_read_us\":%" PRId64
           ",\"bytes\":%u,\"raw_hex\":\"",
           device_id, boot_id, ++sequence, channel->gpio, channel->uart,
           channel->first_read_us, channel->last_read_us, (unsigned)channel->used);
    for (size_t i = 0; i < channel->used; ++i) printf("%02X", channel->pending[i]);
    puts("\"}");
    fflush(stdout);
    channel->used = 0;
}

static void poll_channel(channel_t *channel)
{
    uint8_t data[128];
    int n;
    while ((n = uart_read_bytes(channel->uart, data, sizeof(data), 0)) > 0) {
        int64_t now = esp_timer_get_time();
        if (channel->used + (size_t)n > sizeof(channel->pending)) flush_chunk(channel);
        if (!channel->used) channel->first_read_us = now;
        memcpy(channel->pending + channel->used, data, (size_t)n);
        channel->used += (size_t)n;
        channel->last_read_us = now;
        channel->bytes += (uint32_t)n;
    }
    if (channel->used && esp_timer_get_time() - channel->last_read_us >= 5000)
        flush_chunk(channel);
    uart_event_t event;
    while (xQueueReceive(channel->events, &event, 0) == pdTRUE) {
        if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL ||
            event.type == UART_FRAME_ERR || event.type == UART_PARITY_ERR) {
            ++channel->errors;
            printf("SNIFFER_UART_ERROR gpio=%d event=%d total=%" PRIu32 "\n",
                   channel->gpio, event.type, channel->errors);
            fflush(stdout);
        }
    }
}

static void print_status(const char *kind)
{
    if (!inputs_verified()) fail_closed();
    printf("%s {\"device_id\":\"%s\",\"boot_id\":\"%08" PRIx32
           "\",\"baud\":9600,\"gpio19_output_enabled\":false,"
           "\"gpio20_output_enabled\":false,\"sensor_tx_pin_assigned\":false,"
           "\"usb_pad_enabled\":false,\"input_only_verified\":true,"
           "\"gpio19_level\":%d,\"gpio20_level\":%d,"
           "\"request_gpio20_bytes\":%" PRIu32 ",\"response_gpio19_bytes\":%" PRIu32
           ",\"request_uart_errors\":%" PRIu32 ",\"response_uart_errors\":%" PRIu32 "}\n",
           kind, device_id, boot_id, gpio_get_level(GPIO_NUM_19), gpio_get_level(GPIO_NUM_20),
           request_line.bytes, response_line.bytes, request_line.errors, response_line.errors);
    fflush(stdout);
}

void app_main(void)
{
    PERIPH_RCC_ATOMIC() {
        if (!usb_serial_jtag_ll_module_is_enabled()) {
            usb_serial_jtag_ll_enable_bus_clock(true);
            usb_serial_jtag_ll_reset_register();
        }
    }
    usb_serial_jtag_ll_phy_enable_pad(false);
    release_inputs();
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    snprintf(device_id, sizeof(device_id), "ml-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    boot_id = esp_random();
    init_channel(&request_line);
    init_channel(&response_line);
    /* Enforce input-only mode after the drivers have connected RX signals. */
    const gpio_config_t pins = {
        .pin_bit_mask = (1ULL << GPIO_NUM_19) | (1ULL << GPIO_NUM_20),
        .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE, .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&pins));
    if (!inputs_verified()) fail_closed();
    ESP_ERROR_CHECK(gpio_dump_io_configuration(stdout, pins.pin_bit_mask));
    print_status("SNIFFER_READY");
    int64_t next_status = esp_timer_get_time() + 2000000;
    for (;;) {
        if (!inputs_verified()) fail_closed();
        poll_channel(&request_line);
        poll_channel(&response_line);
        if (esp_timer_get_time() >= next_status) {
            print_status("SNIFFER_HEALTH");
            next_status = esp_timer_get_time() + 2000000;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
