/* Viewer: pictures.
 *
 * A picture - PNG or JPEG - opens fitted to the window - never past its own size - on a dark
 * ground, with a bar along the bottom: the previous and next picture in the
 * folder, its name and size, the zoom, and a button that makes it the
 * wallpaper. The wheel zooms about the pointer, a drag moves the picture,
 * a double click goes between fitted and actual size; the arrow keys step
 * through the folder, + and - zoom, 0 fits, 1 is actual size.
 *
 * Decoding is a task's of its own, so a large picture does not stop the
 * desktop. It also makes the picture's mipmaps - each half the last, a mean
 * of four pixels - so a large picture drawn small is drawn from the level
 * just above the size wanted, not sampled into shimmer. Past four times its
 * size a picture is drawn with square pixels: the zoom is for seeing them. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/png.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

#define MIPS      10
#define LIST_MAX  256
#define BAR_H     44
#define ONE       65536 /* scale 1.0, in 16.16 */
#define SCALE_MIN (ONE / 50)
#define SCALE_MAX (ONE * 32)

typedef struct {
    char         path[VFS_PATH_MAX];
    surface_t   *mip[MIPS];
    int          n;
    const char  *why;
    volatile int done, orphan;
} job_t;

typedef struct {
    char        path[VFS_PATH_MAX];
    surface_t  *mip[MIPS];
    int         nmip;
    const char *why; /* why there is nothing to show */
    job_t      *job;
    int         fit;
    int64_t     scale;    /* displayed pixels per picture pixel, 16.16 */
    int64_t     ox, oy;   /* the picture's top left in the content */
    int         dragging, drag_x, drag_y;
    int64_t     drag_ox, drag_oy;
    int         hover;    /* the bar's button under the pointer */
    char        names[LIST_MAX][VFS_NAME_MAX];
    int         nnames, at;
} viewer_t;



static viewer_t *V(const window_t *w)
{
    return (viewer_t *)w->priv;
}

static int ends_ci(const char *name, const char *ext)
{
    const size_t n = strlen(name), k = strlen(ext);
    if (n <= k) {
        return 0;
    }
    for (size_t i = 0; i < k; i++) {
        if ((name[n - k + i] | 0x20) != ext[i]) {
            return 0;
        }
    }
    return 1;
}

int viewer_handles(const char *name)
{
    return ends_ci(name, ".png") || ends_ci(name, ".jpg") || ends_ci(name, ".jpeg");
}

surface_t *jpeg_decode(const uint8_t *data, size_t len, const char **why);

/* -- loading ----------------------------------------------------------------------------- */

/* A picture file and its mipmaps, each half the last, down to 64 pixels:
 * how many levels there are, 0 if none (and *why says why). */
int picture_load(const char *path, surface_t **mip, int max, const char **why)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        *why = "the file could not be read";
        return 0;
    }
    const uint8_t *b = (const uint8_t *)data;
    mip[0]           = len > 2 && b[0] == 0xFF && b[1] == 0xD8 ? jpeg_decode(b, len, why) : png_decode(b, len, why);
    kfree(data);
    if (mip[0] == NULL) {
        return 0;
    }
    int n = 1;
    while (n < max && (mip[n - 1]->w > 64 || mip[n - 1]->h > 64)) {
        surface_t *h = gfx_half(mip[n - 1]);
        if (h == NULL) {
            break;
        }
        mip[n++] = h;
    }
    return n;
}

static void decode_main(void *arg)
{
    job_t *j = arg;
    j->n     = picture_load(j->path, j->mip, MIPS, &j->why);
    /* Handed over with preemption off, so the window cannot close between. */
    sched_preempt_disable();
    const int orphan = j->orphan;
    j->done          = 1;
    sched_preempt_enable();
    if (orphan) {
        for (int i = 0; i < j->n; i++) {
            surface_free(j->mip[i]);
        }
        kfree(j);
    }
    sched_exit();
}

static void drop_picture(viewer_t *v)
{
    for (int i = 0; i < v->nmip; i++) {
        surface_free(v->mip[i]);
        v->mip[i] = NULL;
    }
    v->nmip = 0;
}

