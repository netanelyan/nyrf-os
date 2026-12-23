/* Monitor: what the machine is doing, once a second.
 *
 * Four figures across the top, the processor's load over the last minute as
 * an area chart, every task with its share of the processor, and the
 * timer's own health: how far the ticks are from where they should be -
 * the number this kernel was built to keep small. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/histogram.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>

#define HISTORY 60

typedef struct {
    uint8_t     cpu[HISTORY]; /* percent, oldest first */
    int         samples;
    uint64_t    last_ticks, last_idle;
    task_info_t tasks[SCHED_SNAPSHOT_MAX];
    int         ntasks;
    uint64_t    prev_run[SCHED_SNAPSHOT_MAX];
    uint32_t    prev_id[SCHED_SNAPSHOT_MAX];
    int         nprev;
    uint8_t     share[SCHED_SNAPSHOT_MAX]; /* tenths of a percent, /10 */
    uint16_t    share10[SCHED_SNAPSHOT_MAX];
} mon_t;

static mon_t *M(window_t *w)
{
    return (mon_t *)w->priv;
}

static void sample(mon_t *m)
{
    const uint64_t ticks = timer_ticks(), idle = sched_idle_ticks();
    const uint64_t dt = ticks - m->last_ticks, di = idle - m->last_idle;
    if (m->last_ticks != 0 && dt > 0) {
        const int pct = (int)(100 - (di > dt ? dt : di) * 100 / dt);
        memmove(m->cpu, m->cpu + 1, HISTORY - 1);
        m->cpu[HISTORY - 1] = (uint8_t)pct;
        m->samples          = m->samples < HISTORY ? m->samples + 1 : HISTORY;
    }
    /* Each task's share: its ticks since the last sample, of all of them. */
    m->ntasks = sched_snapshot(m->tasks, SCHED_SNAPSHOT_MAX);
    for (int i = 0; i < m->ntasks; i++) {
        uint64_t before = m->tasks[i].ticks_run;
        for (int k = 0; k < m->nprev; k++) {
            if (m->prev_id[k] == m->tasks[i].id) {
                before = m->prev_run[k];
            }
        }
        const uint64_t ran = m->tasks[i].ticks_run - before;
        m->share10[i]      = (uint16_t)(dt > 0 && m->last_ticks != 0 ? (ran > dt ? dt : ran) * 1000 / dt : 0);
    }
    for (int i = 0; i < m->ntasks; i++) {
        m->prev_id[i]  = m->tasks[i].id;
        m->prev_run[i] = m->tasks[i].ticks_run;
    }
    m->nprev      = m->ntasks;
    m->last_ticks = ticks;
    m->last_idle  = idle;
}

static void figure(canvas_t *c, rect_t r, const char *label, const char *value, const char *sub, uint32_t dot)
{
    ui_card(c, r);
    gfx_circle(c, FX(r.x + 20), FX(r.y + 22), FX(4), GFX_RGB(dot));
    text_draw(c, face_bold, 11, r.x + 32, r.y + 26, GFX_RGB(UI_TEXT3), label);
    text_draw_ex(c, face_bold, 24, r.x + 16, r.y + 60, GFX_RGB(UI_TEXT), value, TEXT_TABULAR, r.w - 24);
    text_draw_ex(c, face_regular, 12, r.x + 16, r.y + 80, GFX_RGB(UI_TEXT2), sub, 0, r.w - 24);
}

