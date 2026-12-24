/* The desktop's core: the back buffer, damage, composing and presenting, the
 * pointer, and the task that runs it all. See include/kernel/gui.h. */

#include "widgets.h"

#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/vfs.h>
#include <kernel/nysh.h>
#include <kernel/heap.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>
#include <kernel/vmm.h>
#include <kernel/png.h>
#include <kernel/rtc.h>
#include <kernel/sound.h>
#include <kernel/userwin.h>

surface_t *gui_screen;
int        scr_w, scr_h;
uint32_t   ui_accent = 0x3ad1c4; /* Facet's own: facet */

/* Facet's ink tokens (DESIGN.md): ink-1 the content, ink-2 bars, ink-3 and
 * ink-4 raised and pressed, the edge, three texts, ink-0 behind it all. */
static const uint32_t palette_dark[UIC_COUNT] = {
    0x12161d, 0x181d26, 0x202734, 0x252d3b, 0x2a3342, 0x2c3544, 0xe7ebf2, 0xa2acbd, 0x687387,
    0xffffff, 0x12161d, 0x0f1319, 0x0d1015, 0x181d26, 0x0d1015,
};
static const uint32_t palette_light[UIC_COUNT] = {
    0xffffff, 0xeef0f3, 0xe2e6ec, 0xf4f5f7, 0xd3d9e1, 0xcfd5de, 0x141922, 0x4a5466, 0x7d8798,
    0x000000, 0xffffff, 0xf4f5f7, 0xffffff, 0xeef0f3, 0xf4f5f7,
};
uint32_t ui_palette[UIC_COUNT] = {
    0x12161d, 0x181d26, 0x202734, 0x252d3b, 0x2a3342, 0x2c3544, 0xe7ebf2, 0xa2acbd, 0x687387,
    0xffffff, 0x12161d, 0x0f1319, 0x0d1015, 0x181d26, 0x0d1015,
};
int ui_light;

static uint16_t modes_w[NYRF_MODES_MAX], modes_h[NYRF_MODES_MAX];
static int      modes;
static int      scale = 1;

int gui_scale(void)
{
    return scale;
}

/* scale=2 in ~/.config/desktop, read before anything is sized: the rest of
 * the file is Settings' (settings_load). Only on a screen at least 2048
 * wide, so that what is drawn is never under 1024. */
static int wanted_scale(int phys_w)
{
    char    *data;
    uint64_t len;
    int      want = 1;
    if (phys_w < 2048 || vfs_read_file(NYSH_HOME "/.config/desktop", NULL, &data, &len) != VFS_OK) {
        return 1;
    }
    for (uint64_t i = 0; i + 7 < len; i++) {
        if ((i == 0 || data[i - 1] == '\n') && memcmp(data + i, "scale=2", 7) == 0) {
            want = 2;
        }
    }
    kfree(data);
    return want;
}

int gui_modes(const uint16_t **w, const uint16_t **h)
{
    *w = modes_w, *h = modes_h;
    return modes;
}

void ui_set_light(int on)
{
    ui_light = on != 0;
    memcpy(ui_palette, ui_light ? palette_light : palette_dark, sizeof(ui_palette));
    gui_damage(rect_make(0, 0, 1 << 14, 1 << 14));
    for (window_t *o = win_bottom; o != NULL; o = o->next) {
        gui_redraw(o);
    }
}

static volatile uint32_t *fb;
static int                fb_stride, fb_rgb; /* fb_rgb: red in the low byte, so swap */
static int                active, started;

/* -- damage ------------------------------------------------------------------------------- *
 *
 * A short list of rectangles. A new one that overlaps or nearly touches one
 * already there is merged into it - two cells of the same line are one
 * redraw, not two - and when the list is full everything becomes one. The
 * shell's task adds to it too (the terminal's damage), so it changes with
 * preemption off. */

#define DAMAGE_MAX 24

static rect_t damage[DAMAGE_MAX];
static int    ndamage;