/* The pictures in the folder, for the arrows. */
static void list_folder(viewer_t *v)
{
    char dir[VFS_PATH_MAX];
    ksnprintf(dir, sizeof(dir), "%s", v->path);
    char *slash = strrchr(dir, '/');
    if (slash == NULL) {
        return;
    }
    const char *name = slash + 1;
    char        base[VFS_NAME_MAX];
    ksnprintf(base, sizeof(base), "%s", name);
    if (slash == dir) {
        slash[1] = '\0';
    } else {
        *slash = '\0';
    }
    vfs_node_t  *d;
    vfs_dirent_t e;
    v->nnames = 0;
    v->at     = 0;
    if (vfs_lookup(dir, NULL, &d) != VFS_OK) {
        return;
    }
    for (uint64_t i = 0; v->nnames < LIST_MAX && vfs_readdir(d, i, &e) > 0; i++) {
        if (e.type == VFS_FILE && viewer_handles(e.name)) {
            if (strcmp(e.name, base) == 0) {
                v->at = v->nnames;
            }
            ksnprintf(v->names[v->nnames++], VFS_NAME_MAX, "%s", e.name);
        }
    }
}

static void load(window_t *w, const char *path, int relist)
{
    viewer_t *v = V(w);
    if (v->job != NULL) {
        sched_preempt_disable();
        if (v->job->done) {
            for (int i = 0; i < v->job->n; i++) {
                surface_free(v->job->mip[i]);
            }
            kfree(v->job);
        } else {
            v->job->orphan = 1; /* its task frees it */
        }
        sched_preempt_enable();
        v->job = NULL;
    }
    ksnprintf(v->path, sizeof(v->path), "%s", path);
    if (relist) {
        list_folder(v);
    }
    const char *slash = strrchr(path, '/');
    gui_set_title(w, slash != NULL ? slash + 1 : path);
    v->why  = NULL;
    job_t *j = kzalloc(sizeof(job_t));
    if (j == NULL) {
        v->why = "not enough memory";
        return;
    }
    ksnprintf(j->path, sizeof(j->path), "%s", path);
    if (sched_create("decode", decode_main, j, SCHED_PRIO_SHELL) < 0) {
        kfree(j);
        v->why = "not enough memory";
        return;
    }
    v->job = j;
    gui_redraw(w);
}

/* From Files, the shell, or Super+Space. */
void viewer_open_path(const char *path)
{
    window_t *w = gui_open(&app_viewer);
    if (w != NULL && V(w) != NULL) {
        load(w, path, 1);
    }
}

/* -- the view ---------------------------------------------------------------------------- */

static int view_w(const window_t *w)
{
    return w->content->w;
}

static int view_h(const window_t *w)
{
    return w->content->h - BAR_H;
}

static int64_t fit_scale(const window_t *w)
{
    const viewer_t *v = V(w);
    if (v->nmip == 0) {
        return ONE;
    }
    const int64_t pw = v->mip[0]->w, ph = v->mip[0]->h;
    const int64_t sx = (int64_t)(view_w(w) - 32) * ONE / pw, sy = (int64_t)(view_h(w) - 32) * ONE / ph;
    int64_t       s  = sx < sy ? sx : sy;
    s                = s > ONE ? ONE : s;
    return s < SCALE_MIN ? SCALE_MIN : s;
}

/* Keeps the picture in view: centred along a side it is smaller than the
 * view on, and with no gap at an edge along a side it is larger. */
static void settle(window_t *w)
{
    viewer_t *v = V(w);
    if (v->nmip == 0) {
        return;
    }
    if (v->fit) {
        v->scale = fit_scale(w);
    }
    const int64_t dw = v->mip[0]->w * v->scale / ONE, dh = v->mip[0]->h * v->scale / ONE;
    const int64_t vw = view_w(w), vh = view_h(w);
    if (v->fit || dw <= vw) {
        v->ox = (vw - dw) / 2;
    } else {
        v->ox = v->ox > 0 ? 0 : v->ox < vw - dw ? vw - dw : v->ox;
    }
    if (v->fit || dh <= vh) {
        v->oy = (vh - dh) / 2;
    } else {
        v->oy = v->oy > 0 ? 0 : v->oy < vh - dh ? vh - dh : v->oy;
    }
}

/* To scale s, keeping the picture's point under (px, py) where it is. */
static void zoom_to(window_t *w, int64_t s, int px, int py)
{
    viewer_t *v = V(w);
    if (v->nmip == 0) {
        return;
    }
    s           = s < SCALE_MIN ? SCALE_MIN : s > SCALE_MAX ? SCALE_MAX : s;
    const int64_t ix = (px - v->ox) * ONE / v->scale, iy = (py - v->oy) * ONE / v->scale;
    v->scale         = s;
    v->fit           = 0;
    v->ox            = px - ix * s / ONE;
    v->oy            = py - iy * s / ONE;
    settle(w);
    gui_redraw(w);
}

