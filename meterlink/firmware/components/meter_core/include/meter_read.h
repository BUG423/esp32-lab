#pragma once
#include "meter_protocol.h"

typedef enum { METER_PROTO_645_1997, METER_PROTO_645_2007, METER_PROTO_MODBUS } meter_proto_t;
typedef enum { METER_VALUE_RAW, METER_VALUE_BCD_LE, METER_VALUE_UINT_BE,
               METER_VALUE_UINT_LE } meter_encoding_t;
typedef enum { METER_READ_OK, METER_READ_INVALID, METER_READ_MISMATCH,
               METER_READ_EXCEPTION, METER_READ_MORE } meter_read_result_t;

typedef struct {
    meter_proto_t protocol;
    uint8_t address[6]; /* DL/T645 wire order */
    uint8_t di[4];      /* wire order, two bytes for 1997 */
    uint8_t slave;
    uint8_t function;
    uint16_t reg;
    uint16_t quantity;
    meter_encoding_t encoding;
    uint8_t value_offset;
    uint8_t value_bytes;
} meter_read_spec_t;

bool meter_read_build(const meter_read_spec_t *spec, uint8_t *out, size_t cap, size_t *len);
/* Checks identity, direction/function, DI, response count and wire checksum.
 * Does not accept DL/T645 follow-up frames as complete readings. */
meter_read_result_t meter_read_parse(const meter_read_spec_t *spec,
    const uint8_t *frame, size_t len, uint8_t *raw, size_t cap, size_t *raw_len,
    uint8_t *exception);
bool meter_read_value(const meter_read_spec_t *spec, const uint8_t *raw,
                      size_t len, uint64_t *value);
