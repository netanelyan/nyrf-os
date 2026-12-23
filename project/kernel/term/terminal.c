/* The terminal emulator. See include/kernel/terminal.h for what it supports
 * and why it is shaped the way it is. */

#include <kernel/terminal.h>
#include <kernel/timer.h>
#include <kernel/fmt.h>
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

/* -- state ---------------------------------------------------------------- */

static volatile uint32_t *fb;
static uint32_t           fb_stride, fb_width, fb_height, fb_format;

/* The framebuffer itself, while the terminal may be drawing elsewhere (see
 * term_set_target()), and whether it is: only there does it draw its own
 * mouse pointer - a desktop draws its own. */
static volatile uint32_t *screen_fb;
static uint32_t           screen_stride, screen_width, screen_height, screen_format;
static int                own_pointer = 1;

/* What a redraw changed, for the desktop: one rectangle, grown by every
 * cell and fill, handed over at the end of a flush. */
static void (*damage_fn)(int x, int y, int w, int h);
static int damage_x0 = 1 << 30, damage_y0 = 1 << 30, damage_x1, damage_y1;

static inline void note_damage(int x, int y, int w, int h)
{
    damage_x0 = x < damage_x0 ? x : damage_x0;
    damage_y0 = y < damage_y0 ? y : damage_y0;
    damage_x1 = x + w > damage_x1 ? x + w : damage_x1;
    damage_y1 = y + h > damage_y1 ? y + h : damage_y1;
}

static void report_damage(void)
{
    if (damage_fn != NULL && damage_x1 > damage_x0 && damage_y1 > damage_y0) {
        damage_fn(damage_x0, damage_y0, damage_x1 - damage_x0, damage_y1 - damage_y0);
    }
    damage_x0 = damage_y0 = 1 << 30;
    damage_x1 = damage_y1 = 0;
}

static const font_t  *font;
static const theme_t *theme;
static int            fw, fh;          /* cell size in pixels */
static int            cols, rows;      /* the text area */
static int            pad_x, pad_y;    /* where the text area starts */
static int            status_y;        /* the status bar's top pixel row */

static cell_t *main_rows[TERM_MAX_ROWS];
static cell_t *alt_rows[TERM_MAX_ROWS];
static cell_t *shown[TERM_MAX_ROWS + 1];  /* what is on screen; [rows] = bar */
static cell_t *status_row;
static cell_t **screen = main_rows;        /* the active screen */
static int     on_alt;

/* The scrollback: a ring of rows that scrolled off the top of the main
 * screen, oldest at sb_head. */
static cell_t *sb[SCROLLBACK_LINES];
static int     sb_head, sb_count;
static int     view_offset; /* how far back the view is, in lines */

/* Which rows changed since the last flush; bit `rows` is the status bar. */
static uint64_t dirty[(TERM_MAX_ROWS + 1 + 63) / 64];

/* The cursor and the current rendition. */
static int      cx, cy;
static int      wrap_pending;     /* the last column was written; wrap on the next */
static uint32_t cur_fg = COLOR_DEFAULT_FG;
static uint32_t cur_bg = COLOR_DEFAULT_BG;
static uint16_t cur_attr;
static int      cursor_visible = 1;
static int      cursor_style   = 6;  /* DECSCUSR: 2 block, 4 underline, 6 beam */
static int      cursor_blinks  = 1;
static int      blink_on       = 1;
static int      drawn_cursor_row = -1;

static struct {
    int      cx, cy;
    uint32_t fg, bg;
    uint16_t attr;
} saved;

static char title[64] = "nysh";

/* The mouse pointer: drawn over everything, after the cells, and taken off
 * before the next flush draws any. ptr_x/ptr_y is where it should be (-1:
 * hidden), drawn_x/drawn_y where it is, with the pixels it covers kept in
 * ptr_under to put back. */
#define PTR_W 12
#define PTR_H 19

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

static int      ptr_x = -1, ptr_y = -1;
static int      drawn_x = -1, drawn_y = -1;
static int      ptr_moved;
static uint32_t ptr_under[PTR_W * PTR_H];

/* The selection, in on-screen cells, in reading order: (sel_r0, sel_c0) up
 * to and including (sel_r1, sel_c1). */
static int sel_on, sel_r0, sel_c0, sel_r1, sel_c1;

/* -- the escape sequence parser state -------------------------------------- */

#define ST_GROUND 0
#define ST_ESC    1
#define ST_CSI    2
#define ST_OSC    3
#define ST_SKIP1  4 /* ESC ( and friends take one more byte, ignored */

#define MAX_PARAMS 16

static int      state;
static int      params[MAX_PARAMS];
static int      nparams;
static char     csi_private;      /* '?' or '>' */
static char     csi_intermediate; /* ' ' for DECSCUSR */
static char     osc_buf[96];
static int      osc_len;
static uint32_t utf8_cp;
static int      utf8_need;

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
    dirty[row / 64] |= 1ULL << (row % 64);
}

static void mark_all_dirty(void)
{
    for (int r = 0; r <= rows; r++) {
        mark_dirty(r);
    }
}

/* Makes every on-screen cell differ from anything real, so the next flush
 * redraws the lot: after a theme change, say, when the specs are the same
 * but what they resolve to is not. */
static void invalidate_shown(void)
{
    for (int r = 0; r <= rows; r++) {
        memset(shown[r], 0xFF, sizeof(cell_t) * (size_t)cols);
    }
    mark_all_dirty();
}

static cell_t blank_cell(void)
{
    return (cell_t){ .cp = ' ', .fg = cur_fg, .bg = cur_bg, .attr = 0 };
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
    if (fb_format == NYRF_PIXEL_BGRX) {
        return rgb;
    }
    return ((rgb & 0xFF) << 16) | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF);
}

