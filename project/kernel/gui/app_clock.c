/* Clock: the time where you are, alarms, a timer and a stopwatch.
 *
 * The time zone is set here (or with `timezone`): a fixed offset from UTC,
 * in half hours, kept in ~/.config/timezone; the top bar, the calendar and
 * the shell follow it. Alarms and the timer belong to the desktop
 * (alarms.c), so they ring with this window closed; the stopwatch is the
 * window's own. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/string.h>
#include <kernel/timer.h>

#define HEAD_H 150
#define TABS_Y 162
#define BODY_Y 214
#define ROW_H  64
#define LAPS   64

enum { T_ALARMS, T_TIMER, T_WATCH };

typedef struct {
    int tab, hover;
    /* The alarm being edited: its index, nalarms for a new one, -1 for none. */
    int     edit;
    alarm_t e;
    int     typing;
    /* The timer as set, before it runs. */
    uint64_t set_ms;
    /* The stopwatch. */
    int      sw_on;
    uint64_t sw_start, sw_acc;
    uint64_t laps[LAPS];
    int      nlaps;
    int      last_second;
} ck_t;

static ck_t *K(const window_t *w)
{
    return (ck_t *)w->priv;
}

static uint64_t now_ms(void)
{
    return timer_now_ns() / 1000000;
}

static uint64_t sw_ms(const ck_t *k)
{
    return k->sw_acc + (k->sw_on ? now_ms() - k->sw_start : 0);
}

static int32_t segs[8192][4];

static const char *const wday_long[] = { "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday" };
static const char *const month_long[] = { "January", "February", "March",     "April",   "May",      "June",
                                          "July",    "August",   "September", "October", "November", "December" };

