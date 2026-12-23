/* The terminal emulator. See include/kernel/terminal.h for what it supports
 * and why it is shaped the way it is. */

#include <kernel/terminal.h>
#include <kernel/timer.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/font.h>
#include <kernel/glyph.h>
#include <kernel/pmm.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/vmm.h>
#include <kernel/sched.h>

#include <stdarg.h>

/* -- cells and rows --------------------------------------------------------
 *
 * A cell is a code point, two colour specs (see theme.h) and attributes:
 * sixteen bytes, so a 4 KiB page holds a row of 256 - wider than any screen
 * this will meet. Every row, on either screen or in the scrollback, is one
 * page from the physical memory manager. Nothing is ever copied to scroll:
 * the pointer to the top row moves into the scrollback, the others shift up
 * one slot, and a recycled page becomes the new bottom row. */

typedef struct {
    uint32_t cp;
    uint32_t fg;
    uint32_t bg;
    uint16_t attr;
    uint16_t reserved;
} cell_t;

_Static_assert(sizeof(cell_t) == 16, "a cell is 16 bytes, 256 to a page");

#define TERM_MAX_COLS    ((int)(PMM_PAGE_SIZE / sizeof(cell_t)))
#define TERM_MAX_ROWS    96
#define SCROLLBACK_LINES 2000

#define A_BOLD      0x0001
#define A_DIM       0x0002
#define A_ITALIC    0x0004
#define A_UNDERLINE 0x0008
#define A_INVERSE   0x0010
#define A_STRIKE    0x0020
#define A_SELECT    0x4000 /* set only while a row is being drawn */
#define A_CURSOR    0x8000 /* set only while a row is being drawn */

/* Inner margins, in pixels, so text does not touch the screen's edge. */
#define PAD_X_MIN 10
#define PAD_Y_MIN 8

#define PTR_W 12
#define PTR_H 19
#define MAX_PARAMS 16

/* -- an instance ------------------------------------------------------------
 *
 * Everything above is one terminal's, and there may be several - a window
 * each, with a shell each. They live in a term_t; T is the one the running
 * task writes to, from its task-local slot (sched.h), so that a shell
 * preempted halfway through drawing resumes drawing its own. */

#define CAPTURE_DEPTH 4

typedef struct {
    char  *buf;
    size_t cap, len;
    int    full;
} capture_t;

struct term {
    volatile uint32_t *fb;
    uint32_t           fb_stride, fb_width, fb_height, fb_format;
    int                own_pointer;
    void (*damage_fn)(void *ctx, int x, int y, int w, int h);
    void *damage_ctx;
    int   damage_x0, damage_y0, damage_x1, damage_y1;

    const font_t  *font;
    const theme_t *theme;
    int            fw, fh;       /* cell size in pixels */
    int            cols, rows;   /* the text area */
    int            pad_x, pad_y; /* where the text area starts */
    int            status_y;     /* the status bar's top pixel row */

    cell_t  *main_rows[TERM_MAX_ROWS];
    cell_t  *alt_rows[TERM_MAX_ROWS];
    cell_t  *shown[TERM_MAX_ROWS + 1]; /* what is on screen; [rows] = bar */
    cell_t  *status_row;
    cell_t **screen; /* the active screen */
    int      on_alt;

    cell_t *sb[SCROLLBACK_LINES];
    int     sb_head, sb_count;
    int     view_offset;

    uint64_t dirty[(TERM_MAX_ROWS + 1 + 63) / 64];

    int      cx, cy;
    int      wrap_pending;
    uint32_t cur_fg, cur_bg;
    uint16_t cur_attr;
    int      cursor_visible, cursor_style, cursor_blinks, blink_on, drawn_cursor_row;
    struct {
        int      cx, cy;
        uint32_t fg, bg;
        uint16_t attr;
    } saved;
    char title[64];

    int      ptr_x, ptr_y, drawn_x, drawn_y, ptr_moved;
    uint32_t ptr_under[PTR_W * PTR_H];
    int      sel_on, sel_r0, sel_c0, sel_r1, sel_c1;

    int      state;
    int      params[MAX_PARAMS];
    int      nparams;
    char     csi_private, csi_intermediate;
    char     osc_buf[96];
    int      osc_len;
    uint32_t utf8_cp;
    int      utf8_need;

    int       pending, suspended;
    uint64_t  last_flush_ns;
    capture_t captures[CAPTURE_DEPTH];
    int       capture_depth;

    volatile int          req_pending;
    uint32_t             *req_px;
    int                   req_w, req_h, req_stride;
    const theme_t *volatile req_theme;
    const char *volatile    req_font;
};

static term_t term0;

#define T ((term_t *)sched_tls[SCHED_TLS_TERM])

static void term_defaults(term_t *t)
{
    memset(t, 0, sizeof(*t));
    t->own_pointer      = 1;
    t->damage_x0        = t->damage_y0 = 1 << 30;
    t->screen           = t->main_rows;
    t->cur_fg           = COLOR_DEFAULT_FG;
    t->cur_bg           = COLOR_DEFAULT_BG;
    t->cursor_visible   = 1;
    t->cursor_style     = 6;
    t->cursor_blinks    = 1;
    t->blink_on         = 1;
    t->drawn_cursor_row = -1;
    t->ptr_x = t->ptr_y = t->drawn_x = t->drawn_y = -1;
    memcpy(t->title, "nysh", 5);
}


/* -- state ---------------------------------------------------------------- */


/* The framebuffer itself, while the terminal may be drawing elsewhere (see
 * term_set_target()), and whether it is: only there does it draw its own
 * mouse pointer - a desktop draws its own. */
static volatile uint32_t *screen_fb;
static uint32_t           screen_stride, screen_width, screen_height, screen_format;

/* What a redraw changed, for the desktop: one rectangle, grown by every
 * cell and fill, handed over at the end of a flush. */

static inline void note_damage(int x, int y, int w, int h)
{
    T->damage_x0 = x < T->damage_x0 ? x : T->damage_x0;
    T->damage_y0 = y < T->damage_y0 ? y : T->damage_y0;
    T->damage_x1 = x + w > T->damage_x1 ? x + w : T->damage_x1;
    T->damage_y1 = y + h > T->damage_y1 ? y + h : T->damage_y1;
}

static void report_damage(void)
{
    if (T->damage_fn != NULL && T->damage_x1 > T->damage_x0 && T->damage_y1 > T->damage_y0) {
        T->damage_fn(T->damage_ctx, T->damage_x0, T->damage_y0, T->damage_x1 - T->damage_x0, T->damage_y1 - T->damage_y0);
    }
    T->damage_x0 = T->damage_y0 = 1 << 30;
    T->damage_x1 = T->damage_y1 = 0;
}



/* The scrollback: a ring of rows that scrolled off the top of the main
 * screen, oldest at sb_head. */

/* Which rows changed since the last flush; bit `rows` is the status bar. */

/* The cursor and the current rendition. */



/* The mouse pointer: drawn over everything, after the cells, and taken off
 * before the next flush draws any. ptr_x/ptr_y is where it should be (-1:
 * hidden), drawn_x/drawn_y where it is, with the pixels it covers kept in
 * ptr_under to put back. */

static const char *const ptr_shape[PTR_H] = {
    "X           ",
    "XX          ",
    "X.X         ",
    "X..X        ",
    "X...X       ",
    "X....X      ",
    "X.....X     ",
    "X......X    ",
    "X.......X   ",
    "X........X  ",
    "X.........X ",
    "X......XXXXX",
    "X...X..X    ",
    "X..XX..X    ",
    "X.X  X..X   ",
    "XX   X..X   ",
    "X     X..X  ",
    "      X..X  ",
    "       XX   ",
};


/* The selection, in on-screen cells, in reading order: (sel_r0, sel_c0) up
 * to and including (sel_r1, sel_c1). */

/* -- the escape sequence parser state -------------------------------------- */

#define ST_GROUND 0
#define ST_ESC    1
#define ST_CSI    2
#define ST_OSC    3
#define ST_SKIP1  4 /* ESC ( and friends take one more byte, ignored */



