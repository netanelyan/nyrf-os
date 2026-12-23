/* Comet: a small arcade game, and the point of the kernel under it.
 *
 * Steer a comet with the arrows; rocks fall, faster as the score climbs;
 * shards are worth fifty. The game is a periodic task - sched_set_period(),
 * one frame every 16 ticks, 62.5 a second - which is what this kernel's
 * scheduler and clock were built for: a frame loop that runs on time, every
 * time. The corner of the screen says how well it does, measured: the frame
 * rate, and how far the worst of the last two seconds' frames was from its
 * 16 ms.
 *
 * The game's task draws a frame into a buffer of its own and swaps it with
 * the one the desktop shows - never while the desktop is copying it - so a
 * frame is seen whole or not at all. Text is drawn by the desktop, over the
 * frame: the glyph cache belongs to the desktop's task. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/sound.h>
#include <kernel/heap.h>
#include <kernel/histogram.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#define GW        640
#define GH        460
#define PERIOD    16 /* ticks: 62.5 frames a second */
#define ROCKS     40
#define SHARDS    6
#define PARTICLES 320
#define STARS     90
#define BEST_FILE NYSH_HOME "/.config/comet"

#define S_TITLE 0
#define S_PLAY  1
#define S_OVER  2

typedef struct {
    int32_t x, y, vx, vy; /* 24.8 pixels, and per frame */
    int     size;         /* sprite index; 0 = free */
} body_t;

typedef struct {
    int32_t  x, y, vx, vy;
    int      life, max;
    uint32_t color;
} spark_t;

static struct {
    window_t   *w;
    surface_t  *buf[2];
    volatile int front;
    volatile int copying;
    volatile int quit, alive;

    /* Built once, on the desktop's task. */
    surface_t *bg, *rock[4], *shard, *glow;

    volatile int state;
    volatile int start; /* Space pressed, for the game's task */
    int32_t      px, pvx;
    volatile int score, best, level;
    uint64_t     frame;
    body_t       rocks[ROCKS], shards[SHARDS];
    spark_t      sparks[PARTICLES];
    int32_t      star_x[STARS], star_y[STARS];
    uint32_t     rng;
    int          spawn_in, shard_in;
    uint64_t     shake;

    /* Frame timing: the intervals of the last 128 frames, in microseconds. */
    uint32_t     interval[128];
    int          ni;
    volatile int fps10, worst_us;
} G;

static const int rock_r[4] = { 13, 19, 26, 34 };

static uint32_t rnd(void)
{
    G.rng ^= G.rng << 13;
    G.rng ^= G.rng >> 17;
    G.rng ^= G.rng << 5;
    return G.rng;
}

static int32_t rnd_range(int32_t a, int32_t b)
{
    return a + (int32_t)(rnd() % (uint32_t)(b - a + 1));
}

/* -- sprites, built once --------------------------------------------------------------- */

static surface_t *disc(int r, uint32_t inner, uint32_t outer)
{
    surface_t *s = surface_new(2 * r + 4, 2 * r + 4);
    if (s == NULL) {
        return NULL;
    }
    canvas_t c = canvas_of(s);
    /* Shading: a disc, then smaller ones lit from the upper left. */
    for (int k = 0; k < 6; k++) {
        const int32_t rr  = FX(r) - k * FX(r) / 8;
        const int32_t off = k * FX(r) / 20;
        gfx_circle(&c, FX(r + 2) - off, FX(r + 2) - off, rr, gfx_lerp(GFX_RGB(outer), GFX_RGB(inner), (uint32_t)(k * 50)));
    }
    return s;
}