static int monday0(int y, int m, int d)
{
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    y -= m < 3;
    return ((y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7 + 6) % 7;
}

/* -- where things are ---------------------------------------------------------------------- */

enum {
    H_NONE,
    H_ZONE_DOWN,
    H_ZONE_UP,
    H_TAB0,
    H_TAB1,
    H_TAB2,
    H_STOP_RING,
    H_NEW,
    H_ROW = 100,    /* + i: an alarm's row */
    H_TOGGLE = 200, /* + i */
    H_DELETE = 300, /* + i */
    H_HOUR_UP = 400,
    H_HOUR_DOWN,
    H_MIN_UP,
    H_MIN_DOWN,
    H_DAY0, /* ... H_DAY0 + 6 */
    H_LABEL = H_DAY0 + 7,
    H_SAVE,
    H_CANCEL,
    H_REMOVE,
    H_PRESET0 = 500, /* + i */
    H_START  = 600,
    H_RESET,
    H_LAP,
};

static const int presets[] = { 1, 3, 5, 10, 15, 30 };

static rect_t ring_rect(const window_t *w)
{
    return rect_make(24, 118, w->content->w / 2 - 40, 26);
}

static rect_t zone_btn(const window_t *w, int up)
{
    return rect_make(w->content->w - 24 - (up ? 30 : 64), 112, 30, 26);
}

static rect_t tab_rect(const window_t *w, int i)
{
    const int tw = 120, x0 = (w->content->w - 3 * tw) / 2;
    return rect_make(x0 + i * tw, TABS_Y, tw, 34);
}

static rect_t row_rect(const window_t *w, int i)
{
    return rect_make(20, BODY_Y + 8 + i * ROW_H, w->content->w - 40, ROW_H - 8);
}

static rect_t toggle_rect(const window_t *w, int i)
{
    const rect_t r = row_rect(w, i);
    return rect_make(r.x + r.w - 56, r.y + (r.h - 22) / 2, 38, 22);
}

static rect_t delete_rect(const window_t *w, int i)
{
    const rect_t r = row_rect(w, i);
    return rect_make(r.x + r.w - 96, r.y + (r.h - 28) / 2, 28, 28);
}

static rect_t new_rect(const window_t *w)
{
    const int y = nalarms == 0 ? BODY_Y + 104 : BODY_Y + 8 + nalarms * ROW_H + 6; /* with none, under what says so */
    return rect_make((w->content->w - 160) / 2, y, 160, 36);
}

/* The editor: the hour and the minute, each with a step up above and down below. */
static rect_t spin_rect(const window_t *w, int minute, int up)
{
    const int cx = w->content->w / 2 + (minute ? 70 : -70);
    return rect_make(cx - 40, up ? BODY_Y + 6 : BODY_Y + 124, 80, 30);
}

static rect_t day_rect(const window_t *w, int d)
{
    const int x0 = (w->content->w - 7 * 44) / 2;
    return rect_make(x0 + d * 44 + 3, BODY_Y + 172, 38, 38);
}

static rect_t label_rect(const window_t *w)
{
    return rect_make(60, BODY_Y + 226, w->content->w - 120, 36);
}

static rect_t edit_btn(const window_t *w, int k) /* 0 cancel, 1 save, 2 delete */
{
    const int y = BODY_Y + 282;
    if (k == 2) {
        return rect_make(60, y, 100, 36);
    }
    return rect_make(w->content->w - 60 - (k == 1 ? 110 : 230), y, 110, 36);
}

static rect_t preset_rect(const window_t *w, int i)
{
    const int x0 = (w->content->w - 6 * 64) / 2;
    return rect_make(x0 + i * 64 + 4, w->content->h - 112, 56, 30);
}

static rect_t action_rect(const window_t *w, int k) /* 0 start/stop, 1 reset or lap */
{
    const int cy = K(w)->tab == T_TIMER ? w->content->h - 62 : BODY_Y + 140;
    return rect_make(w->content->w / 2 + (k == 0 ? 8 : -128), cy, 120, 38);
}

static int hit(window_t *w, int x, int y)
{
    ck_t *k = K(w);
    if (rect_contains(zone_btn(w, 0), x, y)) {
        return H_ZONE_DOWN;
    }
    if (rect_contains(zone_btn(w, 1), x, y)) {
        return H_ZONE_UP;
    }
    for (int i = 0; i < 3; i++) {
        if (rect_contains(tab_rect(w, i), x, y)) {
            return H_TAB0 + i;
        }
    }
    if (alarms_ringing() && rect_contains(ring_rect(w), x, y)) {
        return H_STOP_RING;
    }
    if (k->tab == T_ALARMS && k->edit >= 0) {
        for (int m = 0; m < 2; m++) {
            for (int up = 0; up < 2; up++) {
                if (rect_contains(spin_rect(w, m, up), x, y)) {
                    return m ? (up ? H_MIN_UP : H_MIN_DOWN) : (up ? H_HOUR_UP : H_HOUR_DOWN);
                }
            }
        }
        for (int d = 0; d < 7; d++) {
            if (rect_contains(day_rect(w, d), x, y)) {
                return H_DAY0 + d;
            }
        }
        if (rect_contains(label_rect(w), x, y)) {
            return H_LABEL;
        }
        for (int b = 0; b < 3; b++) {
            if ((b < 2 || k->edit < nalarms) && rect_contains(edit_btn(w, b), x, y)) {
                return b == 0 ? H_CANCEL : b == 1 ? H_SAVE : H_REMOVE;
            }
        }
        return H_NONE;
    }
    if (k->tab == T_ALARMS) {
        for (int i = 0; i < nalarms; i++) {
            if (rect_contains(toggle_rect(w, i), x, y)) {
                return H_TOGGLE + i;
            }
            if (rect_contains(delete_rect(w, i), x, y)) {
                return H_DELETE + i;
            }
            if (rect_contains(row_rect(w, i), x, y)) {
                return H_ROW + i;
            }
        }
        if (nalarms < ALARMS_MAX && rect_contains(new_rect(w), x, y)) {
            return H_NEW;
        }
        return H_NONE;
    }
    if (k->tab == T_TIMER && !cd_running() && cd_left_ms() == 0) {
        for (int i = 0; i < 6; i++) {
            if (rect_contains(preset_rect(w, i), x, y)) {
                return H_PRESET0 + i;
            }
        }
    }
    if (k->tab != T_ALARMS) {
        if (rect_contains(action_rect(w, 0), x, y)) {
            return H_START;
        }
        if (rect_contains(action_rect(w, 1), x, y)) {
            return k->tab == T_WATCH && k->sw_on ? H_LAP : H_RESET;
        }
    }
    return H_NONE;
}

/* -- drawing ------------------------------------------------------------------------------------- */

static void days_text(int days, char *out, size_t cap)
{
    static const char *const d3[] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
    if (days == 0) {
        ksnprintf(out, cap, "Once");
    } else if (days == 127) {
        ksnprintf(out, cap, "Every day");
    } else if (days == 31) {
        ksnprintf(out, cap, "Weekdays");
    } else if (days == 96) {
        ksnprintf(out, cap, "Weekends");
    } else {
        size_t n = 0;
        out[0]   = '\0';
        for (int i = 0; i < 7; i++) {
            if (days & (1 << i)) {
                n += (size_t)ksnprintf(out + n, cap - n, "%s%s", n > 0 ? " " : "", d3[i]);
            }
        }
    }
}

static void chevron(canvas_t *c, int cx, int cy, int up, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 8192);
    const int d = up ? -1 : 1;
    path_stroke(&p, FX(cx - 7), FX(cy - d * 3), FX(cx), FX(cy + d * 4), 420);
    path_stroke(&p, FX(cx), FX(cy + d * 4), FX(cx + 7), FX(cy - d * 3), 420);
    path_fill(c, &p, color);
}