/* -- helpers -------------------------------------------------------------- */

__attribute__((noreturn)) static void term_fatal(const char *why)
{
    serial_panic(); /* the queued output, then this, straight to the wire */
    serial_printf("[term]  FATAL: %s\n", why);
    for (;;) {
        __asm__ __volatile__("cli; hlt");
    }
}

static cell_t *alloc_row(void)
{
    const uint64_t page = pmm_alloc_page();
    if (page == 0) {
        term_fatal("out of memory for terminal rows");
    }
    return (cell_t *)phys_to_virt(page); /* a page is exactly one row */
}

static void mark_dirty(int row)
{
    T->dirty[row / 64] |= 1ULL << (row % 64);
}

static void mark_all_dirty(void)
{
    for (int r = 0; r <= T->rows; r++) {
        mark_dirty(r);
    }
}

/* Makes every on-screen cell differ from anything real, so the next flush
 * redraws the lot: after a theme change, say, when the specs are the same
 * but what they resolve to is not. */
static void invalidate_shown(void)
{
    for (int r = 0; r <= T->rows; r++) {
        memset(T->shown[r], 0xFF, sizeof(cell_t) * (size_t)T->cols);
    }
    mark_all_dirty();
}

static cell_t blank_cell(void)
{
    return (cell_t){ .cp = ' ', .fg = T->cur_fg, .bg = T->cur_bg, .attr = 0 };
}

static void clear_cells(cell_t *row, int from, int to)
{
    const cell_t b = blank_cell();
    for (int c = from; c < to; c++) {
        row[c] = b;
    }
}

/* -- pixels ---------------------------------------------------------------- */

/* 0xRRGGBB to what the framebuffer wants. BGRX happens to be exactly the
 * 0xRRGGBB word in little-endian memory; RGBX swaps red and blue. */
static inline uint32_t pack(uint32_t rgb)
{
    term_t *const self = T;
    if (self->fb_format == NYRF_PIXEL_BGRX) {
        return rgb;
    }
    return ((rgb & 0xFF) << 16) | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF);
}

/* Two pixels per store where alignment allows: the cell grid starts on an
 * even column and every font is an even number of pixels wide, so whole
 * cells always can. Half the stores is half the trips to video memory. */
static void fill_rect(int x, int y, int w, int h, uint32_t rgb)
{
    term_t *const self = T;
    note_damage(x, y, w, h);
    const uint32_t px   = pack(rgb);
    const uint64_t pair = (uint64_t)px | ((uint64_t)px << 32);
    for (int j = 0; j < h; j++) {
        volatile uint32_t *line = self->fb + (uint64_t)(y + j) * self->fb_stride + (uint64_t)x;
        int i = 0;
        if ((((uintptr_t)line) & 7) == 0) {
            volatile uint64_t *line64 = (volatile uint64_t *)(void *)line;
            for (; i + 1 < w; i += 2) {
                line64[i / 2] = pair;
            }
        }
        for (; i < w; i++) {
            line[i] = px;
        }
    }
}

/* Draws one cell at pixel (x0, y0). */
static void draw_cell(int x0, int y0, cell_t c)
{
    term_t *const self = T;
    note_damage(x0, y0, self->fw, self->fh);
    uint32_t fg = theme_resolve(self->theme, c.fg);
    uint32_t bg = theme_resolve(self->theme, c.bg);

    if (c.attr & A_INVERSE) {
        const uint32_t t = fg;
        fg = bg;
        bg = t;
    }
    if (c.attr & A_DIM) {
        fg = color_blend(fg, bg, 150);
    }
    if (c.attr & A_SELECT) {
        /* The cursor colour washed into the background, and the text pulled
         * toward the theme's own foreground: dim grey on the wash would
         * barely read, and a selection is there to be read. */
        bg = color_blend(self->theme->cursor, bg, 100);
        fg = color_blend(self->theme->fg, fg, 170);
    }

    /* A block cursor is the cell drawn in reverse, in the cursor colour. */
    const int cursor = (c.attr & A_CURSOR) != 0;
    if (cursor && self->cursor_style <= 2) {
        fg = bg;
        bg = self->theme->cursor;
    }

    const uint32_t pf = pack(fg), pb = pack(bg);

    if (c.cp == ' ' || c.cp == 0) {
        fill_rect(x0, y0, self->fw, self->fh, bg);
    } else {
        const uint8_t *alpha = glyph_shape(c.cp, self->fw, self->fh);
        if (alpha != NULL) {
            /* An anti-aliased shape: blend through its mask. Pure 0 and 255
             * are the common case and skip the arithmetic. */
            for (int y = 0; y < self->fh; y++) {
                volatile uint32_t *line = self->fb + (uint64_t)(y0 + y) * self->fb_stride + (uint64_t)x0;
                const uint8_t     *a    = alpha + y * self->fw;
                for (int x = 0; x < self->fw; x++) {
                    line[x] = a[x] == 0 ? pb : a[x] == 255 ? pf : pack(color_blend(fg, bg, a[x]));
                }
            }
        } else {
            const uint16_t *glyph = font_glyph(self->font, c.cp);
            if (glyph == NULL) {
                glyph = font_glyph(self->font, 0xFFFD);
            }
            /* Not in the font at all: a hollow box, so the gap is visible
             * instead of silently blank. Its rows, as glyph rows would be. */
            uint32_t box_edge = 0, box_side = 0;
            if (glyph == NULL) {
                for (int x = 1; x <= self->fw - 2; x++) {
                    box_edge |= 0x8000u >> x;
                }
                box_side = (0x8000u >> 1) | (0x8000u >> (self->fw - 2));
            }
            for (int y = 0; y < self->fh; y++) {
                uint32_t bits;
                if (glyph != NULL) {
                    bits = glyph[y];
                } else if (y == self->fh / 5 || y == self->fh - self->fh / 5) {
                    bits = box_edge;
                } else {
                    bits = (y > self->fh / 5 && y < self->fh - self->fh / 5) ? box_side : 0;
                }
                /* Bold: smear one pixel right. Italic: shift the upper rows
                 * right, up to a quarter of the width at the top. */
                if (c.attr & A_BOLD) {
                    bits |= bits >> 1;
                }
                if (c.attr & A_ITALIC) {
                    bits >>= (unsigned)((self->fh - 1 - y) * (self->fw / 4) / self->fh);
                }
                volatile uint64_t *line = (volatile uint64_t *)(void *)(self->fb + (uint64_t)(y0 + y) * self->fb_stride + (uint64_t)x0);
                for (int x = 0; x < self->fw; x += 2) {
                    const uint64_t a = (bits & (0x8000u >> x)) ? pf : pb;
                    const uint64_t b = (bits & (0x4000u >> x)) ? pf : pb;
                    line[x / 2] = a | (b << 32);
                }
            }
        }
    }

    const int thick = self->fw >= 12 ? 2 : 1;
    if (c.attr & A_UNDERLINE) {
        fill_rect(x0, y0 + self->font->ascent + thick, self->fw, thick, fg);
    }
    if (c.attr & A_STRIKE) {
        fill_rect(x0, y0 + self->font->ascent * 6 / 10, self->fw, thick, fg);
    }
    if (cursor && self->cursor_style >= 5) {
        fill_rect(x0, y0, thick, self->fh, self->theme->cursor);              /* beam */
    } else if (cursor && self->cursor_style >= 3) {
        fill_rect(x0, y0 + self->fh - 2 * thick, self->fw, 2 * thick, self->theme->cursor); /* underline */
    }
}

/* -- what is visible -------------------------------------------------------- */

/* The line shown at text row r, taking the scrollback view into account. */
static cell_t *visible_line(int r)
{
    if (T->view_offset == 0 || T->on_alt) {
        return T->screen[r];
    }
    const int line = T->sb_count - T->view_offset + r;
    if (line < T->sb_count) {
        return T->sb[(T->sb_head + line) % SCROLLBACK_LINES];
    }
    return T->screen[line - T->sb_count];
}

/* Composes the row as it should appear - the line, plus the cursor, plus the
 * scrollback badge - into `out`. */