static void damage_add(rect_t r)
{
    r = rect_intersect(r, rect_make(0, 0, scr_w, scr_h));
    if (rect_empty(r)) {
        return;
    }
    sched_preempt_disable();
    const rect_t near = rect_inset(r, -8);
    for (int i = 0; i < ndamage; i++) {
        if (!rect_empty(rect_intersect(damage[i], near))) {
            damage[i] = rect_union(damage[i], r);
            sched_preempt_enable();
            return;
        }
    }
    if (ndamage < DAMAGE_MAX) {
        damage[ndamage++] = r;
    } else {
        for (int i = 1; i < ndamage; i++) {
            damage[0] = rect_union(damage[0], damage[i]);
        }
        damage[0] = rect_union(damage[0], r);
        ndamage   = 1;
    }
    sched_preempt_enable();
}

void gui_damage(rect_t r)
{
    damage_add(r);
    desktop_scene_changed(r);
}

void gui_damage_top(rect_t r)
{
    damage_add(r);
}

uint64_t gui_now_ms(void)
{
    return timer_now_ns() / 1000000;
}

/* -- the pointer ---------------------------------------------------------------------------- */

#define CURSOR_SIZE 32

static surface_t *cursor_art[CURSOR_COUNT];
static int        cursor_hot[CURSOR_COUNT][2];
static int        mouse_x, mouse_y, cursor_shape, cursor_hidden = 1;

static rect_t cursor_rect(void)
{
    return rect_make(mouse_x - cursor_hot[cursor_shape][0], mouse_y - cursor_hot[cursor_shape][1], CURSOR_SIZE,
                     CURSOR_SIZE);
}

void gui_set_cursor(int shape)
{
    if (shape != cursor_shape) {
        gui_damage_top(cursor_rect());
        cursor_shape = shape;
        gui_damage_top(cursor_rect());
    }
}

void gui_mouse_pos(int *x, int *y)
{
    *x = mouse_x;
    *y = mouse_y;
}

/* A cursor drawn from strokes: black, edged in white, over a soft shadow -
 * readable on any wallpaper and any window. Points are in 1/16 pixel around
 * the hot spot, which sits at (8, 8) of the image; rot45 turns a shape
 * through 45 degrees, for the diagonal resize cursors. */
typedef struct {
    int16_t x0, y0, x1, y1;
} stroke_t;

static void cursor_shape_path(path_t *p, const int16_t *poly, int npoly, const stroke_t *st, int nst, int32_t width,
                              int rot45, int dx, int dy)
{
#define CX(x, y) ((rot45 ? ((x) - (y)) * 181 / 256 : (x)) * 16 + FX(8) + dx)
#define CY(x, y) ((rot45 ? ((x) + (y)) * 181 / 256 : (y)) * 16 + FX(8) + dy)
    if (npoly > 0) {
        path_move(p, CX(poly[0], poly[1]), CY(poly[0], poly[1]));
        for (int i = 1; i < npoly; i++) {
            path_line(p, CX(poly[2 * i], poly[2 * i + 1]), CY(poly[2 * i], poly[2 * i + 1]));
        }
        path_close(p);
    }
    for (int i = 0; i < nst; i++) {
        path_stroke(p, CX(st[i].x0, st[i].y0), CY(st[i].x0, st[i].y0), CX(st[i].x1, st[i].y1),
                    CY(st[i].x1, st[i].y1), width);
    }
#undef CX
#undef CY
}

