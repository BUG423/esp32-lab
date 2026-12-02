#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t slave;
    uint8_t function;
    uint8_t exception;
    uint16_t registers[2];
    size_t offset;
    size_t length;
} bench_modbus_response_t;

uint16_t bench_modbus_crc16(const uint8_t *data, size_t length);
bool bench_modbus_find_response(const uint8_t *data, size_t length, uint8_t slave, uint8_t function,
                               bench_modbus_response_t *result);
