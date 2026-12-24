/* time.c: time.h, in UTC - nyrf keeps no time zone, so localtime is gmtime. */

time_t (time)(time_t *t)
{
    return __time_ptr(t, 0);
}

clock_t clock(void)
{
    return (clock_t)(uptime_ns() / 1000); /* CLOCKS_PER_SEC is a million */
}

double difftime(time_t a, time_t b)
{
    return (double)(a - b);
}

int clock_gettime(int clock, struct timespec *ts)
{
    if (clock == CLOCK_MONOTONIC) {
        const uint64_t ns = uptime_ns();
        ts->tv_sec        = (time_t)(ns / 1000000000);
        ts->tv_nsec       = (long)(ns % 1000000000);
        return 0;
    }
    ts->tv_sec  = __time_ptr(NULL, 0);
    ts->tv_nsec = 0;
    return 0;
}

int timespec_get(struct timespec *ts, int base)
{
    if (base != TIME_UTC) {
        return 0;
    }
    clock_gettime(CLOCK_REALTIME, ts);
    return base;
}

int nanosleep(const struct timespec *req, struct timespec *rem)
{
    sleep_ms((uint64_t)req->tv_sec * 1000 + (uint64_t)req->tv_nsec / 1000000);
    if (rem != NULL) {
        rem->tv_sec  = 0;
        rem->tv_nsec = 0;
    }
    return 0;
}