static surface_t *cursor_make(const int16_t *poly, int npoly, const stroke_t *st, int nst, int rot45)
{
    surface_t *s = surface_new(CURSOR_SIZE, CURSOR_SIZE);
    if (s == NULL) {
        return NULL;
    }
    canvas_t       c = canvas_of(s);
    static int32_t segs[1024][4];
    path_t         p;

    /* A polygon and strokes are separate fills: the polygons here wind the
     * other way from path_stroke(), and under the non-zero rule the two
     * would cancel where they overlap. */

    /* Shadow: the shape, a pixel and a half down, blurred. */
    path_init(&p, segs, 1024);
    if (npoly > 0) {
        cursor_shape_path(&p, poly, npoly, NULL, 0, 0, rot45, 64, 384);
    } else {
        cursor_shape_path(&p, NULL, 0, st, nst, FX(3), rot45, 64, 384);
    }
    path_fill(&c, &p, gfx_rgba(0x000000, 100));
    gfx_blur(s, rect_make(0, 0, CURSOR_SIZE, CURSOR_SIZE), 1, 2);

    /* The white edge: every edge of the outline stroked wide, and the shape
     * itself; then the shape in black over it. */
    path_init(&p, segs, 1024);
    for (int i = 0; i < npoly; i++) {
        const int      j = (i + 1) % npoly;
        const stroke_t e = { poly[2 * i], poly[2 * i + 1], poly[2 * j], poly[2 * j + 1] };
        cursor_shape_path(&p, NULL, 0, &e, 1, FX(3), rot45, 0, 0);
    }
    cursor_shape_path(&p, NULL, 0, st, nst, FX(4), rot45, 0, 0);
    path_fill(&c, &p, 0xFFFFFFFFu);
    if (npoly > 0) {
        path_init(&p, segs, 1024);
        cursor_shape_path(&p, poly, npoly, NULL, 0, 0, rot45, 0, 0);
        path_fill(&c, &p, 0xFFFFFFFFu);
        path_init(&p, segs, 1024);
        cursor_shape_path(&p, poly, npoly, NULL, 0, 0, rot45, 0, 0);
        path_fill(&c, &p, 0xFF0A0A0Cu);
    }
    if (nst > 0) {
        path_init(&p, segs, 1024);
        cursor_shape_path(&p, NULL, 0, st, nst, FX(2) - 64, rot45, 0, 0);
        path_fill(&c, &p, 0xFF0A0A0Cu);
    }
    return s;
}

static void cursors_init(void)
{
    /* The arrow: tip at the hot spot. In 1/16 px. */
    static const int16_t arrow[] = { 0, 0, 0, 248, 58, 196, 100, 290, 138, 274, 96, 182, 176, 182 };
    cursor_art[CURSOR_ARROW]    = cursor_make(arrow, 7, NULL, 0, 0);
    cursor_hot[CURSOR_ARROW][0] = 8;
    cursor_hot[CURSOR_ARROW][1] = 8;

    /* The I-beam: a stem with serifs; the hot spot in its middle. */
    static const stroke_t beam[] = {
        { 0, -136, 0, 136 }, { -48, -152, 48, -152 }, { -48, 152, 48, 152 },
    };
    cursor_art[CURSOR_TEXT]    = cursor_make(NULL, 0, beam, 3, 0);
    cursor_hot[CURSOR_TEXT][0] = 8;
    cursor_hot[CURSOR_TEXT][1] = 8;

    /* A double arrow, left-right; the others are it turned. */
    static const int16_t ew[] = { -168, 0, -88, -72, -88, -28, 88, -28, 88, -72, 168, 0,
                                  88, 72, 88, 28, -88, 28, -88, 72 };
    static const int16_t ns[] = { 0, -168, -72, -88, -28, -88, -28, 88, -72, 88, 0, 168,
                                  72, 88, 28, 88, 28, -88, 72, -88 };
    cursor_art[CURSOR_EW]   = cursor_make(ew, 10, NULL, 0, 0);
    cursor_art[CURSOR_NS]   = cursor_make(ns, 10, NULL, 0, 0);
    cursor_art[CURSOR_NWSE] = cursor_make(ew, 10, NULL, 0, 1);
    cursor_art[CURSOR_NESW] = cursor_make(ns, 10, NULL, 0, 1);
    for (int i = CURSOR_EW; i <= CURSOR_NESW; i++) {
        cursor_hot[i][0] = 8;
        cursor_hot[i][1] = 8;
    }
}

/* -- composing --------------------------------------------------------------------------------- */

