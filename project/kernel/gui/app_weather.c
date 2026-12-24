/* Weather: the forecast for a place, from Open-Meteo - which needs no key
 * and no account, so nobody's service is signed up to.
 *
 * Type a city and Enter: its name is looked up (Open-Meteo's geocoding),
 * then the forecast fetched - now, the next twelve hours, the next seven
 * days - by a task of its own, over HTTPS, and read where it lies in the
 * JSON (kernel/lib/json.c). The place is kept in ~/.config/weather and the
 * forecast fetched again every fifteen minutes while the window is open.
 * Degrees are Celsius and wind km/h. The sky behind it is the sky it
 * describes: clear, cloud, rain, snow or storm, by day or by night. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/json.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#define PLACE_FILE NYSH_HOME "/.config/weather"
#define REFRESH_MS (15 * 60 * 1000)
#define HOURS      12
#define DAYS       7

typedef struct {
    char place[96];
    int  temp, feels, humidity, wind, code, is_day; /* temperatures in tenths of a degree */
    int  nh;
    char h_time[HOURS][6];
    int  h_temp[HOURS], h_code[HOURS];
    int  nd;
    char d_name[DAYS][12];
    int  d_max[DAYS], d_min[DAYS], d_code[DAYS], d_rain[DAYS];
    char sunrise[6], sunset[6], at[6];
} wx_t;

typedef struct {
    volatile int done, orphan;
    int          ok;
    char         error[128];
    char         query[64];
    int64_t      lat, lon; /* hundredths of a degree */
    char         place[96];
    wx_t         wx;
} job_t;

typedef struct {
    wx_t     wx;
    int      have;
    job_t   *job;
    int64_t  lat, lon;
    char     place[96];
    char     field[64];
    int      flen, typing;
    char     status[160];
    uint64_t fetched_ms;
} wa_t;

static wa_t *A(const window_t *w)
{
    return (wa_t *)w->priv;
}

/* -- fetching, on a task of its own ------------------------------------------------------------ */

static void deg(char *out, size_t cap, int64_t hundredths)
{
    const int64_t a = hundredths < 0 ? -hundredths : hundredths;
    ksnprintf(out, cap, "%s%ld.%02ld", hundredths < 0 ? "-" : "", (long)(a / 100), (long)(a % 100));
}

static int num(json_t doc, const char *path, int scale_to_tenths, int *out)
{
    json_t  v;
    int64_t x;
    if (!json_get(doc, path, &v) || !json_num100(v, &x)) {
        return 0;
    }
    *out = scale_to_tenths ? (int)((x + (x >= 0 ? 5 : -5)) / 10) : (int)((x + (x >= 0 ? 50 : -50)) / 100);
    return 1;
}

static const char *weekday(const char *ymd)
{
    /* A date as the day of the week: days since 1970-01-01, a Thursday. */
    int y = 0, m = 0, d = 0;
    for (int i = 0; i < 4; i++) {
        y = y * 10 + (ymd[i] - '0');
    }
    m = (ymd[5] - '0') * 10 + (ymd[6] - '0');
    d = (ymd[8] - '0') * 10 + (ymd[9] - '0');
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int days = era * 146097 + doe - 719468;
    static const char *const names[] = { "Thursday", "Friday", "Saturday", "Sunday", "Monday", "Tuesday", "Wednesday" };
    return names[((days % 7) + 7) % 7];
}

static int fetch_json(const char *url, http_response_t *r, char *error, size_t cap)
{
    if (http_request(HTTP_GET, url, NULL, r, 1u << 20, 20000) != 0 || r->status != 200 || r->body == NULL) {
        ksnprintf(error, cap, "%s", r->error[0] != '\0' ? r->error : "Open-Meteo did not answer as it should");
        http_free(r);
        return 0;
    }
    return 1;
}

