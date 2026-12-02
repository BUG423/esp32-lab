#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
bool calendar_valid(const struct tm *value);
bool calendar_decode_rtc(const uint8_t registers[7], struct tm *value);
time_t calendar_utc_epoch(const struct tm *value);