static void compose_row(int r, cell_t *out)
{
    term_t *const self = T;
    const cell_t *src = visible_line(r);
    for (int c = 0; c < self->cols; c++) {
        out[c] = src[c];
    }

    if (r == self->cy && self->view_offset == 0 && self->cursor_visible && (self->blink_on || !self->cursor_blinks)) {
        out[self->cx].attr |= A_CURSOR;
    }

    if (self->sel_on && r >= self->sel_r0 && r <= self->sel_r1) {
        const int from = r == self->sel_r0 ? self->sel_c0 : 0;
        const int to   = r == self->sel_r1 ? self->sel_c1 : self->cols - 1;
        for (int c = from; c <= to && c < self->cols; c++) {
            out[c].attr |= A_SELECT;
        }
    }

    /* While scrolled back, a badge in the top-right corner says where. */
    if (r == 0 && self->view_offset > 0) {
        char badge[32];
        const int n = ksnprintf(badge, sizeof(badge), " \xE2\x86\x91 %d/%d ", self->view_offset, self->sb_count);
        int       c = self->cols - (n - 2); /* the arrow is 3 bytes, one cell */
        for (int i = 0; i < n && c < self->cols; i++) {
            uint32_t cp = (unsigned char)badge[i];
            if (cp == 0xE2) {
                cp = 0x2191;
                i += 2;
            }
            out[c++] = (cell_t){ .cp = cp, .fg = COLOR_DEFAULT_BG, .bg = COLOR_INDEX(ANSI_YELLOW),
                                 .attr = A_BOLD };
        }
    }
}


static inline int cell_eq(const cell_t *a, const cell_t *b)
{
    return a->cp == b->cp && a->fg == b->fg && a->bg == b->bg && a->attr == b->attr;
}

/* Puts back what the pointer covered. */
static void ptr_remove(void)
{
    if (T->drawn_x < 0 || !T->own_pointer) {
        return;
    }
    for (int y = 0; y < PTR_H && T->drawn_y + y < (int)T->fb_height; y++) {
        volatile uint32_t *line = T->fb + (uint64_t)(T->drawn_y + y) * T->fb_stride;
        for (int x = 0; x < PTR_W && T->drawn_x + x < (int)T->fb_width; x++) {
            if (ptr_shape[y][x] != ' ') {
                line[T->drawn_x + x] = T->ptr_under[y * PTR_W + x];
            }
        }
    }
    T->drawn_x = T->drawn_y = -1;
}

/* Keeps what is under the pointer, then draws it: a white arrow with a dark
 * edge, which reads on any theme. */
static void ptr_draw(void)
{
    if (T->ptr_x < 0 || !T->own_pointer) {
        return;
    }
    const uint32_t fill = pack(0xFFFFFF), edge = pack(0x101014);
    for (int y = 0; y < PTR_H && T->ptr_y + y < (int)T->fb_height; y++) {
        volatile uint32_t *line = T->fb + (uint64_t)(T->ptr_y + y) * T->fb_stride;
        for (int x = 0; x < PTR_W && T->ptr_x + x < (int)T->fb_width; x++) {
            const char s = ptr_shape[y][x];
            if (s != ' ') {
                T->ptr_under[y * PTR_W + x] = line[T->ptr_x + x];
                line[T->ptr_x + x]          = s == '.' ? fill : edge;
            }
        }
    }
    T->drawn_x   = T->ptr_x;
    T->drawn_y   = T->ptr_y;
    T->ptr_moved = 0;
}

/* While POC 1's test pattern is on screen, nothing is drawn: changes are
 * still recorded, and term_redraw() shows them all at once. */

static int apply_request(void);

static void flush(void)
{
    static cell_t row[TERM_MAX_COLS];

    if (apply_request() || T->suspended) {
        return; /* a switch of target repaints everything itself */
    }
    ptr_remove();

    if (T->cy != T->drawn_cursor_row) {
        if (T->drawn_cursor_row >= 0 && T->drawn_cursor_row < T->rows) {
            mark_dirty(T->drawn_cursor_row);
        }
        mark_dirty(T->cy);
    }

    for (int r = 0; r <= T->rows; r++) {
        if (!(T->dirty[r / 64] & (1ULL << (r % 64)))) {
            continue;
        }
        int y0;
        if (r < T->rows) {
            compose_row(r, row);
            y0 = T->pad_y + r * T->fh;
        } else {
            for (int c = 0; c < T->cols; c++) {
                row[c] = T->status_row[c];
            }
            y0 = T->status_y;
        }
        for (int c = 0; c < T->cols; c++) {
            if (!cell_eq(&row[c], &T->shown[r][c])) {
                draw_cell(T->pad_x + c * T->fw, y0, row[c]);
                T->shown[r][c] = row[c];
            }
        }
        if (r == T->rows) {
            /* The bar runs to the screen's edges: its padding takes the
             * colour of the cell beside it, so segments look continuous. */
            fill_rect(0, T->status_y, T->pad_x, T->fh, theme_resolve(T->theme, row[0].bg));
            fill_rect(T->pad_x + T->cols * T->fw, T->status_y, (int)T->fb_width - T->pad_x - T->cols * T->fw, T->fh,
                      theme_resolve(T->theme, row[T->cols - 1].bg));
        }
    }
    memset(T->dirty, 0, sizeof(T->dirty));
    T->pending = 0;
    T->drawn_cursor_row = T->cy;

    ptr_draw();
    report_damage();
}

/* -- scrolling ------------------------------------------------------------- */

static void scroll_up(void)
{
    cell_t *top = T->screen[0];
    for (int r = 0; r < T->rows - 1; r++) {
        T->screen[r] = T->screen[r + 1];
    }

    cell_t *fresh;
    if (T->on_alt) {
        fresh = top; /* the alternate screen keeps no history */
    } else if (T->sb_count < SCROLLBACK_LINES) {
        T->sb[(T->sb_head + T->sb_count) % SCROLLBACK_LINES] = top;
        T->sb_count++;
        fresh = alloc_row();
    } else {
        /* Full: the oldest line's page becomes the new bottom row. */
        fresh = T->sb[T->sb_head];
        T->sb[T->sb_head] = top;
        T->sb_head = (T->sb_head + 1) % SCROLLBACK_LINES;
    }
    clear_cells(fresh, 0, TERM_MAX_COLS);
    T->screen[T->rows - 1] = fresh;

    mark_all_dirty();
}

static void scroll_down(void)
{
    cell_t *bottom = T->screen[T->rows - 1];
    for (int r = T->rows - 1; r > 0; r--) {
        T->screen[r] = T->screen[r - 1];
    }
    clear_cells(bottom, 0, TERM_MAX_COLS);
    T->screen[0] = bottom;
    mark_all_dirty();
}

static void linefeed(void)
{
    T->wrap_pending = 0;
    if (T->cy == T->rows - 1) {
        scroll_up();
    } else {
        T->cy++;
    }
}

/* -- writing --------------------------------------------------------------- */

static void put_cp(uint32_t cp)
{
    if (T->wrap_pending) {
        T->cx = 0;
        linefeed();
    }
    T->screen[T->cy][T->cx] = (cell_t){ .cp = cp, .fg = T->cur_fg, .bg = T->cur_bg, .attr = T->cur_attr };
    mark_dirty(T->cy);
    if (T->cx == T->cols - 1) {
        T->wrap_pending = 1;
    } else {
        T->cx++;
    }
}

static void clamp_cursor(void)
{
    if (T->cx < 0) T->cx = 0;
    if (T->cx >= T->cols) T->cx = T->cols - 1;
    if (T->cy < 0) T->cy = 0;
    if (T->cy >= T->rows) T->cy = T->rows - 1;
    T->wrap_pending = 0;
}

