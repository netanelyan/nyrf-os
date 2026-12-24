/* Text fields, for the apps that take typing: a search box, a key pasted
 * in, a message being written over several lines. See widgets.h.
 *
 * The text is one buffer and the cursor a byte offset into it, always on
 * the start of a character. Several lines are wrapped where they are drawn,
 * at the width they are drawn at, so the field keeps no layout that could
 * go stale: wrapping a message of a few hundred words is a few hundred
 * measurements, and only happens when it is drawn or a key moves between
 * lines. The app draws the box; the field draws the text, the selection
 * and the cursor inside the rectangle it is given. */

#include "widgets.h"

#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/string.h>

#define WRAP_MAX 1024 /* lines a field wraps into, at most */

static int starts[WRAP_MAX + 1]; /* the desktop's task alone draws: one buffer will do */

static int fsize(const textfield_t *f)
{
    return f->size > 0 ? f->size : 14;
}

int tf_line_h(const textfield_t *f)
{
    return fsize(f) * 10 / 7;
}

static int reserve(textfield_t *f, int need)
{
    if (need + 1 <= f->cap) {
        return 1;
    }
    int cap = f->cap > 0 ? f->cap : 64;
    while (cap < need + 1) {
        cap *= 2;
    }
    char *p = kmalloc((size_t)cap);
    if (p == NULL) {
        return 0;
    }
    memcpy(p, f->s, (size_t)f->n + 1);
    kfree(f->s);
    f->s   = p;
    f->cap = cap;
    return 1;
}

void tf_init(textfield_t *f, int multi, int max)
{
    memset(f, 0, sizeof(*f));
    f->multi  = multi;
    f->max    = max > 0 ? max : 4096;
    f->want_x = -1;
    f->s      = kmalloc(64);
    f->cap    = f->s != NULL ? 64 : 0;
    if (f->s != NULL) {
        f->s[0] = '\0';
    }
}

void tf_free(textfield_t *f)
{
    kfree(f->s);
    f->s   = NULL;
    f->cap = f->n = 0;
}

const char *tf_text(const textfield_t *f)
{
    return f->s != NULL ? f->s : "";
}

void tf_set(textfield_t *f, const char *s)
{
    if (f->s == NULL) {
        return;
    }
    f->n = 0;
    f->s[0] = '\0';
    f->cur = f->anchor = 0;
    f->scroll = 0;
    tf_insert(f, s, (int)strlen(s));
}

void tf_select_all(textfield_t *f)
{
    f->anchor = 0;
    f->cur    = f->n;
    f->want_x = -1;
    f->reveal = 1;
}

/* -- characters and words -------------------------------------------------------------- */

static int prev_char(const textfield_t *f, int i)
{
    if (i <= 0) {
        return 0;
    }
    i--;
    while (i > 0 && ((unsigned char)f->s[i] & 0xC0) == 0x80) {
        i--;
    }
    return i;
}

static int next_char(const textfield_t *f, int i)
{
    if (i >= f->n) {
        return f->n;
    }
    i++;
    while (i < f->n && ((unsigned char)f->s[i] & 0xC0) == 0x80) {
        i++;
    }
    return i;
}

static int is_word(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           ((unsigned char)c >= 0x80);
}

static int word_left(const textfield_t *f, int i)
{
    while (i > 0 && !is_word(f->s[i - 1])) {
        i--;
    }
    while (i > 0 && is_word(f->s[i - 1])) {
        i--;
    }
    return i;
}

static int word_right(const textfield_t *f, int i)
{
    while (i < f->n && !is_word(f->s[i])) {
        i++;
    }
    while (i < f->n && is_word(f->s[i])) {
        i++;
    }
    return i;
}

/* -- editing ----------------------------------------------------------------------------- */

static void sel_range(const textfield_t *f, int *a, int *b)
{
    *a = f->cur < f->anchor ? f->cur : f->anchor;
    *b = f->cur < f->anchor ? f->anchor : f->cur;
}

static void delete_range(textfield_t *f, int a, int b)
{
    if (b <= a) {
        return;
    }
    memmove(f->s + a, f->s + b, (size_t)(f->n - b) + 1);
    f->n -= b - a;
    f->cur = f->anchor = a;
}