static void url_word(char *out, size_t cap, const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t            o     = 0;
    for (; *s != '\0' && o + 4 < cap; s++) {
        const unsigned char ch = (unsigned char)*s;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.') {
            out[o++] = (char)ch;
        } else {
            out[o++] = '%', out[o++] = hex[ch >> 4], out[o++] = hex[ch & 15];
        }
    }
    out[o] = '\0';
}

static void job_main(void *arg)
{
    job_t          *j = arg;
    http_response_t r;
    char            url[512];
    memset(&r, 0, sizeof(r));
    if (j->query[0] != '\0') {
        /* The place first: its name, and where it is. */
        char q[192];
        url_word(q, sizeof(q), j->query);
        ksnprintf(url, sizeof(url), "https://geocoding-api.open-meteo.com/v1/search?name=%s&count=1&language=en&format=json", q);
        if (!fetch_json(url, &r, j->error, sizeof(j->error))) {
            goto out;
        }
        json_t doc = json_doc((const char *)r.body, r.len), v;
        char   name[64] = "", country[48] = "";
        int64_t lat, lon;
        if (!json_get(doc, "results.0.latitude", &v) || !json_num100(v, &lat) || !json_get(doc, "results.0.longitude", &v) ||
            !json_num100(v, &lon)) {
            ksnprintf(j->error, sizeof(j->error), "No place called %s", j->query);
            http_free(&r);
            goto out;
        }
        if (json_get(doc, "results.0.name", &v)) {
            json_str(v, name, sizeof(name));
        }
        if (json_get(doc, "results.0.country", &v)) {
            json_str(v, country, sizeof(country));
        }
        ksnprintf(j->place, sizeof(j->place), "%s%s%s", name, country[0] != '\0' ? ", " : "", country);
        j->lat = lat, j->lon = lon;
        http_free(&r);
    }

    char la[16], lo[16];
    deg(la, sizeof(la), j->lat);
    deg(lo, sizeof(lo), j->lon);
    ksnprintf(url, sizeof(url),
              "https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s"
              "&current=temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,wind_speed_10m,is_day"
              "&hourly=temperature_2m,weather_code"
              "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max,sunrise,sunset"
              "&timezone=auto&forecast_days=7",
              la, lo);
    if (!fetch_json(url, &r, j->error, sizeof(j->error))) {
        goto out;
    }
    json_t doc = json_doc((const char *)r.body, r.len), v;
    wx_t  *x   = &j->wx;
    ksnprintf(x->place, sizeof(x->place), "%s", j->place);
    if (!num(doc, "current.temperature_2m", 1, &x->temp)) {
        ksnprintf(j->error, sizeof(j->error), "The forecast came without the weather in it");
        http_free(&r);
        goto out;
    }
    num(doc, "current.apparent_temperature", 1, &x->feels);
    num(doc, "current.relative_humidity_2m", 0, &x->humidity);
    num(doc, "current.wind_speed_10m", 0, &x->wind);
    num(doc, "current.weather_code", 0, &x->code);
    num(doc, "current.is_day", 0, &x->is_day);
    char now[24] = "";
    if (json_get(doc, "current.time", &v)) {
        json_str(v, now, sizeof(now));
        ksnprintf(x->at, sizeof(x->at), "%.5s", now + 11);
    }
    /* The hours from this one on. */
    json_t times;
    int    start = 0;
    if (json_get(doc, "hourly.time", &times)) {
        const int n = json_count(times);
        for (int i = 0; i < n; i++) {
            char t[24], path[40];
            ksnprintf(path, sizeof(path), "%d", i);
            json_t tv;
            if (json_get(times, path, &tv) && json_str(tv, t, sizeof(t)) && strncmp(t, now, 13) == 0) {
                start = i;
                break;
            }
        }
    }
    for (int h = 0; h < HOURS; h++) {
        char   path[48], t[24];
        json_t tv;
        ksnprintf(path, sizeof(path), "hourly.time.%d", start + h);
        if (!json_get(doc, path, &tv) || !json_str(tv, t, sizeof(t))) {
            break;
        }
        ksnprintf(x->h_time[h], sizeof(x->h_time[h]), "%.5s", t + 11);
        ksnprintf(path, sizeof(path), "hourly.temperature_2m.%d", start + h);
        num(doc, path, 1, &x->h_temp[h]);
        ksnprintf(path, sizeof(path), "hourly.weather_code.%d", start + h);
        num(doc, path, 0, &x->h_code[h]);
        x->nh = h + 1;
    }
    for (int d = 0; d < DAYS; d++) {
        char   path[48], t[24];
        json_t tv;
        ksnprintf(path, sizeof(path), "daily.time.%d", d);
        if (!json_get(doc, path, &tv) || !json_str(tv, t, sizeof(t)) || strlen(t) < 10) {
            break;
        }
        ksnprintf(x->d_name[d], sizeof(x->d_name[d]), "%s", d == 0 ? "Today" : weekday(t));
        ksnprintf(path, sizeof(path), "daily.temperature_2m_max.%d", d);
        num(doc, path, 1, &x->d_max[d]);
        ksnprintf(path, sizeof(path), "daily.temperature_2m_min.%d", d);
        num(doc, path, 1, &x->d_min[d]);
        ksnprintf(path, sizeof(path), "daily.weather_code.%d", d);
        num(doc, path, 0, &x->d_code[d]);
        ksnprintf(path, sizeof(path), "daily.precipitation_probability_max.%d", d);
        num(doc, path, 0, &x->d_rain[d]);
        if (d == 0) {
            if (json_get(doc, "daily.sunrise.0", &tv) && json_str(tv, t, sizeof(t))) {
                ksnprintf(x->sunrise, sizeof(x->sunrise), "%.5s", t + 11);
            }
            if (json_get(doc, "daily.sunset.0", &tv) && json_str(tv, t, sizeof(t))) {
                ksnprintf(x->sunset, sizeof(x->sunset), "%.5s", t + 11);
            }
        }
        x->nd = d + 1;
    }
    http_free(&r);
    j->ok = 1;
out:
    sched_preempt_disable();
    if (j->orphan) {
        sched_preempt_enable();
        kfree(j);
    } else {
        j->done = 1;
        sched_preempt_enable();
    }
    sched_exit();
}