static void erase_display(int mode)
{
    if (mode == 0) {
        clear_cells(T->screen[T->cy], T->cx, T->cols);
        for (int r = T->cy + 1; r < T->rows; r++) {
            clear_cells(T->screen[r], 0, T->cols);
        }
    } else if (mode == 1) {
        for (int r = 0; r < T->cy; r++) {
            clear_cells(T->screen[r], 0, T->cols);
        }
        clear_cells(T->screen[T->cy], 0, T->cx + 1);
    } else {
        for (int r = 0; r < T->rows; r++) {
            clear_cells(T->screen[r], 0, T->cols);
        }
        if (mode == 3 && !T->on_alt) {
            /* Forget the scrollback too, and give its pages back. */
            for (int i = 0; i < T->sb_count; i++) {
                pmm_free_page((uint64_t)(uintptr_t)T->sb[(T->sb_head + i) % SCROLLBACK_LINES]);
            }
            T->sb_head = T->sb_count = T->view_offset = 0;
        }
    }
    mark_all_dirty();
}

static void reset_rendition(void)
{
    T->cur_fg   = COLOR_DEFAULT_FG;
    T->cur_bg   = COLOR_DEFAULT_BG;
    T->cur_attr = 0;
}

/* SGR: Select Graphic Rendition. 38 and 48 take sub-parameters - 5;n for the
 * 256-colour palette, 2;r;g;b for truecolor - so the index advances by more
 * than one for those. */
static void sgr(void)
{
    if (T->nparams == 0) {
        reset_rendition();
        return;
    }
    for (int i = 0; i < T->nparams; i++) {
        const int p = T->params[i];
        switch (p) {
        case 0:  reset_rendition(); break;
        case 1:  T->cur_attr |= A_BOLD; break;
        case 2:  T->cur_attr |= A_DIM; break;
        case 3:  T->cur_attr |= A_ITALIC; break;
        case 4:  case 21: T->cur_attr |= A_UNDERLINE; break;
        case 7:  T->cur_attr |= A_INVERSE; break;
        case 9:  T->cur_attr |= A_STRIKE; break;
        case 22: T->cur_attr &= (uint16_t)~(A_BOLD | A_DIM); break;
        case 23: T->cur_attr &= (uint16_t)~A_ITALIC; break;
        case 24: T->cur_attr &= (uint16_t)~A_UNDERLINE; break;
        case 27: T->cur_attr &= (uint16_t)~A_INVERSE; break;
        case 29: T->cur_attr &= (uint16_t)~A_STRIKE; break;
        case 39: T->cur_fg = COLOR_DEFAULT_FG; break;
        case 49: T->cur_bg = COLOR_DEFAULT_BG; break;
        case 38:
        case 48: {
            uint32_t spec = 0;
            int      ok   = 0;
            if (i + 2 < T->nparams && T->params[i + 1] == 5) {
                spec = COLOR_INDEX(T->params[i + 2]);
                i += 2;
                ok = 1;
            } else if (i + 4 < T->nparams && T->params[i + 1] == 2) {
                spec = COLOR_RGB(T->params[i + 2] & 0xFF, T->params[i + 3] & 0xFF, T->params[i + 4] & 0xFF);
                i += 4;
                ok = 1;
            }
            if (ok) {
                if (p == 38) {
                    T->cur_fg = spec;
                } else {
                    T->cur_bg = spec;
                }
            }
            break;
        }
        default:
            if (p >= 30 && p <= 37) {
                T->cur_fg = COLOR_INDEX(p - 30);
            } else if (p >= 40 && p <= 47) {
                T->cur_bg = COLOR_INDEX(p - 40);
            } else if (p >= 90 && p <= 97) {
                T->cur_fg = COLOR_INDEX(p - 90 + 8);
            } else if (p >= 100 && p <= 107) {
                T->cur_bg = COLOR_INDEX(p - 100 + 8);
            }
            break;
        }
    }
}

static int param(int i, int dflt)
{
    return (i < T->nparams && T->params[i] > 0) ? T->params[i] : dflt;
}

static void save_cursor(void)
{
    T->saved.cx   = T->cx;
    T->saved.cy   = T->cy;
    T->saved.fg   = T->cur_fg;
    T->saved.bg   = T->cur_bg;
    T->saved.attr = T->cur_attr;
}

static void restore_cursor(void)
{
    T->cx       = T->saved.cx;
    T->cy       = T->saved.cy;
    T->cur_fg   = T->saved.fg;
    T->cur_bg   = T->saved.bg;
    T->cur_attr = T->saved.attr;
    clamp_cursor();
}

static void set_alt_screen(int on)
{
    if (on == T->on_alt) {
        return;
    }
    if (on) {
        save_cursor();
        T->screen = T->alt_rows;
        T->on_alt = 1;
        T->view_offset = 0;
        for (int r = 0; r < T->rows; r++) {
            clear_cells(T->screen[r], 0, TERM_MAX_COLS);
        }
        T->cx = T->cy = 0;
    } else {
        T->screen = T->main_rows;
        T->on_alt = 0;
        restore_cursor();
    }
    mark_all_dirty();
}

static void private_mode(int set)
{
    for (int i = 0; i < T->nparams; i++) {
        switch (T->params[i]) {
        case 25:
            T->cursor_visible = set;
            mark_dirty(T->cy);
            break;
        case 47:
        case 1047:
        case 1049:
            set_alt_screen(set);
            break;
        default:
            break; /* autowrap (7) and the rest: always on, or ignored */
        }
    }
}

static void insert_chars(int n)
{
    cell_t *row = T->screen[T->cy];
    for (int c = T->cols - 1; c >= T->cx + n; c--) {
        row[c] = row[c - n];
    }
    clear_cells(row, T->cx, T->cx + n < T->cols ? T->cx + n : T->cols);
    mark_dirty(T->cy);
}

static void delete_chars(int n)
{
    cell_t *row = T->screen[T->cy];
    for (int c = T->cx; c + n < T->cols; c++) {
        row[c] = row[c + n];
    }
    clear_cells(row, T->cols - n > T->cx ? T->cols - n : T->cx, T->cols);
    mark_dirty(T->cy);
}

static void insert_lines(int n)
{
    for (int k = 0; k < n; k++) {
        cell_t *bottom = T->screen[T->rows - 1];
        for (int r = T->rows - 1; r > T->cy; r--) {
            T->screen[r] = T->screen[r - 1];
        }
        clear_cells(bottom, 0, TERM_MAX_COLS);
        T->screen[T->cy] = bottom;
    }
    mark_all_dirty();
}

static void delete_lines(int n)
{
    for (int k = 0; k < n; k++) {
        cell_t *top = T->screen[T->cy];
        for (int r = T->cy; r < T->rows - 1; r++) {
            T->screen[r] = T->screen[r + 1];
        }
        clear_cells(top, 0, TERM_MAX_COLS);
        T->screen[T->rows - 1] = top;
    }
    mark_all_dirty();
}

static void full_reset(void)
{
    set_alt_screen(0);
    reset_rendition();
    T->cursor_visible = 1;
    T->cursor_style   = 6;
    T->cursor_blinks  = 1;
    T->cx = T->cy = 0;
    T->wrap_pending = 0;
    erase_display(2);
}