static void zoom_by(window_t *w, int up, int px, int py)
{
    const viewer_t *v = V(w);
    zoom_to(w, up ? v->scale * 5 / 4 : v->scale * 4 / 5, px, py);
}

static void step(window_t *w, int by)
{
    viewer_t *v = V(w);
    if (v->nnames < 2) {
        return;
    }
    v->at = (v->at + by + v->nnames) % v->nnames;
    char path[VFS_PATH_MAX];
    char dir[VFS_PATH_MAX];
    ksnprintf(dir, sizeof(dir), "%s", v->path);
    char *slash = strrchr(dir, '/');
    if (slash != NULL) {
        slash[slash == dir ? 1 : 0] = '\0';
    }
    ksnprintf(path, sizeof(path), "%s%s%s", dir, strcmp(dir, "/") == 0 ? "" : "/", v->names[v->at]);
    load(w, path, 0);
}

/* -- drawing ----------------------------------------------------------------------------- */

/* Square pixels, for a picture zoomed in past four times. */
static void blit_nearest(canvas_t *c, const surface_t *s, int64_t ox, int64_t oy, int64_t scale, rect_t view)
{
    const rect_t vis = rect_intersect(view, rect_make((int)ox, (int)oy, (int)(s->w * scale / ONE) + 1,
                                                      (int)(s->h * scale / ONE) + 1));
    for (int y = vis.y; y < vis.y + vis.h; y++) {
        const int64_t sy = (y - oy) * ONE / scale;
        if (sy < 0 || sy >= s->h) {
            continue;
        }
        const uint32_t *row = s->px + (size_t)sy * (size_t)s->stride;
        int64_t         sx0 = -1;
        uint32_t        p   = 0;
        int             run = vis.x;
        for (int x = vis.x; x <= vis.x + vis.w; x++) {
            const int64_t sx = x < vis.x + vis.w ? (x - ox) * ONE / scale : -2;
            if (sx != sx0) {
                if (x > run && sx0 >= 0 && sx0 < s->w) {
                    gfx_fill(c, run, y, x - run, 1, p);
                }
                sx0 = sx;
                run = x;
                p   = sx >= 0 && sx < s->w ? row[sx] : 0;
            }
        }
    }
}

/* Under a see-through picture, the usual grey squares. */
static void checks(canvas_t *c, rect_t r)
{
    for (int y = r.y; y < r.y + r.h; y += 8) {
        for (int x = r.x; x < r.x + r.w; x += 8) {
            const int on = ((x - r.x) / 8 + (y - r.y) / 8) & 1;
            const int w  = r.x + r.w - x < 8 ? r.x + r.w - x : 8;
            const int h  = r.y + r.h - y < 8 ? r.y + r.h - y : 8;
            gfx_fill(c, x, y, w, h, GFX_RGB(on ? 0x2a2c33 : 0x1f2026));
        }
    }
}

enum { B_NONE, B_PREV, B_NEXT, B_OUT, B_IN, B_FIT, B_WALL };

static rect_t button_rect(const window_t *w, int b)
{
    const int cw = view_w(w), y = view_h(w) + (BAR_H - 30) / 2;
    switch (b) {
    case B_PREV: return rect_make(10, y, 30, 30);
    case B_NEXT: return rect_make(42, y, 30, 30);
    case B_OUT: return rect_make(cw - 262, y, 30, 30);
    case B_IN: return rect_make(cw - 194, y, 30, 30);
    case B_FIT: return rect_make(cw - 160, y, 42, 30);
    case B_WALL: return rect_make(cw - 112, y, 102, 30);
    default: return rect_make(0, 0, 0, 0);
    }
}

static void glyph_minus_plus(canvas_t *c, rect_t r, int plus, uint32_t color)
{
    const int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    gfx_fill(c, cx - 6, cy - 1, 12, 2, color);
    if (plus) {
        gfx_fill(c, cx - 1, cy - 6, 2, 12, color);
    }
}

