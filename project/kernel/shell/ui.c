/* Drawing helpers for the shell's output. See include/kernel/nysh.h. */

#include <kernel/nysh.h>
#include <kernel/fmt.h>
#include <kernel/string.h>
#include <kernel/terminal.h>

int ui_width(const char *s)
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
        if (p[0] == 0x1B && p[1] == ']') {
            /* OSC: skip to BEL or ST. */
            p += 2;
            while (*p != '\0' && *p != 0x07 && *p != 0x1B) {
                p++;
            }
            if (*p == 0x07) {
                p++;
            } else if (*p == 0x1B && p[1] == '\\') {
                p += 2;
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

void ui_flow(const char *label, int indent, const char *const *items, int n)
{
    const int limit = term_cols() - 1;
    term_printf("%*s" C_BOLD "%s" C_RESET, 2, "", label);
    int col = 2 + ui_width(label);
    for (; col < indent; col++) {
        term_puts(" ");
    }
    term_puts(C_GREY);
    for (int i = 0; i < n; i++) {
        const int w   = ui_width(items[i]);
        const int sep = i > 0 ? 3 : 0; /* " · " */
        if (i > 0 && col + sep + w > limit) {
            term_printf(C_RESET "\n%*s" C_GREY, indent, "");
            col = indent;
        } else if (i > 0) {
            term_puts(" " G_MIDDOT " ");
            col += sep;
        }
        term_puts(items[i]);
        col += w;
    }
    term_puts(C_RESET "\n");
}

void ui_put_cp(char *buf, size_t cap, size_t *len, uint32_t cp)
{
    char   enc[4];
    size_t n;

    if (cp < 0x80) {
        enc[0] = (char)cp;
        n      = 1;
    } else if (cp < 0x800) {
        enc[0] = (char)(0xC0 | (cp >> 6));
        enc[1] = (char)(0x80 | (cp & 0x3F));
        n      = 2;
    } else if (cp < 0x10000) {
        enc[0] = (char)(0xE0 | (cp >> 12));
        enc[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        enc[2] = (char)(0x80 | (cp & 0x3F));
        n      = 3;
    } else {
        enc[0] = (char)(0xF0 | (cp >> 18));
        enc[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        enc[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        enc[3] = (char)(0x80 | (cp & 0x3F));
        n      = 4;
    }
    if (*len + n < cap) {
        memcpy(buf + *len, enc, n);
        *len += n;
        buf[*len] = '\0';
    }
}

static void put_str(char *buf, size_t cap, size_t *len, const char *s)
{
    while (*s != '\0' && *len + 1 < cap) {
        buf[(*len)++] = *s++;
    }
    buf[*len] = '\0';
}

void ui_bar(char *buf, size_t cap, size_t *len, unsigned permille, int width, const char *color)
{
    if (permille > 1000) {
        permille = 1000;
    }
    /* In eighths of a cell: U+2588 is a full block, U+2589..U+258F are 7/8
     * down to 1/8 from the left. */
    const unsigned eighths = permille * (unsigned)width * 8 / 1000;
    const unsigned full    = eighths / 8;
    const unsigned part    = eighths % 8;

    put_str(buf, cap, len, color);
    for (unsigned i = 0; i < full; i++) {
        ui_put_cp(buf, cap, len, 0x2588);
    }
    int used = (int)full;
    if (part != 0) {
        ui_put_cp(buf, cap, len, 0x2590 - part);
        used++;
    }
    put_str(buf, cap, len, C_GREY);
    for (; used < width; used++) {
        ui_put_cp(buf, cap, len, 0x2500); /* a thin track for the empty part */
    }
    put_str(buf, cap, len, C_RESET);
}

void ui_sparkline(char *buf, size_t cap, size_t *len, const uint64_t *v, int n, uint64_t max)
{
    for (int i = 0; i < n; i++) {
        unsigned level = max ? (unsigned)(v[i] * 8 / max) : 0;
        if (level > 7) {
            level = 7;
        }
        /* U+2581 is the lowest eighth, U+2588 a full cell; an empty sample
         * still shows the lowest bar, so the line has a baseline. */
        ui_put_cp(buf, cap, len, 0x2581 + level);
    }
}

void ui_box(const char *title, const char *const *lines, int n, int width, const char *color)
{
    if (width == 0) {
        for (int i = 0; i < n; i++) {
            const int w = ui_width(lines[i]);
            width = w > width ? w : width;
        }
        const int tw = title ? ui_width(title) + 4 : 0;
        width = tw > width ? tw : width;
    }

    /* ╭─ title ───╮ */
    term_printf("%s" G_TL G_H, color);
    int used = 1;
    if (title != NULL) {
        term_printf(" " C_BOLD "%s" C_NOBOLD "%s ", title, color);
        used += ui_width(title) + 2;
    }
    for (; used < width + 2; used++) {
        term_puts(G_H);
    }
    term_puts(G_TR C_RESET "\n");

    for (int i = 0; i < n; i++) {
        term_printf("%s" G_V C_RESET " %s", color, lines[i]);
        for (int pad = ui_width(lines[i]); pad < width; pad++) {
            term_puts(" ");
        }
        term_printf(" %s" G_V C_RESET "\n", color);
    }

    term_printf("%s" G_BL, color);
    for (int i = 0; i < width + 2; i++) {
        term_puts(G_H);
    }
    term_puts(G_BR C_RESET "\n");
}

const char *ui_duration(char *buf, size_t cap, uint64_t ns)
{
    if (ns < 1000) {
        ksnprintf(buf, cap, "%lu ns", ns);
    } else if (ns < 1000000) {
        ksnprintf(buf, cap, "%lu.%lu " G_MICRO "s", ns / 1000, (ns / 100) % 10);
    } else if (ns < 1000000000) {
        ksnprintf(buf, cap, "%lu.%lu ms", ns / 1000000, (ns / 100000) % 10);
    } else if (ns < 60000000000ULL) {
        ksnprintf(buf, cap, "%lu.%lu s", ns / 1000000000, (ns / 100000000) % 10);
    } else {
        const uint64_t s = ns / 1000000000;
        ksnprintf(buf, cap, "%lum %lus", s / 60, s % 60);
    }
    return buf;
}

int ui_distance(const char *a, const char *b)
{
    /* Two rows of the classic dynamic programme; words here are short. */
    int prev[32], cur[32];
    const int la = (int)strlen(a), lb = (int)strlen(b);
    if (la >= 31 || lb >= 31) {
        return 99;
    }
    for (int j = 0; j <= lb; j++) {
        prev[j] = j;
    }
    for (int i = 1; i <= la; i++) {
        cur[0] = i;
        for (int j = 1; j <= lb; j++) {
            const int sub = prev[j - 1] + (a[i - 1] != b[j - 1]);
            const int del = prev[j] + 1;
            const int ins = cur[j - 1] + 1;
            cur[j] = sub < del ? (sub < ins ? sub : ins) : (del < ins ? del : ins);
        }
        for (int j = 0; j <= lb; j++) {
            prev[j] = cur[j];
        }
    }
    return prev[lb];
}

void completion_add(completion_t *c, const char *item, const char *desc)
{
    if (c->count >= COMPLETION_MAX) {
        return;
    }
    const size_t n = strlen(item) + 1;
    if (c->used + (int)n > (int)sizeof(c->store)) {
        return;
    }
    memcpy(c->store + c->used, item, n);
    c->item[c->count] = c->store + c->used;
    c->desc[c->count] = desc;
    c->used += (int)n;
    c->count++;
}

/* -- powerline segments ------------------------------------------------------ */

#include <stdarg.h>

void pl_init(pl_t *p, char *buf, size_t cap, int style)
{
    p->buf   = buf;
    p->cap   = cap;
    p->len   = 0;
    p->bg    = PL_NONE;
    p->style = style;
    buf[0]   = '\0';
}

/* The neutral surfaces, from the theme itself: its foreground blended a
 * little or a lot into its background - a slightly lighter panel on a dark
 * theme, a slightly darker one on a light theme, always with the theme's
 * own text colour readable on top. */
static uint32_t surface_rgb(int c)
{
    const theme_t *t = term_theme();
    return color_blend(t->fg, t->bg, c == PL_SURFACE ? 42 : 80);
}

/* The SGR for colour spec c as foreground (38) or background (48). */
static void pl_color(pl_t *p, int which, int c)
{
    if (c >= 0) {
        pl_text(p, "\x1b[%d;5;%dm", which, c);
    } else if (c == PL_SURFACE || c == PL_SURFACE2) {
        const uint32_t rgb = surface_rgb(c);
        pl_text(p, "\x1b[%d;2;%u;%u;%um", which, (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
    } else if (c == PL_FG) {
        pl_text(p, which == 38 ? "\x1b[39m" : "\x1b[49m");
    } else {
        pl_text(p, "\x1b[%dm", which == 38 ? 39 : 49); /* PL_NONE: the default */
    }
}

/* A segment's own colours. Text in PL_AUTO is the theme's background colour:
 * on a palette-coloured segment that is done with inverse video - fg the
 * segment colour, bg the default, swapped - which keeps it symbolic, so it
 * recolours with the theme like everything else. */
static void pl_body(pl_t *p, int bg, int fg)
{
    if (fg == PL_AUTO && bg >= 0) {
        pl_text(p, "\x1b[49;38;5;%d;7m", bg);
        return;
    }
    pl_color(p, 48, bg);
    if (fg == PL_AUTO) {
        const uint32_t rgb = term_theme()->bg;
        pl_text(p, "\x1b[38;2;%u;%u;%um", (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
    } else {
        pl_color(p, 38, fg);
    }
}

static void pl_vtext(pl_t *p, const char *fmt, va_list ap)
{
    if (p->len + 1 < p->cap) {
        const int n = kvsnprintf(p->buf + p->len, p->cap - p->len, fmt, ap);
        p->len += (size_t)n < p->cap - p->len ? (size_t)n : p->cap - p->len - 1;
    }
}

void pl_text(pl_t *p, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    pl_vtext(p, fmt, ap);
    va_end(ap);
}

static const char *right_sep(int style)
{
    return style == PL_ROUND ? G_PL_ROUND_R : style == PL_SLANT ? G_PL_SLANT_R : G_PL_RIGHT;
}

static const char *left_sep(int style)
{
    return style == PL_ROUND ? G_PL_ROUND_L : style == PL_SLANT ? G_PL_SLANT_L : G_PL_LEFT;
}

/* A separator glyph drawn in `fg` over `bg`, inverse first switched off. */
static void pl_sep(pl_t *p, int fg, int bg, const char *glyph)
{
    pl_text(p, "\x1b[27m");
    pl_color(p, 38, fg);
    pl_color(p, 48, bg);
    pl_text(p, "%s", glyph);
}

void pl_seg(pl_t *p, int bg, int fg, const char *fmt, ...)
{
    if (p->bg != PL_NONE) {
        /* The separator: the old segment's colour as an arrow on the new
         * one's background. In the rounded style segments are separate
         * pills, so the old one is closed and a gap left. */
        if (p->style == PL_ROUND) {
            pl_sep(p, p->bg, PL_NONE, G_PL_ROUND_R);
            pl_text(p, " ");
            pl_sep(p, bg, PL_NONE, G_PL_ROUND_L);
        } else {
            pl_sep(p, p->bg, bg, right_sep(p->style));
        }
    } else if (p->style == PL_ROUND) {
        pl_sep(p, bg, PL_NONE, G_PL_ROUND_L);
    }
    pl_body(p, bg, fg);

    va_list ap;
    va_start(ap, fmt);
    pl_vtext(p, fmt, ap);
    va_end(ap);
    p->bg = bg;
}

void pl_rseg(pl_t *p, int bg, int fg, const char *fmt, ...)
{
    if (p->style == PL_ROUND) {
        if (p->bg != PL_NONE) {
            pl_sep(p, p->bg, PL_NONE, G_PL_ROUND_R);
            pl_text(p, " ");
        }
        pl_sep(p, bg, PL_NONE, G_PL_ROUND_L);
    } else {
        pl_sep(p, bg, p->bg, left_sep(p->style));
    }
    pl_body(p, bg, fg);

    va_list ap;
    va_start(ap, fmt);
    pl_vtext(p, fmt, ap);
    va_end(ap);
    p->bg = bg;
}

void pl_end(pl_t *p)
{
    if (p->bg != PL_NONE) {
        pl_text(p, "\x1b[0m");
        pl_color(p, 38, p->bg);
        pl_text(p, "%s" C_RESET, right_sep(p->style));
    }
    p->bg = PL_NONE;
}

void pl_rend(pl_t *p)
{
    /* Only the rounded style needs closing on the right: a pill's cap. */
    if (p->style == PL_ROUND && p->bg != PL_NONE) {
        pl_sep(p, p->bg, PL_NONE, G_PL_ROUND_R);
    }
    pl_text(p, C_RESET);
    p->bg = PL_NONE;
}

/* -- pixel art ------------------------------------------------------------- */

void ui_pixels(const char *const *rows, int nrows, int scale, uint32_t top, uint32_t bottom,
               int indent, const char *const *side, int nside)
{
    const int width  = (int)strlen(rows[0]) * scale;
    const int height = nrows * scale;
    const int lines  = (height + 1) / 2;

    /* The text beside the picture, if the terminal is wide enough for it;
     * otherwise under it. */
    int widest = 0;
    for (int i = 0; i < nside; i++) {
        const int w = side[i] != NULL ? ui_width(side[i]) : 0;
        widest      = w > widest ? w : widest;
    }
    const int beside = indent + width + 3 + widest < term_cols();

    for (int line = 0; line < lines || (beside && line < nside); line++) {
        /* A colour change costs a truecolor sequence of twenty-odd bytes, so
         * one is written only when the colours actually change - which, with
         * a gradient running down the rows, is about once a line rather than
         * once a cell. */
        static char out[4096];
        size_t      len = 0;
        out[0] = '\0';
        for (int i = 0; i < indent; i++) {
            put_str(out, sizeof(out), &len, " ");
        }
        if (line < lines) {
            const int y0 = 2 * line, y1 = 2 * line + 1;
            const uint32_t c0 = color_blend(bottom, top, (unsigned)(y0 * 255 / (height > 1 ? height - 1 : 1)));
            const uint32_t c1 = color_blend(bottom, top, (unsigned)(y1 * 255 / (height > 1 ? height - 1 : 1)));
            int state = -1; /* 0 nothing, 1 both, 2 top only, 3 bottom only */
            for (int x = 0; x < width; x++) {
                const int on0 = rows[y0 / scale][x / scale] == '#';
                const int on1 = y1 < height && rows[y1 / scale][x / scale] == '#';
                const int s   = on0 && on1 ? 1 : on0 ? 2 : on1 ? 3 : 0;
                if (s != state) {
                    char sgr[64];
                    if (s == 1) {
                        ksnprintf(sgr, sizeof(sgr), "\x1b[38;2;%u;%u;%u;48;2;%u;%u;%um",
                                  (c0 >> 16) & 0xFF, (c0 >> 8) & 0xFF, c0 & 0xFF,
                                  (c1 >> 16) & 0xFF, (c1 >> 8) & 0xFF, c1 & 0xFF);
                    } else if (s == 2 || s == 3) {
                        const uint32_t c = s == 2 ? c0 : c1;
                        ksnprintf(sgr, sizeof(sgr), "\x1b[49;38;2;%u;%u;%um", (c >> 16) & 0xFF,
                                  (c >> 8) & 0xFF, c & 0xFF);
                    } else {
                        ksnprintf(sgr, sizeof(sgr), "\x1b[49m");
                    }
                    put_str(out, sizeof(out), &len, sgr);
                    state = s;
                }
                if (s == 0) {
                    put_str(out, sizeof(out), &len, " ");
                } else {
                    ui_put_cp(out, sizeof(out), &len, s == 3 ? 0x2584 : 0x2580);
                }
            }
            put_str(out, sizeof(out), &len, C_RESET);
        } else {
            for (int x = 0; x < width; x++) {
                put_str(out, sizeof(out), &len, " ");
            }
        }
        term_puts(out);
        if (beside && line < nside && side[line] != NULL) {
            term_puts("   ");
            term_puts(side[line]);
        }
        term_puts("\n");
    }
    if (!beside) {
        for (int i = 0; i < nside; i++) {
            term_puts(i == 0 ? "\n" : "");
            for (int k = 0; k < indent; k++) {
                term_puts(" ");
            }
            term_puts(side[i] != NULL ? side[i] : "");
            term_puts("\n");
        }
    }
}

/* -- braille graphs -----------------------------------------------------------
 *
 * A braille cell is a 2 x 4 grid of dots, so a text row of them is a plot
 * four dots tall and two samples per cell wide - eight times the resolution
 * of one character per sample. Dots fill from the bottom up to each value. */

void ui_braille(char *buf, size_t cap, size_t *len, const uint64_t *v, int n, uint64_t max,
                int rows, int row)
{
    /* Bits for dots 1-4 down the left column and 5-8 down the right, listed
     * bottom up: the lowest dot first. */
    static const uint8_t left_bits[4]  = { 0x40, 0x04, 0x02, 0x01 };
    static const uint8_t right_bits[4] = { 0x80, 0x20, 0x10, 0x08 };
    const int levels = rows * 4;
    const int base   = (rows - 1 - row) * 4; /* dots below this text row */

    for (int i = 0; i < n; i += 2) {
        unsigned bits = 0;
        for (int side = 0; side < 2 && i + side < n; side++) {
            int level = max ? (int)(v[i + side] * (uint64_t)levels / max) : 0;
            if (v[i + side] > 0 && level == 0) {
                level = 1; /* anything at all shows as one dot */
            }
            level = level > levels ? levels : level;
            int here = level - base;
            here     = here < 0 ? 0 : here > 4 ? 4 : here;
            for (int d = 0; d < here; d++) {
                bits |= side ? right_bits[d] : left_bits[d];
            }
        }
        ui_put_cp(buf, cap, len, 0x2800 + bits);
    }
}
