#include "meter_protocol.h"

#include <string.h>

static void stream_drop(meter_dlt645_stream_t *stream, size_t count)
{
    if (count >= stream->length) {
        stream->length = 0;
        return;
    }
    memmove(stream->bytes, stream->bytes + count, stream->length - count);
    stream->length -= count;
}

void meter_dlt645_stream_init(meter_dlt645_stream_t *stream)
{
    if (stream) {
        stream->length = 0;
        memset(stream->bytes, 0, sizeof(stream->bytes));
    }
}

bool meter_dlt645_stream_push(meter_dlt645_stream_t *stream,
                              const uint8_t *bytes, size_t length)
{
    if (!stream || (length && !bytes)) return false;
    if (stream->length > sizeof(stream->bytes)) {
        meter_dlt645_stream_init(stream);
        return false;
    }
    if (length > sizeof(stream->bytes) - stream->length) {
        meter_dlt645_stream_init(stream);
        return false;
    }
    if (length) {
        memcpy(stream->bytes + stream->length, bytes, length);
        stream->length += length;
    }
    return true;
}

meter_dlt645_stream_result_t meter_dlt645_stream_next(
    meter_dlt645_stream_t *stream, uint8_t *out, size_t capacity,
    size_t *written)
{
    if (written) *written = 0;
    if (!stream || !out || !written) return METER_DLT645_STREAM_MALFORMED;
    if (stream->length > sizeof(stream->bytes)) {
        meter_dlt645_stream_init(stream);
        return METER_DLT645_STREAM_MALFORMED;
    }

    size_t start = 0;
    while (start < stream->length && stream->bytes[start] != 0x68) start++;
    if (start) stream_drop(stream, start);
    if (stream->length < 10) return METER_DLT645_STREAM_EMPTY;
    if (stream->bytes[7] != 0x68) {
        stream_drop(stream, 1);
        return METER_DLT645_STREAM_MALFORMED;
    }

    size_t frame_len = (size_t)stream->bytes[9] + 12u;
    if (frame_len > METER_DLT645_MAX_FRAME) {
        stream_drop(stream, 1);
        return METER_DLT645_STREAM_MALFORMED;
    }
    if (stream->length < frame_len) return METER_DLT645_STREAM_EMPTY;
    if (capacity < frame_len) return METER_DLT645_STREAM_OVERFLOW;
    if (stream->bytes[frame_len - 1] != 0x16) {
        stream_drop(stream, 1);
        return METER_DLT645_STREAM_MALFORMED;
    }

    /* Decode performs the checksum, length and marker validation. Keeping the
     * parser independent of the caller's address/control policy means a
     * transaction layer can still reject a valid frame for the wrong meter. */
    uint8_t address[6], control, data[255];
    size_t data_len;
    if (!meter_dlt645_decode(stream->bytes, frame_len, address, &control,
                             data, sizeof(data), &data_len)) {
        stream_drop(stream, 1);
        return METER_DLT645_STREAM_MALFORMED;
    }
    memcpy(out, stream->bytes, frame_len);
    *written = frame_len;
    stream_drop(stream, frame_len);
    return METER_DLT645_STREAM_FRAME;
}

bool meter_dlt645_encode(const uint8_t address[6], uint8_t control,
                         const uint8_t *data, size_t data_len,
                         uint8_t *out, size_t capacity, size_t *written)
{
    if (written) *written = 0;
    if (!address || !out || !written || data_len > 255 ||
        (data_len && !data) || capacity < data_len + 12) return false;
    out[0] = 0x68;
    memcpy(out + 1, address, 6);
    out[7] = 0x68;
    out[8] = control;
    out[9] = (uint8_t)data_len;
    for (size_t i = 0; i < data_len; ++i) out[10 + i] = (uint8_t)(data[i] + 0x33);
    uint8_t sum = 0;
    for (size_t i = 0; i < data_len + 10; ++i) sum = (uint8_t)(sum + out[i]);
    out[data_len + 10] = sum;
    out[data_len + 11] = 0x16;
    *written = data_len + 12;
    return true;
}