/* Two pixels per store where alignment allows: the cell grid starts on an
 * even column and every font is an even number of pixels wide, so whole
 * cells always can. Half the stores is half the trips to video memory. */
static void fill_rect(int x, int y, int w, int h, uint32_t rgb)
{
    note_damage(x, y, w, h);
    const uint32_t px   = pack(rgb);
    const uint64_t pair = (uint64_t)px | ((uint64_t)px << 32);
    for (int j = 0; j < h; j++) {
        volatile uint32_t *line = fb + (uint64_t)(y + j) * fb_stride + (uint64_t)x;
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
    note_damage(x0, y0, fw, fh);
    uint32_t fg = theme_resolve(theme, c.fg);
    uint32_t bg = theme_resolve(theme, c.bg);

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
        bg = color_blend(theme->cursor, bg, 100);
        fg = color_blend(theme->fg, fg, 170);
    }

    /* A block cursor is the cell drawn in reverse, in the cursor colour. */
    const int cursor = (c.attr & A_CURSOR) != 0;
    if (cursor && cursor_style <= 2) {
        fg = bg;
        bg = theme->cursor;
    }

    const uint32_t pf = pack(fg), pb = pack(bg);

    if (c.cp == ' ' || c.cp == 0) {
        fill_rect(x0, y0, fw, fh, bg);
    } else {
        const uint8_t *alpha = glyph_shape(c.cp, fw, fh);
        if (alpha != NULL) {
            /* An anti-aliased shape: blend through its mask. Pure 0 and 255
             * are the common case and skip the arithmetic. */
            for (int y = 0; y < fh; y++) {
                volatile uint32_t *line = fb + (uint64_t)(y0 + y) * fb_stride + (uint64_t)x0;
                const uint8_t     *a    = alpha + y * fw;
                for (int x = 0; x < fw; x++) {
                    line[x] = a[x] == 0 ? pb : a[x] == 255 ? pf : pack(color_blend(fg, bg, a[x]));
                }
            }
        } else {
            const uint16_t *glyph = font_glyph(font, c.cp);
            if (glyph == NULL) {
                glyph = font_glyph(font, 0xFFFD);
            }
            /* Not in the font at all: a hollow box, so the gap is visible
             * instead of silently blank. Its rows, as glyph rows would be. */
            uint32_t box_edge = 0, box_side = 0;
            if (glyph == NULL) {
                for (int x = 1; x <= fw - 2; x++) {
                    box_edge |= 0x8000u >> x;
                }
                box_side = (0x8000u >> 1) | (0x8000u >> (fw - 2));
            }
            for (int y = 0; y < fh; y++) {
                uint32_t bits;
                if (glyph != NULL) {
                    bits = glyph[y];
                } else if (y == fh / 5 || y == fh - fh / 5) {
                    bits = box_edge;
                } else {
                    bits = (y > fh / 5 && y < fh - fh / 5) ? box_side : 0;
                }
                /* Bold: smear one pixel right. Italic: shift the upper rows
                 * right, up to a quarter of the width at the top. */
                if (c.attr & A_BOLD) {
                    bits |= bits >> 1;
                }
                if (c.attr & A_ITALIC) {
                    bits >>= (unsigned)((fh - 1 - y) * (fw / 4) / fh);
                }
                volatile uint64_t *line = (volatile uint64_t *)(void *)(fb + (uint64_t)(y0 + y) * fb_stride + (uint64_t)x0);
                for (int x = 0; x < fw; x += 2) {
                    const uint64_t a = (bits & (0x8000u >> x)) ? pf : pb;
                    const uint64_t b = (bits & (0x4000u >> x)) ? pf : pb;
                    line[x / 2] = a | (b << 32);
                }
            }
        }
    }

    const int thick = fw >= 12 ? 2 : 1;
    if (c.attr & A_UNDERLINE) {
        fill_rect(x0, y0 + font->ascent + thick, fw, thick, fg);
    }
    if (c.attr & A_STRIKE) {
        fill_rect(x0, y0 + font->ascent * 6 / 10, fw, thick, fg);
    }
    if (cursor && cursor_style >= 5) {
        fill_rect(x0, y0, thick, fh, theme->cursor);              /* beam */
    } else if (cursor && cursor_style >= 3) {
        fill_rect(x0, y0 + fh - 2 * thick, fw, 2 * thick, theme->cursor); /* underline */
    }
}

/* -- what is visible -------------------------------------------------------- */

/* The line shown at text row r, taking the scrollback view into account. */
static cell_t *visible_line(int r)
{
    if (view_offset == 0 || on_alt) {
        return screen[r];
    }
    const int line = sb_count - view_offset + r;
    if (line < sb_count) {
        return sb[(sb_head + line) % SCROLLBACK_LINES];
    }
    return screen[line - sb_count];
}

/* Composes the row as it should appear - the line, plus the cursor, plus the
 * scrollback badge - into `out`. */
