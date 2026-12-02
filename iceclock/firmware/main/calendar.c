#include "calendar.h"
#include <string.h>
static bool leap(int year) { return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0); }
static int month_days(int year, int month)
{
    static const int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return days[month] + (month == 1 && leap(year));
}
bool calendar_valid(const struct tm *t)
{
    return t && t->tm_year >= 100 && t->tm_year <= 199 && t->tm_mon >= 0 &&
        t->tm_mon < 12 && t->tm_mday >= 1 && t->tm_mday <= month_days(t->tm_year + 1900, t->tm_mon) &&
        t->tm_hour >= 0 && t->tm_hour < 24 && t->tm_min >= 0 && t->tm_min < 60 &&
        t->tm_sec >= 0 && t->tm_sec < 60 && t->tm_wday >= 0 && t->tm_wday < 7;
}
static int bcd(uint8_t v) { return (v & 15) > 9 || (v >> 4) > 9 ? -1 : (v >> 4) * 10 + (v & 15); }
bool calendar_decode_rtc(const uint8_t r[7], struct tm *t)
{
    if (!r || !t || (r[5] & 0x80)) return false; /* this profile covers 2000..2099 */
    memset(t, 0, sizeof(*t));
    t->tm_sec = bcd(r[0] & 0x7f);
    t->tm_min = bcd(r[1] & 0x7f);
    int hour = bcd(r[2] & ((r[2] & 0x40) ? 0x1f : 0x3f));
    if ((r[2] & 0x40) && (hour < 1 || hour > 12)) return false;
    t->tm_hour = r[2] & 0x40 ? hour % 12 + ((r[2] & 0x20) ? 12 : 0) : hour;
    int weekday = bcd(r[3] & 7);
    if (weekday < 1 || weekday > 7) return false;
    t->tm_wday = weekday - 1;
    t->tm_mday = bcd(r[4] & 0x3f);
    t->tm_mon = bcd(r[5] & 0x1f) - 1;
    int year = bcd(r[6]);
    if (year < 0) return false;
    t->tm_year = year + 100;
    t->tm_isdst = 0; /* DS3231 stores UTC; local timezone is only a display policy. */
    return calendar_valid(t);
}
time_t calendar_utc_epoch(const struct tm *t)
{
    if (!calendar_valid(t)) return (time_t)-1;
    int64_t days = 0;
    for (int year = 1970; year < t->tm_year + 1900; ++year) days += leap(year) ? 366 : 365;
    for (int month = 0; month < t->tm_mon; ++month) days += month_days(t->tm_year + 1900, month);
    days += t->tm_mday - 1;
    return days * 86400 + t->tm_hour * 3600 + t->tm_min * 60 + t->tm_sec;
}
