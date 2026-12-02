#pragma once
/* Portable C: no ESP-IDF, serial I/O, allocation, floating point or global state.
 * Parsers consume an accumulated RX buffer; offset/length delimit the exact
 * accepted frame, excluding leading noise, FE wake bytes and request echoes. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    METER_PARSE_NONE=0,
    METER_PARSE_OK=1,
    METER_PARSE_EXCEPTION=2,
    /* Only a request echo (or intrinsically ambiguous Modbus-06 ACK) exists.
     * Never treat this as proof of a reading, configuration or reboot. */
    METER_PARSE_ECHO=3
} meter_parse_status_t;

typedef enum {
    METER645_ADDRESS=0,
    METER645_ENERGY=1,    /* DI 00010000; value_raw in 0.01 kWh. */
    METER645_VOLTAGE=2    /* DI 02010100; value_raw in 0.1 V. */
} meter645_kind_t;

typedef struct {
    size_t offset,length;
    uint8_t address[6]; /* Wire order: least-significant BCD byte first. */
    uint8_t control,error_code;
    uint32_t data_identifier;
    uint64_t value_raw;
    bool request_echo;
} meter645_reply_t;

/* Address text is exactly 12 decimal digits (leading zeros preserved). */
bool meter645_address_parse(const char *text,uint8_t wire[6]);
bool meter645_address_format(const uint8_t wire[6],char text[13]);
/* Four FE wake bytes; address NULL selects AA AA AA AA AA AA broadcast. */
size_t meter645_make_request(uint8_t *out,size_t capacity,meter645_kind_t kind,
                            const uint8_t address[6]);
/* expected_address NULL permits any valid BCD address; otherwise exact match.
 * Only a complete normal response or matching exception is accepted; request
 * echoes, follow-up/continuation controls, malformed length/DI/BCD are rejected.
 * An echo-only buffer returns METER_PARSE_ECHO; append RX data and call again. */
meter_parse_status_t meter645_parse_response(const uint8_t *raw,size_t length,
                            meter645_kind_t kind,const uint8_t expected_address[6],
                            meter645_reply_t *reply);

#define QYIRA_UNLOCK_COMMAND "QCMD_8510415033323531390F00A3A61543020078_FACTORY\r\n"
#define QYIRA_UNLOCK_RESPONSE "QCMD_FACTORY_OK"
#define QYIRA_CONFIG_BASE 40000u
#define QYIRA_CONFIG_COUNT 27u
#define QYIRA_MODE_INDEX 10u
#define QYIRA_MODE_WRITE_BASE 40009u
#define QYIRA_MODE_WRITE_COUNT 7u
#define QYIRA_VERSION_REGISTER 40997u
#define QYIRA_REBOOT_REGISTER 40999u
#define QYIRA_MODE_TRANSPARENT 0u
#define QYIRA_MODE_CYCLIC 2u

typedef struct {
    size_t offset,length,register_count;
    uint16_t registers[QYIRA_CONFIG_COUNT];
    uint8_t function,error_code;
    bool request_echo;
    bool ambiguous_ack;
} qyira_reply_t;

uint16_t qyira_crc16(const uint8_t *data,size_t length);
bool qyira_unlock_ok(const uint8_t *raw,size_t length);
/* FF03 PDU register numbers are literal (do not subtract 40001). */
size_t qyira_make_read(uint8_t *out,size_t capacity,uint16_t address,uint16_t count);
/* FF10 writes exactly 40009..40015, copies the baseline's seven registers and
 * changes only baseline[10]. Accepts mode 0/1/2; performs no I/O/readback. */
size_t qyira_make_mode_write(uint8_t *out,size_t capacity,
                           const uint16_t baseline[QYIRA_CONFIG_COUNT],uint16_t mode);
/* FF06 register40999 =1. Its normal reply equals the request, so parsing it
 * returns METER_PARSE_ECHO with ambiguous_ack=true; later readback is required. */
size_t qyira_make_reboot(uint8_t *out,size_t capacity);
meter_parse_status_t qyira_parse_response(const uint8_t *raw,size_t length,
                            const uint8_t *request,size_t request_length,
                            qyira_reply_t *reply);