bool meter_dlt645_build_read_request(const uint8_t address[6],
                                     meter_dlt645_version_t version,
                                     const uint8_t di[4], uint8_t *out,
                                     size_t capacity, size_t *written)
{
    if (version != METER_DLT645_VERSION_1997 &&
        version != METER_DLT645_VERSION_2007) {
        if (written) *written = 0;
        return false;
    }
    /* 1997 and 2007 use different read-data control values. */
    uint8_t control = version == METER_DLT645_VERSION_1997 ? 0x01 : 0x11;
    size_t di_len = version == METER_DLT645_VERSION_1997 ? 2u : 4u;
    return meter_dlt645_encode(address, control, di, di_len, out, capacity, written);
}

bool meter_dlt645_decode(const uint8_t *frame, size_t frame_len,
                         uint8_t address[6], uint8_t *control,
                         uint8_t *data, size_t capacity, size_t *data_len)
{
    if (data_len) *data_len = 0;
    if (!frame || !address || !control || !data_len || frame_len < 12 ||
        frame[0] != 0x68 || frame[7] != 0x68) return false;
    size_t n = frame[9];
    if (frame_len != n + 12 || capacity < n || (n && !data) ||
        frame[n + 11] != 0x16) return false;
    uint8_t sum = 0;
    for (size_t i = 0; i < n + 10; ++i) sum = (uint8_t)(sum + frame[i]);
    if (sum != frame[n + 10]) return false;
    memcpy(address, frame + 1, 6);
    *control = frame[8];
    for (size_t i = 0; i < n; ++i) data[i] = (uint8_t)(frame[i + 10] - 0x33);
    *data_len = n;
    return true;
}

uint16_t meter_modbus_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xa001) : (uint16_t)(crc >> 1);
    }
    return crc;
}

static void modbus_put_crc(uint8_t *frame, size_t payload_len)
{
    uint16_t crc = meter_modbus_crc16(frame, payload_len);
    frame[payload_len] = (uint8_t)crc;
    frame[payload_len + 1] = (uint8_t)(crc >> 8);
}

bool meter_modbus_build_read_request(uint8_t slave, uint8_t function,
                                     uint16_t start, uint16_t quantity,
                                     uint8_t *out, size_t capacity,
                                     size_t *written)
{
    if (written) *written = 0;
    if (!out || !written || slave == 0 || slave > 247 ||
        (function != 0x03 && function != 0x04) ||
        quantity == 0 || quantity > 125 || capacity < 8 ||
        (uint32_t)start + quantity > 65536u) return false;
    out[0] = slave;
    out[1] = function;
    out[2] = (uint8_t)(start >> 8);
    out[3] = (uint8_t)start;
    out[4] = (uint8_t)(quantity >> 8);
    out[5] = (uint8_t)quantity;
    modbus_put_crc(out, 6);
    *written = 8;
    return true;
}

bool meter_modbus_decode_read_response(const uint8_t *frame, size_t frame_len,
                                       uint8_t slave, uint8_t function,
                                       uint8_t *data, size_t capacity,
                                       size_t *data_len,
                                       uint8_t *exception_code)
{
    if (data_len) *data_len = 0;
    if (exception_code) *exception_code = 0;
    if (!frame || !data_len || slave == 0 || slave > 247 ||
        (function != 0x03 && function != 0x04) ||
        frame_len < 5 || frame[0] != slave ||
        meter_modbus_crc16(frame, frame_len - 2) !=
            ((uint16_t)frame[frame_len - 2] |
             ((uint16_t)frame[frame_len - 1] << 8))) return false;

    uint8_t response_function = frame[1];
    if (response_function == (uint8_t)(function | 0x80)) {
        if (frame_len != 5) return false;
        if (exception_code) *exception_code = frame[2];
        return false;
    }
    if (response_function != function) return false;
    size_t byte_count = frame[2];
    if (byte_count == 0 || byte_count > 250 || (byte_count & 1u) != 0 ||
        frame_len != byte_count + 5 ||
        capacity < byte_count || (byte_count && !data)) return false;
    memcpy(data, frame + 3, byte_count);
    *data_len = byte_count;
    return true;
}