static void start(window_t *w, const char *query)
{
    wa_t *a = A(w);
    if (a->job != NULL) {
        return;
    }
    job_t *j = kzalloc(sizeof(job_t));
    if (j == NULL) {
        return;
    }
    ksnprintf(j->query, sizeof(j->query), "%s", query != NULL ? query : "");
    j->lat = a->lat, j->lon = a->lon;
    ksnprintf(j->place, sizeof(j->place), "%s", a->place);
    if (sched_create("weather", job_main, j, SCHED_PRIO_SHELL) < 0) {
        kfree(j);
        return;
    }
    a->job = j;
    ksnprintf(a->status, sizeof(a->status), query != NULL ? "Looking for %s\xE2\x80\xA6" : "Fetching the forecast\xE2\x80\xA6",
              query != NULL ? query : "");
    gui_redraw(w);
}

static void save_place(const wa_t *a)
{
    char line[160], la[16], lo[16];
    deg(la, sizeof(la), a->lat);
    deg(lo, sizeof(lo), a->lon);
    const int n = ksnprintf(line, sizeof(line), "%s\t%s\t%s\n", a->place, la, lo);
    vfs_mkdir_p(NYSH_HOME "/.config", NULL);
    vfs_write_file(PLACE_FILE, NULL, line, (uint64_t)n, 0);
}

static int64_t parse100(const char *s)
{
    const json_t v = json_doc(s, strlen(s));
    int64_t      x = 0;
    json_num100(v, &x);
    return x;
}