static void chart(canvas_t *c, rect_t r, const mon_t *m)
{
    ui_card(c, r);
    text_draw(c, face_bold, 13, r.x + 16, r.y + 26, GFX_RGB(UI_TEXT), "Processor");
    char now[16];
    ksnprintf(now, sizeof(now), "%d%%", m->samples > 0 ? m->cpu[HISTORY - 1] : 0);
    text_draw_ex(c, face_bold, 13, r.x + r.w - 16 - text_width(face_bold, 13, now), r.y + 26, GFX_RGB(ui_accent),
                 now, TEXT_TABULAR, 0);
    text_draw(c, face_regular, 12, r.x + 100, r.y + 26, GFX_RGB(UI_TEXT3), "the last minute");

    const rect_t g = rect_make(r.x + 16, r.y + 40, r.w - 32, r.h - 56);
    for (int k = 0; k <= 4; k++) {
        gfx_fill(c, g.x, g.y + g.h * k / 4, g.w, 1, gfx_rgba(0xFFFFFF, k == 4 ? 26 : 12));
    }
    if (m->samples < 2) {
        return;
    }
    /* The area under the line, fading down; then the line. */
    static int32_t segs[1024][4];
    path_t         p;
    path_init(&p, segs, 1024);
    const int     n  = m->samples;
    const int32_t x0 = FX(g.x), w = FX(g.w), bottom = FX(g.y + g.h);
#define PX(i) (x0 + (int32_t)((int64_t)w * (HISTORY - n + (i)) / (HISTORY - 1)))
#define PY(i) (bottom - (int32_t)((int64_t)FX(g.h) * m->cpu[HISTORY - n + (i)] / 100))
    path_move(&p, PX(0), bottom);
    for (int i = 0; i < n; i++) {
        path_line(&p, PX(i), PY(i));
    }
    path_line(&p, PX(n - 1), bottom);
    path_close(&p);
    path_fill_gradient(c, &p, gfx_rgba(ui_accent, 110), gfx_rgba(ui_accent, 6));
    path_init(&p, segs, 1024);
    for (int i = 0; i + 1 < n; i++) {
        path_stroke(&p, PX(i), PY(i), PX(i + 1), PY(i + 1), 520);
    }
    path_fill(c, &p, GFX_RGB(ui_accent));
    gfx_circle(c, PX(n - 1), PY(n - 1), FX(4), GFX_RGB(ui_accent));
    gfx_circle(c, PX(n - 1), PY(n - 1), FX(2), GFX_RGB(UI_CARD));
#undef PX
#undef PY
}

static const char *state_name(int s)
{
    switch (s) {
    case SCHED_STATE_READY:    return "ready";
    case SCHED_STATE_RUNNING:  return "running";
    case SCHED_STATE_SLEEPING: return "sleeping";
    case SCHED_STATE_BLOCKED:  return "waiting";
    default:                   return "ended";
    }
}

static void task_table(canvas_t *c, rect_t r, const mon_t *m)
{
    ui_card(c, r);
    text_draw(c, face_bold, 13, r.x + 16, r.y + 26, GFX_RGB(UI_TEXT), "Tasks");
    const int cx[] = { r.x + 16, r.x + r.w * 46 / 100, r.x + r.w * 66 / 100, r.x + r.w - 16 };
    int       y    = r.y + 52;
    text_draw(c, face_bold, 11, cx[0], y, GFX_RGB(UI_TEXT3), "NAME");
    text_draw(c, face_bold, 11, cx[1], y, GFX_RGB(UI_TEXT3), "STATE");
    text_draw(c, face_bold, 11, cx[2], y, GFX_RGB(UI_TEXT3), "PRIORITY");
    text_draw_right(c, face_bold, 11, cx[3], y, GFX_RGB(UI_TEXT3), "CPU");
    y += 8;
    for (int i = 0; i < m->ntasks && y + 24 < r.y + r.h; i++) {
        const task_info_t *t = &m->tasks[i];
        y += 24;
        if (i % 2 == 0) {
            gfx_fill(c, r.x + 8, y - 16, r.w - 16, 24, gfx_rgba(0xFFFFFF, 6));
        }
        const uint32_t sc = t->state == SCHED_STATE_RUNNING ? 0x4fd18b
                            : t->state == SCHED_STATE_READY ? 0xfebc2e
                                                            : 0x6d707d;
        gfx_circle(c, FX(cx[1] + 3), FX(y - 4), FX(3), GFX_RGB(sc));
        text_draw_ex(c, face_regular, 13, cx[0], y, GFX_RGB(UI_TEXT), t->name, 0, cx[1] - cx[0] - 8);
        text_draw(c, face_regular, 13, cx[1] + 12, y, GFX_RGB(UI_TEXT2), state_name(t->state));
        char prio[8], cpu[16];
        ksnprintf(prio, sizeof(prio), "%u", (unsigned)t->prio);
        ksnprintf(cpu, sizeof(cpu), "%u.%u%%", (unsigned)(m->share10[i] / 10), (unsigned)(m->share10[i] % 10));
        text_draw(c, face_regular, 13, cx[2], y, GFX_RGB(UI_TEXT2), prio);
        text_draw_ex(c, face_regular, 13, cx[3] - text_width_n(face_regular, 13, cpu, -1, TEXT_TABULAR), y,
                     GFX_RGB(m->share10[i] > 100 ? UI_TEXT : UI_TEXT2), cpu, TEXT_TABULAR, 0);
    }
}

static void us(char *out, size_t cap, uint64_t ns)
{
    ksnprintf(out, cap, "%lu.%lu \xC2\xB5s", ns / 1000, ns % 1000 / 100);
}

