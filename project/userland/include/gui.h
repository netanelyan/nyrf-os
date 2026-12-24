/* Windows, drawing and sound for programs (userland/lib/gui.c), on the
 * kernel's window calls (include/kernel/userwin.h in the kernel's tree).
 *
 *   gwin_t *w = win_open("Hello", 640, 400, WIN_RESIZABLE, NULL);
 *   for (;;) {
 *       gevent_t e;
 *       while (win_event(w, &e, 0)) {
 *           if (e.type == EV_CLOSE) return 0;
 *       }
 *       draw_fill(w, 0, 0, w->w, w->h, 0x202430);
 *       draw_text(w, 20, 40, "hello", 24, 0xffffff, FACE_REGULAR);
 *       win_present(w);
 *       sleep_ms(16);
 *   }
 *
 * A window's pixels are w->px, w->stride apart, 0xRRGGBB; they show when
 * presented. The content is w->w x w->h, which changes when the person
 * resizes a resizable window (win_event says so first, with EV_RESIZE, and
 * updates them); the buffer is as big as the screen, so the pixels never
 * move. Text is drawn by the kernel, in the desktop's own font. */
#ifndef NYRF_GUI_USER_H
#define NYRF_GUI_USER_H

#include <nyrf.h>

/* -- as the kernel lays them out -------------------------------------------------------- */

#define WIN_RESIZABLE 0x01

typedef struct {
    int32_t  w, h;
    uint32_t flags;
    uint32_t pad;
    char     title[64];
    char     icon[128];
    uint64_t pixels;
    int32_t  stride;
    int32_t  max_w, max_h;
} gwin_spec_t;

#define EV_KEY_DOWN   1
#define EV_KEY_UP     2
#define EV_MOUSE_MOVE 3
#define EV_MOUSE_DOWN 4
#define EV_MOUSE_UP   5
#define EV_WHEEL      6
#define EV_RESIZE     7
#define EV_CLOSE      8 /* the close button: the window is already gone */
#define EV_FOCUS      9
#define EV_BLUR       10
#define EV_LEAVE      11

typedef struct {
    uint32_t type;
    uint32_t key;     /* a character, or KEY_* */
    int32_t  x, y;    /* the pointer, in the content; EV_RESIZE: the new size */
    int32_t  wheel;   /* negative is up */
    uint32_t buttons; /* MOUSE_* held, after the event */
    uint32_t button;  /* the one that went down or up */
    uint32_t mods;    /* MOD_* */
    uint32_t clicks;  /* 2 on a double click */
    uint32_t pad;
    uint64_t time_ns;
} gevent_t;

typedef struct {
    int32_t  handle;
    int32_t  x, y;
    int32_t  size;
    uint32_t color;
    uint32_t face;
    uint32_t flags;
    int32_t  max_w;
    uint64_t text;
} gtext_t;

/* Keys besides characters (Enter is '\n', Backspace '\b', Tab '\t', Esc 27). */
#define KEY_HOME   0x104
#define KEY_END    0x105
#define KEY_DELETE 0x106
#define KEY_PGUP   0x107
#define KEY_PGDN   0x108
#define KEY_F1     0x111 /* KEY_F1 + n - 1 is Fn */
#define KEY_ESC    27

#define MOD_SHIFT 0x01
#define MOD_CTRL  0x02
#define MOD_ALT   0x04

#define MOUSE_LEFT   0x01
#define MOUSE_RIGHT  0x02
#define MOUSE_MIDDLE 0x04

#define FACE_REGULAR  0
#define FACE_SEMIBOLD 1
#define FACE_LIGHT    2

/* -- windows ----------------------------------------------------------------------------- */

typedef struct {
    int       handle;
    uint32_t *px;
    int       stride;
    int       w, h;
    int       max_w, max_h;
} gwin_t;

/* NULL if there is no desktop, or no room; icon is a PNG's path, or NULL. */
gwin_t *win_open(const char *title, int w, int h, int flags, const char *icon);
void    win_close(gwin_t *w);
void    win_present(gwin_t *w);
void    win_present_rect(gwin_t *w, int x, int y, int rw, int rh);
/* An event, waiting up to timeout_ms for one (0: not at all, -1: for
 * ever): 1, or 0 if none came. EV_RESIZE has updated w->w and w->h. */
int     win_event(gwin_t *w, gevent_t *e, int timeout_ms);
void    win_title(gwin_t *w, const char *title);
int     win_focused(gwin_t *w);
int     win_mods(void); /* MOD_* held now: Shift alone sends no event */
/* Whether a key is held, as the events have said: letters by their small
 * form and digits by themselves, whatever Shift did to them - so a game can
 * ask key_held('w') or key_held('1'). Every key is let go when the window
 * loses focus. */
int     key_held(int key);

/* -- drawing into w->px ------------------------------------------------------------------ */

static inline uint32_t rgb(int r, int g, int b)
{
    return (uint32_t)((r < 0 ? 0 : r > 255 ? 255 : r) << 16 | (g < 0 ? 0 : g > 255 ? 255 : g) << 8 |
                      (b < 0 ? 0 : b > 255 ? 255 : b));
}
uint32_t mix(uint32_t a, uint32_t b, int t); /* a to b, t of 256 */

void draw_fill(gwin_t *w, int x, int y, int rw, int rh, uint32_t color);
void draw_fill_alpha(gwin_t *w, int x, int y, int rw, int rh, uint32_t color, int alpha); /* alpha of 255 */
void draw_rect(gwin_t *w, int x, int y, int rw, int rh, uint32_t color); /* an outline */
void draw_round(gwin_t *w, int x, int y, int rw, int rh, int r, uint32_t color, int alpha);
void draw_line(gwin_t *w, int x0, int y0, int x1, int y1, uint32_t color);
void draw_circle(gwin_t *w, int cx, int cy, int r, uint32_t color, int alpha);
void draw_triangle(gwin_t *w, int x0, int y0, int x1, int y1, int x2, int y2, uint32_t color);
/* src is sw x sh pixels, sstride apart; key: a colour left out, or -1. */
void draw_blit(gwin_t *w, int x, int y, const uint32_t *src, int sw, int sh, int sstride, int64_t key);
/* Text at (x, baseline y): its width. max_w > 0 cuts it short with "...". */
int  draw_text(gwin_t *w, int x, int y, const char *s, int size, uint32_t color, int face);
int  draw_text_max(gwin_t *w, int x, int y, const char *s, int size, uint32_t color, int face, int max_w);
int  text_width(gwin_t *w, const char *s, int size, int face);

/* -- sound: 48 kHz, stereo, 16-bit; one program (or Music) at a time ------------------- */

#define AUDIO_RATE 48000
int  audio_open(void);  /* 1 if the card's stream is this program's now */
int  audio_write(const int16_t *lr, int frames); /* how many were taken */
int  audio_space(void); /* frames that fit now */
void audio_close(void);

#endif /* NYRF_GUI_USER_H */