/* An arc of the ring, from the top, clockwise, `of` 1000 of the way round. */
static void arc(canvas_t *c, int cx, int cy, int r, int width, int of, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 8192);
    const int steps = 96 * of / 1000;
    for (int i = 0; i < steps; i++) {
        const int a0 = i * 1024 / 96, a1 = (i + 1) * 1024 / 96;
        path_stroke(&p, FX(cx) + (int32_t)((int64_t)FX(r) * gfx_sin(a0) / 16384), FX(cy) - (int32_t)((int64_t)FX(r) * gfx_cos(a0) / 16384),
                    FX(cx) + (int32_t)((int64_t)FX(r) * gfx_sin(a1) / 16384), FX(cy) - (int32_t)((int64_t)FX(r) * gfx_cos(a1) / 16384),
                    FX(width));
    }
    path_fill(c, &p, color);
}

static void mmss(char *out, size_t cap, uint64_t ms, int hundredths)
{
    const uint64_t s = ms / 1000;
    if (s >= 3600) {
        ksnprintf(out, cap, "%lu:%02lu:%02lu", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60), (unsigned long)(s % 60));
    } else if (hundredths) {
        ksnprintf(out, cap, "%02lu:%02lu.%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60), (unsigned long)(ms / 10 % 100));
    } else {
        ksnprintf(out, cap, "%02lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
    }
}

static void draw_alarms(window_t *w, canvas_t *c, ck_t *k)
{
    const int cw = w->content->w;
    if (k->edit >= 0) {
        char hh[4], mm[4];
        ksnprintf(hh, sizeof(hh), "%02d", k->e.hour);
        ksnprintf(mm, sizeof(mm), "%02d", k->e.minute);
        for (int m = 0; m < 2; m++) {
            const rect_t up = spin_rect(w, m, 1), dn = spin_rect(w, m, 0);
            const int    hu = k->hover == (m ? H_MIN_UP : H_HOUR_UP), hd = k->hover == (m ? H_MIN_DOWN : H_HOUR_DOWN);
            if (hu) {
                gfx_chamfer(c, up.x, up.y, up.w, up.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_HOVER));
            }
            if (hd) {
                gfx_chamfer(c, dn.x, dn.y, dn.w, dn.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_HOVER));
            }
            chevron(c, up.x + up.w / 2, up.y + up.h / 2, 1, GFX_RGB(UI_TEXT2));
            chevron(c, dn.x + dn.w / 2, dn.y + dn.h / 2, 0, GFX_RGB(UI_TEXT2));
            text_draw_centered(c, face_light, 64, up.x + up.w / 2, BODY_Y + 106, GFX_RGB(UI_TEXT), m ? mm : hh);
        }
        text_draw_centered(c, face_light, 56, cw / 2, BODY_Y + 102, GFX_RGB(UI_TEXT3), ":");
        static const char *const d1[] = { "M", "T", "W", "T", "F", "S", "S" };
        for (int d = 0; d < 7; d++) {
            const rect_t r  = day_rect(w, d);
            const int    on = (k->e.days & (1 << d)) != 0;
            gfx_circle(c, FX(r.x + r.w / 2), FX(r.y + r.h / 2), FX(r.w / 2), on ? GFX_RGB(ui_accent) : GFX_RGB(UI_HOVER));
            text_draw_centered(c, face_bold, 13, r.x + r.w / 2, r.y + r.h / 2 + 5, on ? GFX_RGB(0xFFFFFF) : GFX_RGB(UI_TEXT2), d1[d]);
        }
        const rect_t l = label_rect(w);
        gfx_chamfer(c, l.x, l.y, l.w, l.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_FIELD));
        gfx_chamfer_stroke(c, l.x, l.y, l.w, l.h, FACET_BUTTON, CORNERS_ALL, k->typing ? GFX_RGB(ui_accent) : gfx_rgba(UI_INK, 40));
        const int tw = k->e.label[0] != '\0' ? text_draw(c, face_regular, 14, l.x + 12, l.y + 23, GFX_RGB(UI_TEXT), k->e.label)
                                             : (text_draw(c, face_regular, 14, l.x + 12, l.y + 23, GFX_RGB(UI_TEXT3), "Label"), 0);
        if (k->typing) {
            gfx_fill(c, l.x + 13 + tw, l.y + 9, 2, l.h - 18, GFX_RGB(ui_accent));
        }
        ui_button(c, edit_btn(w, 0), "Cancel", 0, k->hover == H_CANCEL);
        ui_button(c, edit_btn(w, 1), "Save", 1, k->hover == H_SAVE);
        if (k->edit < nalarms) {
            ui_button(c, edit_btn(w, 2), "Delete", 0, k->hover == H_REMOVE);
        }
        return;
    }
    if (nalarms == 0) {
        text_draw_centered(c, face_bold, 15, cw / 2, BODY_Y + 60, GFX_RGB(UI_TEXT2), "No alarms");
        text_draw_centered(c, face_regular, 12, cw / 2, BODY_Y + 82, GFX_RGB(UI_TEXT3),
                           "They ring with this window closed, too.");
    }
    for (int i = 0; i < nalarms; i++) {
        const alarm_t *a = &alarms[i];
        const rect_t   r = row_rect(w, i);
        ui_card(c, r);
        if (k->hover == H_ROW + i || k->hover == H_DELETE + i || k->hover == H_TOGGLE + i) {
            gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, gfx_rgba(UI_INK, 14));
        }
        char t[8], d[48];
        ksnprintf(t, sizeof(t), "%02d:%02d", a->hour, a->minute);
        text_draw(c, face_light, 30, r.x + 18, r.y + 38, GFX_RGB(a->on ? UI_TEXT : UI_TEXT3), t);
        days_text(a->days, d, sizeof(d));
        char line[96];
        ksnprintf(line, sizeof(line), "%s%s%s", a->label, a->label[0] != '\0' ? "  \xC2\xB7  " : "", d);
        text_draw_ex(c, face_regular, 12, r.x + 120, r.y + 33, GFX_RGB(a->on ? UI_TEXT2 : UI_TEXT3), line, 0, r.w - 240);
        ui_toggle(c, toggle_rect(w, i).x, toggle_rect(w, i).y, a->on);
        if (k->hover == H_ROW + i || k->hover == H_DELETE + i || k->hover == H_TOGGLE + i) {
            const rect_t x = delete_rect(w, i);
            if (k->hover == H_DELETE + i) {
                gfx_chamfer(c, x.x, x.y, x.w, x.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_HOVER));
            }
            text_draw_centered(c, face_regular, 18, x.x + x.w / 2, x.y + x.h / 2 + 6, GFX_RGB(UI_TEXT3), "\xC3\x97");
        }
    }
    if (nalarms < ALARMS_MAX) {
        const rect_t b = new_rect(w);
        ui_button(c, b, "New Alarm", 1, k->hover == H_NEW);
    }
}

