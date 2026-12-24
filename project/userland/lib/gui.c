/* Windows, drawing and sound for programs. See userland/include/gui.h.
 *
 * The drawing is plain loops over the window's pixels - clipped to the
 * content once, at the top of each function, so the loops inside need not
 * ask. Text is the exception: the kernel draws it, with the desktop's
 * TrueType font, straight into the same pixels. */

#include <gui.h>

#define SYS_WIN_OPEN    25
#define SYS_WIN_PRESENT 26
#define SYS_WIN_EVENT   27
#define SYS_WIN_CTL     28
#define SYS_WIN_TEXT    29
#define SYS_AUDIO       30

#define UCTL_CLOSE   1
#define UCTL_TITLE   2
#define UCTL_SIZE    3
#define UCTL_MODS    4
#define UCTL_FOCUSED 6

static long sc(long n, long a, long b, long c)
{
    long r;
    __asm__ __volatile__("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "memory");
    return r;
}

/* -- windows ----------------------------------------------------------------------------- */

static uint8_t held[0x200];

/* A key as key_held() names it: the small letter, the digit under a
 * shifted one (on a US keyboard, which is the PS/2 driver's map). */
static int fold(int key)
{
    static const char shifted[] = ")!@#$%^&*(";
    if (key >= 'A' && key <= 'Z') {
        return key + 32;
    }
    if (key > 0 && key < 0x80) {
        for (int i = 0; i < 10; i++) {
            if (key == shifted[i]) {
                return '0' + i;
            }
        }
        if (key < 0x20 && key != '\n' && key != '\b' && key != '\t' && key != 27) {
            return key + 'a' - 1; /* Ctrl+letter */
        }
    }
    return key & 0x1FF;
}

gwin_t *win_open(const char *title, int w, int h, int flags, const char *icon)
{
    gwin_spec_t s;
    memset(&s, 0, sizeof(s));
    s.w     = w;
    s.h     = h;
    s.flags = (uint32_t)flags;
    strncpy(s.title, title != NULL ? title : "", sizeof(s.title) - 1);
    if (icon != NULL) {
        strncpy(s.icon, icon, sizeof(s.icon) - 1);
    }
    const long handle = sc(SYS_WIN_OPEN, (long)&s, 0, 0);
    if (handle <= 0) {
        return NULL;
    }
    gwin_t *g = calloc(1, sizeof(gwin_t));
    if (g == NULL) {
        sc(SYS_WIN_CTL, handle, UCTL_CLOSE, 0);
        return NULL;
    }
    g->handle = (int)handle;
    g->px     = (uint32_t *)(uintptr_t)s.pixels;
    g->stride = s.stride;
    g->w      = s.w;
    g->h      = s.h;
    g->max_w  = s.max_w;
    g->max_h  = s.max_h;
    return g;
}

void win_close(gwin_t *w)
{
    if (w != NULL) {
        sc(SYS_WIN_CTL, w->handle, UCTL_CLOSE, 0);
        free(w);
    }
}

void win_present(gwin_t *w)
{
    sc(SYS_WIN_PRESENT, w->handle, 0, 0);
}

void win_present_rect(gwin_t *w, int x, int y, int rw, int rh)
{
    if (x < 0) {
        rw += x, x = 0;
    }
    if (y < 0) {
        rh += y, y = 0;
    }
    if (rw <= 0 || rh <= 0) {
        return;
    }
    sc(SYS_WIN_PRESENT, w->handle, (long)((uint32_t)x | (uint32_t)y << 16), (long)((uint32_t)rw | (uint32_t)rh << 16));
}

int win_event(gwin_t *w, gevent_t *e, int timeout_ms)
{
    const uint64_t t = timeout_ms < 0 ? (uint64_t)1 << 40 : (uint64_t)timeout_ms;
    if (sc(SYS_WIN_EVENT, w->handle, (long)e, (long)t) != 1) {
        return 0;
    }
    switch (e->type) {
    case EV_RESIZE:
        w->w = e->x;
        w->h = e->y;
        break;
    case EV_KEY_DOWN:
    case EV_KEY_UP:
        held[fold((int)e->key)] = e->type == EV_KEY_DOWN;
        break;
    case EV_BLUR:
    case EV_CLOSE:
        memset(held, 0, sizeof(held));
        break;
    default:
        break;
    }
    return 1;
}

void win_title(gwin_t *w, const char *title)
{
    sc(SYS_WIN_CTL, w->handle, UCTL_TITLE, (long)title);
}

int win_focused(gwin_t *w)
{
    return sc(SYS_WIN_CTL, w->handle, UCTL_FOCUSED, 0) == 1;
}

int win_mods(void)
{
    return (int)sc(SYS_WIN_CTL, 0, UCTL_MODS, 0);
}

int key_held(int key)
{
    return held[fold(key)];
}

/* -- drawing ----------------------------------------------------------------------------- */

uint32_t mix(uint32_t a, uint32_t b, int t)
{
    const uint32_t rb = ((a & 0xFF00FF) * (uint32_t)(256 - t) + (b & 0xFF00FF) * (uint32_t)t) >> 8;
    const uint32_t g  = ((a & 0x00FF00) * (uint32_t)(256 - t) + (b & 0x00FF00) * (uint32_t)t) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

/* The rectangle, inside the content: 0 if nothing of it is. */
static int clip(const gwin_t *w, int *x, int *y, int *rw, int *rh)
{
    if (*x < 0) {
        *rw += *x, *x = 0;
    }
    if (*y < 0) {
        *rh += *y, *y = 0;
    }
    if (*x + *rw > w->w) {
        *rw = w->w - *x;
    }
    if (*y + *rh > w->h) {
        *rh = w->h - *y;
    }
    return *rw > 0 && *rh > 0;
}

void draw_fill(gwin_t *w, int x, int y, int rw, int rh, uint32_t color)
{
    if (!clip(w, &x, &y, &rw, &rh)) {
        return;
    }
    for (int j = 0; j < rh; j++) {
        uint32_t *p = w->px + (size_t)(y + j) * (size_t)w->stride + x;
        for (int i = 0; i < rw; i++) {
            p[i] = color;
        }
    }
}

void draw_fill_alpha(gwin_t *w, int x, int y, int rw, int rh, uint32_t color, int alpha)
{
    if (alpha >= 255) {
        draw_fill(w, x, y, rw, rh, color);
        return;
    }
    if (alpha <= 0 || !clip(w, &x, &y, &rw, &rh)) {
        return;
    }
    for (int j = 0; j < rh; j++) {
        uint32_t *p = w->px + (size_t)(y + j) * (size_t)w->stride + x;
        for (int i = 0; i < rw; i++) {
            p[i] = mix(p[i], color, alpha);
        }
    }
}

void draw_rect(gwin_t *w, int x, int y, int rw, int rh, uint32_t color)
{
    draw_fill(w, x, y, rw, 1, color);
    draw_fill(w, x, y + rh - 1, rw, 1, color);
    draw_fill(w, x, y + 1, 1, rh - 2, color);
    draw_fill(w, x + rw - 1, y + 1, 1, rh - 2, color);
}

/* A rounded rectangle, its corners' edges softened by how much of each
 * pixel the circle covers - four samples a pixel. */
void draw_round(gwin_t *w, int x, int y, int rw, int rh, int r, uint32_t color, int alpha)
{
    if (r * 2 > rw) {
        r = rw / 2;
    }
    if (r * 2 > rh) {
        r = rh / 2;
    }
    for (int j = 0; j < rh; j++) {
        const int py = y + j;
        if (py < 0 || py >= w->h) {
            continue;
        }
        const int dy = j < r ? r - j : j >= rh - r ? j - (rh - r - 1) : 0;
        for (int i = 0; i < rw; i++) {
            const int px = x + i;
            if (px < 0 || px >= w->w) {
                continue;
            }
            const int dx = i < r ? r - i : i >= rw - r ? i - (rw - r - 1) : 0;
            int       a  = alpha;
            if (dx > 0 && dy > 0) {
                int in = 0;
                for (int s = 0; s < 4; s++) {
                    const int sx = dx * 4 - 2 - (s & 1) * 2 + 1, sy = dy * 4 - 2 - (s >> 1) * 2 + 1;
                    in += sx * sx + sy * sy <= r * r * 16;
                }
                a = alpha * in / 4;
            }
            if (a > 0) {
                uint32_t *p = w->px + (size_t)py * (size_t)w->stride + px;
                *p          = a >= 255 ? color : mix(*p, color, a);
            }
        }
    }
}

void draw_line(gwin_t *w, int x0, int y0, int x1, int y1, uint32_t color)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (int guard = 0; guard < 1 << 16; guard++) {
        if (x0 >= 0 && y0 >= 0 && x0 < w->w && y0 < w->h) {
            w->px[(size_t)y0 * (size_t)w->stride + x0] = color;
        }
        if (x0 == x1 && y0 == y1) {
            break;
        }
        const int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy, x0 += sx;
        }
        if (e2 <= dx) {
            err += dx, y0 += sy;
        }
    }
}

