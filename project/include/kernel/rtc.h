/* The CMOS real-time clock - wall-clock time, read once at boot.
 *
 * Every other clock in this kernel counts from power-on and knows nothing of
 * dates. The RTC is the battery-backed one that does. Its resolution is one
 * second and reading it is slow, so it is read exactly once; after that the
 * date is "boot time plus uptime", with uptime from the TSC (see
 * clock_walltime() in clock.h).
 *
 * On QEMU it is set from the host clock at start-up, in UTC unless told
 * otherwise, so that is what the kernel reports.
 */
#ifndef NYRF_RTC_H
#define NYRF_RTC_H

#include <stdint.h>

typedef struct {
    uint16_t year;   /* full year, e.g. 2026 */
    uint8_t  month;  /* 1-12 */
    uint8_t  day;    /* 1-31 */
    uint8_t  hour;   /* 0-23 */
    uint8_t  minute;
    uint8_t  second;
} rtc_time_t;

/* Reads a consistent snapshot - never one torn across an update - and
 * normalises BCD and 12-hour formats away. */
void rtc_read(rtc_time_t *out);

/* Adds `seconds` to *t, carrying through minutes, hours, days, months and
 * years, leap years included. */
void rtc_add_seconds(rtc_time_t *t, uint64_t seconds);

/* Seconds since 1970-01-01 as a date and time. */
void rtc_from_unix(uint64_t unix_time, rtc_time_t *out);

#endif /* NYRF_RTC_H */
