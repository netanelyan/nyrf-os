#ifndef _TIME_H
#define _TIME_H
#include <stddef.h>
/* The wall clock, in UTC: nyrf keeps no time zone. */
typedef long time_t;
typedef long clock_t;
#define CLOCKS_PER_SEC 1000000L
#define TIME_UTC       1
#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1
struct tm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
    long        tm_gmtoff;
    const char *tm_zone;
};
struct timespec {
    time_t tv_sec;
    long   tv_nsec;
};
/* time(&t) and time(NULL), as C has it - and time(), as nyrf's own programs call it. */
time_t __time_ptr(time_t *t, ...);
#ifndef _NYRF_TIME
#define _NYRF_TIME
#define time(...) __time_ptr(__VA_ARGS__ __VA_OPT__(,) 0)
#endif
clock_t    clock(void);
double     difftime(time_t a, time_t b);
time_t     mktime(struct tm *tm);
time_t     timegm(struct tm *tm);
struct tm *gmtime(const time_t *t);
struct tm *gmtime_r(const time_t *t, struct tm *out);
struct tm *localtime(const time_t *t);
struct tm *localtime_r(const time_t *t, struct tm *out);
char      *asctime(const struct tm *tm);
char      *ctime(const time_t *t);
size_t     strftime(char *s, size_t cap, const char *fmt, const struct tm *tm);
int        timespec_get(struct timespec *ts, int base);
int        clock_gettime(int clock, struct timespec *ts);
int        nanosleep(const struct timespec *req, struct timespec *rem);
#endif
