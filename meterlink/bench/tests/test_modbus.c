#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "bench_modbus.h"

static void checksum(uint8_t *frame, size_t size)
{
    uint16_t crc = bench_modbus_crc16(frame, size - 2);
    frame[size - 2] = crc & 255;
    frame[size - 1] = crc >> 8;
}

int main(void)
{
    uint8_t request[] = {1,3,0,0,0,2};
    assert(bench_modbus_crc16(request, sizeof(request)) == 0x0bc4);
    /* Captured QY-IRA001 response, also valid for the two-register parser. */
    uint8_t captured[] = {1,3,4,0,0,0,0,0xfa,0x33};
    bench_modbus_response_t result;
    assert(bench_modbus_find_response(captured,sizeof(captured),1,3,&result));
    assert(result.offset == 0 && result.length == 9 && result.registers[0] == 0);
    for (size_t i = 0; i < sizeof(captured); ++i)
        assert(!bench_modbus_find_response(captured,i,1,3,&result));
    assert(!bench_modbus_find_response(captured,sizeof(captured),2,3,&result));
    captured[3] ^= 1;
    assert(!bench_modbus_find_response(captured,sizeof(captured),1,3,&result));
    captured[3] ^= 1;
    uint8_t noise[32] = {0xff,0x01,0xff};
    memcpy(noise+3,captured,sizeof(captured));
    assert(bench_modbus_find_response(noise,12,1,3,&result));
    assert(result.offset == 3 && !memcmp(noise+result.offset,captured,result.length));
    uint8_t echo[] = {1,3,0,0,0,2,0xc4,0x0b};
    assert(!bench_modbus_find_response(echo,sizeof(echo),1,3,&result));
    captured[1] = 4; checksum(captured,sizeof(captured));
    assert(!bench_modbus_find_response(captured,sizeof(captured),1,3,&result));
    uint8_t exception[] = {1,0x83,2,0,0}; checksum(exception,sizeof(exception));
    assert(bench_modbus_find_response(exception,sizeof(exception),1,3,&result));
    assert(result.function == 0x83 && result.exception == 2 && result.length == 5);
    puts("Modbus parser: CRC, partial, noise, echo, slave, function and exception checks passed");
}