void draw_circle(gwin_t *w, int cx, int cy, int r, uint32_t color, int alpha)
{
    if (r <= 0) {
        return;
    }
    for (int j = -r; j <= r; j++) {
        const int py = cy + j;
        if (py < 0 || py >= w->h) {
            continue;
        }
        for (int i = -r; i <= r; i++) {
            const int px = cx + i;
            if (px < 0 || px >= w->w) {
                continue;
            }
            /* Coverage from the distance to the edge, a pixel wide. */
            const int d2 = i * i + j * j;
            if (d2 > (r + 1) * (r + 1)) {
                continue;
            }
            int a = alpha;
            if (d2 > (r - 1) * (r - 1)) {
                const int rr = r * r;
                a = d2 >= rr + r ? 0 : d2 <= rr - r ? alpha : alpha * (rr + r - d2) / (2 * r);
            }
            if (a > 0) {
                uint32_t *p = w->px + (size_t)py * (size_t)w->stride + px;
                *p          = a >= 255 ? color : mix(*p, color, a);
            }
        }
    }
}

void draw_triangle(gwin_t *w, int x0, int y0, int x1, int y1, int x2, int y2, uint32_t color)
{
    /* Sorted top to bottom, then filled a row at a time between its two
     * edges - top-left fill, so triangles that share an edge do not both
     * draw it. */
    if (y1 < y0) {
        int t = y0; y0 = y1; y1 = t; t = x0; x0 = x1; x1 = t;
    }
    if (y2 < y0) {
        int t = y0; y0 = y2; y2 = t; t = x0; x0 = x2; x2 = t;
    }
    if (y2 < y1) {
        int t = y1; y1 = y2; y2 = t; t = x1; x1 = x2; x2 = t;
    }
    if (y2 == y0) {
        return;
    }
    const int ytop = y0 < 0 ? 0 : y0, ybot = y2 > w->h ? w->h : y2;
    for (int y = ytop; y < ybot; y++) {
        int xa = x0 + (int)((int64_t)(x2 - x0) * (y - y0) / (y2 - y0));
        int xb = y < y1 ? (y1 == y0 ? x1 : x0 + (int)((int64_t)(x1 - x0) * (y - y0) / (y1 - y0)))
                        : (y2 == y1 ? x1 : x1 + (int)((int64_t)(x2 - x1) * (y - y1) / (y2 - y1)));
        if (xa > xb) {
            const int t = xa; xa = xb; xb = t;
        }
        if (xa < 0) {
            xa = 0;
        }
        if (xb > w->w) {
            xb = w->w;
        }
        uint32_t *p = w->px + (size_t)y * (size_t)w->stride;
        for (int x = xa; x < xb; x++) {
            p[x] = color;
        }
    }
}