static void draw_timer(window_t *w, canvas_t *c, ck_t *k)
{
    const int      cw = w->content->w, ch = w->content->h;
    const int      cx = cw / 2, cy = BODY_Y + (ch - BODY_Y - 130) / 2 + 4;
    const int      r  = (ch - BODY_Y - 150) / 2 < 120 ? (ch - BODY_Y - 150) / 2 : 120;
    const uint64_t left = cd_left_ms(), total = cd_total_ms();
    const int      set = total > 0 || left > 0;
    arc(c, cx, cy, r, 10, 1000, gfx_rgba(UI_INK, 30));
    if (set && total > 0) {
        arc(c, cx, cy, r, 10, (int)(left * 1000 / total), GFX_RGB(ui_accent));
    }
    char t[16];
    mmss(t, sizeof(t), set ? left + 999 : k->set_ms, 0);
    text_draw_centered(c, face_light, 52, cx, cy + 16, GFX_RGB(UI_TEXT), t);
    char sub[40];
    if (set) {
        ksnprintf(sub, sizeof(sub), "%s %lu min", cd_running() ? "of" : "paused \xC2\xB7 of", (unsigned long)(total / 60000));
    } else {
        ksnprintf(sub, sizeof(sub), "pick a time");
    }
    text_draw_centered(c, face_regular, 13, cx, cy + 42, GFX_RGB(UI_TEXT3), sub);
    if (!set) {
        for (int i = 0; i < 6; i++) {
            const rect_t p  = preset_rect(w, i);
            const int    on = k->set_ms == (uint64_t)presets[i] * 60000;
            gfx_chamfer(c, p.x, p.y, p.w, p.h, FACET_CARD, CORNERS_ALL, on ? GFX_RGB(ui_accent) : GFX_RGB(UI_HOVER));
            char m[8];
            ksnprintf(m, sizeof(m), "%d min", presets[i]);
            text_draw_centered(c, face_bold, 12, p.x + p.w / 2, p.y + 20, on ? GFX_RGB(0xFFFFFF) : GFX_RGB(UI_TEXT), m);
        }
    }
    ui_button(c, action_rect(w, 0), cd_running() ? "Pause" : set ? "Resume" : "Start", 1, k->hover == H_START);
    ui_button(c, action_rect(w, 1), "Reset", 0, k->hover == H_RESET);
}