static void paint_layers(canvas_t *c, window_t *from)
{
    if (from == NULL) {
        desktop_paint_below(c);
        wm_paint(c);
    } else {
        wm_paint_from(c, from);
    }
    desktop_paint_above(c);
    if (!cursor_hidden && cursor_art[cursor_shape] != NULL) {
        const rect_t r = cursor_rect();
        gfx_blit(c, r.x, r.y, cursor_art[cursor_shape], rect_make(0, 0, CURSOR_SIZE, CURSOR_SIZE), 255);
    }
}

/* One damaged rectangle: what the top window covers of it is painted from
 * that window up - everything under an opaque window is invisible - and the
 * rest from the wallpaper up. Typing in the terminal recomposes the
 * terminal's cells, not the wallpaper behind them. */
static void compose(rect_t r)
{
    canvas_t  c = canvas_of(gui_screen);
    window_t *top;
    const rect_t o  = wm_opaque_top(&top);
    const rect_t in = rect_intersect(r, o);
    if (rect_empty(in)) {
        c.clip = r;
        paint_layers(&c, NULL);
        return;
    }
    c.clip = in;
    paint_layers(&c, top);
    /* The rest of r, as up to four bands around `in`. */
    const rect_t parts[4] = {
        rect_make(r.x, r.y, r.w, in.y - r.y),
        rect_make(r.x, in.y + in.h, r.w, r.y + r.h - (in.y + in.h)),
        rect_make(r.x, in.y, in.x - r.x, in.h),
        rect_make(in.x + in.w, in.y, r.x + r.w - (in.x + in.w), in.h),
    };
    for (int i = 0; i < 4; i++) {
        if (!rect_empty(parts[i])) {
            c.clip = parts[i];
            paint_layers(&c, NULL);
        }
    }
}

static void present(rect_t r)
{
    if (scale == 2) {
        /* Each pixel as four: two across, on two rows. */
        for (int y = r.y; y < r.y + r.h; y++) {
            const uint32_t *s = gui_screen->px + (size_t)y * (size_t)scr_w + r.x;
            for (int k = 0; k < 2; k++) {
                volatile uint32_t *d = fb + (size_t)(2 * y + k) * (size_t)fb_stride + 2 * r.x;
                for (int i = 0; i < r.w; i++) {
                    const uint32_t p = s[i];
                    const uint32_t q = fb_rgb ? ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF) : p & 0xFFFFFF;
                    d[2 * i] = d[2 * i + 1] = q;
                }
            }
        }
        return;
    }
    for (int y = r.y; y < r.y + r.h; y++) {
        const uint32_t    *s = gui_screen->px + (size_t)y * (size_t)scr_w + r.x;
        volatile uint32_t *d = fb + (size_t)y * (size_t)fb_stride + r.x;
        if (!fb_rgb) {
            int i = 0;
            if (((uintptr_t)d & 7) == 0) {
                volatile uint64_t *d64 = (volatile uint64_t *)(void *)d;
                for (; i + 1 < r.w; i += 2) {
                    d64[i / 2] = ((uint64_t)s[i] | ((uint64_t)s[i + 1] << 32)) & 0x00FFFFFF00FFFFFFULL;
                }
            }
            for (; i < r.w; i++) {
                d[i] = s[i] & 0x00FFFFFF;
            }
        } else {
            for (int i = 0; i < r.w; i++) {
                const uint32_t p = s[i];
                d[i]             = ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF);
            }
        }
    }
}

/* -- screenshots --------------------------------------------------------------------------------- */

/* What the screen shows, from the framebuffer itself. */
static surface_t *grab(void)
{
    if (fb == NULL) {
        return NULL;
    }
    surface_t *s = surface_new(scr_w, scr_h);
    for (int y = 0; s != NULL && y < scr_h; y++) {
        const volatile uint32_t *row = fb + (size_t)y * (size_t)scale * (size_t)fb_stride;
        uint32_t                *o   = s->px + (size_t)y * (size_t)s->stride;
        for (int x = 0; x < scr_w; x++) {
            const uint32_t p = row[x * scale];
            o[x] = 0xFF000000u | (fb_rgb ? ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF) : p & 0xFFFFFF);
        }
    }
    return s;
}

