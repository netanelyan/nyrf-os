/* Date: a time value in milliseconds since 1970 (UTC), NaN when invalid.
 *
 * Days to and from years, months and days by Howard Hinnant's algorithms,
 * which are exact over the whole range Date allows. Local time is UTC
 * moved by the host's time zone - a fixed offset, as nyrf's clock keeps it,
 * so there is no summer time to account for. Text is read in the ISO
 * format the language defines and, forgivingly, in the forms pages and
 * servers write ("Thu, 24 Dec 2026 08:00:00 GMT", "Dec 24, 2026",
 * "2026/12/24 10:00"). */

#include "js_int.h"

#define NATIVE(name) static jsval name(js_rt *rt, jsval this_val, int argc, jsval *argv, int magic)
#define UNUSED_ARGS  \
    (void)rt;        \
    (void)this_val;  \
    (void)argc;      \
    (void)argv;      \
    (void)magic

#define MS_DAY 86400000.0

static const char *const day_names[7]    = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const month_names[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                             "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
static const char *const month_long[12]  = { "january", "february", "march", "april", "may", "june",
                                             "july", "august", "september", "october", "november", "december" };

/* -- calendar arithmetic ---------------------------------------------------------------------------------- */

static double days_from_civil(double y, double m, double d)
{
    /* m 1..12 */
    y -= m <= 2;
    const double era = js_floor(y / 400);
    const double yoe = y - era * 400;
    const double mp  = m > 2 ? m - 3 : m + 9;
    const double doy = js_floor((153 * mp + 2) / 5) + d - 1;
    const double doe = yoe * 365 + js_floor(yoe / 4) - js_floor(yoe / 100) + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(double z, int *yy, int *mm, int *dd)
{
    z += 719468;
    const double era = js_floor(z / 146097);
    const double doe = z - era * 146097;
    const double yoe = js_floor((doe - js_floor(doe / 1460) + js_floor(doe / 36524) - js_floor(doe / 146096)) / 365);
    const double y   = yoe + era * 400;
    const double doy = doe - (365 * yoe + js_floor(yoe / 4) - js_floor(yoe / 100));
    const double mp  = js_floor((5 * doy + 2) / 153);
    const double d   = doy - js_floor((153 * mp + 2) / 5) + 1;
    const double m   = mp < 10 ? mp + 3 : mp - 9;
    *yy = (int)(y + (m <= 2));
    *mm = (int)m;
    *dd = (int)d;
}

/* MakeDate from parts that may overflow: month 13 is January next year. */
static double make_time(double y, double mon, double d, double h, double mi, double s, double ms)
{
    if (y != y || mon != mon || d != d || h != h || mi != mi || s != s || ms != ms || js_isinf(y) || js_isinf(mon) ||
        js_isinf(d) || js_isinf(h) || js_isinf(mi) || js_isinf(s) || js_isinf(ms)) {
        return JS_NAN;
    }
    y   = js_trunc(y);
    mon = js_trunc(mon);
    const double ym = y + js_floor(mon / 12);
    const double mn = js_fmod(mon, 12) + (js_fmod(mon, 12) < 0 ? 12 : 0);
    const double days = days_from_civil(ym, mn + 1, 1) + js_trunc(d) - 1;
    return days * MS_DAY + js_trunc(h) * 3600000.0 + js_trunc(mi) * 60000.0 + js_trunc(s) * 1000.0 + js_trunc(ms);
}

static double time_clip(double t)
{
    if (t != t || t > 8.64e15 || t < -8.64e15) {
        return JS_NAN;
    }
    return js_trunc(t) + 0.0;
}

typedef struct {
    int year, month, day, hour, minute, second, ms, wday;
} parts_t;

static void split_time(double t, parts_t *p)
{
    const double days = js_floor(t / MS_DAY);
    double       rem  = t - days * MS_DAY;
    civil_from_days(days, &p->year, &p->month, &p->day);
    p->month -= 1;
    p->hour   = (int)(rem / 3600000.0);
    rem -= p->hour * 3600000.0;
    p->minute = (int)(rem / 60000.0);
    rem -= p->minute * 60000.0;
    p->second = (int)(rem / 1000.0);
    p->ms     = (int)(rem - p->second * 1000.0);
    const double w = js_fmod(days + 4, 7);
    p->wday   = (int)(w < 0 ? w + 7 : w);
}

static double tz_ms(js_rt *rt)
{
    return rt->host.tz_minutes != NULL ? rt->host.tz_minutes() * 60000.0 : 0;
}

static double now_ms(js_rt *rt)
{
    return rt->host.now_ms != NULL ? (double)rt->host.now_ms() : 0;
}

/* -- parsing ------------------------------------------------------------------------------------------------ */

static int digits(const char *s, int n, int *out)
{
    int v = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return 0;
        }
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return 1;
}

/* The ISO format: NaN if it is not that. */
static double parse_iso(js_rt *rt, const char *s, size_t n)
{
    size_t i = 0;
    int    sign = 1, year, mon = 1, day = 1, h = 0, mi = 0, sec = 0, ms = 0;
    if (i < n && (s[i] == '+' || s[i] == '-')) {
        sign = s[i] == '-' ? -1 : 1;
        if (i + 7 > n || !digits(s + 1, 6, &year)) {
            return JS_NAN;
        }
        i = 7;
    } else {
        if (n < 4 || !digits(s, 4, &year)) {
            return JS_NAN;
        }
        i = 4;
    }
    year *= sign;
    int date_only = 1;
    if (i < n && s[i] == '-') {
        if (i + 3 > n || !digits(s + i + 1, 2, &mon)) {
            return JS_NAN;
        }
        i += 3;
        if (i < n && s[i] == '-') {
            if (i + 3 > n || !digits(s + i + 1, 2, &day)) {
                return JS_NAN;
            }
            i += 3;
        }
    }
    int has_tz = 0;
    double off = 0;
    if (i < n && (s[i] == 'T' || s[i] == 't' || s[i] == ' ')) {
        date_only = 0;
        if (i + 6 > n || !digits(s + i + 1, 2, &h) || s[i + 3] != ':' || !digits(s + i + 4, 2, &mi)) {
            return JS_NAN;
        }
        i += 6;
        if (i < n && s[i] == ':') {
            if (i + 3 > n || !digits(s + i + 1, 2, &sec)) {
                return JS_NAN;
            }
            i += 3;
            if (i < n && (s[i] == '.' || s[i] == ',')) {
                i++;
                int scale = 100, any = 0;
                while (i < n && s[i] >= '0' && s[i] <= '9') {
                    ms += (s[i] - '0') * scale;
                    scale /= 10;
                    any = 1;
                    i++;
                }
                if (!any) {
                    return JS_NAN;
                }
            }
        }
    }
    if (i < n && (s[i] == 'Z' || s[i] == 'z')) {
        has_tz = 1;
        i++;
    } else if (i < n && (s[i] == '+' || s[i] == '-') && !date_only) {
        int oh, om = 0;
        const int sg = s[i] == '-' ? -1 : 1;
        if (i + 3 > n || !digits(s + i + 1, 2, &oh)) {
            return JS_NAN;
        }
        i += 3;
        if (i < n && s[i] == ':') {
            i++;
        }
        if (i + 2 <= n && digits(s + i, 2, &om)) {
            i += 2;
        }
        has_tz = 1;
        off    = sg * (oh * 60 + om) * 60000.0;
    }
    if (i != n || mon < 1 || mon > 12 || day < 1 || day > 31 || h > 24 || mi > 59 || sec > 59 ||
        (h == 24 && (mi || sec || ms))) {
        return JS_NAN;
    }
    double t = make_time(year, mon - 1, day, h, mi, sec, ms);
    /* A date alone is UTC; a date and time without a zone is local. */
    if (has_tz) {
        t -= off;
    } else if (!date_only) {
        t -= tz_ms(rt);
    }
    return t;
}

/* Anything else: words and numbers, as browsers read them. */
static double parse_loose(js_rt *rt, const char *s, size_t n)
{
    int    nums[8], nn = 0, month = -1, pm = -1, have_tz = 0, year = -1;
    int    h = 0, mi = 0, sec = 0, have_time = 0;
    double off = 0;
    for (size_t i = 0; i < n;) {
        const char c = s[i];
        if (c >= '0' && c <= '9') {
            int v = 0;
            size_t k = i;
            while (k < n && s[k] >= '0' && s[k] <= '9') {
                v = v * 10 + (s[k] - '0');
                k++;
            }
            if (k < n && s[k] == ':') {
                /* A time: h:mm[:ss] */
                h = v;
                k++;
                int m2 = 0;
                while (k < n && s[k] >= '0' && s[k] <= '9') {
                    m2 = m2 * 10 + (s[k] - '0');
                    k++;
                }
                mi = m2;
                if (k < n && s[k] == ':') {
                    k++;
                    int s2 = 0;
                    while (k < n && s[k] >= '0' && s[k] <= '9') {
                        s2 = s2 * 10 + (s[k] - '0');
                        k++;
                    }
                    sec = s2;
                    if (k < n && s[k] == '.') {
                        k++;
                        while (k < n && s[k] >= '0' && s[k] <= '9') {
                            k++;
                        }
                    }
                }
                have_time = 1;
            } else if (nn < 8) {
                if (k - i >= 3 && year < 0) {
                    year = v;
                } else {
                    nums[nn++] = v;
                }
            }
            i = k;
        } else if ((c == '+' || c == '-') && i + 1 < n && s[i + 1] >= '0' && s[i + 1] <= '9' && (have_tz || have_time)) {
            int v = 0;
            size_t k = i + 1, nd = 0;
            while (k < n && s[k] >= '0' && s[k] <= '9') {
                v = v * 10 + (s[k] - '0');
                k++;
                nd++;
            }
            if (k < n && s[k] == ':') {
                int m2 = 0;
                k++;
                while (k < n && s[k] >= '0' && s[k] <= '9') {
                    m2 = m2 * 10 + (s[k] - '0');
                    k++;
                }
                v = v * 100 + m2;
                nd = 4;
            }
            const int mins = nd <= 2 ? v * 60 : (v / 100) * 60 + v % 100;
            off            = (c == '-' ? -1 : 1) * mins * 60000.0;
            have_tz        = 1;
            i              = k;
        } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
            char   w[16];
            size_t k = 0;
            while (i < n && ((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z'))) {
                if (k < sizeof(w) - 1) {
                    w[k++] = (char)(s[i] | 0x20);
                }
                i++;
            }
            w[k] = '\0';
            if (strcmp(w, "am") == 0 || strcmp(w, "pm") == 0) {
                pm = w[0] == 'p';
            } else if (strcmp(w, "gmt") == 0 || strcmp(w, "utc") == 0 || strcmp(w, "z") == 0 || strcmp(w, "ut") == 0) {
                have_tz = 1;
            } else if (k >= 3) {
                for (int m = 0; m < 12; m++) {
                    if (strncmp(w, month_long[m], 3) == 0) {
                        month = m;
                    }
                }
            }
        } else {
            i++;
        }
    }
    int day;
    if (month >= 0) {
        if (nn < 1) {
            return JS_NAN;
        }
        day = nums[0];
        if (year < 0) {
            if (nn < 2) {
                return JS_NAN;
            }
            year = nums[1];
        }
    } else if (year >= 0 && nn >= 2) {
        /* 2026/12/24 */
        month = nums[0] - 1;
        day   = nums[1];
    } else if (nn >= 2 && year >= 0) {
        month = nums[0] - 1;
        day   = nums[1];
    } else if (nn >= 3) {
        /* 12/24/26 */
        month = nums[0] - 1;
        day   = nums[1];
        year  = nums[2] < 50 ? 2000 + nums[2] : nums[2] < 100 ? 1900 + nums[2] : nums[2];
    } else {
        return JS_NAN;
    }
    if (year >= 0 && year < 100 && month >= 0) {
        year += year < 50 ? 2000 : 1900;
    }
    if (pm == 1 && h < 12) {
        h += 12;
    } else if (pm == 0 && h == 12) {
        h = 0;
    }
    if (month < 0 || month > 11 || day < 1 || day > 31 || year < 0) {
        return JS_NAN;
    }
    double t = make_time(year, month, day, h, mi, sec, 0);
    t -= have_tz ? off : tz_ms(rt);
    return t;
}

static double parse_date(js_rt *rt, js_str *str)
{
    const char *s = js_str_flat(rt, str);
    size_t      n = str->len;
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\n')) {
        n--;
    }
    while (n > 0 && (*s == ' ' || *s == '\t')) {
        s++, n--;
    }
    double t = parse_iso(rt, s, n);
    if (t != t) {
        t = parse_loose(rt, s, n);
    }
    return time_clip(t);
}

/* -- the object --------------------------------------------------------------------------------------------- */

static js_obj *this_date(js_rt *rt, jsval this_val)
{
    return js_this_obj(rt, this_val, C_DATE, "Date method");
}

static jsval new_date(js_rt *rt, js_obj *proto, double t)
{
    js_obj *d = js_obj_new(rt, C_DATE, proto);
    d->u.date = time_clip(t);
    return MK_OBJ(d);
}

static void fmt_offset(js_rt *rt, char *out)
{
    const int m  = rt->host.tz_minutes != NULL ? rt->host.tz_minutes() : 0;
    const int am = m < 0 ? -m : m;
    js_snprintf(out, 16, "%c%c%c%c%c", m < 0 ? '-' : '+', '0' + am / 600, '0' + am / 60 % 10, '0' + am % 60 / 10,
                '0' + am % 10);
}

static void two(char *o, int v)
{
    o[0] = (char)('0' + v / 10 % 10);
    o[1] = (char)('0' + v % 10);
}

jsval js_date_to_iso(js_rt *rt, double t)
{
    if (t != t) {
        return js_str_val(rt, "Invalid Date");
    }
    parts_t p;
    split_time(t, &p);
    char out[40];
    int  o = 0;
    if (p.year < 0 || p.year > 9999) {
        o += js_snprintf(out, sizeof(out), "%c%c%c%c%c%c%c", p.year < 0 ? '-' : '+', '0' + (p.year < 0 ? -p.year : p.year) / 100000 % 10,
                         '0' + (p.year < 0 ? -p.year : p.year) / 10000 % 10, '0' + (p.year < 0 ? -p.year : p.year) / 1000 % 10,
                         '0' + (p.year < 0 ? -p.year : p.year) / 100 % 10, '0' + (p.year < 0 ? -p.year : p.year) / 10 % 10,
                         '0' + (p.year < 0 ? -p.year : p.year) % 10);
    } else {
        two(out, p.year / 100);
        two(out + 2, p.year % 100);
        o = 4;
    }
    out[o++] = '-';
    two(out + o, p.month + 1), o += 2;
    out[o++] = '-';
    two(out + o, p.day), o += 2;
    out[o++] = 'T';
    two(out + o, p.hour), o += 2;
    out[o++] = ':';
    two(out + o, p.minute), o += 2;
    out[o++] = ':';
    two(out + o, p.second), o += 2;
    out[o++] = '.';
    out[o++] = (char)('0' + p.ms / 100);
    two(out + o, p.ms % 100), o += 2;
    out[o++] = 'Z';
    return js_string(rt, out, (size_t)o);
}

NATIVE(date_ctor)
{
    UNUSED_ARGS;
    if (js_is_undefined(rt->new_target)) {
        /* Date() as a function: the time now, as text. */
        js_obj *d = V_OBJ(new_date(rt, rt->proto[PR_DATE], now_ms(rt)));
        js_push_tmp(rt, MK_OBJ(d));
        const jsval f = js_get_atom(rt, MK_OBJ(d), A_toString);
        const jsval r = js_call_v(rt, f, MK_OBJ(d), 0, NULL);
        js_pop_tmp(rt, 1);
        return r;
    }
    js_obj *proto = js_proto_from_ctor(rt, rt->new_target, PR_DATE);
    if (proto == NULL) {
        return JS_EXCEPTION;
    }
    if (argc == 0) {
        return new_date(rt, proto, now_ms(rt));
    }
    if (argc == 1) {
        jsval v = argv[0];
        if (js_is_object(v) && V_OBJ(v)->cls == C_DATE) {
            return new_date(rt, proto, V_OBJ(v)->u.date);
        }
        v = js_to_primitive(rt, v, 0);
        if (v == JS_EXCEPTION) {
            return v;
        }
        if (js_is_string(v)) {
            return new_date(rt, proto, parse_date(rt, V_STR(v)));
        }
        double t;
        if (js_tonum(rt, v, &t) < 0) {
            return JS_EXCEPTION;
        }
        return new_date(rt, proto, t);
    }
    double f[7] = { 0, 0, 1, 0, 0, 0, 0 };
    for (int i = 0; i < argc && i < 7; i++) {
        if (js_tonum(rt, argv[i], &f[i]) < 0) {
            return JS_EXCEPTION;
        }
    }
    if (f[0] == f[0] && js_trunc(f[0]) >= 0 && js_trunc(f[0]) <= 99) {
        f[0] = 1900 + js_trunc(f[0]);
    }
    return new_date(rt, proto, make_time(f[0], f[1], f[2], f[3], f[4], f[5], f[6]) - tz_ms(rt));
}

NATIVE(date_now)
{
    UNUSED_ARGS;
    return js_number(now_ms(rt));
}

NATIVE(date_parse)
{
    UNUSED_ARGS;
    js_str *s = js_tostr_s(rt, js_arg(argc, argv, 0));
    if (s == NULL) {
        return JS_EXCEPTION;
    }
    return js_number(parse_date(rt, s));
}

NATIVE(date_utc)
{
    UNUSED_ARGS;
    double f[7] = { JS_NAN, 0, 1, 0, 0, 0, 0 };
    for (int i = 0; i < argc && i < 7; i++) {
        if (js_tonum(rt, argv[i], &f[i]) < 0) {
            return JS_EXCEPTION;
        }
    }
    if (f[0] == f[0] && js_trunc(f[0]) >= 0 && js_trunc(f[0]) <= 99) {
        f[0] = 1900 + js_trunc(f[0]);
    }
    return js_number(time_clip(make_time(f[0], f[1], f[2], f[3], f[4], f[5], f[6])));
}

enum { G_TIME, G_YEAR, G_MONTH, G_DATE, G_DAY, G_HOURS, G_MINUTES, G_SECONDS, G_MS, G_TZ, G_YEAR2 };

/* get*: magic is the field, + 16 for the UTC ones. */
NATIVE(date_get)
{
    UNUSED_ARGS;
    js_obj *d = this_date(rt, this_val);
    if (d == NULL) {
        return JS_EXCEPTION;
    }
    const double t = d->u.date;
    const int    f = magic & 15, utc = magic & 16;
    if (f == G_TIME) {
        return js_number(t);
    }
    if (t != t) {
        return js_number(JS_NAN);
    }
    if (f == G_TZ) {
        return js_number(-tz_ms(rt) / 60000.0);
    }
    parts_t p;
    split_time(utc ? t : t + tz_ms(rt), &p);
    switch (f) {
    case G_YEAR: return js_number(p.year);
    case G_YEAR2: return js_number(p.year - 1900);
    case G_MONTH: return js_number(p.month);
    case G_DATE: return js_number(p.day);
    case G_DAY: return js_number(p.wday);
    case G_HOURS: return js_number(p.hour);
    case G_MINUTES: return js_number(p.minute);
    case G_SECONDS: return js_number(p.second);
    default: return js_number(p.ms);
    }
}

/* set*: magic is the first field it sets, + 16 for UTC. The later arguments set the fields after it. */
NATIVE(date_set)
{
    UNUSED_ARGS;
    js_obj *d = this_date(rt, this_val);
    if (d == NULL) {
        return JS_EXCEPTION;
    }
    const int f = magic & 15, utc = magic & 16;
    double    a[4];
    for (int i = 0; i < 4; i++) {
        a[i] = JS_NAN;
        if (i < argc && js_tonum(rt, argv[i], &a[i]) < 0) {
            return JS_EXCEPTION;
        }
    }
    if (f == G_TIME) {
        d->u.date = time_clip(a[0]);
        return js_number(d->u.date);
    }
    double t = d->u.date;
    if (t != t) {
        if (f != G_YEAR) {
            return js_number(JS_NAN);
        }
        t = 0;
    }
    const double tz = utc ? 0 : tz_ms(rt);
    parts_t      p;
    split_time(t + tz, &p);
    double v[7] = { p.year, p.month, p.day, p.hour, p.minute, p.second, p.ms };
    /* Which field the first argument is, and how many may follow it. */
    int start, most;
    switch (f) {
    case G_YEAR: start = 0, most = 3; break;
    case G_MONTH: start = 1, most = 2; break;
    case G_DATE: start = 2, most = 1; break;
    case G_HOURS: start = 3, most = 4; break;
    case G_MINUTES: start = 4, most = 3; break;
    case G_SECONDS: start = 5, most = 2; break;
    default: start = 6, most = 1; break;
    }
    for (int i = 0; i < most && i < (argc > 0 ? argc : 1); i++) {
        v[start + i] = a[i];
    }
    d->u.date = time_clip(make_time(v[0], v[1], v[2], v[3], v[4], v[5], v[6]) - tz);
    return js_number(d->u.date);
}

enum { F_STRING, F_DATE, F_TIME, F_UTC, F_ISO, F_LOCALE, F_LOCALE_DATE, F_LOCALE_TIME, F_JSON };

NATIVE(date_format)
{
    UNUSED_ARGS;
    if (magic == F_JSON) {
        const jsval tv = js_to_primitive(rt, this_val, 1);
        if (tv == JS_EXCEPTION) {
            return tv;
        }
        if (js_is_number(tv) && (js_num(tv) != js_num(tv) || js_isinf(js_num(tv)))) {
            return JS_NULL;
        }
        const jsval f = js_get_atom(rt, this_val, A_toISOString);
        if (f == JS_EXCEPTION) {
            return f;
        }
        return js_call_v(rt, f, this_val, 0, NULL);
    }
    js_obj *d = this_date(rt, this_val);
    if (d == NULL) {
        return JS_EXCEPTION;
    }
    const double t = d->u.date;
    if (t != t) {
        if (magic == F_ISO) {
            return js_throw_err(rt, E_RANGE, "Invalid time value");
        }
        return js_str_val(rt, "Invalid Date");
    }
    if (magic == F_ISO) {
        return js_date_to_iso(rt, t);
    }
    parts_t p;
    split_time(magic == F_UTC ? t : t + tz_ms(rt), &p);
    char tz[16];
    fmt_offset(rt, tz);
    char year[16];
    js_snprintf(year, sizeof(year), p.year < 0 ? "-%d" : "%d", p.year < 0 ? -p.year : p.year);
    if (p.year >= 0 && p.year < 1000) {
        js_snprintf(year, sizeof(year), "%c%c%c%c", '0' + p.year / 1000, '0' + p.year / 100 % 10, '0' + p.year / 10 % 10, '0' + p.year % 10);
    }
    char hms[12];
    two(hms, p.hour), hms[2] = ':', two(hms + 3, p.minute), hms[5] = ':', two(hms + 6, p.second), hms[8] = '\0';
    char dd[4];
    two(dd, p.day), dd[2] = '\0';
    switch (magic) {
    case F_STRING:
        return js_stringf(rt, "%s %s %s %s %s GMT%s", day_names[p.wday], month_names[p.month], dd, year, hms, tz);
    case F_DATE: return js_stringf(rt, "%s %s %s %s", day_names[p.wday], month_names[p.month], dd, year);
    case F_TIME: return js_stringf(rt, "%s GMT%s", hms, tz);
    case F_UTC: return js_stringf(rt, "%s, %s %s %s %s GMT", day_names[p.wday], dd, month_names[p.month], year, hms);
    default: {
        const int h12 = p.hour % 12 == 0 ? 12 : p.hour % 12;
        char      tm[24];
        js_snprintf(tm, sizeof(tm), "%d:%c%c:%c%c %s", h12, '0' + p.minute / 10, '0' + p.minute % 10, '0' + p.second / 10,
                    '0' + p.second % 10, p.hour < 12 ? "AM" : "PM");
        if (magic == F_LOCALE_TIME) {
            return js_str_val(rt, tm);
        }
        if (magic == F_LOCALE_DATE) {
            return js_stringf(rt, "%d/%d/%d", p.month + 1, p.day, p.year);
        }
        return js_stringf(rt, "%d/%d/%d, %s", p.month + 1, p.day, p.year, tm);
    }
    }
}

NATIVE(date_to_primitive)
{
    UNUSED_ARGS;
    if (!js_is_object(this_val)) {
        return js_throw_err(rt, E_TYPE, "Date.prototype[Symbol.toPrimitive] called on non-object");
    }
    const jsval h = js_arg(argc, argv, 0);
    const char *hint = js_is_string(h) ? js_cstr(rt, h) : "";
    const int   number = strcmp(hint, "number") == 0;
    if (!number && strcmp(hint, "string") != 0 && strcmp(hint, "default") != 0) {
        return js_throw_err(rt, E_TYPE, "Invalid hint");
    }
    const int order[2] = { number ? A_valueOf : A_toString, number ? A_toString : A_valueOf };
    for (int i = 0; i < 2; i++) {
        const jsval f = js_get_atom(rt, this_val, order[i]);
        if (f == JS_EXCEPTION) {
            return f;
        }
        if (js_callable(f)) {
            const jsval r = js_call_v(rt, f, this_val, 0, NULL);
            if (r == JS_EXCEPTION || !js_is_object(r)) {
                return r;
            }
        }
    }
    return js_throw_err(rt, E_TYPE, "Cannot convert object to primitive value");
}

void js_init_date(js_rt *rt)
{
    js_obj *dp = js_obj_new(rt, C_OBJECT, rt->proto[PR_OBJECT]);
    rt->proto[PR_DATE] = dp;
    js_obj *dc = js_ctor(rt, "Date", date_ctor, 7, dp, 0);
    js_method(rt, dc, "now", date_now, 0, 0);
    js_method(rt, dc, "parse", date_parse, 1, 0);
    js_method(rt, dc, "UTC", date_utc, 7, 0);
    static const struct {
        const char *name;
        int         magic;
    } getters[] = { { "getTime", G_TIME }, { "valueOf", G_TIME }, { "getFullYear", G_YEAR }, { "getYear", G_YEAR2 },
                    { "getMonth", G_MONTH }, { "getDate", G_DATE }, { "getDay", G_DAY }, { "getHours", G_HOURS },
                    { "getMinutes", G_MINUTES }, { "getSeconds", G_SECONDS }, { "getMilliseconds", G_MS },
                    { "getTimezoneOffset", G_TZ }, { "getUTCFullYear", G_YEAR | 16 }, { "getUTCMonth", G_MONTH | 16 },
                    { "getUTCDate", G_DATE | 16 }, { "getUTCDay", G_DAY | 16 }, { "getUTCHours", G_HOURS | 16 },
                    { "getUTCMinutes", G_MINUTES | 16 }, { "getUTCSeconds", G_SECONDS | 16 },
                    { "getUTCMilliseconds", G_MS | 16 } };
    for (unsigned i = 0; i < sizeof(getters) / sizeof(getters[0]); i++) {
        js_method(rt, dp, getters[i].name, date_get, 0, getters[i].magic);
    }
    static const struct {
        const char *name;
        int         magic, nargs;
    } setters[] = { { "setTime", G_TIME, 1 }, { "setFullYear", G_YEAR, 3 }, { "setMonth", G_MONTH, 2 },
                    { "setDate", G_DATE, 1 }, { "setHours", G_HOURS, 4 }, { "setMinutes", G_MINUTES, 3 },
                    { "setSeconds", G_SECONDS, 2 }, { "setMilliseconds", G_MS, 1 },
                    { "setUTCFullYear", G_YEAR | 16, 3 }, { "setUTCMonth", G_MONTH | 16, 2 },
                    { "setUTCDate", G_DATE | 16, 1 }, { "setUTCHours", G_HOURS | 16, 4 },
                    { "setUTCMinutes", G_MINUTES | 16, 3 }, { "setUTCSeconds", G_SECONDS | 16, 2 },
                    { "setUTCMilliseconds", G_MS | 16, 1 } };
    for (unsigned i = 0; i < sizeof(setters) / sizeof(setters[0]); i++) {
        js_method(rt, dp, setters[i].name, date_set, setters[i].nargs, setters[i].magic);
    }
    static const struct {
        const char *name;
        int         magic;
    } fmts[] = { { "toString", F_STRING }, { "toDateString", F_DATE }, { "toTimeString", F_TIME },
                 { "toUTCString", F_UTC }, { "toGMTString", F_UTC }, { "toISOString", F_ISO },
                 { "toLocaleString", F_LOCALE }, { "toLocaleDateString", F_LOCALE_DATE },
                 { "toLocaleTimeString", F_LOCALE_TIME }, { "toJSON", F_JSON } };
    for (unsigned i = 0; i < sizeof(fmts) / sizeof(fmts[0]); i++) {
        js_method(rt, dp, fmts[i].name, date_format, 0, fmts[i].magic);
    }
    js_define_raw(rt, dp, MK_SYM(rt->sym[S_toPrimitive]), js_cfn(rt, "[Symbol.toPrimitive]", date_to_primitive, 1, 0), P_CONFIG);
}