static void draw_watch(window_t *w, canvas_t *c, ck_t *k)
{
    const int cw = w->content->w, ch = w->content->h;
    char      t[24];
    mmss(t, sizeof(t), sw_ms(k), 1);
    text_draw_centered(c, face_light, 60, cw / 2, BODY_Y + 96, GFX_RGB(UI_TEXT), t);
    ui_button(c, action_rect(w, 0), k->sw_on ? "Stop" : "Start", 1, k->hover == H_START);
    ui_button(c, action_rect(w, 1), k->sw_on ? "Lap" : "Reset", 0, k->hover == H_LAP || k->hover == H_RESET);
    /* The laps, the newest first: each its own time and the total at its end. */
    int y = BODY_Y + 210;
    for (int i = k->nlaps - 1; i >= 0 && y < ch - 10; i--, y += 30) {
        char a[24], b[24], n[12];
        mmss(a, sizeof(a), k->laps[i] - (i > 0 ? k->laps[i - 1] : 0), 1);
        mmss(b, sizeof(b), k->laps[i], 1);
        ksnprintf(n, sizeof(n), "Lap %d", i + 1);
        gfx_fill(c, 60, y - 20, cw - 120, 1, gfx_rgba(UI_INK, 24));
        text_draw(c, face_regular, 13, 70, y, GFX_RGB(UI_TEXT2), n);
        text_draw_ex(c, face_bold, 13, cw / 2 - 30, y, GFX_RGB(UI_TEXT), a, TEXT_TABULAR, 0);
        text_draw_right(c, face_regular, 13, cw - 70, y, GFX_RGB(UI_TEXT3), b);
    }
}