void draw_blit(gwin_t *w, int x, int y, const uint32_t *src, int sw, int sh, int sstride, int64_t key)
{
    int ox = x, oy = y, rw = sw, rh = sh;
    if (!clip(w, &x, &y, &rw, &rh)) {
        return;
    }
    for (int j = 0; j < rh; j++) {
        const uint32_t *s = src + (size_t)(y - oy + j) * (size_t)sstride + (x - ox);
        uint32_t       *d = w->px + (size_t)(y + j) * (size_t)w->stride + x;
        if (key < 0) {
            memcpy(d, s, (size_t)rw * 4);
        } else {
            for (int i = 0; i < rw; i++) {
                if ((s[i] & 0xFFFFFF) != (uint32_t)key) {
                    d[i] = s[i];
                }
            }
        }
    }
}

int draw_text_max(gwin_t *w, int x, int y, const char *s, int size, uint32_t color, int face, int max_w)
{
    const gtext_t t = { .handle = w->handle, .x = x, .y = y, .size = size, .color = color, .face = (uint32_t)face,
                        .max_w = max_w, .text = (uint64_t)(uintptr_t)s };
    return (int)sc(SYS_WIN_TEXT, (long)&t, 0, 0);
}

int draw_text(gwin_t *w, int x, int y, const char *s, int size, uint32_t color, int face)
{
    return draw_text_max(w, x, y, s, size, color, face, 0);
}

int text_width(gwin_t *w, const char *s, int size, int face)
{
    const gtext_t t = { .handle = w->handle, .size = size, .face = (uint32_t)face, .flags = 1,
                        .text = (uint64_t)(uintptr_t)s };
    return (int)sc(SYS_WIN_TEXT, (long)&t, 0, 0);
}

/* -- sound ------------------------------------------------------------------------------- */

int audio_open(void)
{
    return sc(SYS_AUDIO, 1, 0, 0) == 1;
}

void audio_close(void)
{
    sc(SYS_AUDIO, 2, 0, 0);
}

int audio_write(const int16_t *lr, int frames)
{
    const long n = sc(SYS_AUDIO, 3, (long)lr, frames);
    return n < 0 ? 0 : (int)n;
}

int audio_space(void)
{
    return (int)sc(SYS_AUDIO, 4, 0, 0);
}