static void csi_dispatch(char final)
{
    if (T->csi_private == '?') {
        if (final == 'h') {
            private_mode(1);
        } else if (final == 'l') {
            private_mode(0);
        }
        return;
    }
    if (T->csi_private != 0) {
        return; /* '>' sequences: device attributes queries, ignored */
    }
    if (T->csi_intermediate == ' ' && final == 'q') {
        /* DECSCUSR: 0/1 blinking block, 2 block, 3/4 underline, 5/6 beam,
         * odd numbers blinking. */
        const int s = T->nparams ? T->params[0] : 0;
        T->cursor_style  = s == 0 ? 2 : (s + 1) / 2 * 2;
        T->cursor_blinks = s == 0 || (s & 1);
        mark_dirty(T->cy);
        return;
    }

    const int n = param(0, 1);
    switch (final) {
    case 'A': T->cy -= n; clamp_cursor(); break;
    case 'B': T->cy += n; clamp_cursor(); break;
    case 'C': T->cx += n; clamp_cursor(); break;
    case 'D': T->cx -= n; clamp_cursor(); break;
    case 'E': T->cy += n; T->cx = 0; clamp_cursor(); break;
    case 'F': T->cy -= n; T->cx = 0; clamp_cursor(); break;
    case 'G': case '`': T->cx = n - 1; clamp_cursor(); break;
    case 'd': T->cy = n - 1; clamp_cursor(); break;
    case 'H': case 'f': T->cy = param(0, 1) - 1; T->cx = param(1, 1) - 1; clamp_cursor(); break;
    case 'J': erase_display(T->nparams ? T->params[0] : 0); break;
    case 'K': {
        const int mode = T->nparams ? T->params[0] : 0;
        if (mode == 0) {
            clear_cells(T->screen[T->cy], T->cx, T->cols);
        } else if (mode == 1) {
            clear_cells(T->screen[T->cy], 0, T->cx + 1);
        } else {
            clear_cells(T->screen[T->cy], 0, T->cols);
        }
        mark_dirty(T->cy);
        break;
    }
    case 'X': clear_cells(T->screen[T->cy], T->cx, T->cx + n < T->cols ? T->cx + n : T->cols); mark_dirty(T->cy); break;
    case '@': insert_chars(n < T->cols - T->cx ? n : T->cols - T->cx); break;
    case 'P': delete_chars(n < T->cols - T->cx ? n : T->cols - T->cx); break;
    case 'L': insert_lines(n < T->rows - T->cy ? n : T->rows - T->cy); break;
    case 'M': delete_lines(n < T->rows - T->cy ? n : T->rows - T->cy); break;
    case 'S': for (int i = 0; i < n && i < T->rows; i++) { scroll_up(); } break;
    case 'T': for (int i = 0; i < n && i < T->rows; i++) { scroll_down(); } break;
    case 'm': sgr(); break;
    case 's': save_cursor(); break;
    case 'u': restore_cursor(); break;
    default:  break;
    }
}

static void osc_dispatch(void)
{
    /* OSC 0 and 2 set the window title: "0;title". Everything else - OSC 133
     * shell-integration marks among them - is accepted and ignored, which is
     * what lets the shell send them for the serial side's benefit. */
    T->osc_buf[T->osc_len] = '\0';
    if ((T->osc_buf[0] == '0' || T->osc_buf[0] == '2') && T->osc_buf[1] == ';') {
        int i = 0;
        for (; T->osc_buf[2 + i] != '\0' && i < (int)sizeof(T->title) - 1; i++) {
            T->title[i] = T->osc_buf[2 + i];
        }
        T->title[i] = '\0';
    }
}

static void put_byte(unsigned char ch)
{
    switch (T->state) {
    case ST_ESC:
        T->state = ST_GROUND;
        switch (ch) {
        case '[':
            T->state       = ST_CSI;
            T->nparams     = 0;
            T->csi_private = 0;
            T->csi_intermediate = 0;
            for (int i = 0; i < MAX_PARAMS; i++) {
                T->params[i] = 0;
            }
            break;
        case ']':
            T->state   = ST_OSC;
            T->osc_len = 0;
            break;
        case '(': case ')': case '*': case '+':
            T->state = ST_SKIP1;
            break;
        case '7': save_cursor(); break;
        case '8': restore_cursor(); break;
        case 'D': linefeed(); break;
        case 'E': T->cx = 0; linefeed(); break;
        case 'M':
            T->wrap_pending = 0;
            if (T->cy == 0) {
                scroll_down();
            } else {
                T->cy--;
            }
            break;
        case 'c': full_reset(); break;
        default:  break;
        }
        return;

    case ST_SKIP1:
        T->state = ST_GROUND;
        return;

    case ST_CSI:
        if (ch >= '0' && ch <= '9') {
            if (T->nparams == 0) {
                T->nparams = 1;
            }
            T->params[T->nparams - 1] = T->params[T->nparams - 1] * 10 + (ch - '0');
        } else if (ch == ';' || ch == ':') {
            if (T->nparams == 0) {
                T->nparams = 1;
            }
            if (T->nparams < MAX_PARAMS) {
                T->nparams++;
            }
        } else if (ch == '?' || ch == '>' || ch == '<' || ch == '=') {
            T->csi_private = (char)ch;
        } else if (ch >= 0x20 && ch <= 0x2F) {
            T->csi_intermediate = (char)ch;
        } else if (ch >= 0x40 && ch <= 0x7E) {
            T->state = ST_GROUND;
            csi_dispatch((char)ch);
        } else if (ch == 0x1B) {
            T->state = ST_ESC; /* aborted sequence */
        }
        return;

    case ST_OSC:
        if (ch == 0x07) {
            T->state = ST_GROUND;
            osc_dispatch();
        } else if (ch == 0x1B) {
            /* ESC \ (ST) ends it; treat the ESC as the end and swallow the
             * backslash, if it comes, in the ESC state. */
            T->state = ST_ESC;
            osc_dispatch();
        } else if (T->osc_len < (int)sizeof(T->osc_buf) - 1) {
            T->osc_buf[T->osc_len++] = (char)ch;
        }
        return;

    default:
        break;
    }

    /* Ground state: UTF-8 first. */
    if (T->utf8_need > 0) {
        if ((ch & 0xC0) == 0x80) {
            T->utf8_cp = (T->utf8_cp << 6) | (ch & 0x3F);
            if (--T->utf8_need == 0) {
                put_cp(T->utf8_cp);
            }
            return;
        }
        /* A broken sequence: show the replacement, then handle this byte. */
        T->utf8_need = 0;
        put_cp(0xFFFD);
    }
    if (ch >= 0xC0 && ch < 0xF8) {
        T->utf8_need = ch >= 0xF0 ? 3 : ch >= 0xE0 ? 2 : 1;
        T->utf8_cp   = ch & (0x3F >> T->utf8_need);
        return;
    }
    if (ch >= 0x80) {
        put_cp(0xFFFD);
        return;
    }

    switch (ch) {
    case 0x1B: T->state = ST_ESC; break;
    /* \n is newline, carriage return included - the translation a tty
     * layer would make (ONLCR), done here because there is no tty layer.
     * serial_putc() makes the same one on the wire. */
    case '\n': T->cx = 0; linefeed(); break;
    case '\r': T->cx = 0; T->wrap_pending = 0; break;
    case '\b':
        T->wrap_pending = 0;
        if (T->cx > 0) {
            T->cx--;
        }
        break;
    case '\t': {
        const int next = (T->cx / 8 + 1) * 8;
        T->cx = next < T->cols ? next : T->cols - 1;
        T->wrap_pending = 0;
        break;
    }
    case 0x07: break; /* bell: no speaker driver yet */
    default:
        if (ch >= 0x20 && ch != 0x7F) {
            put_cp(ch);
        }
        break;
    }
}

/* -- the public interface ---------------------------------------------------- */

/* Drawing is rate-limited to one flush per frame. A command printing fifty
 * lines would otherwise scroll - and redraw the whole screen - fifty times;
 * now it redraws a few times, and the last state is drawn by term_flush(),
 * which the shell calls whenever it is about to wait. */
#define FRAME_NS 16000000ULL



static void maybe_flush(void)
{
    const uint64_t now = timer_now_ns();
    if (now - T->last_flush_ns >= FRAME_NS) {
        flush();
        T->last_flush_ns = now;
        T->pending       = 0;
    } else {
        T->pending = 1;
    }
}

void term_flush(void)
{
    if (apply_request()) {
        return;
    }
    if (T->pending || T->ptr_moved) {
        flush();
        T->last_flush_ns = timer_now_ns();
        T->pending       = 0;
    }
}

/* Output capture for the shell's pipes: while a capture is open, writes land
 * in its buffer instead of on the screen or the serial line. Captures nest -
 * watch captures its command, which may be a pipe capturing its stages - and
 * only the innermost one receives. */

void term_capture_begin(char *buf, size_t cap)
{
    if (T->capture_depth == CAPTURE_DEPTH) {
        term_fatal("capture nested too deep");
    }
    T->captures[T->capture_depth++] = (capture_t){ .buf = buf, .cap = cap };
}