static void w_draw(window_t *w, canvas_t *c)
{
    ck_t     *k  = K(w);
    const int cw = w->content->w, ch = w->content->h;
    if (k == NULL) {
        return;
    }
    gfx_fill(c, 0, 0, cw, ch, GFX_RGB(UI_WINDOW));
    /* Now, where you are. */
    rtc_time_t t;
    timer_localtime(&t);
    char hm[8], sec[4], date[64], zone[16];
    ksnprintf(hm, sizeof(hm), "%02u:%02u", (unsigned)t.hour, (unsigned)t.minute);
    ksnprintf(sec, sizeof(sec), "%02u", (unsigned)t.second);
    const int hw = text_draw_ex(c, face_light, 64, 24, 82, GFX_RGB(UI_TEXT), hm, TEXT_TABULAR, 0);
    text_draw_ex(c, face_light, 26, 30 + hw, 82, GFX_RGB(UI_TEXT3), sec, TEXT_TABULAR, 0);
    ksnprintf(date, sizeof(date), "%s %u %s %u", wday_long[monday0(t.year, t.month, t.day)], (unsigned)t.day,
              month_long[(t.month + 11) % 12], (unsigned)t.year);
    text_draw(c, face_regular, 14, 28, 106, GFX_RGB(UI_TEXT2), date);
    timer_zone_name(timer_zone(), zone, sizeof(zone));
    text_draw_right(c, face_bold, 14, zone_btn(w, 0).x - 10, 130, GFX_RGB(UI_TEXT), zone);
    text_draw_right(c, face_regular, 11, cw - 24, 100, GFX_RGB(UI_TEXT3), "TIME ZONE");
    for (int up = 0; up < 2; up++) {
        const rect_t b = zone_btn(w, up);
        gfx_chamfer(c, b.x, b.y, b.w, b.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(k->hover == (up ? H_ZONE_UP : H_ZONE_DOWN) ? UI_HOVER : UI_CARD));
        text_draw_centered(c, face_bold, 16, b.x + b.w / 2, b.y + b.h / 2 + 6, GFX_RGB(UI_TEXT), up ? "+" : "\xE2\x88\x92");
    }
    if (alarms_ringing()) {
        const rect_t rr = ring_rect(w);
        gfx_chamfer(c, rr.x, rr.y, rr.w, rr.h, FACET_CARD, CORNERS_ALL, GFX_RGB(ui_accent));
        char line[96];
        ksnprintf(line, sizeof(line), "Ringing: %s  \xC2\xB7  Stop", alarms_ringing_what());
        text_draw_ex(c, face_bold, 12, rr.x + 14, rr.y + 18, GFX_RGB(0xFFFFFF), line, 0, rr.w - 28);
    }
    gfx_fill(c, 0, HEAD_H, cw, 1, gfx_rgba(UI_INK, 24));

    /* The three, as a segmented control. */
    static const char *const names[] = { "Alarms", "Timer", "Stopwatch" };
    const rect_t             all     = rect_make(tab_rect(w, 0).x, TABS_Y, 3 * tab_rect(w, 0).w, 34);
    gfx_chamfer(c, all.x, all.y, all.w, all.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_HOVER));
    for (int i = 0; i < 3; i++) {
        const rect_t r = tab_rect(w, i);
        if (i == k->tab) {
            gfx_chamfer(c, r.x + 3, r.y + 3, r.w - 6, r.h - 6, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_RAISED));
        }
        text_draw_centered(c, i == k->tab ? face_bold : face_regular, 13, r.x + r.w / 2, r.y + 22,
                           GFX_RGB(i == k->tab ? UI_TEXT : UI_TEXT2), names[i]);
    }
    if (k->tab == T_ALARMS) {
        draw_alarms(w, c, k);
    } else if (k->tab == T_TIMER) {
        draw_timer(w, c, k);
    } else {
        draw_watch(w, c, k);
    }
}