static void timer_card(canvas_t *c, rect_t r)
{
    ui_card(c, r);
    text_draw(c, face_bold, 13, r.x + 16, r.y + 26, GFX_RGB(UI_TEXT), "Timer");
    const timer_info_t *ti = timer_info();
    char                line[64];
    ksnprintf(line, sizeof(line), "%s \xE2\x86\x92 TSC %lu MHz, 1000 Hz", ti->source, ti->tsc_hz / 1000000);
    text_draw_ex(c, face_regular, 12, r.x + 16, r.y + 46, GFX_RGB(UI_TEXT3), line, 0, r.w - 32);

    const histogram_t *h = timer_jitter_histogram();
    const struct {
        const char *label;
        uint64_t    ns;
    } rows[] = {
        { "Typical tick error", hist_percentile(h, 50) },
        { "99th percentile", hist_percentile(h, 99) },
        { "Worst", h->max },
    };
    int y = r.y + 76;
    for (int i = 0; i < 3; i++, y += 26) {
        text_draw(c, face_regular, 13, r.x + 16, y, GFX_RGB(UI_TEXT2), rows[i].label);
        us(line, sizeof(line), rows[i].ns);
        text_draw_ex(c, face_bold, 13, r.x + r.w - 16 - text_width_n(face_bold, 13, line, -1, TEXT_TABULAR), y,
                     GFX_RGB(UI_TEXT), line, TEXT_TABULAR, 0);
    }
    ksnprintf(line, sizeof(line), "%lu ticks measured", h->count);
    text_draw(c, face_regular, 12, r.x + 16, r.y + r.h - 14, GFX_RGB(UI_TEXT3), line);
}

static void m_draw(window_t *w, canvas_t *c)
{
    mon_t    *m  = M(w);
    const int cw = w->content->w, ch = w->content->h;
    if (m == NULL) {
        return;
    }
    gfx_fill(c, 0, 0, cw, ch, GFX_RGB(UI_WINDOW));

    char           v[4][32], s[4][48];
    const uint64_t total = pmm_tracked_count() * 4096, used = (pmm_tracked_count() - pmm_free_count()) * 4096;
    const uint64_t up    = timer_now_ns() / 1000000000ULL;
    int            ready = 0;
    for (int i = 0; i < m->ntasks; i++) {
        ready += m->tasks[i].state == SCHED_STATE_READY || m->tasks[i].state == SCHED_STATE_RUNNING;
    }
    ksnprintf(v[0], 32, "%d%%", m->samples > 0 ? m->cpu[HISTORY - 1] : 0);
    ksnprintf(s[0], 48, "one core, preemptive");
    ksnprintf(v[1], 32, "%lu MB", used >> 20);
    ksnprintf(s[1], 48, "of %lu MB", total >> 20);
    ksnprintf(v[2], 32, "%d", m->ntasks);
    ksnprintf(s[2], 48, "%d ready to run", ready);
    ksnprintf(v[3], 32, "%lu:%02lu:%02lu", up / 3600, up / 60 % 60, up % 60);
    ksnprintf(s[3], 48, "since power-on");
    static const char *const labels[] = { "PROCESSOR", "MEMORY", "TASKS", "UP" };
    static const uint32_t    dots[]   = { 0x7c9cff, 0x4fd18b, 0xfebc2e, 0xc792ea };
    const int gap = 12, cwid = (cw - 32 - 3 * gap) / 4;
    for (int i = 0; i < 4; i++) {
        figure(c, rect_make(16 + i * (cwid + gap), 16, cwid, 94), labels[i], v[i], s[i], i == 0 ? ui_accent : dots[i]);
    }
    chart(c, rect_make(16, 122, cw - 32, 168), m);
    const int bottom = 302, bh = ch - bottom - 16;
    const int tw     = (cw - 32 - gap) * 60 / 100;
    task_table(c, rect_make(16, bottom, tw, bh), m);
    timer_card(c, rect_make(16 + tw + gap, bottom, cw - 32 - tw - gap, bh));
}

static void m_tick(window_t *w)
{
    if (w->priv != NULL) {
        sample(M(w));
        gui_redraw(w);
    }
}

static void m_open(window_t *w)
{
    w->priv = kzalloc(sizeof(mon_t));
    if (w->priv != NULL) {
        sample(M(w));
    }
}

static void m_close(window_t *w)
{
    kfree(w->priv);
    w->priv = NULL;
}

const app_t app_monitor = {
    .name = "Monitor", .icon = ICON_MONITOR, .w = 780, .h = 560, .min_w = 600, .min_h = 460,
    .open = m_open, .draw = m_draw, .tick = m_tick, .tick_ms = 1000, .close = m_close,
};