int term_capturing(void)
{
    return T->capture_depth > 0;
}

size_t term_capture_end(int *truncated)
{
    if (T->capture_depth == 0) {
        return 0;
    }
    T->capture_depth--;
    if (truncated != NULL) {
        *truncated = T->captures[T->capture_depth].full;
    }
    return T->captures[T->capture_depth].len;
}

static void write_bytes(const char *s, size_t n, int mirror)
{
    if (T->capture_depth > 0) {
        capture_t   *c    = &T->captures[T->capture_depth - 1];
        const size_t         room = c->cap - c->len;
        const size_t         take = n < room ? n : room;
        memcpy(c->buf + c->len, s, take);
        c->len += take;
        c->full |= take < n;
        return;
    }

    /* Output always brings the view back to the live screen, the way every
     * terminal behaves: you see what is happening now. And it ends a
     * selection, whose cells it may be about to move. */
    if (T->view_offset != 0) {
        T->view_offset = 0;
        mark_all_dirty();
    }
    if (T->sel_on) {
        T->sel_on = 0;
        mark_all_dirty();
    }

    /* The serial copy goes out in runs, between the moments the alternate
     * screen is entered or left: a full-screen program redraws far more than
     * a serial line can carry, so while one runs only the switch itself is
     * mirrored, and the serial side sees a pause instead of a flood. */
    size_t run = 0;
    for (size_t i = 0; i < n; i++) {
        const int was_alt = T->on_alt;
        put_byte((unsigned char)s[i]);
        if (T->on_alt != was_alt || i + 1 == n) {
            if (mirror && !was_alt) {
                serial_write(s + run, i + 1 - run);
            } else if (mirror && was_alt && !T->on_alt) {
                serial_write("\x1b[?1049l", 8);
            }
            run = i + 1;
        }
    }
    maybe_flush();
}

void term_write(const char *s, size_t n)
{
    write_bytes(s, n, 1);
}

void term_write_local(const char *s, size_t n)
{
    write_bytes(s, n, 0);
}

void term_puts(const char *s)
{
    term_write(s, strlen(s));
}

int term_printf(const char *fmt, ...)
{
    /* Static: one task writes to the terminal, and nothing below here
     * calls term_printf() again. A kilobyte off every deep stack. */
    static char buf[1024];
    va_list ap;

    va_start(ap, fmt);
    const int n = kvsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    term_write(buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1));
    return n;
}

int term_cols(void) { return T->cols; }
int term_rows(void) { return T->rows; }

void term_cursor(int *row, int *col)
{
    *row = T->cy;
    *col = T->cx;
}

/* Renders an SGR-styled UTF-8 string into cells, from column `at`, over the
 * given default colours. Returns the column after the last one written. Only
 * colour and attribute sequences are understood - which is all a status bar
 * needs - and nothing is mirrored to serial. */
static int render_styled(cell_t *dst, int at, int limit, const char *s, uint32_t dfg, uint32_t dbg)
{
    uint32_t fg = dfg, bg = dbg;
    uint16_t attr = 0;

    for (const unsigned char *p = (const unsigned char *)s; *p != '\0' && at < limit;) {
        if (p[0] == 0x1B && p[1] == '[') {
            /* Reuse the main parser's SGR on a private copy of the state. */
            const uint32_t sf = T->cur_fg, sb_ = T->cur_bg;
            const uint16_t sa = T->cur_attr;
            T->cur_fg = fg; T->cur_bg = bg; T->cur_attr = attr;
            T->nparams = 0;
            for (int i = 0; i < MAX_PARAMS; i++) {
                T->params[i] = 0;
            }
            p += 2;
            while ((*p >= '0' && *p <= '9') || *p == ';') {
                if (T->nparams == 0) {
                    T->nparams = 1;
                }
                if (*p == ';') {
                    if (T->nparams < MAX_PARAMS) {
                        T->nparams++;
                    }
                } else {
                    T->params[T->nparams - 1] = T->params[T->nparams - 1] * 10 + (*p - '0');
                }
                p++;
            }
            if (*p == 'm') {
                sgr();
                /* The bar's notion of "default" is its own colours. */
                fg   = T->cur_fg == COLOR_DEFAULT_FG ? dfg : T->cur_fg;
                bg   = T->cur_bg == COLOR_DEFAULT_BG ? dbg : T->cur_bg;
                attr = T->cur_attr;
            }
            if (*p != '\0') {
                p++;
            }
            T->cur_fg = sf; T->cur_bg = sb_; T->cur_attr = sa;
            continue;
        }

        uint32_t cp = *p++;
        if (cp >= 0xC0) {
            const int extra = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : 1;
            cp &= 0x3F >> extra;
            for (int k = 0; k < extra && (*p & 0xC0) == 0x80; k++) {
                cp = (cp << 6) | (*p++ & 0x3F);
            }
        }
        dst[at++] = (cell_t){ .cp = cp, .fg = fg, .bg = bg, .attr = attr };
    }
    return at;
}

/* How many cells a styled string occupies: code points that are not part of
 * an escape sequence. */
static int styled_width(const char *s)
{
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0';) {
        if (p[0] == 0x1B && p[1] == '[') {
            p += 2;
            while (*p != '\0' && !(*p >= 0x40 && *p <= 0x7E)) {
                p++;
            }
            if (*p != '\0') {
                p++;
            }
            continue;
        }
        if ((*p & 0xC0) != 0x80) {
            n++;
        }
        p++;
    }
    return n;
}

void term_status(const char *left, const char *right)
{
    const cell_t base = { .cp = ' ', .fg = COLOR_BAR_FG, .bg = COLOR_BAR_BG, .attr = 0 };
    for (int c = 0; c < T->cols; c++) {
        T->status_row[c] = base;
    }
    const int end = render_styled(T->status_row, 0, T->cols, left, COLOR_BAR_FG, COLOR_BAR_BG);
    const int rw  = styled_width(right);
    if (rw <= T->cols - end) {
        render_styled(T->status_row, T->cols - rw, T->cols, right, COLOR_BAR_FG, COLOR_BAR_BG);
    }
    mark_dirty(T->rows);
    flush();
}

/* -- layout ---------------------------------------------------------------- */

static void layout(void)
{
    T->fw = T->font->width;
    T->fh = T->font->height;

    T->cols = ((int)T->fb_width - 2 * PAD_X_MIN) / T->fw;
    if (T->cols > TERM_MAX_COLS) {
        T->cols = TERM_MAX_COLS;
    }
    T->rows = ((int)T->fb_height - T->fh - 2 * PAD_Y_MIN) / T->fh;
    if (T->rows > TERM_MAX_ROWS) {
        T->rows = TERM_MAX_ROWS;
    }

    T->pad_x    = ((int)T->fb_width - T->cols * T->fw) / 2;
    T->status_y = (int)T->fb_height - T->fh;
    T->pad_y    = (T->status_y - T->rows * T->fh) / 2;

    for (int r = 0; r < T->rows; r++) {
        if (T->main_rows[r] == NULL) {
            T->main_rows[r] = alloc_row();
        }
        if (T->alt_rows[r] == NULL) {
            T->alt_rows[r] = alloc_row();
        }
    }
    for (int r = 0; r <= T->rows; r++) {
        if (T->shown[r] == NULL) {
            T->shown[r] = alloc_row();
        }
    }
}

/* Paints the whole framebuffer: background, padding, the bar's strip. */
static void repaint(void);

/* POC 1's graded test pattern (research document, section 3.4), drawn over
 * the whole screen until term_redraw() puts the cells back:
 *   - three vertical bars, one per colour channel, each a dark-to-bright
 *     ramp. A swapped RGB/BGR order shows up as red and blue trading places,
 *     and banding is visible too.
 *   - a one pixel white frame around the screen. If stride were confused
 *     with width, the frame would run diagonally instead of square.
 * A single filled rectangle would have caught neither mistake. pack() does
 * the byte order; the rows are found by stride, never by width. */