/* -- input ------------------------------------------------------------------------------------------ */

static void edit_alarm(ck_t *k, int i)
{
    k->edit = i;
    if (i < nalarms) {
        k->e = alarms[i];
    } else {
        rtc_time_t t;
        timer_localtime(&t);
        memset(&k->e, 0, sizeof(k->e));
        k->e.hour = (t.hour + 1) % 24, k->e.minute = 0, k->e.on = 1;
    }
    k->typing = 0;
}

static void press(window_t *w, int h)
{
    ck_t *k = K(w);
    if (h == H_ZONE_DOWN || h == H_ZONE_UP) {
        timer_set_zone(timer_zone() + (h == H_ZONE_UP ? 30 : -30));
        timer_zone_save();
        desktop_time_changed();
    } else if (h >= H_TAB0 && h <= H_TAB2) {
        k->tab = h - H_TAB0;
    } else if (h == H_STOP_RING) {
        alarms_silence();
    } else if (h == H_NEW) {
        edit_alarm(k, nalarms);
    } else if (h >= H_ROW && h < H_ROW + ALARMS_MAX) {
        edit_alarm(k, h - H_ROW);
    } else if (h >= H_TOGGLE && h < H_TOGGLE + ALARMS_MAX) {
        alarms[h - H_TOGGLE].on = !alarms[h - H_TOGGLE].on;
        alarms_save();
    } else if (h >= H_DELETE && h < H_DELETE + ALARMS_MAX) {
        const int i = h - H_DELETE;
        memmove(&alarms[i], &alarms[i + 1], sizeof(alarm_t) * (size_t)(nalarms - i - 1));
        nalarms--;
        alarms_save();
    } else if (h == H_HOUR_UP || h == H_HOUR_DOWN) {
        k->e.hour = (k->e.hour + (h == H_HOUR_UP ? 1 : 23)) % 24;
    } else if (h == H_MIN_UP || h == H_MIN_DOWN) {
        k->e.minute = (k->e.minute + (h == H_MIN_UP ? 1 : 59)) % 60;
    } else if (h >= H_DAY0 && h < H_DAY0 + 7) {
        k->e.days ^= 1 << (h - H_DAY0);
    } else if (h == H_LABEL) {
        k->typing = 1;
    } else if (h == H_CANCEL) {
        k->edit = -1;
    } else if (h == H_SAVE) {
        k->e.on = 1;
        if (k->edit >= nalarms && nalarms < ALARMS_MAX) {
            alarms[nalarms++] = k->e;
        } else if (k->edit < nalarms) {
            alarms[k->edit] = k->e;
        }
        alarms_save();
        k->edit = -1;
    } else if (h == H_REMOVE && k->edit < nalarms) {
        press(w, H_DELETE + k->edit);
        k->edit = -1;
    } else if (h >= H_PRESET0 && h < H_PRESET0 + 6) {
        k->set_ms = (uint64_t)presets[h - H_PRESET0] * 60000;
    } else if (h == H_START && k->tab == T_TIMER) {
        if (cd_running()) {
            cd_pause();
        } else if (cd_left_ms() > 0) {
            cd_resume();
        } else if (k->set_ms > 0) {
            cd_start(k->set_ms);
        }
    } else if (h == H_RESET && k->tab == T_TIMER) {
        cd_reset();
    } else if (h == H_START && k->tab == T_WATCH) {
        if (k->sw_on) {
            k->sw_acc += now_ms() - k->sw_start;
            k->sw_on = 0;
        } else {
            k->sw_start = now_ms();
            k->sw_on    = 1;
        }
    } else if (h == H_LAP && k->nlaps < LAPS) {
        k->laps[k->nlaps++] = sw_ms(k);
    } else if (h == H_RESET && k->tab == T_WATCH) {
        k->sw_acc = 0, k->nlaps = 0;
    }
}

