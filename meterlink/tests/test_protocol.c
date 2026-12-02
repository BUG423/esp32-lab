#include "meter_protocol.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    const uint8_t address[6] = {1, 2, 3, 4, 5, 6};
    const uint8_t di[4] = {0, 0, 1, 0};
    /* Hand-derived frame: data bytes +0x33; checksum includes both 0x68. */
    const uint8_t expected[] = {0x68,1,2,3,4,5,6,0x68,0x11,4,
                                0x33,0x33,0x34,0x33,0xc7,0x16};
    uint8_t frame[267], decoded[255], got_address[6], control;
    size_t n, got;
    assert(meter_dlt645_encode(address, 0x11, di, 4, frame, sizeof(frame), &n));
    assert(n == sizeof(expected) && memcmp(frame, expected, n) == 0);
    assert(meter_dlt645_decode(frame, n, got_address, &control, decoded, sizeof(decoded), &got));
    assert(got == 4 && control == 0x11 && memcmp(decoded, di, got) == 0);
    assert(memcmp(address, got_address, 6) == 0);
    for (size_t i = 0; i < n; ++i) {
        frame[i] ^= 1;
        assert(!meter_dlt645_decode(frame, n, got_address, &control, decoded, sizeof(decoded), &got));
        frame[i] ^= 1;
    }
    for (size_t i = 0; i < n; ++i)
        assert(!meter_dlt645_decode(frame, i, got_address, &control, decoded, sizeof(decoded), &got));
    assert(!meter_dlt645_decode(frame, n, got_address, &control, decoded, 3, &got));
    assert(!meter_dlt645_encode(address, 0x11, di, 4, frame, 15, &n));
    uint8_t data[255];
    for (size_t i = 0; i < sizeof(data); ++i) data[i] = (uint8_t)i;
    assert(meter_dlt645_encode(address, 0x91, data, 255, frame, sizeof(frame), &n));
    assert(meter_dlt645_decode(frame, n, got_address, &control, decoded, sizeof(decoded), &got));
    assert(got == 255 && memcmp(data, decoded, got) == 0);
    assert(meter_dlt645_encode(address, 0x13, NULL, 0, frame, sizeof(frame), &n));
    assert(meter_dlt645_decode(frame, n, got_address, &control, NULL, 0, &got));
    assert(!meter_dlt645_encode(NULL, 0x11, di, 4, frame, sizeof(frame), &n));
    assert(!meter_dlt645_encode(address, 0x11, NULL, 4, frame, sizeof(frame), &n));
    assert(!meter_dlt645_encode(address, 0x11, data, 256, frame, sizeof(frame), &n));
    assert(!meter_dlt645_encode(address, 0x11, di, 4, frame, sizeof(frame), NULL));
    assert(!meter_dlt645_decode(NULL, 12, got_address, &control, decoded, sizeof(decoded), &got));
    assert(!meter_dlt645_decode(frame, 12, got_address, &control, decoded, sizeof(decoded), NULL));
    const uint8_t request[] = {1, 3, 0, 0, 0, 10};
    assert(meter_modbus_crc16(request, sizeof(request)) == 0xcdc5);

    uint8_t modbus[256], modbus_data[8];
    size_t modbus_len = 0, modbus_data_len = 0;
    assert(meter_modbus_build_read_request(1, 0x03, 0, 2, modbus,
                                           sizeof(modbus), &modbus_len));
    assert(modbus_len == 8 && modbus[0] == 1 && modbus[1] == 3 &&
           modbus[5] == 2);
    uint8_t modbus_response[] = {1, 3, 4, 0, 1, 0, 2, 0, 0};
    uint16_t modbus_response_crc = meter_modbus_crc16(modbus_response, 7);
    modbus_response[7] = (uint8_t)modbus_response_crc;
    modbus_response[8] = (uint8_t)(modbus_response_crc >> 8);
    assert(meter_modbus_decode_read_response(modbus_response,
                                             sizeof(modbus_response), 1, 3,
                                             modbus_data, sizeof(modbus_data),
                                             &modbus_data_len, NULL));
    assert(modbus_data_len == 4 && modbus_data[0] == 0 &&
           modbus_data[3] == 2);
    uint8_t exception[] = {1, 0x83, 2, 0, 0};
    uint16_t exception_crc = meter_modbus_crc16(exception, 3);
    exception[3] = (uint8_t)exception_crc;
    exception[4] = (uint8_t)(exception_crc >> 8);
    uint8_t exception_code = 0;
    assert(!meter_modbus_decode_read_response(exception, sizeof(exception), 1,
                                              3, modbus_data,
                                              sizeof(modbus_data),
                                              &modbus_data_len,
                                              &exception_code));
    assert(exception_code == 2 && modbus_data_len == 0);
    assert(!meter_modbus_build_read_request(1, 6, 0, 1, modbus,
                                            sizeof(modbus), &modbus_len));
    assert(!meter_modbus_build_read_request(1, 3, 0, 126, modbus,
                                            sizeof(modbus), &modbus_len));

    uint8_t read_request[sizeof(expected)];
    size_t read_request_len = 0;
    assert(meter_dlt645_build_read_request(address,
                                          METER_DLT645_VERSION_2007, di,
                                          read_request, sizeof(read_request),
                                          &read_request_len));
    assert(read_request_len == 16 && read_request[8] == 0x11);
    assert(meter_dlt645_build_read_request(address,
                                          METER_DLT645_VERSION_1997, di,
                                          read_request, sizeof(read_request),
                                          &read_request_len));
    assert(read_request_len == 14 && read_request[8] == 0x01 && read_request[9] == 2);
    assert(!meter_dlt645_build_read_request(address, (meter_dlt645_version_t)0,
                                            di, read_request,
                                            sizeof(read_request),
                                            &read_request_len));

    meter_dlt645_stream_t stream;
    meter_dlt645_stream_init(&stream);
    uint8_t parsed[267];
    size_t parsed_len = 0;
    const uint8_t noise_and_prefix[] = {0xfe, 0xfe, 0x00, 0x7f};
    assert(meter_dlt645_stream_push(&stream, noise_and_prefix,
                                    sizeof(noise_and_prefix)));
    assert(meter_dlt645_stream_next(&stream, parsed, sizeof(parsed),
                                    &parsed_len) == METER_DLT645_STREAM_EMPTY);
    /* Split at arbitrary points, then append a second frame to exercise
     * coalesced UART reads. */
    assert(meter_dlt645_stream_push(&stream, expected, 3));
    assert(meter_dlt645_stream_next(&stream, parsed, sizeof(parsed),
                                    &parsed_len) == METER_DLT645_STREAM_EMPTY);
    assert(meter_dlt645_stream_push(&stream, expected + 3, sizeof(expected) - 3));
    assert(meter_dlt645_stream_push(&stream, expected, sizeof(expected)));
    assert(meter_dlt645_stream_next(&stream, parsed, sizeof(parsed),
                                    &parsed_len) == METER_DLT645_STREAM_FRAME);
    assert(parsed_len == sizeof(expected) &&
           memcmp(parsed, expected, sizeof(expected)) == 0);
    assert(meter_dlt645_stream_next(&stream, parsed, sizeof(parsed),
                                    &parsed_len) == METER_DLT645_STREAM_FRAME);
    assert(parsed_len == sizeof(expected) &&
           memcmp(parsed, expected, sizeof(expected)) == 0);
    assert(meter_dlt645_stream_next(&stream, parsed, sizeof(parsed),
                                    &parsed_len) == METER_DLT645_STREAM_EMPTY);

    meter_dlt645_stream_init(&stream);
    assert(meter_dlt645_stream_push(&stream, expected, sizeof(expected)));
    uint8_t too_small[sizeof(expected) - 1];
    assert(meter_dlt645_stream_next(&stream, too_small, sizeof(too_small),
                                    &parsed_len) == METER_DLT645_STREAM_OVERFLOW);
    assert(meter_dlt645_stream_next(&stream, parsed, sizeof(parsed),
                                    &parsed_len) == METER_DLT645_STREAM_FRAME);
    assert(parsed_len == sizeof(expected));

    uint8_t corrupt[sizeof(expected)];
    memcpy(corrupt, expected, sizeof(corrupt));
    corrupt[sizeof(corrupt) - 1] = 0;
    meter_dlt645_stream_init(&stream);
    assert(meter_dlt645_stream_push(&stream, corrupt, sizeof(corrupt)));
    assert(meter_dlt645_stream_next(&stream, parsed, sizeof(parsed),
                                    &parsed_len) == METER_DLT645_STREAM_MALFORMED);
    assert(meter_dlt645_stream_next(&stream, parsed, sizeof(parsed),
                                    &parsed_len) == METER_DLT645_STREAM_EMPTY);
    assert(!meter_dlt645_stream_push(&stream, NULL, 1));
    uint8_t too_much[METER_DLT645_STREAM_CAPACITY + 1] = {0};
    assert(!meter_dlt645_stream_push(&stream, too_much, sizeof(too_much)));
    puts("protocol tests passed");
    return 0;
}