static int load_place(wa_t *a)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(PLACE_FILE, NULL, &data, &len) != VFS_OK) {
        return 0;
    }
    char *t1 = memchr(data, '\t', len);
    char *t2 = t1 != NULL ? memchr(t1 + 1, '\t', len - (size_t)(t1 + 1 - data)) : NULL;
    if (t1 == NULL || t2 == NULL) {
        kfree(data);
        return 0;
    }
    *t1 = *t2 = '\0';
    char *nl = memchr(t2 + 1, '\n', len - (size_t)(t2 + 1 - data));
    if (nl != NULL) {
        *nl = '\0';
    }
    ksnprintf(a->place, sizeof(a->place), "%s", data);
    a->lat = parse100(t1 + 1);
    a->lon = parse100(t2 + 1);
    kfree(data);
    return 1;
}

/* -- drawing ------------------------------------------------------------------------------------------ */

enum { SKY_CLEAR, SKY_PARTLY, SKY_CLOUD, SKY_FOG, SKY_RAIN, SKY_SNOW, SKY_STORM };

static int sky_of(int code)
{
    return code <= 1 ? SKY_CLEAR : code == 2 ? SKY_PARTLY : code == 3 ? SKY_CLOUD : code <= 48 ? SKY_FOG
           : (code >= 71 && code <= 77) || code == 85 || code == 86 ? SKY_SNOW
           : code >= 95                                             ? SKY_STORM
                                                                    : SKY_RAIN;
}

static const char *words_of(int code)
{
    switch (code) {
    case 0: return "Clear";
    case 1: return "Mostly clear";
    case 2: return "Partly cloudy";
    case 3: return "Overcast";
    case 45: case 48: return "Fog";
    case 51: case 53: case 55: return "Drizzle";
    case 56: case 57: return "Freezing drizzle";
    case 61: return "Light rain";
    case 63: return "Rain";
    case 65: return "Heavy rain";
    case 66: case 67: return "Freezing rain";
    case 71: case 73: case 75: case 77: return "Snow";
    case 80: case 81: case 82: return "Showers";
    case 85: case 86: return "Snow showers";
    case 95: return "Thunderstorm";
    case 96: case 99: return "Thunderstorm with hail";
    default: return "";
    }
}

static const uint32_t sky_day[][2]   = { { 0x3d8bd8, 0x8cc4f5 }, { 0x4a86c5, 0x9fc3e8 }, { 0x5d6b80, 0x9aa6b8 },
                                         { 0x7a8494, 0xb3bac6 }, { 0x3b4a63, 0x6f7f98 }, { 0x8aa0bf, 0xd8e2ef },
                                         { 0x2d3047, 0x5a5d80 } };
static const uint32_t sky_night[][2] = { { 0x0c1631, 0x263a6b }, { 0x111d3b, 0x2c3f6c }, { 0x1d2433, 0x3c4558 },
                                         { 0x232a38, 0x485162 }, { 0x151c2c, 0x323c52 }, { 0x3a4660, 0x6c7a95 },
                                         { 0x14152a, 0x35375a } };

static const uint32_t *sky_colors(const wa_t *a)
{
    const int sky = a->have ? sky_of(a->wx.code) : SKY_PARTLY;
    return a->have && !a->wx.is_day ? sky_night[sky] : sky_day[sky];
}

/* An hour of today is by day if it is between sunrise and sunset ("HH:MM" compares as text). */
static int by_day(const wx_t *x, const char *hhmm)
{
    if (x->sunrise[0] == '\0') {
        return 1;
    }
    char hour[6];
    ksnprintf(hour, sizeof(hour), "%.2s:59", hhmm);
    return strcmp(hour, x->sunrise) >= 0 && strcmp(hhmm, x->sunset) < 0;
}

static int32_t segs[512][4];