static void w_event(window_t *w, const gui_event_t *e)
{
    ck_t *k = K(w);
    if (k == NULL) {
        return;
    }
    switch (e->type) {
    case GUI_MOUSE_DOWN: {
        const int h = hit(w, e->x, e->y);
        if (h != H_LABEL) {
            k->typing = 0;
        }
        press(w, h);
        gui_redraw(w);
        break;
    }
    case GUI_MOUSE_MOVE: {
        const int h = hit(w, e->x, e->y);
        if (h != k->hover) {
            k->hover = h;
            gui_redraw(w);
        }
        break;
    }
    case GUI_LEAVE:
        k->hover = H_NONE;
        gui_redraw(w);
        break;
    case GUI_WHEEL: {
        /* Over the hour or the minute: turn it. */
        if (k->tab == T_ALARMS && k->edit >= 0 && e->y > BODY_Y && e->y < BODY_Y + 160) {
            const int m = e->x > w->content->w / 2;
            for (int i = 0; i < (e->wheel < 0 ? -e->wheel : e->wheel); i++) {
                press(w, m ? (e->wheel < 0 ? H_MIN_UP : H_MIN_DOWN) : (e->wheel < 0 ? H_HOUR_UP : H_HOUR_DOWN));
            }
            gui_redraw(w);
        }
        break;
    }
    case GUI_KEY: {
        const uint16_t key = e->key;
        if (k->typing) {
            const int n = (int)strlen(k->e.label);
            if (key == '\n' || key == 0x1B) {
                k->typing = 0;
            } else if (key == '\b' && n > 0) {
                k->e.label[n - 1] = '\0';
            } else if (key >= 0x20 && key < 0x7F && n + 1 < (int)sizeof(k->e.label)) {
                k->e.label[n]     = (char)key;
                k->e.label[n + 1] = '\0';
            }
        } else if (key == ' ' && k->tab != T_ALARMS) {
            press(w, H_START);
        } else if (key == '\n' && k->edit >= 0) {
            press(w, H_SAVE);
        } else if (key == 0x1B) {
            if (alarms_ringing()) {
                alarms_silence();
            } else {
                k->edit = -1;
            }
        } else if (key == '\t') {
            k->tab = (k->tab + 1) % 3;
        }
        gui_redraw(w);
        break;
    }
    default: break;
    }
}

static void w_tick(window_t *w)
{
    ck_t *k = K(w);
    if (k == NULL) {
        return;
    }
    rtc_time_t t;
    timer_localtime(&t);
    if ((k->tab == T_WATCH && k->sw_on) || (k->tab == T_TIMER && cd_running()) || t.second != k->last_second ||
        alarms_ringing()) {
        k->last_second = t.second;
        gui_redraw(w);
    }
}

static void w_open(window_t *w)
{
    ck_t *k = kzalloc(sizeof(ck_t));
    w->priv = k;
    if (k != NULL) {
        k->edit        = -1;
        k->set_ms      = 5 * 60000;
        k->last_second = -1;
        k->tab         = cd_running() || cd_left_ms() > 0 ? T_TIMER : T_ALARMS;
    }
}

static void w_close(window_t *w)
{
    kfree(w->priv);
    w->priv = NULL;
}

const app_t app_clock = {
    .name = "Clock", .icon = ICON_CLOCK, .w = 600, .h = 600, .min_w = 520, .min_h = 560,
    .open = w_open, .draw = w_draw, .event = w_event, .tick = w_tick, .tick_ms = 50, .close = w_close,
};