static void build_sprites(void)
{
    G.bg = surface_new(GW, GH);
    if (G.bg != NULL) {
        canvas_t c = canvas_of(G.bg);
        gfx_gradient(&c, 0, 0, GW, GH, GFX_RGB(0x070a1a), GFX_RGB(0x1a0d2e));
        /* Nebulae: soft clouds of colour, blurred together. */
        gfx_circle(&c, FX(140), FX(120), FX(150), gfx_rgba(0x5b2bd6, 70));
        gfx_circle(&c, FX(520), FX(300), FX(170), gfx_rgba(0x0a8fb0, 60));
        gfx_circle(&c, FX(320), FX(470), FX(140), gfx_rgba(0xc02a7a, 55));
        gfx_blur(G.bg, rect_make(0, 0, GW, GH), 40, 3);
    }
    for (int i = 0; i < 4; i++) {
        G.rock[i] = disc(rock_r[i], 0x9a8f86, 0x3b3430);
        if (G.rock[i] != NULL) {
            /* Craters: darker dents. */
            canvas_t  c = canvas_of(G.rock[i]);
            const int r = rock_r[i];
            gfx_circle(&c, FX(r + 2 + r / 3), FX(r + 2 + r / 4), FX(r / 4 + 1), gfx_rgba(0x1d1916, 120));
            gfx_circle(&c, FX(r + 2 - r / 3), FX(r + 2 + r / 2), FX(r / 6 + 1), gfx_rgba(0x1d1916, 110));
            gfx_circle(&c, FX(r + 2 - r / 5), FX(r + 2 - r / 3), FX(r / 7 + 1), gfx_rgba(0x1d1916, 90));
        }
    }
    G.shard = surface_new(28, 28);
    if (G.shard != NULL) {
        canvas_t       c = canvas_of(G.shard);
        static int32_t segs[64][4];
        path_t         p;
        gfx_circle(&c, FX(14), FX(14), FX(13), gfx_rgba(0xffd36b, 50));
        path_init(&p, segs, 64);
        path_move(&p, FX(14), FX(3));
        path_line(&p, FX(23), FX(14));
        path_line(&p, FX(14), FX(25));
        path_line(&p, FX(5), FX(14));
        path_close(&p);
        path_fill_gradient(&c, &p, GFX_RGB(0xfff1b8), GFX_RGB(0xf29a0c));
    }
    G.glow = surface_new(64, 64);
    if (G.glow != NULL) {
        canvas_t c = canvas_of(G.glow);
        for (int k = 0; k < 8; k++) {
            gfx_circle(&c, FX(32), FX(32), FX(30 - k * 3), gfx_rgba(0x7cc8ff, 22 + k * 6));
        }
        gfx_circle(&c, FX(32), FX(32), FX(7), GFX_RGB(0xe8f6ff));
    }
}

/* -- the game ---------------------------------------------------------------------------- */

static void reset(void)
{
    G.px    = FX(GW / 2);
    G.pvx   = 0;
    G.score = 0;
    G.level = 1;
    G.frame = 0;
    memset(G.rocks, 0, sizeof(G.rocks));
    memset(G.shards, 0, sizeof(G.shards));
    G.spawn_in = 30;
    G.shard_in = 120;
}

static void burst(int32_t x, int32_t y, int n, uint32_t color, int speed)
{
    for (int i = 0, k = 0; i < PARTICLES && k < n; i++) {
        spark_t *s = &G.sparks[i];
        if (s->life > 0) {
            continue;
        }
        const int a = (int)(rnd() & 1023);
        const int v = rnd_range(speed / 4, speed);
        s->x = x, s->y = y;
        s->vx    = (int32_t)((int64_t)gfx_cos(a) * v / 16384);
        s->vy    = (int32_t)((int64_t)gfx_sin(a) * v / 16384);
        s->max   = rnd_range(24, 60);
        s->life  = s->max;
        s->color = color;
        k++;
    }
}

static void save_best(void)
{
    char text[16];
    const int n = ksnprintf(text, sizeof(text), "%d\n", G.best);
    vfs_mkdir_p(NYSH_HOME "/.config", NULL);
    vfs_write_file(BEST_FILE, NULL, text, (uint64_t)n, 0);
}