void term_test_pattern(void)
{
    T->suspended = 1;
    T->drawn_x = T->drawn_y = -1; /* the pointer is painted over with the rest */
    const uint32_t width = T->fb_width, height = T->fb_height;
    const uint32_t bar   = width / 3;
    const uint32_t white = pack(0xFFFFFF);

    for (uint32_t y = 0; y < height; y++) {
        volatile uint32_t *row = T->fb + (uint64_t)y * T->fb_stride;
        for (uint32_t x = 0; x < width; x++) {
            /* Which third, and how far into it; the last bar absorbs the
             * remainder when the width is not a multiple of three. The floor
             * of 32 keeps each bar's dark end distinguishable from a black
             * screen, which is the failure the pattern must not look like. */
            const uint32_t channel = bar != 0 ? x / bar : 0;
            const uint32_t offset  = bar != 0 ? x % bar : x;
            const uint32_t level   = 32 + offset * 223 / (bar != 0 ? bar : width);
            row[x] = pack(channel == 0 ? level << 16 : channel == 1 ? level << 8 : level);
        }
        if (y == 0 || y == height - 1) {
            for (uint32_t x = 0; x < width; x++) {
                row[x] = white;
            }
        } else {
            row[0]         = white;
            row[width - 1] = white;
        }
    }
    note_damage(0, 0, (int)width, (int)height);
    report_damage();
}

void term_redraw(void)
{
    T->suspended = 0;
    repaint();
}

static void repaint(void)
{
    if (T->suspended) {
        return;
    }
    T->drawn_x = T->drawn_y = -1; /* about to be painted over: nothing to put back */
    fill_rect(0, 0, (int)T->fb_width, T->status_y, T->theme->bg);
    fill_rect(0, T->status_y, (int)T->fb_width, T->fh, T->theme->bar_bg);
    invalidate_shown();
    flush();
}

int term_set_font(const char *name)
{
    const font_t *f = font_by_name(name);
    if (f == NULL) {
        return 0;
    }
    T->font = f;
    set_alt_screen(0);
    erase_display(3);
    layout();
    for (int r = 0; r < T->rows; r++) {
        clear_cells(T->main_rows[r], 0, TERM_MAX_COLS);
    }
    for (int c = 0; c < TERM_MAX_COLS; c++) {
        T->status_row[c] = (cell_t){ .cp = ' ', .fg = COLOR_BAR_FG, .bg = COLOR_BAR_BG, .attr = 0 };
    }
    T->cx = T->cy = 0;
    T->wrap_pending = 0;
    repaint();
    return 1;
}

const char *term_font_name(void)
{
    return T->font->name;
}

void term_cell_size(int *w, int *h)
{
    *w = T->fw;
    *h = T->fh;
}

void term_screen_size(int *w, int *h)
{
    *w = (int)T->fb_width;
    *h = (int)T->fb_height;
}

void term_display_size(int *w, int *h)
{
    *w = (int)screen_width;
    *h = (int)screen_height;
}

/* -- where it draws ---------------------------------------------------------------- */

void term_set_damage(void (*damage)(void *ctx, int x, int y, int w, int h), void *ctx)
{
    T->damage_fn  = damage;
    T->damage_ctx = ctx;
}

/* -- instances ------------------------------------------------------------------------ */

term_t *term_primary(void)
{
    return &term0;
}

term_t *term_current(void)
{
    return T;
}

void term_bind(term_t *t)
{
    sched_tls[SCHED_TLS_TERM] = t;
}

/* Runs f(args) as if t were the calling task's terminal, for the _of
 * functions: the slot is this task's own, so nothing else sees the swap. */
#define AS(t, call)                                \
    do {                                           \
        void *was_                = sched_tls[SCHED_TLS_TERM]; \
        sched_tls[SCHED_TLS_TERM] = (t);           \
        call;                                      \
        sched_tls[SCHED_TLS_TERM] = was_;          \
    } while (0)

term_t *term_create(void)
{
    term_t *t = kzalloc(sizeof(term_t));
    if (t == NULL) {
        return NULL;
    }
    term_defaults(t);
    t->theme      = term0.theme;
    t->font       = term0.font;
    t->fw         = t->font->width; /* the cell, before any layout */
    t->fh         = t->font->height;
    t->status_row = alloc_row();
    for (int c = 0; c < TERM_MAX_COLS && t->status_row != NULL; c++) {
        t->status_row[c] = (cell_t){ .cp = ' ', .fg = COLOR_BAR_FG, .bg = COLOR_BAR_BG, .attr = 0 };
    }
    /* Drawing nowhere until it is given a target: a 1x1 grid in a dummy. */
    static uint32_t nowhere[4];
    t->fb        = nowhere;
    t->fb_stride = 1;
    t->fb_width  = 1;
    t->fb_height = 1;
    t->fb_format = NYRF_PIXEL_BGRX;
    t->own_pointer = 0;
    t->suspended   = 1;
    return t;
}

static void free_row(cell_t *row)
{
    if (row != NULL) {
        pmm_free_page(virt_to_phys(row));
    }
}

void term_destroy(term_t *t)
{
    if (t == NULL || t == &term0) {
        return;
    }
    for (int r = 0; r < TERM_MAX_ROWS; r++) {
        free_row(t->main_rows[r]);
        free_row(t->alt_rows[r]);
    }
    for (int r = 0; r <= TERM_MAX_ROWS; r++) {
        free_row(t->shown[r]);
    }
    for (int i = 0; i < SCROLLBACK_LINES; i++) {
        free_row(t->sb[i]);
    }
    free_row(t->status_row);
    kfree(t);
}

void term_set_target_of(term_t *t, uint32_t *px, int w, int h, int stride)
{
    AS(t, (t->suspended = 0, term_set_target(px, w, h, stride)));
}

void term_request_target_of(term_t *t, uint32_t *px, int w, int h, int stride)
{
    AS(t, term_request_target(px, w, h, stride));
}

void term_request_theme_of(term_t *t, const char *name)
{
    AS(t, term_request_theme(name));
}

void term_request_font_of(term_t *t, const char *name)
{
    AS(t, term_request_font(name));
}

void term_set_damage_of(term_t *t, void (*damage)(void *ctx, int x, int y, int w, int h), void *ctx)
{
    t->damage_fn  = damage;
    t->damage_ctx = ctx;
}

const theme_t *term_theme_of(const term_t *t)
{
    return t->theme;
}

const char *term_title_of(const term_t *t)
{
    return t->title;
}

int term_on_framebuffer(void)
{
    return T->own_pointer;
}

void term_set_target(uint32_t *px, int w, int h, int stride)
{
    if (px == NULL) {
        T->fb        = screen_fb;
        T->fb_stride = screen_stride;
        T->fb_width  = screen_width;
        T->fb_height = screen_height;
        T->fb_format = screen_format;
    } else {
        T->fb        = px;
        T->fb_stride = (uint32_t)stride;
        T->fb_width  = (uint32_t)w;
        T->fb_height = (uint32_t)h;
        T->fb_format = NYRF_PIXEL_BGRX; /* 0x00RRGGBB, as a desktop surface is */
    }
    T->own_pointer = px == NULL;
    T->drawn_x = T->drawn_y = -1;

    /* The new grid, keeping the screen: if the cursor would fall below the
     * last row, the top lines scroll into the scrollback first. */
    const int old_rows = T->rows;
    int       new_rows = ((int)T->fb_height - T->fh - 2 * PAD_Y_MIN) / T->fh;
    new_rows           = new_rows < 1 ? 1 : new_rows > TERM_MAX_ROWS ? TERM_MAX_ROWS : new_rows;
    if (!T->on_alt) {
        while (T->cy >= new_rows) {
            scroll_up();
            T->cy--;
        }
    }
    layout();
    T->rows = T->rows < 1 ? 1 : T->rows;
    T->cols = T->cols < 1 ? 1 : T->cols;
    for (int r = old_rows; r < T->rows; r++) {
        clear_cells(T->main_rows[r], 0, TERM_MAX_COLS);
        clear_cells(T->alt_rows[r], 0, TERM_MAX_COLS);
    }
    T->cy           = T->cy >= T->rows ? T->rows - 1 : T->cy;
    T->cx           = T->cx >= T->cols ? T->cols - 1 : T->cx;
    T->wrap_pending = 0;
    T->sel_on       = 0;
    T->view_offset  = T->view_offset > T->sb_count ? T->sb_count : T->view_offset;
    repaint();
}