void gui_screenshot_name(char *out, size_t cap)
{
    rtc_time_t t = { .year = 1970, .month = 1, .day = 1 };
    rtc_add_seconds(&t, timer_unix_time());
    ksnprintf(out, cap, "%s/Pictures/Screenshot %04u-%02u-%02u at %02u.%02u.%02u.png", NYSH_HOME, t.year, t.month,
              t.day, t.hour, t.minute, t.second);
}

static int save(surface_t *s, const char *path)
{
    uint8_t      *png;
    const int64_t n = png_encode(s, &png);
    if (n < 0) {
        return VFS_ENOMEM;
    }
    char dir[VFS_PATH_MAX];
    ksnprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash != NULL && slash != dir) {
        *slash = '\0';
        vfs_mkdir_p(dir, NULL);
    }
    const int r = vfs_write_file(path, NULL, png, (uint64_t)n, 0);
    kfree(png);
    return r;
}

typedef struct {
    surface_t *s;
    char       path[VFS_PATH_MAX];
} shot_t;

static void shot_main(void *arg)
{
    shot_t   *j = arg;
    const int r = save(j->s, j->path);
    surface_free(j->s);
    const char *slash = strrchr(j->path, '/');
    gui_request(GUI_REQ_NOTIFY, 0, r == VFS_OK ? "Screenshot saved" : "The screenshot was not saved",
                r == VFS_OK ? (slash != NULL ? slash + 1 : j->path) : vfs_strerror(r));
    kfree(j);
    sched_exit();
}

void gui_screenshot(const char *path)
{
    shot_t *j = kzalloc(sizeof(shot_t));
    if (j == NULL || (j->s = grab()) == NULL) {
        kfree(j);
        gui_notify("The screenshot was not saved", "not enough memory");
        return;
    }
    if (path != NULL && path[0] != '\0') {
        ksnprintf(j->path, sizeof(j->path), "%s", path);
    } else {
        gui_screenshot_name(j->path, sizeof(j->path));
    }
    sound_play(SFX_SHUTTER);
    /* Low: encoding takes a while, and everything else should go on meanwhile. */
    if (sched_create("screenshot", shot_main, j, SCHED_PRIO_LOW) < 0) {
        surface_free(j->s);
        kfree(j);
    }
}

int gui_screenshot_now(const char *path)
{
    surface_t *s = grab();
    if (s == NULL) {
        return VFS_ENOMEM;
    }
    const int r = save(s, path);
    surface_free(s);
    return r;
}

/* -- frame times ----------------------------------------------------------------------------------
 *
 * Each frame - the damage of one pass composed and shown - is timed: the
 * last FRAME_RING of them kept for the median and p99, the sums for the
 * means, since the last reset (`fps`, in the shell). Composing is the
 * drawing into the back buffer, presenting the copy to the framebuffer,
 * which on a real machine is the part the memory type decides. */

#define FRAME_RING 512

static uint32_t frame_us[FRAME_RING];
static uint64_t frames, frame_pixels, frame_compose_ns, frame_present_ns, frame_max_ns, frames_since_ms;

void gui_frame_stats(gui_frame_stats_t *out, int reset)
{
    sched_preempt_disable();
    memset(out, 0, sizeof(*out));
    out->frames  = frames;
    out->pixels  = frame_pixels;
    out->span_ms = gui_now_ms() - frames_since_ms;
    out->max_us  = (uint32_t)(frame_max_ns / 1000);
    if (frames > 0) {
        out->compose_us = (uint32_t)(frame_compose_ns / frames / 1000);
        out->present_us = (uint32_t)(frame_present_ns / frames / 1000);
        out->mean_us    = (uint32_t)((frame_compose_ns + frame_present_ns) / frames / 1000);
        /* The median and p99 of the ring, by counting: a sort without a buffer. */
        const int n = frames < FRAME_RING ? (int)frames : FRAME_RING;
        static uint32_t sorted[FRAME_RING];
        memcpy(sorted, frame_us, sizeof(uint32_t) * (size_t)n);
        for (int i = 1; i < n; i++) {
            const uint32_t v = sorted[i];
            int            j = i;
            while (j > 0 && sorted[j - 1] > v) {
                sorted[j] = sorted[j - 1];
                j--;
            }
            sorted[j] = v;
        }
        out->p50_us = sorted[n / 2];
        out->p99_us = sorted[(n * 99) / 100 < n ? (n * 99) / 100 : n - 1];
    }
    if (reset) {
        frames = frame_pixels = frame_compose_ns = frame_present_ns = frame_max_ns = 0;
        frames_since_ms = gui_now_ms();
    }
    sched_preempt_enable();
}