void tf_insert(textfield_t *f, const char *s, int n)
{
    if (f->s == NULL) {
        return;
    }
    int a, b;
    sel_range(f, &a, &b);
    delete_range(f, a, b);
    /* What goes in: one line takes no line breaks, and nothing takes the
     * other control characters a paste can carry. */
    int keep = 0;
    for (int i = 0; i < n; i++) {
        const unsigned char ch = (unsigned char)s[i];
        keep += ch >= 0x20 || ch == '\t' || ch == '\n';
    }
    if (f->n + keep > f->max) {
        keep = f->max - f->n;
    }
    if (keep <= 0 || !reserve(f, f->n + keep)) {
        return;
    }
    memmove(f->s + f->cur + keep, f->s + f->cur, (size_t)(f->n - f->cur) + 1);
    int o = f->cur;
    for (int i = 0; i < n && o < f->cur + keep; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 0x20 && ch != '\t' && ch != '\n') {
            continue;
        }
        if (ch == '\t' || (ch == '\n' && !f->multi)) {
            ch = ' ';
        }
        f->s[o++] = (char)ch;
    }
    f->n += o - f->cur;
    f->s[f->n] = '\0';
    f->cur = f->anchor = o;
    /* A cut short paste may have split a character: back to its start. */
    while (f->cur > 0 && f->cur < f->n && ((unsigned char)f->s[f->cur] & 0xC0) == 0x80) {
        f->cur--;
    }
    f->anchor = f->cur;
    f->reveal = 1;
}

/* -- wrapping ---------------------------------------------------------------------------- */

/* The lines of the text at width w: starts[i] is where line i begins, and
 * starts[count] is the end. A line broken at a space keeps the space; one
 * broken at a new line does not show it. */
static int wrap(const textfield_t *f, int w)
{
    face_t   *face = face_regular;
    const int size = fsize(f);
    int       n    = 0, i = 0;
    starts[n++]    = 0;
    if (!f->multi) {
        starts[n] = f->n;
        return 1;
    }
    while (i < f->n && n < WRAP_MAX) {
        const int ls   = i;
        int       last = -1; /* after the last space that fits */
        int       j    = i;
        while (j < f->n && f->s[j] != '\n') {
            const int nj = next_char(f, j);
            if (text_width_n(face, size, f->s + ls, nj - ls, 0) > w && j > ls) {
                break;
            }
            if (f->s[j] == ' ') {
                last = nj;
            }
            j = nj;
        }
        if (j >= f->n) {
            break;
        }
        if (f->s[j] == '\n') {
            i = j + 1;
        } else {
            i = last > ls ? last : j;
        }
        starts[n++] = i;
    }
    starts[n] = f->n;
    return n;
}

/* The line the cursor (or offset at) is on. At a soft break the offset is
 * the next line's start. */
static int line_of(int count, int at)
{
    int l = 0;
    while (l + 1 < count && starts[l + 1] <= at) {
        l++;
    }
    return l;
}

/* The end of line l, without the new line or the space it was broken at. */
static int line_end(const textfield_t *f, int count, int l)
{
    int e = starts[l + 1];
    if (l + 1 < count && e > starts[l] && (f->s[e - 1] == '\n' || f->s[e - 1] == ' ')) {
        e--;
    } else if (l + 1 == count) {
        e = f->n;
    }
    return e;
}

static int x_of(const textfield_t *f, int ls, int at)
{
    if (f->secret) {
        return (at - ls) * text_width(face_regular, fsize(f), "\xE2\x80\xA2");
    }
    return text_width_n(face_regular, fsize(f), f->s + ls, at - ls, 0);
}

/* The offset on line [ls, le) nearest x. */
static int at_x(const textfield_t *f, int ls, int le, int x)
{
    int best = ls, bd = 1 << 30;
    for (int i = ls;; i = next_char(f, i)) {
        const int d = x_of(f, ls, i) - x;
        const int ad = d < 0 ? -d : d;
        if (ad < bd) {
            bd = ad, best = i;
        }
        if (i >= le || d > 0) {
            break;
        }
    }
    return best;
}

int tf_height(textfield_t *f, int w)
{
    return wrap(f, w) * tf_line_h(f);
}

/* -- keys ------------------------------------------------------------------------------------- */

static void move(textfield_t *f, int to, int extend)
{
    f->cur = to < 0 ? 0 : to > f->n ? f->n : to;
    if (!extend) {
        f->anchor = f->cur;
    }
    f->reveal = 1;
}

static void copy_selection(const textfield_t *f)
{
    int a, b;
    sel_range(f, &a, &b);
    if (b > a && !f->secret) {
        nysh_set_clipboard(f->s + a, (size_t)(b - a));
    }
}