/* A switch asked for by another task, made here in the terminal's own. */

void term_request_target(uint32_t *px, int w, int h, int stride)
{
    sched_preempt_disable();
    T->req_px      = px;
    T->req_w       = w;
    T->req_h       = h;
    T->req_stride  = stride;
    T->req_pending = 1;
    sched_preempt_enable();
}

/* A theme or a font, chosen by another task (Settings), likewise. */

void term_request_theme(const char *name)
{
    const theme_t *t = theme_by_name(name);
    if (t != NULL) {
        T->req_theme = t;
    }
}

void term_request_font(const char *name)
{
    const font_t *f = font_by_name(name);
    if (f != NULL) {
        T->req_font = f->name;
    }
}

static int apply_request(void)
{
    int done = 0;
    if (T->req_theme != NULL) {
        const theme_t *t = T->req_theme;
        T->req_theme        = NULL;
        if (t != T->theme) {
            T->theme = t;
            repaint();
            done = 1;
        }
    }
    if (T->req_font != NULL) {
        const char *f = T->req_font;
        T->req_font      = NULL;
        if (strcmp(f, T->font->name) != 0) {
            term_set_font(f);
            done = 1;
        }
    }
    if (!T->req_pending) {
        return done;
    }
    sched_preempt_disable();
    uint32_t *px = T->req_px;
    const int w = T->req_w, h = T->req_h, stride = T->req_stride;
    T->req_pending = 0;
    sched_preempt_enable();
    if (px == (uint32_t *)T->fb && (uint32_t)w == T->fb_width && (uint32_t)h == T->fb_height) {
        return 0; /* already there */
    }
    term_set_target(px, w, h, stride);
    return 1;
}

int term_set_theme(const char *name)
{
    const theme_t *t = theme_by_name(name);
    if (t == NULL) {
        return 0;
    }
    T->theme = t;
    repaint();
    return 1;
}

const theme_t *term_theme(void)
{
    return T->theme;
}

void term_scroll_view(int lines)
{
    if (T->on_alt) {
        return;
    }
    int v = T->view_offset + lines;
    if (v < 0) {
        v = 0;
    }
    if (v > T->sb_count) {
        v = T->sb_count;
    }
    if (v != T->view_offset) {
        T->view_offset = v;
        T->sel_on      = 0;
        mark_all_dirty();
        flush();
    }
}

/* -- the mouse ------------------------------------------------------------------------- */

void term_pointer(int x, int y)
{
    if (x != T->ptr_x || y != T->ptr_y) {
        T->ptr_x     = x;
        T->ptr_y     = y;
        T->ptr_moved = 1;
    }
}

int term_cell_at(int x, int y, int *row, int *col)
{
    const int c = (x - T->pad_x) >= 0 ? (x - T->pad_x) / T->fw : -1;
    const int r = (y - T->pad_y) >= 0 ? (y - T->pad_y) / T->fh : -1;
    *col = c < 0 ? 0 : c >= T->cols ? T->cols - 1 : c;
    *row = r < 0 ? 0 : r >= T->rows ? T->rows - 1 : r;
    return c >= 0 && c < T->cols && r >= 0 && r < T->rows;
}

int term_alt_screen(void)
{
    return T->on_alt;
}

void term_select(int r0, int c0, int r1, int c1)
{
    if (r1 < r0 || (r1 == r0 && c1 < c0)) {
        int t = r0;
        r0    = r1;
        r1    = t;
        t     = c0;
        c0    = c1;
        c1    = t;
    }
    T->sel_on = 1;
    T->sel_r0 = r0;
    T->sel_c0 = c0;
    T->sel_r1 = r1;
    T->sel_c1 = c1;
    mark_all_dirty();
    T->pending = 1;
}

void term_select_clear(void)
{
    if (T->sel_on) {
        T->sel_on  = 0;
        mark_all_dirty();
        T->pending = 1;
    }
}

int term_selecting(void)
{
    return T->sel_on;
}

void term_word_at(int row, int col, int *from, int *to)
{
    const cell_t *line = visible_line(row);
    int           a = col, b = col;
    if (line[col].cp != ' ' && line[col].cp != 0) {
        while (a > 0 && line[a - 1].cp != ' ' && line[a - 1].cp != 0) {
            a--;
        }
        while (b + 1 < T->cols && line[b + 1].cp != ' ' && line[b + 1].cp != 0) {
            b++;
        }
    }
    *from = a;
    *to   = b;
}

size_t term_select_text(char *buf, size_t cap)
{
    size_t n = 0;
    if (!T->sel_on || cap == 0) {
        return 0;
    }
    for (int r = T->sel_r0; r <= T->sel_r1; r++) {
        const cell_t *line = visible_line(r);
        const int     from = r == T->sel_r0 ? T->sel_c0 : 0;
        int           to   = r == T->sel_r1 ? T->sel_c1 : T->cols - 1;
        while (to >= from && (line[to].cp == ' ' || line[to].cp == 0)) {
            to--; /* trailing blanks are the screen's, not the text's */
        }
        for (int c = from; c <= to; c++) {
            uint32_t cp = line[c].cp == 0 ? ' ' : line[c].cp;
            char     enc[4];
            size_t   k;
            if (cp < 0x80) {
                enc[0] = (char)cp;
                k      = 1;
            } else if (cp < 0x800) {
                enc[0] = (char)(0xC0 | (cp >> 6));
                enc[1] = (char)(0x80 | (cp & 0x3F));
                k      = 2;
            } else {
                enc[0] = (char)(0xE0 | (cp >> 12));
                enc[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
                enc[2] = (char)(0x80 | (cp & 0x3F));
                k      = 3;
            }
            if (n + k + 1 > cap) {
                buf[n] = '\0';
                return n;
            }
            memcpy(buf + n, enc, k);
            n += k;
        }
        if (r < T->sel_r1 && n + 2 <= cap) {
            buf[n++] = '\n';
        }
    }
    buf[n] = '\0';
    return n;
}

void term_scroll_reset(void)
{
    term_scroll_view(-T->view_offset);
}

int term_scroll_offset(void)
{
    return T->view_offset;
}

int term_scrollback_lines(void)
{
    return T->sb_count;
}

void term_blink(void)
{
    T->blink_on = !T->blink_on;
    if (T->cursor_visible && T->cursor_blinks) {
        mark_dirty(T->cy);
        flush();
    }
}

void term_cursor_wake(void)
{
    if (!T->blink_on) {
        T->blink_on = 1;
        mark_dirty(T->cy);
        flush();
    }
}

const char *term_title(void)
{
    return T->title;
}

void term_init(const boot_info_t *bi)
{
    /* The primary terminal, and this task - kernel_main, whose tasks the
     * shell and the desktop will be - writing to it. */
    term_defaults(&term0);
    term_bind(&term0);

    /* vmm_init() put the framebuffer in the direct map, like RAM. */
    T->fb        = (volatile uint32_t *)phys_to_virt(bi->fb_base);
    T->fb_stride = bi->stride;
    T->fb_width  = bi->width;
    T->fb_height = bi->height;
    T->fb_format = bi->pixel_format;
    screen_fb     = T->fb;
    screen_stride = T->fb_stride;
    screen_width  = T->fb_width;
    screen_height = T->fb_height;
    screen_format = T->fb_format;

    T->theme      = theme_list[0];
    T->status_row = alloc_row();
    T->font       = bi->width >= 1024 ? &font_12_24 : &font_8_16;

    term_set_font(T->font->name);

    serial_printf("[term]  %ux%u cells of %s, theme %s, %u-line scrollback, framebuffer %x\n",
                  (uint64_t)T->cols, (uint64_t)T->rows, T->font->name, T->theme->name,
                  (uint64_t)SCROLLBACK_LINES, bi->fb_base);
}