static void cloud(canvas_t *c, int x, int y, int s, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 512);
    path_circle(&p, FX(x + s * 30 / 100), FX(y + s * 62 / 100), FX(s * 20 / 100));
    path_circle(&p, FX(x + s * 52 / 100), FX(y + s * 48 / 100), FX(s * 27 / 100));
    path_circle(&p, FX(x + s * 74 / 100), FX(y + s * 62 / 100), FX(s * 19 / 100));
    path_rrect(&p, FX(x + s * 12 / 100), FX(y + s * 60 / 100), FX(s * 78 / 100), FX(s * 22 / 100), FX(s * 11 / 100));
    path_fill(c, &p, color);
}

/* A little picture of the weather, s pixels square. */
static void icon(canvas_t *c, int code, int is_day, int x, int y, int s)
{
    const int sky = sky_of(code);
    path_t    p;
    if (sky == SKY_CLEAR || sky == SKY_PARTLY) {
        const int cx = sky == SKY_PARTLY ? x + s * 38 / 100 : x + s / 2, cy = sky == SKY_PARTLY ? y + s * 38 / 100 : y + s / 2;
        const int r = sky == SKY_PARTLY ? s * 22 / 100 : s * 26 / 100;
        if (is_day) {
            path_init(&p, segs, 512);
            for (int k = 0; k < 8; k++) {
                static const int dx[8] = { 100, 71, 0, -71, -100, -71, 0, 71 }, dy[8] = { 0, 71, 100, 71, 0, -71, -100, -71 };
                const int a = r + s * 8 / 100, b = r + s * 17 / 100;
                path_stroke(&p, FX(cx + dx[k] * a / 100), FX(cy + dy[k] * a / 100), FX(cx + dx[k] * b / 100),
                            FX(cy + dy[k] * b / 100), FX(s > 40 ? 3 : 2));
            }
            path_fill(c, &p, GFX_RGB(0xFFD25A));
            gfx_circle(c, FX(cx), FX(cy), FX(r), GFX_RGB(0xFFC83D));
        } else {
            gfx_circle(c, FX(cx), FX(cy), FX(r), GFX_RGB(0xF2EBD3));
            gfx_circle(c, FX(cx + r * 45 / 100), FX(cy - r * 30 / 100), FX(r * 80 / 100), gfx_rgba(0x24304f, 255));
        }
        if (sky == SKY_PARTLY) {
            cloud(c, x + s * 10 / 100, y + s * 18 / 100, s * 90 / 100, GFX_RGB(0xF4F6FA));
        }
        return;
    }
    if (sky == SKY_FOG) {
        path_init(&p, segs, 512);
        for (int k = 0; k < 4; k++) {
            const int ly = y + s * (30 + k * 14) / 100;
            path_stroke(&p, FX(x + s * (12 + (k % 2) * 8) / 100), FX(ly), FX(x + s * (88 - (k % 2) * 8) / 100), FX(ly), FX(s > 40 ? 4 : 2));
        }
        path_fill(c, &p, gfx_rgba(0xFFFFFF, 220));
        return;
    }
    const uint32_t body = sky == SKY_STORM ? GFX_RGB(0x8E94A8) : sky == SKY_CLOUD ? GFX_RGB(0xE8ECF3) : GFX_RGB(0xD5DBE6);
    cloud(c, x, y - s * 10 / 100, s, body);
    path_init(&p, segs, 512);
    if (sky == SKY_RAIN) {
        for (int k = 0; k < 3; k++) {
            const int lx = x + s * (32 + k * 18) / 100;
            path_stroke(&p, FX(lx), FX(y + s * 78 / 100), FX(lx - s * 6 / 100), FX(y + s * 94 / 100), FX(s > 40 ? 3 : 2));
        }
        path_fill(c, &p, GFX_RGB(0x6FB7FF));
    } else if (sky == SKY_SNOW) {
        for (int k = 0; k < 3; k++) {
            gfx_circle(c, FX(x + s * (32 + k * 18) / 100), FX(y + s * (84 + (k % 2) * 6) / 100), FX(s > 40 ? 4 : 2), GFX_RGB(0xFFFFFF));
        }
    } else if (sky == SKY_STORM) {
        path_move(&p, FX(x + s * 52 / 100), FX(y + s * 70 / 100));
        path_line(&p, FX(x + s * 40 / 100), FX(y + s * 88 / 100));
        path_line(&p, FX(x + s * 50 / 100), FX(y + s * 88 / 100));
        path_line(&p, FX(x + s * 44 / 100), FX(y + s * 100 / 100));
        path_line(&p, FX(x + s * 62 / 100), FX(y + s * 80 / 100));
        path_line(&p, FX(x + s * 52 / 100), FX(y + s * 80 / 100));
        path_close(&p);
        path_fill(c, &p, GFX_RGB(0xFFD25A));
    }
}

