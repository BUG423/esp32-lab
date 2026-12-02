#ifndef METER_PROTOCOL_H
#define METER_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A DL/T 645 frame is 12 bytes plus a one-byte data field for every data
 * byte.  The stream parser keeps a little more than one frame so a caller
 * can feed arbitrary UART chunks without having to align reads itself. */
#define METER_DLT645_MAX_FRAME 267u
#define METER_DLT645_STREAM_CAPACITY (METER_DLT645_MAX_FRAME * 2u)

typedef struct {
    uint8_t bytes[METER_DLT645_STREAM_CAPACITY];
    size_t length;
} meter_dlt645_stream_t;

typedef enum {
    METER_DLT645_STREAM_EMPTY = 0,
    METER_DLT645_STREAM_FRAME,
    METER_DLT645_STREAM_MALFORMED,
    METER_DLT645_STREAM_OVERFLOW,
} meter_dlt645_stream_result_t;

typedef enum {
    METER_DLT645_VERSION_1997 = 1997,
    METER_DLT645_VERSION_2007 = 2007,
} meter_dlt645_version_t;

void meter_dlt645_stream_init(meter_dlt645_stream_t *stream);
/* Appends arbitrary UART bytes. A false return means the input was invalid
 * or the bounded buffer overflowed; the parser is reset in that case. */
bool meter_dlt645_stream_push(meter_dlt645_stream_t *stream,
                              const uint8_t *bytes, size_t length);
/* Removes one complete frame, if present. Leading FE wake-up bytes and other
 * noise are discarded. A malformed candidate consumes one byte and is
 * reported so callers can count protocol errors before trying again. An
 * output overflow leaves the complete frame queued for a larger buffer. */
meter_dlt645_stream_result_t meter_dlt645_stream_next(
    meter_dlt645_stream_t *stream, uint8_t *out, size_t capacity,
    size_t *written);

/* DL/T 645 address bytes are supplied in wire order (least significant first).
 * This codec handles framing only; meter-specific data identifiers, BCD and
 * scaling belong in a profile. Never use it for writes without authorization.
 */
bool meter_dlt645_encode(const uint8_t address[6], uint8_t control,
                         const uint8_t *data, size_t data_len,
                         uint8_t *out, size_t capacity, size_t *written);

/* Build a read-data request. DI is in wire order; only its first two bytes
 * are used for 1997, all four for 2007. This
 * helper emits only the standard read control code for the selected edition;
 * profile-specific control bits still belong in the transaction layer. */
bool meter_dlt645_build_read_request(const uint8_t address[6],
                                     meter_dlt645_version_t version,
                                     const uint8_t di[4], uint8_t *out,
                                     size_t capacity, size_t *written);
/* Decode an exact frame, excluding optional leading 0xFE wake-up bytes.
 * Only returns validated, de-obfuscated data; does not validate meter identity
 * or response control bits, which must be checked by the transaction layer.
 */
bool meter_dlt645_decode(const uint8_t *frame, size_t frame_len,
                         uint8_t address[6], uint8_t *control,
                         uint8_t *data, size_t capacity, size_t *data_len);
uint16_t meter_modbus_crc16(const uint8_t *data, size_t len);

/* Read holding (0x03) or input (0x04) registers. CRC is serialized low byte
 * first as required by Modbus RTU. No write function is provided. */
bool meter_modbus_build_read_request(uint8_t slave, uint8_t function,
                                     uint16_t start, uint16_t quantity,
                                     uint8_t *out, size_t capacity,
                                     size_t *written);
/* Returns true only for a valid normal read response. For a valid Modbus
 * exception response it returns false and writes the exception code when the
 * pointer is non-NULL, allowing callers to distinguish it from bad CRC/data. */
bool meter_modbus_decode_read_response(const uint8_t *frame, size_t frame_len,
                                       uint8_t slave, uint8_t function,
                                       uint8_t *data, size_t capacity,
                                       size_t *data_len,
                                       uint8_t *exception_code);

#endif