static int is_leap(long y)
{
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

/* Days since 1970 into a civil date, and back (Howard Hinnant's algorithms). */
struct tm *gmtime_r(const time_t *t, struct tm *out)
{
    long secs = *t;
    long days = secs / 86400, rem = secs % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    out->tm_hour = (int)(rem / 3600);
    out->tm_min  = (int)(rem / 60 % 60);
    out->tm_sec  = (int)(rem % 60);
    out->tm_wday = (int)((days % 7 + 11) % 7); /* 1970-01-01 was a Thursday */
    long z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    long doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    long d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    out->tm_year  = (int)(y - 1900);
    out->tm_mon   = (int)(m - 1);
    out->tm_mday  = (int)d;
    static const int before[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
    out->tm_yday  = before[m - 1] + (int)d - 1 + (m > 2 && is_leap(y));
    out->tm_isdst = 0;
    out->tm_gmtoff = 0;
    out->tm_zone  = "UTC";
    return out;
}

struct tm *gmtime(const time_t *t)
{
    static struct tm tm;
    return gmtime_r(t, &tm);
}

struct tm *localtime_r(const time_t *t, struct tm *out) { return gmtime_r(t, out); }
struct tm *localtime(const time_t *t) { return gmtime(t); }

time_t timegm(struct tm *tm)
{
    /* the fields brought into their ranges first, as mktime must */
    long y = tm->tm_year + 1900L, m = tm->tm_mon;
    y += m / 12;
    m %= 12;
    if (m < 0) {
        m += 12, y--;
    }
    m += 1;
    const long yy = y - (m <= 2), era = (yy >= 0 ? yy : yy - 399) / 400;
    const long yoe = yy - era * 400, mp = (m + 9) % 12;
    const long doy = (153 * mp + 2) / 5 + tm->tm_mday - 1;
    const long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long days = era * 146097 + doe - 719468;
    const time_t t = days * 86400 + tm->tm_hour * 3600L + tm->tm_min * 60L + tm->tm_sec;
    gmtime_r(&t, tm);
    return t;
}

time_t mktime(struct tm *tm)
{
    return timegm(tm);
}

static const char *const wday_names[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *const mon_names[12] = { "January", "February", "March",     "April",   "May",      "June",
                                           "July",    "August",   "September", "October", "November", "December" };

char *asctime(const struct tm *tm)
{
    static char buf[64];
    snprintf(buf, sizeof(buf), "%.3s %.3s%3d %02d:%02d:%02d %d\n", wday_names[tm->tm_wday % 7], mon_names[tm->tm_mon % 12],
             tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec, 1900 + tm->tm_year);
    return buf;
}

char *ctime(const time_t *t)
{
    return asctime(gmtime(t));
}

size_t strftime(char *s, size_t cap, const char *f, const struct tm *tm)
{
    size_t n = 0;
    char   tmp[64];
    for (; *f; f++) {
        const char *add = tmp;
        if (*f != '%') {
            tmp[0] = *f, tmp[1] = 0;
        } else {
            f++;
            if (*f == 'E' || *f == 'O') {
                f++;
            }
            switch (*f) {
            case 'a': snprintf(tmp, sizeof(tmp), "%.3s", wday_names[tm->tm_wday % 7]); break;
            case 'A': add = wday_names[tm->tm_wday % 7]; break;
            case 'b': case 'h': snprintf(tmp, sizeof(tmp), "%.3s", mon_names[tm->tm_mon % 12]); break;
            case 'B': add = mon_names[tm->tm_mon % 12]; break;
            case 'c':
                snprintf(tmp, sizeof(tmp), "%.3s %.3s %2d %02d:%02d:%02d %d", wday_names[tm->tm_wday % 7],
                         mon_names[tm->tm_mon % 12], tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec, 1900 + tm->tm_year);
                break;
            case 'C': snprintf(tmp, sizeof(tmp), "%02d", (1900 + tm->tm_year) / 100); break;
            case 'd': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_mday); break;
            case 'D': snprintf(tmp, sizeof(tmp), "%02d/%02d/%02d", tm->tm_mon + 1, tm->tm_mday, tm->tm_year % 100); break;
            case 'e': snprintf(tmp, sizeof(tmp), "%2d", tm->tm_mday); break;
            case 'F': snprintf(tmp, sizeof(tmp), "%d-%02d-%02d", 1900 + tm->tm_year, tm->tm_mon + 1, tm->tm_mday); break;
            case 'H': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_hour); break;
            case 'I': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_hour % 12 == 0 ? 12 : tm->tm_hour % 12); break;
            case 'j': snprintf(tmp, sizeof(tmp), "%03d", tm->tm_yday + 1); break;
            case 'm': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_mon + 1); break;
            case 'M': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_min); break;
            case 'n': add = "\n"; break;
            case 'p': add = tm->tm_hour < 12 ? "AM" : "PM"; break;
            case 'r':
                snprintf(tmp, sizeof(tmp), "%02d:%02d:%02d %s", tm->tm_hour % 12 == 0 ? 12 : tm->tm_hour % 12, tm->tm_min,
                         tm->tm_sec, tm->tm_hour < 12 ? "AM" : "PM");
                break;
            case 'R': snprintf(tmp, sizeof(tmp), "%02d:%02d", tm->tm_hour, tm->tm_min); break;
            case 's': {
                struct tm c = *tm;
                snprintf(tmp, sizeof(tmp), "%ld", (long)timegm(&c));
                break;
            }
            case 'S': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_sec); break;
            case 't': add = "\t"; break;
            case 'T': snprintf(tmp, sizeof(tmp), "%02d:%02d:%02d", tm->tm_hour, tm->tm_min, tm->tm_sec); break;
            case 'u': snprintf(tmp, sizeof(tmp), "%d", tm->tm_wday == 0 ? 7 : tm->tm_wday); break;
            case 'w': snprintf(tmp, sizeof(tmp), "%d", tm->tm_wday); break;
            case 'x': snprintf(tmp, sizeof(tmp), "%02d/%02d/%02d", tm->tm_mon + 1, tm->tm_mday, tm->tm_year % 100); break;
            case 'X': snprintf(tmp, sizeof(tmp), "%02d:%02d:%02d", tm->tm_hour, tm->tm_min, tm->tm_sec); break;
            case 'y': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_year % 100); break;
            case 'Y': snprintf(tmp, sizeof(tmp), "%d", 1900 + tm->tm_year); break;
            case 'z': add = "+0000"; break;
            case 'Z': add = "UTC"; break;
            case '%': add = "%"; break;
            default: snprintf(tmp, sizeof(tmp), "%%%c", *f); break;
            }
        }
        const size_t l = strlen(add);
        if (n + l >= cap) {
            if (cap > 0) {
                s[0] = 0;
            }
            return 0;
        }
        memcpy(s + n, add, l);
        n += l;
    }
    s[n] = 0;
    return n;
}