static void compose_all(void)
{
    const uint64_t t0 = timer_now_ns();
    desktop_prepare();
    rect_t list[DAMAGE_MAX];
    sched_preempt_disable();
    const int n = ndamage;
    memcpy(list, damage, sizeof(rect_t) * (size_t)n);
    ndamage = 0;
    sched_preempt_enable();
    uint64_t px = 0;
    for (int i = 0; i < n; i++) {
        compose(list[i]);
        px += (uint64_t)list[i].w * (uint64_t)list[i].h;
    }
    const uint64_t t1 = timer_now_ns();
    for (int i = 0; i < n; i++) {
        present(list[i]);
    }
    const uint64_t t2 = timer_now_ns();
    if (n > 0) {
        frame_us[frames % FRAME_RING] = (uint32_t)((t2 - t0) / 1000);
        frames++;
        frame_pixels += px;
        frame_compose_ns += t1 - t0;
        frame_present_ns += t2 - t1;
        frame_max_ns = t2 - t0 > frame_max_ns ? t2 - t0 : frame_max_ns;
    }
}

/* -- requests from other tasks --------------------------------------------------------------- */

#define REQ_MAX 8

typedef struct {
    int   kind, arg;
    char  text[2][96];
    void *ptr;
} request_t;

static request_t requests[REQ_MAX];
static int       nrequests;

int gui_request(int kind, int arg, const char *a, const char *b)
{
    sched_preempt_disable();
    if (nrequests >= REQ_MAX) {
        sched_preempt_enable();
        return 0;
    }
    request_t *r = &requests[nrequests++];
    r->kind      = kind;
    r->arg       = arg;
    ksnprintf(r->text[0], sizeof(r->text[0]), "%s", a != NULL ? a : "");
    ksnprintf(r->text[1], sizeof(r->text[1]), "%s", b != NULL ? b : "");
    r->ptr = NULL;
    sched_preempt_enable();
    input_gui_wake();
    return 1;
}

int gui_request_ptr(int kind, void *ptr)
{
    sched_preempt_disable();
    if (nrequests >= REQ_MAX) {
        sched_preempt_enable();
        return 0;
    }
    request_t *r = &requests[nrequests++];
    r->kind      = kind;
    r->ptr       = ptr;
    sched_preempt_enable();
    input_gui_wake();
    return 1;
}