int tf_key(textfield_t *f, const gui_event_t *e)
{
    if (e->type != GUI_KEY || f->s == NULL) {
        return TF_IGNORED;
    }
    const uint16_t k     = e->key;
    const int      shift = (e->mods & MOD_SHIFT) != 0, ctrl = (e->mods & MOD_CTRL) != 0;
    int            a, b;
    sel_range(f, &a, &b);
    if (k != KEY_UP && k != KEY_DOWN) {
        f->want_x = -1;
    }
    switch (k) {
    case '\n':
        if (f->multi && shift) {
            tf_insert(f, "\n", 1);
            return TF_CHANGED;
        }
        return TF_ENTER;
    case 0x1B:
        return TF_ESCAPE;
    case '\b':
    case 0x7F:
        if (b > a) {
            delete_range(f, a, b);
        } else if (ctrl || k == 0x7F) {
            delete_range(f, word_left(f, f->cur), f->cur);
        } else {
            delete_range(f, prev_char(f, f->cur), f->cur);
        }
        f->reveal = 1;
        return TF_CHANGED;
    case KEY_DELETE:
    case KEY_CTRL_DELETE:
        if (b > a) {
            delete_range(f, a, b);
        } else {
            delete_range(f, f->cur, k == KEY_CTRL_DELETE || ctrl ? word_right(f, f->cur) : next_char(f, f->cur));
        }
        f->reveal = 1;
        return TF_CHANGED;
    case KEY_LEFT:
        if (!shift && !ctrl && b > a) {
            move(f, a, 0);
        } else {
            move(f, ctrl ? word_left(f, f->cur) : prev_char(f, f->cur), shift);
        }
        return TF_MOVED;
    case KEY_RIGHT:
        if (!shift && !ctrl && b > a) {
            move(f, b, 0);
        } else {
            move(f, ctrl ? word_right(f, f->cur) : next_char(f, f->cur), shift);
        }
        return TF_MOVED;
    case KEY_CTRL_LEFT: move(f, word_left(f, f->cur), shift); return TF_MOVED;
    case KEY_CTRL_RIGHT: move(f, word_right(f, f->cur), shift); return TF_MOVED;
    case KEY_HOME:
    case KEY_END: {
        if (ctrl || !f->multi || f->wrap_w <= 0) {
            move(f, k == KEY_HOME ? 0 : f->n, shift);
            return TF_MOVED;
        }
        const int count = wrap(f, f->wrap_w), l = line_of(count, f->cur);
        move(f, k == KEY_HOME ? starts[l] : line_end(f, count, l), shift);
        return TF_MOVED;
    }
    case KEY_UP:
    case KEY_DOWN: {
        if (!f->multi || f->wrap_w <= 0) {
            return TF_IGNORED;
        }
        const int count = wrap(f, f->wrap_w), l = line_of(count, f->cur);
        const int to = l + (k == KEY_UP ? -1 : 1);
        if (to < 0 || to >= count) {
            /* Off the top or the bottom: the app's, unless the cursor can go to the very end. */
            if (to < 0 && f->cur > 0) {
                move(f, 0, shift);
                return TF_MOVED;
            }
            if (to >= count && f->cur < f->n) {
                move(f, f->n, shift);
                return TF_MOVED;
            }
            return TF_IGNORED;
        }
        if (f->want_x < 0) {
            f->want_x = x_of(f, starts[l], f->cur);
        }
        const int x = f->want_x;
        move(f, at_x(f, starts[to], line_end(f, count, to), x), shift);
        f->want_x = x;
        return TF_MOVED;
    }
    case 0x01: /* Ctrl+A */
        f->anchor = 0;
        f->cur    = f->n;
        return TF_MOVED;
    case 0x03: /* Ctrl+C */
        copy_selection(f);
        return TF_MOVED;
    case 0x18: /* Ctrl+X */
        copy_selection(f);
        if (b > a && !f->secret) {
            delete_range(f, a, b);
            return TF_CHANGED;
        }
        return TF_MOVED;
    case 0x16: { /* Ctrl+V */
        size_t      len;
        const char *clip = nysh_clipboard(&len);
        if (clip != NULL && len > 0) {
            tf_insert(f, clip, (int)len);
            return TF_CHANGED;
        }
        return TF_MOVED;
    }
    default:
        break;
    }
    if (k >= 0x20 && k < 0x7F && !ctrl) {
        const char ch = (char)k;
        tf_insert(f, &ch, 1);
        return TF_CHANGED;
    }
    return TF_IGNORED;
}

/* -- the mouse ---------------------------------------------------------------------------------- */

static int offset_at(textfield_t *f, rect_t r, int x, int y)
{
    const int lh = tf_line_h(f);
    if (!f->multi) {
        return at_x(f, 0, f->n, x - r.x + f->scroll);
    }
    const int count = wrap(f, r.w);
    int       l     = (y - r.y + f->scroll) / lh;
    l               = l < 0 ? 0 : l >= count ? count - 1 : l;
    return at_x(f, starts[l], line_end(f, count, l), x - r.x);
}

