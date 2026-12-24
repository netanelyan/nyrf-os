/* Windows for programs (kernel/gui/userwin.c): a program in ring 3 opens a
 * window, draws into pixels of its own, and shows them.
 *
 * A window's pixels are a buffer the size of the screen, mapped into the
 * program at an address of the kernel's choosing and reached by the kernel
 * at another, so the program draws with plain stores and the kernel can
 * draw text into the same pixels. Nothing the program writes shows until
 * it presents a rectangle: then those pixels are copied into the window's
 * content, which the compositor draws as it draws every app's. A buffer is
 * kept for the program's life - a closed window's is the next one's - and
 * freed when it ends, because unmapping a page from a program that may be
 * running on another CPU would leave that CPU a stale way to it.
 *
 * Input comes as events, queued by the desktop's task and taken by the
 * program's: keys pressed and released, the pointer in the content, the
 * wheel, a new size, focus, and a request to close.
 *
 * These structures are shared with userland's <gui.h>, field for field. */
#ifndef NYRF_USERWIN_H
#define NYRF_USERWIN_H

#include <stdint.h>

#define UWIN_RESIZABLE 0x01

typedef struct {
    int32_t  w, h;      /* the content's size, to begin with */
    uint32_t flags;     /* UWIN_* */
    uint32_t pad;
    char     title[64];
    char     icon[128]; /* a PNG for the dock and the switcher; "" for the generic one */
    /* Filled in by the kernel: */
    uint64_t pixels;    /* where the buffer is, in the program */
    int32_t  stride;    /* pixels from one row to the next */
    int32_t  max_w, max_h; /* the buffer's size: the most the content can be */
} uwin_spec_t;

#define UWE_KEY_DOWN   1
#define UWE_KEY_UP     2
#define UWE_MOUSE_MOVE 3
#define UWE_MOUSE_DOWN 4
#define UWE_MOUSE_UP   5
#define UWE_WHEEL      6
#define UWE_RESIZE     7 /* x, y: the content's new width and height */
#define UWE_CLOSE      8 /* the window's close button: the window is gone */
#define UWE_FOCUS      9
#define UWE_BLUR       10
#define UWE_LEAVE      11 /* the pointer left the content */

typedef struct {
    uint32_t type;
    uint32_t key;     /* keys: a character, or KEY_* (input.h) */
    int32_t  x, y;
    int32_t  wheel;   /* negative is up */
    uint32_t buttons; /* held, after the event */
    uint32_t button;  /* the one that went down or up */
    uint32_t mods;    /* MOD_* */
    uint32_t clicks;  /* 2 on a double click */
    uint32_t pad;
    uint64_t time_ns;
} uwin_event_t;

#define UTEXT_MEASURE 0x01 /* the width only; nothing drawn */

typedef struct {
    int32_t  handle;
    int32_t  x, y;   /* the baseline's left end */
    int32_t  size;   /* pixels */
    uint32_t color;  /* 0xRRGGBB */
    uint32_t face;   /* 0 regular, 1 semibold, 2 light */
    uint32_t flags;  /* UTEXT_* */
    int32_t  max_w;  /* > 0: cut short with an ellipsis */
    uint64_t text;   /* UTF-8, in the program */
} uwin_text_t;

/* SYS_WIN_CTL's operations. */
#define UCTL_CLOSE    1
#define UCTL_TITLE    2 /* arg: the title, in the program */
#define UCTL_SIZE     3 /* the content's width | height << 16 */
#define UCTL_MODS     4 /* the modifiers held now */
#define UCTL_KEY_DOWN 5 /* arg: a key: 1 if it is held now */
#define UCTL_FOCUSED  6

/* SYS_AUDIO's operations: the sound card's music stream, 48 kHz stereo
 * 16-bit, one program (or the Music app) at a time. */
#define UAUDIO_OPEN  1 /* 1 if it is this program's now */
#define UAUDIO_CLOSE 2
#define UAUDIO_WRITE 3 /* ptr, frames: how many were taken */
#define UAUDIO_SPACE 4 /* frames that fit now */

/* -- the kernel's side, for proc.c ---------------------------------------------------------- */

struct proc;
int     uwin_open(int pid, uint64_t space, uwin_spec_t *spec);
int     uwin_present(int pid, int handle, uint32_t xy, uint32_t wh);
/* 1 and *out, or 0 when timeout_ms passed (0 waits not at all) or *kill
 * was set; negative for a window that is not the program's. */
int     uwin_event(int pid, int handle, uwin_event_t *out, uint64_t timeout_ms, volatile int *kill);
int64_t uwin_ctl(int pid, int handle, int op, uint64_t arg, const char *title);
int     uwin_text(int pid, const uwin_text_t *t, const char *text);
/* The program is ending: its windows closed, its buffers out of its
 * address space - before the space is freed - and given back. */
void    uwin_exit(int pid, uint64_t space);

/* For the desktop's task (gui.c): a program's request to open, close or
 * retitle. */
void    uwin_request(void *u);

#endif /* NYRF_USERWIN_H */