static void v_draw(window_t *w, canvas_t *c)
{
    viewer_t *v  = V(w);
    const int cw = view_w(w), ch = view_h(w);
    gfx_fill(c, 0, 0, cw, ch, GFX_RGB(0x101115));
    const rect_t view = rect_make(0, 0, cw, ch);

    if (v->nmip > 0) {
        settle(w);
        const surface_t *full = v->mip[0];
        const int64_t    dw = full->w * v->scale / ONE, dh = full->h * v->scale / ONE;
        const rect_t     to = rect_make((int)v->ox, (int)v->oy, (int)(dw > 0 ? dw : 1), (int)(dh > 0 ? dh : 1));
        canvas_t         vc = canvas_sub(c, 0, 0, cw, ch);
        checks(&vc, rect_intersect(to, view));
        if (v->scale >= 4 * ONE) {
            blit_nearest(&vc, full, v->ox, v->oy, v->scale, view);
        } else {
            /* The smallest level still at least the size drawn. */
            int k = 0;
            while (k + 1 < v->nmip && (int64_t)v->mip[k + 1]->w >= dw && (int64_t)v->mip[k + 1]->h >= dh) {
                k++;
            }
            const surface_t *m = v->mip[k];
            gfx_blit_scaled(&vc, to, m, rect_make(0, 0, m->w, m->h), 255);
        }
    } else {
        const char *msg = v->why != NULL ? v->why : v->job != NULL ? "Opening\xE2\x80\xA6" : "No picture";
        text_draw_centered(c, face_regular, 15, cw / 2, ch / 2, GFX_RGB(v->why != NULL ? UI_TEXT2 : UI_TEXT3), msg);
        if (v->why != NULL) {
            text_draw_centered(c, face_regular, 12, cw / 2, ch / 2 + 22, GFX_RGB(UI_TEXT3),
                               "This picture could not be shown.");
        }
    }

    /* The bar. */
    gfx_fill(c, 0, ch, cw, BAR_H, GFX_RGB(0x18191e));
    gfx_fill(c, 0, ch, cw, 1, GFX_RGB(UI_LINE));
    for (int b = B_PREV; b <= B_WALL; b++) {
        const rect_t r = button_rect(w, b);
        const int    enabled = b == B_PREV || b == B_NEXT ? v->nnames > 1 : v->nmip > 0;
        if (b == B_WALL) {
            ui_button(c, r, "Wallpaper", 0, enabled && v->hover == b);
            continue;
        }
        if (enabled && v->hover == b) {
            gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_HOVER));
        }
        const uint32_t col = GFX_RGB(enabled ? UI_TEXT : UI_TEXT3);
        switch (b) {
        case B_PREV: ui_glyph(c, GLYPH_BACK, r.x + r.w / 2, r.y + r.h / 2, 14, col); break;
        case B_NEXT: ui_glyph(c, GLYPH_FORWARD, r.x + r.w / 2, r.y + r.h / 2, 14, col); break;
        case B_OUT: glyph_minus_plus(c, r, 0, col); break;
        case B_IN: glyph_minus_plus(c, r, 1, col); break;
        case B_FIT: text_draw_centered(c, face_bold, 12, r.x + r.w / 2, r.y + 19, col, "Fit"); break;
        default: break;
        }
    }
    const int base = ch + BAR_H / 2 + 5;
    if (v->nmip > 0) {
        char zoom[16];
        ksnprintf(zoom, sizeof(zoom), "%u%%", (unsigned)((v->scale * 100 + ONE / 2) / ONE));
        text_draw_centered(c, face_regular, 12, cw - 213, base, GFX_RGB(UI_TEXT2), zoom);
    }
    const char *slash = strrchr(v->path, '/');
    const char *name  = slash != NULL ? slash + 1 : v->path;
    char        info[96];
    int         n = 0;
    info[0]       = '\0';
    if (v->nmip > 0) {
        n = ksnprintf(info, sizeof(info), "%d \xC3\x97 %d", v->mip[0]->w, v->mip[0]->h);
    }
    if (v->nnames > 1) {
        ksnprintf(info + n, sizeof(info) - (size_t)n, "%s%d of %d", n > 0 ? "  \xC2\xB7  " : "", v->at + 1,
                  v->nnames);
    }
    const int left = 86, right = cw - 276;
    if (right - left > 60) {
        const int iw = info[0] != '\0' ? text_width(face_regular, 12, info) + 14 : 0;
        text_draw_ex(c, face_bold, 13, left, base, GFX_RGB(UI_TEXT), name, 0, right - left - iw);
        const int nw = text_width(face_bold, 13, name);
        const int ix = left + (nw < right - left - iw ? nw : right - left - iw) + 10;
        if (info[0] != '\0') {
            text_draw(c, face_regular, 12, ix, base, GFX_RGB(UI_TEXT3), info);
        }
    }
}

/* -- input ------------------------------------------------------------------------------- */

static int button_at(const window_t *w, int x, int y)
{
    for (int b = B_PREV; b <= B_WALL; b++) {
        if (rect_contains(button_rect(w, b), x, y)) {
            return b;
        }
    }
    return B_NONE;
}

