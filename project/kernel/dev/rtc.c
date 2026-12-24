/* CMOS RTC. See include/kernel/rtc.h. */

#include <kernel/rtc.h>
#include <kernel/cpu.h>

/* The CMOS is reached through an index port and a data port. Bit 7 of the
 * index doubles as "disable NMI" - a hardware shortcut from the original AT.
 * The register numbers here are all below 0x80, so NMIs stay enabled. */
#define CMOS_INDEX 0x70
#define CMOS_DATA  0x71

#define REG_SECONDS  0x00
#define REG_MINUTES  0x02
#define REG_HOURS    0x04
#define REG_DAY      0x07
#define REG_MONTH    0x08
#define REG_YEAR     0x09
#define REG_STATUS_A 0x0A
#define REG_STATUS_B 0x0B
/* Not standardised by the original RTC, but the conventional location, and
 * the one the ACPI FADT names on QEMU and on most firmware. */
#define REG_CENTURY  0x32

#define STATUS_A_UPDATING 0x80 /* the clock is mid-update; values may tear */
#define STATUS_B_24HOUR   0x02
#define STATUS_B_BINARY   0x04 /* clear means the values are BCD */
#define HOURS_PM          0x80 /* 12-hour mode only */

static uint8_t cmos_read(uint8_t reg)
{
    outb(CMOS_INDEX, reg);
    return inb(CMOS_DATA);
}

static uint8_t bcd_to_binary(uint8_t v)
{
    return (uint8_t)((v >> 4) * 10 + (v & 0x0F));
}

#define RAW_FIELDS 7

static void read_raw(uint8_t raw[RAW_FIELDS])
{
    /* The update-in-progress flag goes up about 244 us before the RTC
     * changes its registers, so waiting for it to be clear and then reading
     * quickly is usually enough. Usually is the problem - hence the
     * read-until-two-agree loop in rtc_read(). */
    while (cmos_read(REG_STATUS_A) & STATUS_A_UPDATING) {
        cpu_pause();
    }
    raw[0] = cmos_read(REG_SECONDS);
    raw[1] = cmos_read(REG_MINUTES);
    raw[2] = cmos_read(REG_HOURS);
    raw[3] = cmos_read(REG_DAY);
    raw[4] = cmos_read(REG_MONTH);
    raw[5] = cmos_read(REG_YEAR);
    raw[6] = cmos_read(REG_CENTURY);
}

void rtc_read(rtc_time_t *out)
{
    uint8_t now[RAW_FIELDS];
    uint8_t before[RAW_FIELDS];

    /* Two identical reads in a row cannot straddle an update. Bounded,
     * because a CMOS that never settles must not hang the boot; on the last
     * round the most recent read is used as it is. */
    read_raw(now);
    for (int attempt = 0; attempt < 5; attempt++) {
        int same = 1;
        for (int i = 0; i < RAW_FIELDS; i++) {
            before[i] = now[i];
        }
        read_raw(now);
        for (int i = 0; i < RAW_FIELDS; i++) {
            same &= (before[i] == now[i]);
        }
        if (same) {
            break;
        }
    }

    const uint8_t status_b = cmos_read(REG_STATUS_B);
    const uint8_t pm       = now[2] & HOURS_PM;

    now[2] &= (uint8_t)~HOURS_PM;
    if (!(status_b & STATUS_B_BINARY)) {
        for (int i = 0; i < RAW_FIELDS; i++) {
            now[i] = bcd_to_binary(now[i]);
        }
    }

    uint8_t hour = now[2];
    if (!(status_b & STATUS_B_24HOUR)) {
        /* 12-hour clock: 12 AM is midnight, 12 PM is noon. */
        if (hour == 12) {
            hour = 0;
        }
        if (pm) {
            hour = (uint8_t)(hour + 12);
        }
    }

    /* Trust the century register only if it says something plausible;
     * otherwise assume the two-digit year is this century. */
    const uint8_t century = (now[6] >= 19 && now[6] <= 21) ? now[6] : 20;

    out->second = now[0];
    out->minute = now[1];
    out->hour   = hour;
    out->day    = now[3];
    out->month  = now[4];
    out->year   = (uint16_t)(century * 100 + now[5]);
}

/* Days since 1970-01-01 for a proleptic Gregorian date, and back. These are
 * Howard Hinnant's public-domain algorithms: they treat March as the first
 * month, so that the leap day falls at the end of the year and needs no
 * special case, and they count in 400-year eras, the period after which the
 * Gregorian calendar repeats exactly. */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= (m <= 2);
    const int64_t  era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int64_t *y, unsigned *m, unsigned *d)
{
    z += 719468;
    const int64_t  era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp  = (5 * doy + 2) / 153;

    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int64_t)yoe + era * 400 + (*m <= 2);
}

void rtc_from_unix(uint64_t unix_time, rtc_time_t *out)
{
    int64_t  year;
    unsigned month, day;
    civil_from_days((int64_t)(unix_time / 86400), &year, &month, &day);
    const uint64_t rem = unix_time % 86400;
    out->year          = (uint16_t)year;
    out->month         = (uint8_t)month;
    out->day           = (uint8_t)day;
    out->hour          = (uint8_t)(rem / 3600);
    out->minute        = (uint8_t)((rem / 60) % 60);
    out->second        = (uint8_t)(rem % 60);
}

void rtc_add_seconds(rtc_time_t *t, uint64_t seconds)
{
    const uint64_t secs = (uint64_t)t->hour * 3600 + (uint64_t)t->minute * 60 +
                          t->second + seconds;
    int64_t  year;
    unsigned month, day;

    civil_from_days(days_from_civil(t->year, t->month, t->day) + (int64_t)(secs / 86400),
                    &year, &month, &day);

    const uint64_t rem = secs % 86400;
    t->year   = (uint16_t)year;
    t->month  = (uint8_t)month;
    t->day    = (uint8_t)day;
    t->hour   = (uint8_t)(rem / 3600);
    t->minute = (uint8_t)((rem / 60) % 60);
    t->second = (uint8_t)(rem % 60);
}
