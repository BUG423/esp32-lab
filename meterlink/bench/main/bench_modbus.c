#include "bench_modbus.h"

uint16_t bench_modbus_crc16(const uint8_t *data, size_t length)
{
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xa001) : (uint16_t)(crc >> 1);
        }
    }
    return crc;
}

/* Only accept two-register responses to the active slave and function.
 * Request echoes, other slaves/functions, partial frames and bad CRCs do not
 * count. Return the offset as well, so leading noise is never published as
 * part of a validated frame. */
bool bench_modbus_find_response(const uint8_t *data, size_t length, uint8_t slave, uint8_t function,
                               bench_modbus_response_t *result)
{
    if (function != 3 && function != 4) return false;
    for (size_t offset = 0; offset + 5 <= length; ++offset) {
        const uint8_t *p = data + offset;
        if (p[0] != slave) continue;
        const bool exception = p[1] == (function | 0x80);
        if (!exception && (p[1] != function || p[2] != 4)) continue;
        size_t size = exception ? 5 : 9;
        if (offset + size > length) continue;
        uint16_t received_crc = (uint16_t)p[size - 2] | ((uint16_t)p[size - 1] << 8);
        if (bench_modbus_crc16(p, size - 2) != received_crc) continue;
        *result = (bench_modbus_response_t){
            .slave = slave, .function = p[1], .exception = exception ? p[2] : 0,
            .offset = offset, .length = size,
        };
        if (!exception) {
            result->registers[0] = (uint16_t)p[3] << 8 | p[4];
            result->registers[1] = (uint16_t)p[5] << 8 | p[6];
        }
        return true;
    }
    return false;
}