static void temp_text(char *out, size_t cap, int tenths)
{
    const int r = tenths >= 0 ? (tenths + 5) / 10 : (tenths - 5) / 10;
    ksnprintf(out, cap, "%d\xC2\xB0", r);
}

static rect_t field_rect(const window_t *w)
{
    return rect_make(24, 18, w->content->w - 48, 38);
}

static void w_draw(window_t *w, canvas_t *c)
{
    wa_t     *a  = A(w);
    const int cw = w->content->w, ch = w->content->h;
    const wx_t *x = &a->wx;
    /* The sky it describes. */
    const uint32_t *sky = sky_colors(a);
    gfx_gradient(c, 0, 0, cw, ch, GFX_RGB(sky[0]), GFX_RGB(sky[1]));

    /* The search field. */
    const rect_t f = field_rect(w);
    gfx_chamfer(c, f.x, f.y, f.w, f.h, FACET_CARD, CORNERS_ALL, gfx_rgba(0xFFFFFF, a->typing ? 70 : 40));
    if (a->typing) {
        gfx_chamfer_stroke(c, f.x, f.y, f.w, f.h, FACET_CARD, CORNERS_ALL, gfx_rgba(0xFFFFFF, 160));
    }
    const int tw = a->flen > 0 ? text_draw(c, face_regular, 14, f.x + 18, f.y + 24, GFX_RGB(0xFFFFFF), a->field)
                               : (text_draw(c, face_regular, 14, f.x + 18, f.y + 24, gfx_rgba(0xFFFFFF, 170),
                                            "Search a city, then Enter"),
                                  0);
    if (a->typing) {
        gfx_fill(c, f.x + 19 + tw, f.y + 10, 2, f.h - 20, GFX_RGB(0xFFFFFF));
    }

    if (!a->have) {
        text_draw_centered(c, face_bold, 22, cw / 2, ch / 2 - 10, GFX_RGB(0xFFFFFF),
                           a->job != NULL ? "Fetching the forecast" : "Where are you?");
        text_draw_centered(c, face_regular, 13, cw / 2, ch / 2 + 18, gfx_rgba(0xFFFFFF, 200),
                           a->status[0] != '\0' ? a->status : "Type a city above: the forecast is Open-Meteo's, with no account.");
        return;
    }

    /* Now: the place, the picture, the temperature, the rest. */
    text_draw(c, face_bold, 18, 28, 92, GFX_RGB(0xFFFFFF), x->place);
    char line[160];
    ksnprintf(line, sizeof(line), "%s%s%s", a->status[0] != '\0' ? a->status : "at ", a->status[0] != '\0' ? "" : x->at,
              a->status[0] != '\0' ? "" : " local time");
    text_draw(c, face_regular, 12, 28, 112, gfx_rgba(0xFFFFFF, 190), line);
    icon(c, x->code, x->is_day, 24, 126, 96);
    char t[16];
    temp_text(t, sizeof(t), x->temp);
    text_draw(c, face_light, 72, 132, 200, GFX_RGB(0xFFFFFF), t);
    text_draw(c, face_bold, 17, 136, 228, GFX_RGB(0xFFFFFF), words_of(x->code));
    char feels[16];
    temp_text(feels, sizeof(feels), x->feels);
    ksnprintf(line, sizeof(line), "Feels %s  \xC2\xB7  Humidity %d%%  \xC2\xB7  Wind %d km/h", feels, x->humidity, x->wind);
    text_draw(c, face_regular, 13, 136, 250, gfx_rgba(0xFFFFFF, 220), line);
    if (x->sunrise[0] != '\0') {
        ksnprintf(line, sizeof(line), "Sunrise %s  \xC2\xB7  Sunset %s", x->sunrise, x->sunset);
        text_draw_right(c, face_regular, 12, cw - 28, 250, gfx_rgba(0xFFFFFF, 190), line);
    }

    /* The hours. */
    const int hy = 274, hw = (cw - 48) / (x->nh > 0 ? x->nh : 1);
    gfx_chamfer(c, 20, hy, cw - 40, 104, FACET_CARD, CORNERS_ALL, gfx_rgba(0x0A1A33, 46));
    for (int h = 0; h < x->nh; h++) {
        const int cx = 24 + h * hw + hw / 2;
        text_draw_centered(c, face_regular, 12, cx, hy + 22, gfx_rgba(0xFFFFFF, 210), h == 0 ? "Now" : x->h_time[h]);
        icon(c, x->h_code[h], h == 0 ? x->is_day : by_day(x, x->h_time[h]), cx - 15, hy + 32, 30);
        temp_text(t, sizeof(t), x->h_temp[h]);
        text_draw_centered(c, face_bold, 14, cx, hy + 88, GFX_RGB(0xFFFFFF), t);
    }

    /* The days: each its low and high on the week's one scale. */
    int lo = 1 << 20, hi = -(1 << 20);
    for (int d = 0; d < x->nd; d++) {
        lo = x->d_min[d] < lo ? x->d_min[d] : lo;
        hi = x->d_max[d] > hi ? x->d_max[d] : hi;
    }
    const int dy = hy + 118, rowh = (ch - dy - 16) / (x->nd > 0 ? x->nd : 1) < 40 ? (ch - dy - 16) / (x->nd > 0 ? x->nd : 1) : 40;
    gfx_chamfer(c, 20, dy, cw - 40, rowh * x->nd + 12, FACET_CARD, CORNERS_ALL, gfx_rgba(0x0A1A33, 46));
    const int bar_x = cw / 2 - 10, bar_w = cw - 40 - (bar_x - 20) - 90;
    for (int d = 0; d < x->nd; d++) {
        const int y = dy + 6 + d * rowh, mid = y + rowh / 2;
        text_draw(c, d == 0 ? face_bold : face_regular, 14, 40, mid + 5, GFX_RGB(0xFFFFFF), x->d_name[d]);
        icon(c, x->d_code[d], 1, 170, mid - 13, 26);
        if (x->d_rain[d] >= 20) {
            ksnprintf(line, sizeof(line), "%d%%", x->d_rain[d]);
            text_draw(c, face_bold, 12, 204, mid + 4, GFX_RGB(0xCDE8FF), line);
        }
        temp_text(t, sizeof(t), x->d_min[d]);
        text_draw_right(c, face_regular, 14, bar_x - 12, mid + 5, gfx_rgba(0xFFFFFF, 200), t);
        gfx_chamfer(c, bar_x, mid - 3, bar_w, 6, FACET_CHIP, CORNERS_ALL, gfx_rgba(0x000000, 40));
        const int span = hi > lo ? hi - lo : 1;
        const int x0 = bar_x + (x->d_min[d] - lo) * bar_w / span, x1 = bar_x + (x->d_max[d] - lo) * bar_w / span;
        gfx_chamfer(c, x0, mid - 3, x1 - x0 > 6 ? x1 - x0 : 6, 6, FACET_CHIP, CORNERS_ALL, GFX_RGB(x->d_max[d] >= 250 ? 0xFFB454 : x->d_max[d] >= 150 ? 0xFFD25A : 0x9FD2FF));
        temp_text(t, sizeof(t), x->d_max[d]);
        text_draw(c, face_bold, 14, bar_x + bar_w + 12, mid + 5, GFX_RGB(0xFFFFFF), t);
    }
}