static void update(int left, int right)
{
    G.frame++;
    /* The stars fall at three speeds, the near ones fastest. */
    for (int i = 0; i < STARS; i++) {
        G.star_y[i] += 64 + (i % 3) * 96 + (G.state == S_PLAY ? G.level * 12 : 0);
        if (G.star_y[i] > FX(GH)) {
            G.star_y[i] -= FX(GH);
            G.star_x[i] = FX(rnd_range(0, GW - 1));
        }
    }
    for (int i = 0; i < PARTICLES; i++) {
        spark_t *s = &G.sparks[i];
        if (s->life > 0) {
            s->x += s->vx;
            s->y += s->vy;
            s->vx = s->vx * 15 / 16;
            s->vy = s->vy * 15 / 16 + 6;
            s->life--;
        }
    }
    if (G.state != S_PLAY) {
        /* Behind the words, the rocks fall on. */
        for (int i = 0; i < ROCKS; i++) {
            body_t *b = &G.rocks[i];
            if (b->size != 0) {
                b->x += b->vx;
                b->y += b->vy;
                b->size = b->y > FX(GH + 50) ? 0 : b->size;
            }
        }
        if (G.start) {
            G.start = 0;
            reset();
            G.state = S_PLAY;
            sound_play(SFX_START);
        }
        return;
    }
    G.start = 0;

    /* The comet: pushed by the arrows, slowed by drag, kept on screen. */
    G.pvx += (right - left) * 230;
    G.pvx  = G.pvx * 7 / 8;
    G.px += G.pvx;
    G.px   = G.px < FX(18) ? FX(18) : G.px > FX(GW - 18) ? FX(GW - 18) : G.px;
    const int32_t py = FX(GH - 70);
    if ((G.frame & 1) == 0) {
        burst(G.px, py + FX(8), 2, 0x7cc8ff, 220);
    }

    if (G.frame % 6 == 0) {
        G.score++;
    }
    G.level = 1 + G.score / 250;

    /* Rocks: more and faster with the level. */
    if (--G.spawn_in <= 0) {
        for (int i = 0; i < ROCKS; i++) {
            if (G.rocks[i].size == 0) {
                body_t *b = &G.rocks[i];
                b->size   = 1 + (int)(rnd() % 4);
                b->x      = FX(rnd_range(10, GW - 10));
                b->y      = -FX(40);
                b->vy     = 380 + G.level * 70 + (int32_t)(rnd() % 260);
                b->vx     = (int32_t)(rnd() % 161) - 80;
                break;
            }
        }
        const int gap = 34 - G.level * 3;
        G.spawn_in    = gap < 9 ? 9 : gap;
    }
    if (--G.shard_in <= 0) {
        for (int i = 0; i < SHARDS; i++) {
            if (G.shards[i].size == 0) {
                G.shards[i] = (body_t){ FX(rnd_range(20, GW - 20)), -FX(20), 0, 330 + G.level * 30, 1 };
                break;
            }
        }
        G.shard_in = rnd_range(70, 150);
    }
    for (int i = 0; i < ROCKS; i++) {
        body_t *b = &G.rocks[i];
        if (b->size == 0) {
            continue;
        }
        b->x += b->vx;
        b->y += b->vy;
        if (b->y > FX(GH + 50)) {
            b->size = 0;
            continue;
        }
        const int64_t dx = (b->x - G.px) >> 4, dy = (b->y - py) >> 4;
        const int64_t rr = (int64_t)(rock_r[b->size - 1] + 8) * 16;
        if (dx * dx + dy * dy < rr * rr) {
            /* Hit: the comet breaks up, and it is over. */
            burst(G.px, py, 90, 0xffb86b, 1100);
            burst(G.px, py, 60, 0x7cc8ff, 800);
            G.shake = G.frame + 18;
            G.state = S_OVER;
            sound_play(SFX_CRASH);
            if (G.score > G.best) {
                G.best = G.score;
                save_best();
            }
            return;
        }
    }
    for (int i = 0; i < SHARDS; i++) {
        body_t *b = &G.shards[i];
        if (b->size == 0) {
            continue;
        }
        b->y += b->vy;
        if (b->y > FX(GH + 30)) {
            b->size = 0;
            continue;
        }
        const int64_t dx = (b->x - G.px) >> 4, dy = (b->y - py) >> 4;
        if (dx * dx + dy * dy < (int64_t)(22 * 16) * (22 * 16)) {
            b->size = 0;
            G.score += 50;
            sound_play(SFX_COLLECT);
            burst(b->x, b->y, 26, 0xffd36b, 700);
        }
    }
}

static void render(surface_t *s)
{
    canvas_t c = canvas_of(s);
    int      sx = 0, sy = 0;
    if (G.frame < G.shake) {
        sx = (int)(rnd() % 9) - 4;
        sy = (int)(rnd() % 9) - 4;
    }
    if (G.bg != NULL) {
        gfx_copy(&c, 0, 0, G.bg, rect_make(0, 0, GW, GH));
    }
    for (int i = 0; i < STARS; i++) {
        const int layer = i % 3;
        gfx_fill(&c, G.star_x[i] >> 8, G.star_y[i] >> 8, 1 + (layer == 2), 1 + (layer == 2) + (layer > 0),
                 gfx_rgba(0xFFFFFF, 70 + layer * 70));
    }
    c.ox = sx;
    c.oy = sy;
    for (int i = 0; i < SHARDS; i++) {
        if (G.shards[i].size != 0 && G.shard != NULL) {
            gfx_blit(&c, (G.shards[i].x >> 8) - 14, (G.shards[i].y >> 8) - 14, G.shard, rect_make(0, 0, 28, 28), 255);
        }
    }
    for (int i = 0; i < ROCKS; i++) {
        const body_t *b = &G.rocks[i];
        if (b->size != 0 && G.rock[b->size - 1] != NULL) {
            const surface_t *r = G.rock[b->size - 1];
            gfx_blit(&c, (b->x >> 8) - r->w / 2, (b->y >> 8) - r->h / 2, r, rect_make(0, 0, r->w, r->h), 255);
        }
    }
    for (int i = 0; i < PARTICLES; i++) {
        const spark_t *p = &G.sparks[i];
        if (p->life > 0) {
            const uint32_t a = (uint32_t)(255 * p->life / p->max);
            gfx_fill(&c, (p->x >> 8) - 1, (p->y >> 8) - 1, 3, 3, gfx_rgba(p->color, a));
        }
    }
    if (G.state != S_OVER && G.glow != NULL) {
        gfx_blit(&c, (G.px >> 8) - 32, GH - 70 - 32, G.glow, rect_make(0, 0, 64, 64), 255);
    }
}