int tf_mouse(textfield_t *f, rect_t r, const gui_event_t *e)
{
    if (f->s == NULL) {
        return 0;
    }
    if (e->type == GUI_MOUSE_DOWN && rect_contains(r, e->x, e->y)) {
        const int at = offset_at(f, r, e->x, e->y);
        if (e->clicks >= 2) {
            /* A word, or the space between two. */
            int a = at, b = at;
            while (a > 0 && is_word(f->s[a - 1])) {
                a--;
            }
            while (b < f->n && is_word(f->s[b])) {
                b++;
            }
            f->anchor = a, f->cur = b;
        } else {
            move(f, at, (e->mods & MOD_SHIFT) != 0);
            f->drag = 1;
        }
        return 1;
    }
    if (e->type == GUI_MOUSE_MOVE && f->drag) {
        f->cur = offset_at(f, r, e->x, e->y);
        f->reveal = 1;
        return 1;
    }
    if (e->type == GUI_MOUSE_UP && f->drag) {
        f->drag = 0;
        return 1;
    }
    return 0;
}

/* -- drawing ---------------------------------------------------------------------------------------- */

static char dots[1024];

void tf_draw(canvas_t *c, textfield_t *f, rect_t r, const char *placeholder, int focused)
{
    if (f->s == NULL) {
        return;
    }
    const int      size = fsize(f), lh = tf_line_h(f);
    text_metrics_t m;
    text_metrics(face_regular, size, &m);
    canvas_t  cc = canvas_sub(c, r.x, r.y, r.w, r.h);
    int       a, b;
    sel_range(f, &a, &b);
    const uint32_t sel = gfx_rgba(ui_accent, 90);

    if (f->n == 0 && placeholder != NULL) {
        const int base = f->multi ? (lh + m.cap) / 2 : (r.h + m.cap) / 2;
        text_draw_ex(&cc, face_regular, size, 0, base, GFX_RGB(UI_TEXT3), placeholder, 0, r.w);
    }

    if (!f->multi) {
        const char *shown = f->s;
        if (f->secret) {
            int k = 0;
            for (int i = 0; i < f->n && k + 3 < (int)sizeof(dots); i++) {
                memcpy(dots + k, "\xE2\x80\xA2", 3);
                k += 3;
            }
            dots[k] = '\0';
            shown   = dots;
        }
        const int cx = x_of(f, 0, f->cur);
        if (cx - f->scroll > r.w - 4) {
            f->scroll = cx - r.w + 4;
        } else if (cx - f->scroll < 0) {
            f->scroll = cx;
        }
        f->scroll   = f->scroll < 0 ? 0 : f->scroll;
        const int base = (r.h + m.cap) / 2;
        if (b > a) {
            const int x0 = x_of(f, 0, a) - f->scroll, x1 = x_of(f, 0, b) - f->scroll;
            gfx_fill(&cc, x0, base - m.ascent, x1 - x0, m.ascent + m.descent, sel);
        }
        text_draw(&cc, face_regular, size, -f->scroll, base, GFX_RGB(UI_TEXT), shown);
        if (focused) {
            gfx_fill(&cc, cx - f->scroll, base - m.ascent, 2, m.ascent + m.descent, GFX_RGB(ui_accent));
        }
        return;
    }

    f->wrap_w      = r.w;
    f->view_h      = r.h;
    const int count = wrap(f, r.w);
    const int cl    = line_of(count, f->cur);
    if (f->reveal) {
        if (cl * lh < f->scroll) {
            f->scroll = cl * lh;
        } else if ((cl + 1) * lh > f->scroll + r.h) {
            f->scroll = (cl + 1) * lh - r.h;
        }
        f->reveal = 0;
    }
    const int max = count * lh - r.h;
    f->scroll     = f->scroll > max ? max : f->scroll;
    f->scroll     = f->scroll < 0 ? 0 : f->scroll;
    static char line[2048];
    for (int l = f->scroll / lh; l < count; l++) {
        const int top = l * lh - f->scroll;
        if (top > r.h) {
            break;
        }
        const int ls = starts[l], le = line_end(f, count, l);
        const int base = top + (lh + m.cap) / 2;
        if (b > a && b > ls && a <= le) {
            const int s0 = a > ls ? a : ls, s1 = b < le ? b : le;
            const int x0 = x_of(f, ls, s0);
            int       x1 = x_of(f, ls, s1);
            if (b > le && l + 1 < count) {
                x1 += 6; /* the line break, selected */
            }
            gfx_fill(&cc, x0, top + 1, x1 - x0, lh - 2, sel);
        }
        int n = le - ls < (int)sizeof(line) - 1 ? le - ls : (int)sizeof(line) - 1;
        memcpy(line, f->s + ls, (size_t)n);
        line[n] = '\0';
        text_draw(&cc, face_regular, size, 0, base, GFX_RGB(UI_TEXT), line);
        if (focused && l == cl) {
            gfx_fill(&cc, x_of(f, ls, f->cur), base - m.ascent, 2, m.ascent + m.descent, GFX_RGB(ui_accent));
        }
    }
}