/* -- input, and keeping it fresh ---------------------------------------------------------------- */

static void w_event(window_t *w, const gui_event_t *e)
{
    wa_t *a = A(w);
    if (a == NULL) {
        return;
    }
    if (e->type == GUI_MOUSE_DOWN) {
        a->typing = rect_contains(field_rect(w), e->x, e->y);
        gui_redraw(w);
        return;
    }
    if (e->type != GUI_KEY) {
        return;
    }
    const uint16_t k = e->key;
    if (k == KEY_F1 + 4 || (k == 0x12)) { /* F5, Ctrl+R: again */
        start(w, NULL);
        return;
    }
    if (k == '\n') {
        if (a->flen > 0) {
            start(w, a->field);
            a->flen = 0, a->field[0] = '\0', a->typing = 0;
        }
    } else if (k == 0x1B) {
        a->flen = 0, a->field[0] = '\0', a->typing = 0;
    } else if (k == '\b') {
        a->flen = a->flen > 0 ? a->flen - 1 : 0;
        a->field[a->flen] = '\0';
    } else if (k >= 0x20 && k < 0x7F && a->flen + 1 < (int)sizeof(a->field)) {
        a->typing           = 1;
        a->field[a->flen++] = (char)k;
        a->field[a->flen]   = '\0';
    }
    gui_redraw(w);
}