/* Every frame since the game opened: how far it came from its 16 ms
 * (`comet stats`, and the README's measurement). */
static histogram_t frame_error;
static uint64_t    frames_late; /* by more than a millisecond */

int comet_frame_stats(uint64_t *frames, uint64_t *p50_ns, uint64_t *p99_ns, uint64_t *max_ns, uint64_t *late)
{
    *frames = frame_error.count;
    *p50_ns = hist_percentile(&frame_error, 50);
    *p99_ns = hist_percentile(&frame_error, 99);
    *max_ns = frame_error.count > 0 ? frame_error.max : 0;
    *late   = frames_late;
    return G.alive;
}

static void comet_main(void *arg)
{
    (void)arg;
    hist_reset(&frame_error);
    frames_late = 0;
    sched_set_edf(PERIOD); /* the frame's deadline is the next one: earliest deadline first */
    uint64_t last = timer_now_ns();
    G.ni          = 0;
    while (!G.quit) {
        sched_wait_period();
        const uint64_t now = timer_now_ns();
        G.interval[G.ni++ & 127] = (uint32_t)((now - last) / 1000);
        if (G.ni > 1) {
            const uint64_t d   = now - last;
            const uint64_t err = d > 16000000ULL ? d - 16000000ULL : 16000000ULL - d;
            hist_record(&frame_error, err);
            frames_late += err > 1000000ULL;
        }
        last = now;
        if (G.ni % 32 == 0) {
            /* The rate, and the worst frame of the last 128 against its 16 ms;
             * the first frame after the period starts is not one. */
            const int n   = G.ni > 128 ? 128 : G.ni - 1;
            uint64_t  sum = 0;
            uint32_t  worst = 0;
            for (int i = 0; i < n; i++) {
                const uint32_t v = G.interval[(G.ni - 1 - i) & 127];
                sum += v;
                const uint32_t d = v > 16000 ? v - 16000 : 16000 - v;
                worst            = d > worst ? d : worst;
            }
            G.fps10    = sum > 0 ? (int)((uint64_t)n * 10000000ULL / sum) : 0;
            G.worst_us = (int)worst;
        }
        /* The window is the desktop's, freed on its task: looked at only
         * with preemption off, so it cannot go in between. */
        sched_preempt_disable();
        window_t *w       = G.w;
        const int visible = w != NULL && (w->state & WIN_VISIBLE) && !(w->state & WIN_MINIMIZED);
        const int focused = w != NULL && gui_focused(w);
        sched_preempt_enable();
        if (!visible || (!focused && G.state == S_PLAY)) {
            continue; /* out of sight, or in the background: paused */
        }
        update(focused && input_key_down(KEY_LEFT), focused && input_key_down(KEY_RIGHT));
        render(G.buf[1 - G.front]);
        sched_preempt_disable();
        const int swap = !G.copying && G.w != NULL;
        if (swap) {
            G.front ^= 1;
            gui_redraw(G.w);
        }
        sched_preempt_enable();
        if (swap) {
            input_gui_wake();
        }
    }
    G.alive = 0;
    sched_exit();
}

/* -- the window ---------------------------------------------------------------------------- */