static void run_requests(void)
{
    request_t list[REQ_MAX];
    sched_preempt_disable();
    const int n = nrequests;
    memcpy(list, requests, sizeof(request_t) * (size_t)n);
    nrequests = 0;
    sched_preempt_enable();
    for (int i = 0; i < n; i++) {
        const request_t *r = &list[i];
        switch (r->kind) {
        case GUI_REQ_OPEN: {
            const app_t       *app = gui_app_by_name(r->text[0]);
            const gui_entry_t *entry;
            vfs_node_t        *node;
            if (strncmp(r->text[0], "http://", 7) == 0 || strncmp(r->text[0], "https://", 8) == 0) {
                web_open_url(r->text[0]);
            } else if (app != NULL) {
                gui_open(app);
            } else if (r->text[0][0] != '/' && (entry = gui_entry_by_name(r->text[0])) != NULL) {
                gui_entry_start(entry);
            } else if (vfs_lookup(r->text[0], NULL, &node) == VFS_OK) {
                if (node->type == VFS_DIR) {
                    files_open_path(r->text[0]);
                } else if ((launcher_recent_add(r->text[0]), viewer_handles(node->name))) {
                    viewer_open_path(r->text[0]);
                } else if (music_handles(node->name)) {
                    music_open_path(r->text[0]);
                } else {
                    editor_open_path(r->text[0]);
                }
            }
            break;
        }
        case GUI_REQ_WALLPAPER:
            gui_set_wallpaper(r->arg);
            break;
        case GUI_REQ_NOTIFY:
            gui_notify(r->text[0], r->text[1]);
            break;
        case GUI_REQ_CLOSE_TERMINAL:
            terminal_close_of(r->ptr);
            break;
        case GUI_REQ_CODE:
            code_open_path(r->text[0]);
            break;
        case GUI_REQ_SCREENSHOT:
            gui_screenshot(r->text[0]);
            break;
        case GUI_REQ_USERWIN:
            uwin_request(r->ptr);
            break;
        case GUI_REQ_ICONS:
            desktop_show_icon_sheet(r->arg);
            break;
        default:
            break;
        }
    }
}

/* -- events ----------------------------------------------------------------------------------------- */

static uint8_t  held;
static uint64_t last_click_ms;
static int      last_click_x, last_click_y, click_count;

static void mouse(const input_event_t *ev)
{
    const int     x = MOUSE_X(ev->data) / scale, y = MOUSE_Y(ev->data) / scale, wheel = MOUSE_WHEEL(ev->data);
    const uint8_t now = ev->pressed, down = now & (uint8_t)~held, up = held & (uint8_t)~now;
    held              = now;
    if (x != mouse_x || y != mouse_y || cursor_hidden) {
        gui_damage_top(cursor_rect());
        mouse_x       = x < 0 ? 0 : x >= scr_w ? scr_w - 1 : x;
        mouse_y       = y < 0 ? 0 : y >= scr_h ? scr_h - 1 : y;
        cursor_hidden = 0;
        gui_damage_top(cursor_rect());
    }
    if (down) {
        const uint64_t t  = gui_now_ms();
        const int      dx = x - last_click_x, dy = y - last_click_y;
        click_count       = t - last_click_ms < 500 && dx * dx + dy * dy < 36 ? click_count + 1 : 1;
        last_click_ms     = t;
        last_click_x      = x;
        last_click_y      = y;
    }
    if (wm_dragging()) {
        wm_mouse(x, y, now, down, up, wheel, click_count);
        return;
    }
    if (deskitems_dragging() && !menu_is_open()) {
        deskitems_mouse(x, y, now, down, up, click_count); /* an item carried, or a band */
        return;
    }
    if (desktop_mouse(x, y, now, down, up, wheel)) {
        deskitems_leave();
        return;
    }
    if (!wm_mouse(x, y, now, down, up, wheel, click_count)) {
        deskitems_mouse(x, y, now, down, up, click_count); /* nothing there but the desktop */
    } else {
        deskitems_leave();
    }
}

static void event(const input_event_t *ev)
{
    if (ev->key == KEY_MOUSE) {
        mouse(ev);
    } else if (ev->key == KEY_WAKE) {
        /* only to wake the loop */
    } else {
        /* Typing in the terminal hides the pointer until it moves. */
        if (ev->pressed && !cursor_hidden && ev->key < 0x100 && win_focus != NULL &&
            win_focus->app == &app_terminal) {
            gui_damage_top(cursor_rect());
            cursor_hidden = 1;
        }
        if (!desktop_key(ev)) {
            wm_key(ev);
        }
    }
}

static void gui_main(void *arg)
{
    (void)arg;
    for (;;) {
        uint64_t wait = 1000;
        if (active) {
            if (nrequests > 0) {
                run_requests();
            }
            const uint64_t now = gui_now_ms();
            const uint64_t a   = wm_tick(now);
            const uint64_t b   = desktop_tick(now);
            wait               = a < b ? a : b;
            if (ndamage > 0) {
                compose_all();
            }
        }
        input_event_t ev;
        const uint64_t ticks = timer_ms_to_ticks(wait > 0 ? wait : 1);
        if (input_gui_read(&ev, ticks > 0 ? ticks : 1)) {
            do {
                if (active) {
                    event(&ev);
                }
            } while (input_gui_read(&ev, 0));
        }
    }
}