static void w_tick(window_t *w)
{
    wa_t *a = A(w);
    if (a == NULL) {
        return;
    }
    const uint32_t top = sky_colors(a)[0];
    if (w->title_bg != top) {
        w->title_bg = top;
        gui_damage(rect_make(w->frame.x, w->frame.y, w->frame.w, TITLE_H));
    }
    job_t *j = a->job;
    if (j != NULL && j->done) {
        a->job = NULL;
        if (j->ok) {
            a->wx   = j->wx;
            a->have = 1;
            a->lat = j->lat, a->lon = j->lon;
            ksnprintf(a->place, sizeof(a->place), "%s", j->place);
            a->status[0]  = '\0';
            a->fetched_ms = timer_now_ns() / 1000000;
            save_place(a);
            gui_set_title(w, a->place);
        } else {
            ksnprintf(a->status, sizeof(a->status), "%s", j->error);
        }
        kfree(j);
        gui_redraw(w);
    }
    if (a->have && a->job == NULL && timer_now_ns() / 1000000 - a->fetched_ms > REFRESH_MS) {
        start(w, NULL);
    }
}

static void w_open(window_t *w)
{
    wa_t *a = kzalloc(sizeof(wa_t));
    w->priv = a;
    if (a == NULL) {
        return;
    }
    if (load_place(a)) {
        start(w, NULL);
    } else {
        a->typing = 1;
    }
}

static void w_close(window_t *w)
{
    wa_t *a = A(w);
    if (a == NULL) {
        return;
    }
    if (a->job != NULL) {
        /* Still fetching: the task gives it back when it is done. */
        sched_preempt_disable();
        if (a->job->done) {
            sched_preempt_enable();
            kfree(a->job);
        } else {
            a->job->orphan = 1;
            sched_preempt_enable();
        }
    }
    kfree(a);
    w->priv = NULL;
}

const app_t app_weather = {
    .name = "Weather", .icon = ICON_WEATHER, .w = 720, .h = 640, .min_w = 600, .min_h = 560, .flags = APP_SEAMLESS,
    .open = w_open, .draw = w_draw, .event = w_event, .tick = w_tick, .tick_ms = 250, .close = w_close,
};