static void hud(canvas_t *c, int cw, int ch)
{
    char text[64];
    const int ox = (cw - GW) / 2, oy = (ch - GH) / 2;
    if (G.state == S_TITLE) {
        text_draw_centered(c, face_light, 60, ox + GW / 2, oy + 190, GFX_RGB(0xe8f6ff), "Comet");
        text_draw_centered(c, face_regular, 15, ox + GW / 2, oy + 236, GFX_RGB(UI_TEXT2),
                           "\xE2\x86\x90 \xE2\x86\x92 to steer  \xC2\xB7  dodge the rocks  \xC2\xB7  catch the shards");
        text_draw_centered(c, face_bold, 15, ox + GW / 2, oy + 300, GFX_RGB(ui_accent), "Press Space to start");
    } else {
        ksnprintf(text, sizeof(text), "%d", G.score);
        text_draw_ex(c, face_bold, 26, ox + 20, oy + 40, GFX_RGB(UI_TEXT), text, TEXT_TABULAR, 0);
        ksnprintf(text, sizeof(text), "level %d", G.level);
        text_draw(c, face_regular, 13, ox + 22, oy + 60, GFX_RGB(UI_TEXT2), text);
    }
    if (G.best > 0) {
        ksnprintf(text, sizeof(text), "best %d", G.best);
        text_draw_right(c, face_bold, 13, ox + GW - 20, oy + 30, GFX_RGB(0xffd36b), text);
    }
    if (G.state == S_OVER) {
        text_draw_centered(c, face_light, 44, ox + GW / 2, oy + 200, GFX_RGB(0xffffff), "Game over");
        ksnprintf(text, sizeof(text), "%d points%s", G.score, G.score >= G.best && G.score > 0 ? " \xE2\x80\x94 a new best" : "");
        text_draw_centered(c, face_regular, 16, ox + GW / 2, oy + 236, GFX_RGB(UI_TEXT2), text);
        text_draw_centered(c, face_bold, 15, ox + GW / 2, oy + 290, GFX_RGB(ui_accent), "Space to play again");
    }
    if (G.state == S_PLAY && G.w != NULL && !gui_focused(G.w)) {
        text_draw_centered(c, face_light, 40, ox + GW / 2, oy + 220, GFX_RGB(0xffffff), "Paused");
    }
    /* The kernel's part, measured: the rate, and the worst frame's error. */
    ksnprintf(text, sizeof(text), "%d.%d fps  \xC2\xB7  worst frame %d.%02d ms off", G.fps10 / 10, G.fps10 % 10,
              G.worst_us / 1000, G.worst_us % 1000 / 10);
    text_draw_right(c, face_regular, 11, ox + GW - 14, oy + GH - 12, gfx_rgba(0xFFFFFF, 150), text);
}

static void c_draw(window_t *w, canvas_t *c)
{
    const int cw = w->content->w, ch = w->content->h;
    gfx_fill(c, 0, 0, cw, ch, GFX_RGB(0x05060c));
    G.copying = 1;
    const surface_t *f = G.buf[G.front];
    if (f != NULL) {
        gfx_copy(c, (cw - GW) / 2, (ch - GH) / 2, f, rect_make(0, 0, GW, GH));
    }
    G.copying = 0;
    hud(c, cw, ch);
}

static void c_event(window_t *w, const gui_event_t *e)
{
    if (e->type == GUI_FOCUS || e->type == GUI_BLUR) {
        gui_redraw(w); /* Paused, or not */
    }
    if ((e->type == GUI_KEY && (e->key == ' ' || e->key == '\n')) ||
        (e->type == GUI_MOUSE_DOWN && G.state != S_PLAY)) {
        G.start = 1;
    }
}

static void c_open(window_t *w)
{
    G.w = w;
    if (G.buf[0] == NULL) {
        G.buf[0] = surface_new(GW, GH);
        G.buf[1] = surface_new(GW, GH);
        build_sprites();
        G.rng = (uint32_t)timer_now_ns() | 1;
        for (int i = 0; i < STARS; i++) {
            G.star_x[i] = FX(rnd_range(0, GW - 1));
            G.star_y[i] = FX(rnd_range(0, GH - 1));
        }
        char    *data;
        uint64_t len;
        if (vfs_read_file(BEST_FILE, NULL, &data, &len) == VFS_OK) {
            int v = 0;
            for (uint64_t i = 0; i < len && data[i] >= '0' && data[i] <= '9'; i++) {
                v = v * 10 + (data[i] - '0');
            }
            G.best = v;
            kfree(data);
        }
    }
    if (G.buf[0] == NULL || G.buf[1] == NULL) {
        return;
    }
    G.state = S_TITLE;
    reset();
    while (G.alive) {
        sched_sleep(1); /* the last game's task still ending */
    }
    G.quit  = 0;
    G.alive = 1;
    if (sched_create("comet", comet_main, NULL, SCHED_PRIO_HIGH) < 0) {
        G.alive = 0;
    }
}

static void c_close(window_t *w)
{
    (void)w;
    G.quit = 1;
    G.w    = NULL;
}

const app_t app_comet = {
    .name = "Comet", .icon = ICON_COMET, .w = GW, .h = GH, .flags = APP_FIXED,
    .open = c_open, .draw = c_draw, .event = c_event, .close = c_close,
};