static void compose_row(int r, cell_t *out)
{
    const cell_t *src = visible_line(r);
    for (int c = 0; c < cols; c++) {
        out[c] = src[c];
    }

    if (r == cy && view_offset == 0 && cursor_visible && (blink_on || !cursor_blinks)) {
        out[cx].attr |= A_CURSOR;
    }

    if (sel_on && r >= sel_r0 && r <= sel_r1) {
        const int from = r == sel_r0 ? sel_c0 : 0;
        const int to   = r == sel_r1 ? sel_c1 : cols - 1;
        for (int c = from; c <= to && c < cols; c++) {
            out[c].attr |= A_SELECT;
        }
    }

    /* While scrolled back, a badge in the top-right corner says where. */
    if (r == 0 && view_offset > 0) {
        char badge[32];
        const int n = ksnprintf(badge, sizeof(badge), " \xE2\x86\x91 %d/%d ", view_offset, sb_count);
        int       c = cols - (n - 2); /* the arrow is 3 bytes, one cell */
        for (int i = 0; i < n && c < cols; i++) {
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

static int pending; /* output written but not yet drawn; see maybe_flush() */

static inline int cell_eq(const cell_t *a, const cell_t *b)
{
    return a->cp == b->cp && a->fg == b->fg && a->bg == b->bg && a->attr == b->attr;
}

/* Puts back what the pointer covered. */
static void ptr_remove(void)
{
    if (drawn_x < 0 || !own_pointer) {
        return;
    }
    for (int y = 0; y < PTR_H && drawn_y + y < (int)fb_height; y++) {
        volatile uint32_t *line = fb + (uint64_t)(drawn_y + y) * fb_stride;
        for (int x = 0; x < PTR_W && drawn_x + x < (int)fb_width; x++) {
            if (ptr_shape[y][x] != ' ') {
                line[drawn_x + x] = ptr_under[y * PTR_W + x];
            }
        }
    }
    drawn_x = drawn_y = -1;
}

/* Keeps what is under the pointer, then draws it: a white arrow with a dark
 * edge, which reads on any theme. */
static void ptr_draw(void)
{
    if (ptr_x < 0 || !own_pointer) {
        return;
    }
    const uint32_t fill = pack(0xFFFFFF), edge = pack(0x101014);
    for (int y = 0; y < PTR_H && ptr_y + y < (int)fb_height; y++) {
        volatile uint32_t *line = fb + (uint64_t)(ptr_y + y) * fb_stride;
        for (int x = 0; x < PTR_W && ptr_x + x < (int)fb_width; x++) {
            const char s = ptr_shape[y][x];
            if (s != ' ') {
                ptr_under[y * PTR_W + x] = line[ptr_x + x];
                line[ptr_x + x]          = s == '.' ? fill : edge;
            }
        }
    }
    drawn_x   = ptr_x;
    drawn_y   = ptr_y;
    ptr_moved = 0;
}

/* While POC 1's test pattern is on screen, nothing is drawn: changes are
 * still recorded, and term_redraw() shows them all at once. */
static int suspended;

static int apply_request(void);

static void flush(void)
{
    static cell_t row[TERM_MAX_COLS];

    if (apply_request() || suspended) {
        return; /* a switch of target repaints everything itself */
    }
    ptr_remove();

    if (cy != drawn_cursor_row) {
        if (drawn_cursor_row >= 0 && drawn_cursor_row < rows) {
            mark_dirty(drawn_cursor_row);
        }
        mark_dirty(cy);
    }

    for (int r = 0; r <= rows; r++) {
        if (!(dirty[r / 64] & (1ULL << (r % 64)))) {
            continue;
        }
        int y0;
        if (r < rows) {
            compose_row(r, row);
            y0 = pad_y + r * fh;
        } else {
            for (int c = 0; c < cols; c++) {
                row[c] = status_row[c];
            }
            y0 = status_y;
        }
        for (int c = 0; c < cols; c++) {
            if (!cell_eq(&row[c], &shown[r][c])) {
                draw_cell(pad_x + c * fw, y0, row[c]);
                shown[r][c] = row[c];
            }
        }
        if (r == rows) {
            /* The bar runs to the screen's edges: its padding takes the
             * colour of the cell beside it, so segments look continuous. */
            fill_rect(0, status_y, pad_x, fh, theme_resolve(theme, row[0].bg));
            fill_rect(pad_x + cols * fw, status_y, (int)fb_width - pad_x - cols * fw, fh,
                      theme_resolve(theme, row[cols - 1].bg));
        }
    }
    memset(dirty, 0, sizeof(dirty));
    pending = 0;
    drawn_cursor_row = cy;

    ptr_draw();
    report_damage();
}

/* -- scrolling ------------------------------------------------------------- */

static void scroll_up(void)
{
    cell_t *top = screen[0];
    for (int r = 0; r < rows - 1; r++) {
        screen[r] = screen[r + 1];
    }

    cell_t *fresh;
    if (on_alt) {
        fresh = top; /* the alternate screen keeps no history */
    } else if (sb_count < SCROLLBACK_LINES) {
        sb[(sb_head + sb_count) % SCROLLBACK_LINES] = top;
        sb_count++;
        fresh = alloc_row();
    } else {
        /* Full: the oldest line's page becomes the new bottom row. */
        fresh = sb[sb_head];
        sb[sb_head] = top;
        sb_head = (sb_head + 1) % SCROLLBACK_LINES;
    }
    clear_cells(fresh, 0, TERM_MAX_COLS);
    screen[rows - 1] = fresh;

    mark_all_dirty();
}

static void scroll_down(void)
{
    cell_t *bottom = screen[rows - 1];
    for (int r = rows - 1; r > 0; r--) {
        screen[r] = screen[r - 1];
    }
    clear_cells(bottom, 0, TERM_MAX_COLS);
    screen[0] = bottom;
    mark_all_dirty();
}

static void linefeed(void)
{
    wrap_pending = 0;
    if (cy == rows - 1) {
        scroll_up();
    } else {
        cy++;
    }
}

/* -- writing --------------------------------------------------------------- */

static void put_cp(uint32_t cp)
{
    if (wrap_pending) {
        cx = 0;
        linefeed();
    }
    screen[cy][cx] = (cell_t){ .cp = cp, .fg = cur_fg, .bg = cur_bg, .attr = cur_attr };
    mark_dirty(cy);
    if (cx == cols - 1) {
        wrap_pending = 1;
    } else {
        cx++;
    }
}

static void clamp_cursor(void)
{
    if (cx < 0) cx = 0;
    if (cx >= cols) cx = cols - 1;
    if (cy < 0) cy = 0;
    if (cy >= rows) cy = rows - 1;
    wrap_pending = 0;
}

static void erase_display(int mode)
{
    if (mode == 0) {
        clear_cells(screen[cy], cx, cols);
        for (int r = cy + 1; r < rows; r++) {
            clear_cells(screen[r], 0, cols);
        }
    } else if (mode == 1) {
        for (int r = 0; r < cy; r++) {
            clear_cells(screen[r], 0, cols);
        }
        clear_cells(screen[cy], 0, cx + 1);
    } else {
        for (int r = 0; r < rows; r++) {
            clear_cells(screen[r], 0, cols);
        }
        if (mode == 3 && !on_alt) {
            /* Forget the scrollback too, and give its pages back. */
            for (int i = 0; i < sb_count; i++) {
                pmm_free_page((uint64_t)(uintptr_t)sb[(sb_head + i) % SCROLLBACK_LINES]);
            }
            sb_head = sb_count = view_offset = 0;
        }
    }
    mark_all_dirty();
}

static void reset_rendition(void)
{
    cur_fg   = COLOR_DEFAULT_FG;
    cur_bg   = COLOR_DEFAULT_BG;
    cur_attr = 0;
}

/* SGR: Select Graphic Rendition. 38 and 48 take sub-parameters - 5;n for the
 * 256-colour palette, 2;r;g;b for truecolor - so the index advances by more
 * than one for those. */
static void sgr(void)
{
    if (nparams == 0) {
        reset_rendition();
        return;
    }
    for (int i = 0; i < nparams; i++) {
        const int p = params[i];
        switch (p) {
        case 0:  reset_rendition(); break;
        case 1:  cur_attr |= A_BOLD; break;
        case 2:  cur_attr |= A_DIM; break;
        case 3:  cur_attr |= A_ITALIC; break;
        case 4:  case 21: cur_attr |= A_UNDERLINE; break;
        case 7:  cur_attr |= A_INVERSE; break;
        case 9:  cur_attr |= A_STRIKE; break;
        case 22: cur_attr &= (uint16_t)~(A_BOLD | A_DIM); break;
        case 23: cur_attr &= (uint16_t)~A_ITALIC; break;
        case 24: cur_attr &= (uint16_t)~A_UNDERLINE; break;
        case 27: cur_attr &= (uint16_t)~A_INVERSE; break;
        case 29: cur_attr &= (uint16_t)~A_STRIKE; break;
        case 39: cur_fg = COLOR_DEFAULT_FG; break;
        case 49: cur_bg = COLOR_DEFAULT_BG; break;
        case 38:
        case 48: {
            uint32_t spec = 0;
            int      ok   = 0;
            if (i + 2 < nparams && params[i + 1] == 5) {
                spec = COLOR_INDEX(params[i + 2]);
                i += 2;
                ok = 1;
            } else if (i + 4 < nparams && params[i + 1] == 2) {
                spec = COLOR_RGB(params[i + 2] & 0xFF, params[i + 3] & 0xFF, params[i + 4] & 0xFF);
                i += 4;
                ok = 1;
            }
            if (ok) {
                if (p == 38) {
                    cur_fg = spec;
                } else {
                    cur_bg = spec;
                }
            }
            break;
        }
        default:
            if (p >= 30 && p <= 37) {
                cur_fg = COLOR_INDEX(p - 30);
            } else if (p >= 40 && p <= 47) {
                cur_bg = COLOR_INDEX(p - 40);
            } else if (p >= 90 && p <= 97) {
                cur_fg = COLOR_INDEX(p - 90 + 8);
            } else if (p >= 100 && p <= 107) {
                cur_bg = COLOR_INDEX(p - 100 + 8);
            }
            break;
        }
    }
}

static int param(int i, int dflt)
{
    return (i < nparams && params[i] > 0) ? params[i] : dflt;
}

static void save_cursor(void)
{
    saved.cx   = cx;
    saved.cy   = cy;
    saved.fg   = cur_fg;
    saved.bg   = cur_bg;
    saved.attr = cur_attr;
}

static void restore_cursor(void)
{
    cx       = saved.cx;
    cy       = saved.cy;
    cur_fg   = saved.fg;
    cur_bg   = saved.bg;
    cur_attr = saved.attr;
    clamp_cursor();
}

static void set_alt_screen(int on)
{
    if (on == on_alt) {
        return;
    }
    if (on) {
        save_cursor();
        screen = alt_rows;
        on_alt = 1;
        view_offset = 0;
        for (int r = 0; r < rows; r++) {
            clear_cells(screen[r], 0, TERM_MAX_COLS);
        }
        cx = cy = 0;
    } else {
        screen = main_rows;
        on_alt = 0;
        restore_cursor();
    }
    mark_all_dirty();
}

static void private_mode(int set)
{
    for (int i = 0; i < nparams; i++) {
        switch (params[i]) {
        case 25:
            cursor_visible = set;
            mark_dirty(cy);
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
    cell_t *row = screen[cy];
    for (int c = cols - 1; c >= cx + n; c--) {
        row[c] = row[c - n];
    }
    clear_cells(row, cx, cx + n < cols ? cx + n : cols);
    mark_dirty(cy);
}

static void delete_chars(int n)
{
    cell_t *row = screen[cy];
    for (int c = cx; c + n < cols; c++) {
        row[c] = row[c + n];
    }
    clear_cells(row, cols - n > cx ? cols - n : cx, cols);
    mark_dirty(cy);
}

static void insert_lines(int n)
{
    for (int k = 0; k < n; k++) {
        cell_t *bottom = screen[rows - 1];
        for (int r = rows - 1; r > cy; r--) {
            screen[r] = screen[r - 1];
        }
        clear_cells(bottom, 0, TERM_MAX_COLS);
        screen[cy] = bottom;
    }
    mark_all_dirty();
}

static void delete_lines(int n)
{
    for (int k = 0; k < n; k++) {
        cell_t *top = screen[cy];
        for (int r = cy; r < rows - 1; r++) {
            screen[r] = screen[r + 1];
        }
        clear_cells(top, 0, TERM_MAX_COLS);
        screen[rows - 1] = top;
    }
    mark_all_dirty();
}

static void full_reset(void)
{
    set_alt_screen(0);
    reset_rendition();
    cursor_visible = 1;
    cursor_style   = 6;
    cursor_blinks  = 1;
    cx = cy = 0;
    wrap_pending = 0;
    erase_display(2);
}

static void csi_dispatch(char final)
{
    if (csi_private == '?') {
        if (final == 'h') {
            private_mode(1);
        } else if (final == 'l') {
            private_mode(0);
        }
        return;
    }
    if (csi_private != 0) {
        return; /* '>' sequences: device attributes queries, ignored */
    }
    if (csi_intermediate == ' ' && final == 'q') {
        /* DECSCUSR: 0/1 blinking block, 2 block, 3/4 underline, 5/6 beam,
         * odd numbers blinking. */
        const int s = nparams ? params[0] : 0;
        cursor_style  = s == 0 ? 2 : (s + 1) / 2 * 2;
        cursor_blinks = s == 0 || (s & 1);
        mark_dirty(cy);
        return;
    }

    const int n = param(0, 1);
    switch (final) {
    case 'A': cy -= n; clamp_cursor(); break;
    case 'B': cy += n; clamp_cursor(); break;
    case 'C': cx += n; clamp_cursor(); break;
    case 'D': cx -= n; clamp_cursor(); break;
    case 'E': cy += n; cx = 0; clamp_cursor(); break;
    case 'F': cy -= n; cx = 0; clamp_cursor(); break;
    case 'G': case '`': cx = n - 1; clamp_cursor(); break;
    case 'd': cy = n - 1; clamp_cursor(); break;
    case 'H': case 'f': cy = param(0, 1) - 1; cx = param(1, 1) - 1; clamp_cursor(); break;
    case 'J': erase_display(nparams ? params[0] : 0); break;
    case 'K': {
        const int mode = nparams ? params[0] : 0;
        if (mode == 0) {
            clear_cells(screen[cy], cx, cols);
        } else if (mode == 1) {
            clear_cells(screen[cy], 0, cx + 1);
        } else {
            clear_cells(screen[cy], 0, cols);
        }
        mark_dirty(cy);
        break;
    }
    case 'X': clear_cells(screen[cy], cx, cx + n < cols ? cx + n : cols); mark_dirty(cy); break;
    case '@': insert_chars(n < cols - cx ? n : cols - cx); break;
    case 'P': delete_chars(n < cols - cx ? n : cols - cx); break;
    case 'L': insert_lines(n < rows - cy ? n : rows - cy); break;
    case 'M': delete_lines(n < rows - cy ? n : rows - cy); break;
    case 'S': for (int i = 0; i < n && i < rows; i++) { scroll_up(); } break;
    case 'T': for (int i = 0; i < n && i < rows; i++) { scroll_down(); } break;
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
    osc_buf[osc_len] = '\0';
    if ((osc_buf[0] == '0' || osc_buf[0] == '2') && osc_buf[1] == ';') {
        int i = 0;
        for (; osc_buf[2 + i] != '\0' && i < (int)sizeof(title) - 1; i++) {
            title[i] = osc_buf[2 + i];
        }
        title[i] = '\0';
    }
}

static void put_byte(unsigned char ch)
{
    switch (state) {
    case ST_ESC:
        state = ST_GROUND;
        switch (ch) {
        case '[':
            state       = ST_CSI;
            nparams     = 0;
            csi_private = 0;
            csi_intermediate = 0;
            for (int i = 0; i < MAX_PARAMS; i++) {
                params[i] = 0;
            }
            break;
        case ']':
            state   = ST_OSC;
            osc_len = 0;
            break;
        case '(': case ')': case '*': case '+':
            state = ST_SKIP1;
            break;
        case '7': save_cursor(); break;
        case '8': restore_cursor(); break;
        case 'D': linefeed(); break;
        case 'E': cx = 0; linefeed(); break;
        case 'M':
            wrap_pending = 0;
            if (cy == 0) {
                scroll_down();
            } else {
                cy--;
            }
            break;
        case 'c': full_reset(); break;
        default:  break;
        }
        return;

    case ST_SKIP1:
        state = ST_GROUND;
        return;

    case ST_CSI:
        if (ch >= '0' && ch <= '9') {
            if (nparams == 0) {
                nparams = 1;
            }
            params[nparams - 1] = params[nparams - 1] * 10 + (ch - '0');
        } else if (ch == ';' || ch == ':') {
            if (nparams == 0) {
                nparams = 1;
            }
            if (nparams < MAX_PARAMS) {
                nparams++;
            }
        } else if (ch == '?' || ch == '>' || ch == '<' || ch == '=') {
            csi_private = (char)ch;
        } else if (ch >= 0x20 && ch <= 0x2F) {
            csi_intermediate = (char)ch;
        } else if (ch >= 0x40 && ch <= 0x7E) {
            state = ST_GROUND;
            csi_dispatch((char)ch);
        } else if (ch == 0x1B) {
            state = ST_ESC; /* aborted sequence */
        }
        return;

    case ST_OSC:
        if (ch == 0x07) {
            state = ST_GROUND;
            osc_dispatch();
        } else if (ch == 0x1B) {
            /* ESC \ (ST) ends it; treat the ESC as the end and swallow the
             * backslash, if it comes, in the ESC state. */
            state = ST_ESC;
            osc_dispatch();
        } else if (osc_len < (int)sizeof(osc_buf) - 1) {
            osc_buf[osc_len++] = (char)ch;
        }
        return;

    default:
        break;
    }

    /* Ground state: UTF-8 first. */
    if (utf8_need > 0) {
        if ((ch & 0xC0) == 0x80) {
            utf8_cp = (utf8_cp << 6) | (ch & 0x3F);
            if (--utf8_need == 0) {
                put_cp(utf8_cp);
            }
            return;
        }
        /* A broken sequence: show the replacement, then handle this byte. */
        utf8_need = 0;
        put_cp(0xFFFD);
    }
    if (ch >= 0xC0 && ch < 0xF8) {
        utf8_need = ch >= 0xF0 ? 3 : ch >= 0xE0 ? 2 : 1;
        utf8_cp   = ch & (0x3F >> utf8_need);
        return;
    }
    if (ch >= 0x80) {
        put_cp(0xFFFD);
        return;
    }

    switch (ch) {
    case 0x1B: state = ST_ESC; break;
    /* \n is newline, carriage return included - the translation a tty
     * layer would make (ONLCR), done here because there is no tty layer.
     * serial_putc() makes the same one on the wire. */
    case '\n': cx = 0; linefeed(); break;
    case '\r': cx = 0; wrap_pending = 0; break;
    case '\b':
        wrap_pending = 0;
        if (cx > 0) {
            cx--;
        }
        break;
    case '\t': {
        const int next = (cx / 8 + 1) * 8;
        cx = next < cols ? next : cols - 1;
        wrap_pending = 0;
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

static uint64_t last_flush_ns;


static void maybe_flush(void)
{
    const uint64_t now = timer_now_ns();
    if (now - last_flush_ns >= FRAME_NS) {
        flush();
        last_flush_ns = now;
        pending       = 0;
    } else {
        pending = 1;
    }
}

void term_flush(void)
{
    if (apply_request()) {
        return;
    }
    if (pending || ptr_moved) {
        flush();
        last_flush_ns = timer_now_ns();
        pending       = 0;
    }
}

/* Output capture for the shell's pipes: while a capture is open, writes land
 * in its buffer instead of on the screen or the serial line. Captures nest -
 * watch captures its command, which may be a pipe capturing its stages - and
 * only the innermost one receives. */
#define CAPTURE_DEPTH 4

typedef struct {
    char  *buf;
    size_t cap, len;
    int    full;
} capture_t;

static capture_t captures[CAPTURE_DEPTH];
static int capture_depth;

void term_capture_begin(char *buf, size_t cap)
{
    if (capture_depth == CAPTURE_DEPTH) {
        term_fatal("capture nested too deep");
    }
    captures[capture_depth++] = (capture_t){ .buf = buf, .cap = cap };
}

int term_capturing(void)
{
    return capture_depth > 0;
}

size_t term_capture_end(int *truncated)
{
    if (capture_depth == 0) {
        return 0;
    }
    capture_depth--;
    if (truncated != NULL) {
        *truncated = captures[capture_depth].full;
    }
    return captures[capture_depth].len;
}

static void write_bytes(const char *s, size_t n, int mirror)
{
    if (capture_depth > 0) {
        capture_t   *c    = &captures[capture_depth - 1];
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
    if (view_offset != 0) {
        view_offset = 0;
        mark_all_dirty();
    }
    if (sel_on) {
        sel_on = 0;
        mark_all_dirty();
    }

    /* The serial copy goes out in runs, between the moments the alternate
     * screen is entered or left: a full-screen program redraws far more than
     * a serial line can carry, so while one runs only the switch itself is
     * mirrored, and the serial side sees a pause instead of a flood. */
    size_t run = 0;
    for (size_t i = 0; i < n; i++) {
        const int was_alt = on_alt;
        put_byte((unsigned char)s[i]);
        if (on_alt != was_alt || i + 1 == n) {
            if (mirror && !was_alt) {
                serial_write(s + run, i + 1 - run);
            } else if (mirror && was_alt && !on_alt) {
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

int term_cols(void) { return cols; }
int term_rows(void) { return rows; }

void term_cursor(int *row, int *col)
{
    *row = cy;
    *col = cx;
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
            const uint32_t sf = cur_fg, sb_ = cur_bg;
            const uint16_t sa = cur_attr;
            cur_fg = fg; cur_bg = bg; cur_attr = attr;
            nparams = 0;
            for (int i = 0; i < MAX_PARAMS; i++) {
                params[i] = 0;
            }
            p += 2;
            while ((*p >= '0' && *p <= '9') || *p == ';') {
                if (nparams == 0) {
                    nparams = 1;
                }
                if (*p == ';') {
                    if (nparams < MAX_PARAMS) {
                        nparams++;
                    }
                } else {
                    params[nparams - 1] = params[nparams - 1] * 10 + (*p - '0');
                }
                p++;
            }
            if (*p == 'm') {
                sgr();
                /* The bar's notion of "default" is its own colours. */
                fg   = cur_fg == COLOR_DEFAULT_FG ? dfg : cur_fg;
                bg   = cur_bg == COLOR_DEFAULT_BG ? dbg : cur_bg;
                attr = cur_attr;
            }
            if (*p != '\0') {
                p++;
            }
            cur_fg = sf; cur_bg = sb_; cur_attr = sa;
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
    for (int c = 0; c < cols; c++) {
        status_row[c] = base;
    }
    const int end = render_styled(status_row, 0, cols, left, COLOR_BAR_FG, COLOR_BAR_BG);
    const int rw  = styled_width(right);
    if (rw <= cols - end) {
        render_styled(status_row, cols - rw, cols, right, COLOR_BAR_FG, COLOR_BAR_BG);
    }
    mark_dirty(rows);
    flush();
}

/* -- layout ---------------------------------------------------------------- */

static void layout(void)
{
    fw = font->width;
    fh = font->height;

    cols = ((int)fb_width - 2 * PAD_X_MIN) / fw;
    if (cols > TERM_MAX_COLS) {
        cols = TERM_MAX_COLS;
    }
    rows = ((int)fb_height - fh - 2 * PAD_Y_MIN) / fh;
    if (rows > TERM_MAX_ROWS) {
        rows = TERM_MAX_ROWS;
    }

    pad_x    = ((int)fb_width - cols * fw) / 2;
    status_y = (int)fb_height - fh;
    pad_y    = (status_y - rows * fh) / 2;

    for (int r = 0; r < rows; r++) {
        if (main_rows[r] == NULL) {
            main_rows[r] = alloc_row();
        }
        if (alt_rows[r] == NULL) {
            alt_rows[r] = alloc_row();
        }
    }
    for (int r = 0; r <= rows; r++) {
        if (shown[r] == NULL) {
            shown[r] = alloc_row();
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
    suspended = 1;
    drawn_x = drawn_y = -1; /* the pointer is painted over with the rest */
    const uint32_t width = fb_width, height = fb_height;
    const uint32_t bar   = width / 3;
    const uint32_t white = pack(0xFFFFFF);

    for (uint32_t y = 0; y < height; y++) {
        volatile uint32_t *row = fb + (uint64_t)y * fb_stride;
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
    suspended = 0;
    repaint();
}

static void repaint(void)
{
    if (suspended) {
        return;
    }
    drawn_x = drawn_y = -1; /* about to be painted over: nothing to put back */
    fill_rect(0, 0, (int)fb_width, status_y, theme->bg);
    fill_rect(0, status_y, (int)fb_width, fh, theme->bar_bg);
    invalidate_shown();
    flush();
}

int term_set_font(const char *name)
{
    const font_t *f = font_by_name(name);
    if (f == NULL) {
        return 0;
    }
    font = f;
    set_alt_screen(0);
    erase_display(3);
    layout();
    for (int r = 0; r < rows; r++) {
        clear_cells(main_rows[r], 0, TERM_MAX_COLS);
    }
    for (int c = 0; c < TERM_MAX_COLS; c++) {
        status_row[c] = (cell_t){ .cp = ' ', .fg = COLOR_BAR_FG, .bg = COLOR_BAR_BG, .attr = 0 };
    }
    cx = cy = 0;
    wrap_pending = 0;
    repaint();
    return 1;
}

const char *term_font_name(void)
{
    return font->name;
}

void term_cell_size(int *w, int *h)
{
    *w = fw;
    *h = fh;
}

void term_screen_size(int *w, int *h)
{
    *w = (int)fb_width;
    *h = (int)fb_height;
}

void term_display_size(int *w, int *h)
{
    *w = (int)screen_width;
    *h = (int)screen_height;
}

/* -- where it draws ---------------------------------------------------------------- */

void term_set_damage(void (*damage)(int x, int y, int w, int h))
{
    damage_fn = damage;
}

int term_on_framebuffer(void)
{
    return own_pointer;
}

void term_set_target(uint32_t *px, int w, int h, int stride)
{
    if (px == NULL) {
        fb        = screen_fb;
        fb_stride = screen_stride;
        fb_width  = screen_width;
        fb_height = screen_height;
        fb_format = screen_format;
    } else {
        fb        = px;
        fb_stride = (uint32_t)stride;
        fb_width  = (uint32_t)w;
        fb_height = (uint32_t)h;
        fb_format = NYRF_PIXEL_BGRX; /* 0x00RRGGBB, as a desktop surface is */
    }
    own_pointer = px == NULL;
    drawn_x = drawn_y = -1;

    /* The new grid, keeping the screen: if the cursor would fall below the
     * last row, the top lines scroll into the scrollback first. */
    const int old_rows = rows;
    int       new_rows = ((int)fb_height - fh - 2 * PAD_Y_MIN) / fh;
    new_rows           = new_rows < 1 ? 1 : new_rows > TERM_MAX_ROWS ? TERM_MAX_ROWS : new_rows;
    if (!on_alt) {
        while (cy >= new_rows) {
            scroll_up();
            cy--;
        }
    }
    layout();
    rows = rows < 1 ? 1 : rows;
    cols = cols < 1 ? 1 : cols;
    for (int r = old_rows; r < rows; r++) {
        clear_cells(main_rows[r], 0, TERM_MAX_COLS);
        clear_cells(alt_rows[r], 0, TERM_MAX_COLS);
    }
    cy           = cy >= rows ? rows - 1 : cy;
    cx           = cx >= cols ? cols - 1 : cx;
    wrap_pending = 0;
    sel_on       = 0;
    view_offset  = view_offset > sb_count ? sb_count : view_offset;
    repaint();
}

/* A switch asked for by another task, made here in the terminal's own. */
static volatile int req_pending;
static uint32_t    *req_px;
static int          req_w, req_h, req_stride;

void term_request_target(uint32_t *px, int w, int h, int stride)
{
    sched_preempt_disable();
    req_px      = px;
    req_w       = w;
    req_h       = h;
    req_stride  = stride;
    req_pending = 1;
    sched_preempt_enable();
}

/* A theme or a font, chosen by another task (Settings), likewise. */
static const theme_t *volatile req_theme;
static const char *volatile    req_font;

void term_request_theme(const char *name)
{
    const theme_t *t = theme_by_name(name);
    if (t != NULL) {
        req_theme = t;
    }
}

void term_request_font(const char *name)
{
    const font_t *f = font_by_name(name);
    if (f != NULL) {
        req_font = f->name;
    }
}

static int apply_request(void)
{
    int done = 0;
    if (req_theme != NULL) {
        const theme_t *t = req_theme;
        req_theme        = NULL;
        if (t != theme) {
            theme = t;
            repaint();
            done = 1;
        }
    }
    if (req_font != NULL) {
        const char *f = req_font;
        req_font      = NULL;
        if (strcmp(f, font->name) != 0) {
            term_set_font(f);
            done = 1;
        }
    }
    if (!req_pending) {
        return done;
    }
    sched_preempt_disable();
    uint32_t *px = req_px;
    const int w = req_w, h = req_h, stride = req_stride;
    req_pending = 0;
    sched_preempt_enable();
    if (px == (uint32_t *)fb && (uint32_t)w == fb_width && (uint32_t)h == fb_height) {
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
    theme = t;
    repaint();
    return 1;
}

const theme_t *term_theme(void)
{
    return theme;
}

void term_scroll_view(int lines)
{
    if (on_alt) {
        return;
    }
    int v = view_offset + lines;
    if (v < 0) {
        v = 0;
    }
    if (v > sb_count) {
        v = sb_count;
    }
    if (v != view_offset) {
        view_offset = v;
        sel_on      = 0;
        mark_all_dirty();
        flush();
    }
}

/* -- the mouse ------------------------------------------------------------------------- */

void term_pointer(int x, int y)
{
    if (x != ptr_x || y != ptr_y) {
        ptr_x     = x;
        ptr_y     = y;
        ptr_moved = 1;
    }
}

int term_cell_at(int x, int y, int *row, int *col)
{
    const int c = (x - pad_x) >= 0 ? (x - pad_x) / fw : -1;
    const int r = (y - pad_y) >= 0 ? (y - pad_y) / fh : -1;
    *col = c < 0 ? 0 : c >= cols ? cols - 1 : c;
    *row = r < 0 ? 0 : r >= rows ? rows - 1 : r;
    return c >= 0 && c < cols && r >= 0 && r < rows;
}

int term_alt_screen(void)
{
    return on_alt;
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
    sel_on = 1;
    sel_r0 = r0;
    sel_c0 = c0;
    sel_r1 = r1;
    sel_c1 = c1;
    mark_all_dirty();
    pending = 1;
}

void term_select_clear(void)
{
    if (sel_on) {
        sel_on  = 0;
        mark_all_dirty();
        pending = 1;
    }
}

int term_selecting(void)
{
    return sel_on;
}

void term_word_at(int row, int col, int *from, int *to)
{
    const cell_t *line = visible_line(row);
    int           a = col, b = col;
    if (line[col].cp != ' ' && line[col].cp != 0) {
        while (a > 0 && line[a - 1].cp != ' ' && line[a - 1].cp != 0) {
            a--;
        }
        while (b + 1 < cols && line[b + 1].cp != ' ' && line[b + 1].cp != 0) {
            b++;
        }
    }
    *from = a;
    *to   = b;
}

size_t term_select_text(char *buf, size_t cap)
{
    size_t n = 0;
    if (!sel_on || cap == 0) {
        return 0;
    }
    for (int r = sel_r0; r <= sel_r1; r++) {
        const cell_t *line = visible_line(r);
        const int     from = r == sel_r0 ? sel_c0 : 0;
        int           to   = r == sel_r1 ? sel_c1 : cols - 1;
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
        if (r < sel_r1 && n + 2 <= cap) {
            buf[n++] = '\n';
        }
    }
    buf[n] = '\0';
    return n;
}

void term_scroll_reset(void)
{
    term_scroll_view(-view_offset);
}

int term_scroll_offset(void)
{
    return view_offset;
}

int term_scrollback_lines(void)
{
    return sb_count;
}

void term_blink(void)
{
    blink_on = !blink_on;
    if (cursor_visible && cursor_blinks) {
        mark_dirty(cy);
        flush();
    }
}

void term_cursor_wake(void)
{
    if (!blink_on) {
        blink_on = 1;
        mark_dirty(cy);
        flush();
    }
}

const char *term_title(void)
{
    return title;
}

void term_init(const boot_info_t *bi)
{
    /* vmm_init() put the framebuffer in the direct map, like RAM. */
    fb        = (volatile uint32_t *)phys_to_virt(bi->fb_base);
    fb_stride = bi->stride;
    fb_width  = bi->width;
    fb_height = bi->height;
    fb_format = bi->pixel_format;
    screen_fb     = fb;
    screen_stride = fb_stride;
    screen_width  = fb_width;
    screen_height = fb_height;
    screen_format = fb_format;

    theme      = theme_list[0];
    status_row = alloc_row();
    font       = bi->width >= 1024 ? &font_12_24 : &font_8_16;

    term_set_font(font->name);

    serial_printf("[term]  %ux%u cells of %s, theme %s, %u-line scrollback, framebuffer %x\n",
                  (uint64_t)cols, (uint64_t)rows, font->name, theme->name,
                  (uint64_t)SCROLLBACK_LINES, bi->fb_base);
}