/* -- on and off ------------------------------------------------------------------------------------------- */

int gui_active(void)
{
    return active;
}

static void terminal_into_window(int sync);

void gui_set_active(int on)
{
    if (gui_screen == NULL || on == active) {
        return;
    }
    active = on;
    input_set_routed(on);
    if (on) {
        terminal_attach();
        terminal_into_window(1);
        gui_damage(rect_make(0, 0, scr_w, scr_h));
        input_gui_wake();
    } else {
        term_set_damage(NULL, NULL);
        term_set_target(NULL, 0, 0, 0);
    }
}

/* The terminal window's content as the terminal's target. sync: we are the
 * terminal's owner (kernel_main, or the shell's task), so switch now. */
static void terminal_into_window(int sync)
{
    window_t *w = terminal_primary_window();
    if (w == NULL) {
        return;
    }
    if (sync) {
        term_set_target(w->content->px, w->content->w, w->content->h, w->content->stride);
    } else {
        term_request_target(w->content->px, w->content->w, w->content->h, w->content->stride);
    }
}

int gui_started(void);
int gui_started(void)
{
    return started;
}

void gui_init(const boot_info_t *bi)
{
    scale     = wanted_scale((int)bi->width);
    scr_w     = (int)bi->width / scale;
    scr_h     = (int)bi->height / scale;
    /* The sizes on offer, smallest first, for Settings. */
    modes = 0;
    for (uint32_t i = 0; i < bi->mode_count && i < NYRF_MODES_MAX; i++) {
        int at = modes++;
        while (at > 0 && (uint32_t)modes_w[at - 1] * modes_h[at - 1] > (uint32_t)bi->mode_w[i] * bi->mode_h[i]) {
            modes_w[at] = modes_w[at - 1], modes_h[at] = modes_h[at - 1];
            at--;
        }
        modes_w[at] = bi->mode_w[i], modes_h[at] = bi->mode_h[i];
    }
    fb        = (volatile uint32_t *)phys_to_virt(bi->fb_base);
    fb_stride = (int)bi->stride;
    fb_rgb    = bi->pixel_format != NYRF_PIXEL_BGRX;
    const uint64_t t0 = timer_now_ns();

    gui_screen = surface_new(scr_w, scr_h);
    if (gui_screen == NULL) {
        serial_puts("[gui]   no memory for a back buffer: staying in the terminal\n");
        return;
    }
    text_init();
    cursors_init();
    wm_init();
    settings_load();
    desktop_init();
    mouse_x = scr_w / 2;
    mouse_y = scr_h / 2;

    gui_open(&app_terminal);
    active = 1;
    input_set_routed(1);
    gui_damage(rect_make(0, 0, scr_w, scr_h));

    if (sched_create("desktop", gui_main, NULL, SCHED_PRIO_SHELL + 1) < 0) {
        serial_puts("[gui]   no memory for the desktop's task\n");
        gui_set_active(0);
        return;
    }
    started = 1;

    /* The first boot: how to get about, once. */
    vfs_node_t *seen;
    if (vfs_lookup(NYSH_HOME "/.config/welcomed", NULL, &seen) != VFS_OK) {
        gui_notify("Welcome to nyrf OS",
                   "Super or Ctrl+Space finds anything; right-click for more; Super+Enter is a terminal.");
        vfs_mkdir_p(NYSH_HOME "/.config", NULL);
        vfs_write_file(NYSH_HOME "/.config/welcomed", NULL, "", 0, 0);
    }
    serial_printf("[gui]   desktop %ux%u ready in %u ms\n", (unsigned)scr_w, (unsigned)scr_h,
                  (unsigned)((timer_now_ns() - t0) / 1000000));
}