static void press(window_t *w, int b)
{
    viewer_t *v = V(w);
    const int cx = view_w(w) / 2, cy = view_h(w) / 2;
    switch (b) {
    case B_PREV: step(w, -1); break;
    case B_NEXT: step(w, 1); break;
    case B_OUT: zoom_by(w, 0, cx, cy); break;
    case B_IN: zoom_by(w, 1, cx, cy); break;
    case B_FIT:
        v->fit = 1;
        gui_redraw(w);
        break;
    case B_WALL:
        if (v->nmip > 0 && gui_set_wallpaper_picture(v->mip, v->nmip, v->path)) {
            settings_save();
            gui_notify("Wallpaper", "The desktop shows this picture now.");
        }
        break;
    default: break;
    }
}

static void v_event(window_t *w, const gui_event_t *e)
{
    viewer_t *v = V(w);
    switch (e->type) {
    case GUI_MOUSE_DOWN:
        if (e->y >= view_h(w)) {
            press(w, button_at(w, e->x, e->y));
        } else if (e->clicks == 2 && v->nmip > 0) {
            if (v->fit || v->scale != ONE) {
                zoom_to(w, ONE, e->x, e->y);
            } else {
                v->fit = 1;
                gui_redraw(w);
            }
        } else {
            v->dragging = 1;
            v->drag_x = e->x, v->drag_y = e->y;
            v->drag_ox = v->ox, v->drag_oy = v->oy;
            gui_set_cursor(CURSOR_ARROW);
        }
        break;
    case GUI_MOUSE_UP:
        if (v->dragging) {
            v->dragging = 0;
            gui_set_cursor(CURSOR_ARROW);
        }
        break;
    case GUI_MOUSE_MOVE: {
        if (v->dragging && v->nmip > 0) {
            v->fit = 0;
            v->ox  = v->drag_ox + (e->x - v->drag_x);
            v->oy  = v->drag_oy + (e->y - v->drag_y);
            settle(w);
            gui_redraw(w);
        }
        const int h = e->y >= view_h(w) ? button_at(w, e->x, e->y) : B_NONE;
        if (h != v->hover) {
            v->hover = h;
            gui_redraw(w);
        }
        break;
    }
    case GUI_LEAVE:
        if (v->hover != B_NONE) {
            v->hover = B_NONE;
            gui_redraw(w);
        }
        break;
    case GUI_WHEEL:
        if (e->y < view_h(w)) {
            zoom_by(w, e->wheel < 0, e->x, e->y);
        }
        break;
    case GUI_KEY:
        switch (e->key) {
        case KEY_LEFT: step(w, -1); break;
        case KEY_RIGHT: step(w, 1); break;
        case '+':
        case '=': zoom_by(w, 1, view_w(w) / 2, view_h(w) / 2); break;
        case '-': zoom_by(w, 0, view_w(w) / 2, view_h(w) / 2); break;
        case '0': press(w, B_FIT); break;
        case '1': zoom_to(w, ONE, view_w(w) / 2, view_h(w) / 2); break;
        default: break;
        }
        break;
    default: break;
    }
}

static void v_tick(window_t *w)
{
    viewer_t *v = V(w);
    if (v->job == NULL || !v->job->done) {
        return;
    }
    job_t *j = v->job;
    v->job   = NULL;
    drop_picture(v);
    for (int i = 0; i < j->n; i++) {
        v->mip[i] = j->mip[i];
    }
    v->nmip = j->n;
    v->why  = j->n == 0 ? j->why : NULL;
    v->fit  = 1;
    kfree(j);
    gui_redraw(w);
}

static void v_open(window_t *w)
{
    w->priv    = kzalloc(sizeof(viewer_t));

    if (w->priv != NULL) {
        V(w)->fit = 1;
    }
}

static void v_close(window_t *w)
{
    viewer_t *v = V(w);
    if (v == NULL) {
        return;
    }
    if (v->job != NULL) {
        sched_preempt_disable();
        if (v->job->done) {
            for (int i = 0; i < v->job->n; i++) {
                surface_free(v->job->mip[i]);
            }
            kfree(v->job);
        } else {
            v->job->orphan = 1;
        }
        sched_preempt_enable();
    }
    drop_picture(v);
    kfree(v);
    w->priv    = NULL;

}

static void v_resized(window_t *w)
{
    settle(w);
    gui_redraw(w);
}

const app_t app_viewer = {
    .name = "Viewer", .icon = ICON_VIEWER, .w = 900, .h = 620, .min_w = 420, .min_h = 260,
    .open = v_open, .draw = v_draw, .event = v_event, .tick = v_tick, .tick_ms = 40, .close = v_close,
    .resized = v_resized,
};
