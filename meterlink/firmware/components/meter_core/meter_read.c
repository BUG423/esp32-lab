#include "meter_read.h"
#include <string.h>

bool meter_read_build(const meter_read_spec_t *s, uint8_t *out, size_t cap, size_t *len)
{
    if (!s) return false;
    if (s->protocol == METER_PROTO_MODBUS)
        return meter_modbus_build_read_request(s->slave, s->function, s->reg,
                                               s->quantity, out, cap, len);
    if (s->protocol != METER_PROTO_645_1997 && s->protocol != METER_PROTO_645_2007)
        return false;
    return meter_dlt645_build_read_request(s->address,
        s->protocol == METER_PROTO_645_1997 ? METER_DLT645_VERSION_1997 :
                                            METER_DLT645_VERSION_2007,
        s->di, out, cap, len);
}

meter_read_result_t meter_read_parse(const meter_read_spec_t *s,
    const uint8_t *frame, size_t len, uint8_t *raw, size_t cap, size_t *raw_len,
    uint8_t *exception)
{
    if (raw_len) *raw_len = 0;
    if (exception) *exception = 0;
    if (!s || !frame || !raw || !raw_len) return METER_READ_INVALID;
    if (s->protocol == METER_PROTO_MODBUS) {
        uint8_t ex = 0;
        if (!meter_modbus_decode_read_response(frame, len, s->slave, s->function,
                                               raw, cap, raw_len, &ex)) {
            if (exception) *exception = ex;
            return ex ? METER_READ_EXCEPTION : METER_READ_INVALID;
        }
        if (*raw_len != (size_t)s->quantity * 2) {
            *raw_len = 0;
            return METER_READ_MISMATCH;
        }
        return METER_READ_OK;
    }
    if (s->protocol != METER_PROTO_645_1997 && s->protocol != METER_PROTO_645_2007)
        return METER_READ_INVALID;
    uint8_t addr[6], ctrl, data[255];
    size_t n;
    if (!meter_dlt645_decode(frame, len, addr, &ctrl, data, sizeof(data), &n))
        return METER_READ_INVALID;
    if (memcmp(addr, s->address, 6) != 0) return METER_READ_MISMATCH;
    uint8_t expected = s->protocol == METER_PROTO_645_1997 ? 0x81 : 0x91;
    if ((ctrl & 0x9f) != expected) return METER_READ_MISMATCH;
    if (ctrl & 0x40) {
        if (n != 1) return METER_READ_INVALID;
        if (exception) *exception = data[0];
        return METER_READ_EXCEPTION;
    }
    size_t di_len = s->protocol == METER_PROTO_645_1997 ? 2u : 4u;
    if (n < di_len || memcmp(data, s->di, di_len) != 0) return METER_READ_MISMATCH;
    if (ctrl & 0x20) return METER_READ_MORE;
    n -= di_len;
    if (n == 0 || n > cap) return METER_READ_INVALID;
    memcpy(raw, data + di_len, n);
    *raw_len = n;
    return METER_READ_OK;
}

bool meter_read_value(const meter_read_spec_t *s, const uint8_t *raw,
                      size_t len, uint64_t *value)
{
    if (!s || !raw || !value || s->encoding == METER_VALUE_RAW ||
        s->value_bytes == 0 || s->value_bytes > 8 ||
        s->value_offset > len || s->value_bytes > len - s->value_offset)
        return false;
    raw += s->value_offset;
    uint64_t v = 0;
    for (size_t k = 0; k < s->value_bytes; ++k) {
        size_t i = s->encoding == METER_VALUE_UINT_BE ? k : s->value_bytes - k - 1;
        uint8_t b = raw[i];
        if (s->encoding == METER_VALUE_BCD_LE) {
            if ((b & 15) > 9 || (b >> 4) > 9) return false;
            v = v * 100u + (b >> 4) * 10u + (b & 15);
        } else if (s->encoding == METER_VALUE_UINT_BE || s->encoding == METER_VALUE_UINT_LE) {
            v = (v << 8) | b;
        } else return false;
    }
    *value = v;
    return true;
}
