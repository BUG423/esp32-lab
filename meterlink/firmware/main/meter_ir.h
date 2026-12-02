#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The optical head owns the physical conversion. RAW uses a direct UART
 * LED/phototransistor pair; MODULATED_38K uses a head with a 38 kHz carrier
 * generator/demodulator. Both expose UART-level bytes to the ESP32. */
typedef enum {
    METER_IR_PHY_RAW = 0,
    METER_IR_PHY_MODULATED_38K,
} meter_ir_phy_t;

esp_err_t meter_ir_init(void);
esp_err_t meter_ir_set_enabled(bool enabled);
int meter_ir_read(uint8_t *buffer, size_t capacity, uint32_t timeout_ms);
esp_err_t meter_ir_write(const uint8_t *buffer, size_t length);
meter_ir_phy_t meter_ir_phy(void);
