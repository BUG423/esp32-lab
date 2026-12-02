#include "meter_ir.h"

#include "driver/gpio.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"

#include <string.h>

static bool s_ready;

static uart_parity_t ir_parity(void)
{
#if CONFIG_METERLINK_IR_PARITY_EVEN
    return UART_PARITY_EVEN;
#elif CONFIG_METERLINK_IR_PARITY_ODD
    return UART_PARITY_ODD;
#else
    return UART_PARITY_DISABLE;
#endif
}

esp_err_t meter_ir_init(void)
{
    esp_err_t err;
    const uart_config_t config = {
        .baud_rate = CONFIG_METERLINK_IR_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = ir_parity(),
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
#if CONFIG_METERLINK_IR_EN_GPIO >= 0
    const gpio_config_t enable_config = {
        .pin_bit_mask = 1ULL << CONFIG_METERLINK_IR_EN_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&enable_config);
    if (err != ESP_OK) return err;
    err = gpio_set_level(CONFIG_METERLINK_IR_EN_GPIO, 0);
    if (err != ESP_OK) return err;
#endif
    err = uart_param_config(CONFIG_METERLINK_IR_UART_PORT, &config);
    if (err != ESP_OK) return err;
    err = uart_set_pin(CONFIG_METERLINK_IR_UART_PORT,
                       CONFIG_METERLINK_IR_TX_GPIO,
                       CONFIG_METERLINK_IR_RX_GPIO,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) return err;
    err = uart_driver_install(CONFIG_METERLINK_IR_UART_PORT,
                              CONFIG_METERLINK_UART_RX_BUFFER, 0, 0, NULL, 0);
    if (err != ESP_OK) return err;
    s_ready = true;
    return ESP_OK;
}

esp_err_t meter_ir_set_enabled(bool enabled)
{
    if (!s_ready) return ESP_ERR_INVALID_STATE;
#if CONFIG_METERLINK_IR_EN_GPIO >= 0
    return gpio_set_level(CONFIG_METERLINK_IR_EN_GPIO, enabled ? 1 : 0);
#else
    (void)enabled;
    return ESP_OK;
#endif
}

int meter_ir_read(uint8_t *buffer, size_t capacity, uint32_t timeout_ms)
{
    if (!s_ready || !buffer || capacity == 0) return -1;
    return uart_read_bytes(CONFIG_METERLINK_IR_UART_PORT, buffer, capacity,
                           pdMS_TO_TICKS(timeout_ms));
}

esp_err_t meter_ir_write(const uint8_t *buffer, size_t length)
{
    if (!s_ready || !buffer || length == 0) return ESP_ERR_INVALID_ARG;
    int written = uart_write_bytes(CONFIG_METERLINK_IR_UART_PORT,
                                   (const char *)buffer, length);
    return written == (int)length ? ESP_OK : ESP_FAIL;
}

meter_ir_phy_t meter_ir_phy(void)
{
#if CONFIG_METERLINK_IR_PHY_MODULATED_38K
    return METER_IR_PHY_MODULATED_38K;
#else
    return METER_IR_PHY_RAW;
#endif
}
