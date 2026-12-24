/* Markdown, laid out and drawn. See markdown.h.
 *
 * Two levels, as CommonMark has them. The block level walks lines: a fence
 * opens code, # a heading, > a quote, -, * or 1. a list item, a line of
 * pipes over a line of dashes a table; anything else gathers into a
 * paragraph until a blank line. Quotes and list items hold blocks of their
 * own, so their lines are stripped of the marker and walked again, at an
 * indent. The inline level reads a paragraph into tokens - text, runs of
 * * _ ~ that may open or close emphasis, code spans, the two ends of a link
 * - then pairs the delimiters, innermost first, the way CommonMark's
 * algorithm does (without its rule of three), and lays the words out,
 * breaking lines where the next word would not fit.
 *
 * What comes out is runs (a piece of a line, one style) and boxes
 * (backgrounds and marks), both in the document's coordinates. Colours are
 * kept as roles and looked up when drawn, so the document follows the
 * palette; a change of width needs a new layout. */

#include "markdown.h"

#include <kernel/font.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/string.h>

enum { FONT_REG, FONT_BOLD, FONT_MONO };

#define RF_ITALIC 0x01
#define RF_STRIKE 0x02
#define RF_LINK   0x04
#define RF_CODE   0x08

/* Colour roles: the style's, then a code block's classes. */
enum { R_TEXT, R_MUTED, R_LINK, R_CODE, S_TEXT, S_KEY, S_TYPE, S_STR, S_COM, S_NUM, S_FUNC, S_PUNCT, R_COUNT };

typedef struct {
    int32_t  x, y; /* y: the baseline */
    uint32_t off, len;
    int16_t  w, link;
    uint8_t  font, size, flags, role;
    int16_t  code; /* the inline code span it belongs to, for joining its pieces; -1 */
} run_t;

enum { BX_CODE, BX_INLINE, BX_QUOTE, BX_RULE, BX_DOT, BX_RING, BX_SQUARE, BX_LINE, BX_HEAD, BX_COPY };

typedef struct {
    int32_t x, y, w, h;
    uint8_t kind;
    int16_t block;
} box_t;

typedef struct {
    uint32_t off, len;
} span_t;

struct md_doc {
    md_style_t st;
    int        width, height, widest;
    run_t     *runs;
    int        nruns, cruns;
    box_t     *boxes;
    int        nboxes, cboxes;
    char      *store;
    size_t     nstore, cstore;
    span_t    *links;
    int        nlinks, clinks;
    span_t    *codes;
    int        ncodes, ccodes;
    int        oom;
    int        measure; /* laying out only to know how wide: nothing kept */
    int        spans;   /* inline code spans so far */
};

/* -- storage ------------------------------------------------------------------------------- */

static void *grow(md_doc_t *d, void *p, int *cap, int need, size_t elem)
{
    if (need <= *cap) {
        return p;
    }
    int c = *cap > 0 ? *cap * 2 : 32;
    while (c < need) {
        c *= 2;
    }
    void *q = kmalloc((size_t)c * elem);
    if (q == NULL) {
        d->oom = 1;
        return p;
    }
    if (p != NULL) {
        memcpy(q, p, (size_t)*cap * elem);
        kfree(p);
    }
    *cap = c;
    return q;
}

static uint32_t put(md_doc_t *d, const char *s, size_t n)
{
    if (d->nstore + n + 1 > d->cstore) {
        size_t c = d->cstore > 0 ? d->cstore * 2 : 1024;
        while (c < d->nstore + n + 1) {
            c *= 2;
        }
        char *q = kmalloc(c);
        if (q == NULL) {
            d->oom = 1;
            return (uint32_t)d->nstore;
        }
        if (d->store != NULL) {
            memcpy(q, d->store, d->nstore);
            kfree(d->store);
        }
        d->store  = q;
        d->cstore = c;
    }
    memcpy(d->store + d->nstore, s, n);
    const uint32_t at = (uint32_t)d->nstore;
    d->nstore += n;
    d->store[d->nstore] = '\0';
    return at;
}

static box_t *add_box(md_doc_t *d, int kind, int x, int y, int w, int h)
{
    if (d->measure) {
        return NULL;
    }
    d->boxes = grow(d, d->boxes, &d->cboxes, d->nboxes + 1, sizeof(box_t));
    if (d->nboxes >= d->cboxes) {
        return NULL;
    }
    box_t *b = &d->boxes[d->nboxes++];
    *b       = (box_t){ .x = x, .y = y, .w = w, .h = h, .kind = (uint8_t)kind, .block = -1 };
    return b;
}

static int add_span(md_doc_t *d, span_t **arr, int *n, int *cap, const char *s, size_t len, int nul)
{
    if (d->measure) {
        return -1;
    }
    *arr = grow(d, *arr, cap, *n + 1, sizeof(span_t));
    if (*n >= *cap) {
        return -1;
    }
    const uint32_t off = put(d, s, len);
    if (nul) {
        put(d, "", 0); /* put() keeps a NUL after what it adds; the next put would overwrite it */
        d->nstore++;
    }
    (*arr)[*n] = (span_t){ off, (uint32_t)len };
    return (*n)++;
}

/* -- measuring ------------------------------------------------------------------------------- */

static face_t *face_of(int font)
{
    return font == FONT_BOLD ? face_bold : face_regular;
}

/* Code is set in JetBrains Mono (DESIGN.md 4), loaded the first time any
 * is drawn, at 13 px in cells 8 px apart - the bitmap font's own width, so
 * that the layout is the same whichever draws it. Without the face the
 * bitmap font draws instead. */
#define MONO_SIZE 13

static face_t *mono_face(void)
{
    static face_t *f;
    static int     tried;
    if (!tried) {
        tried = 1;
        f     = face_load("/usr/share/fonts/JetBrainsMono-Regular.ttf");
    }
    return f;
}

static int utf8_chars(const char *s, int n)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        k += ((unsigned char)s[i] & 0xC0) != 0x80;
    }
    return k;
}

static int width_of(int font, int size, const char *s, int n, int flags)
{
    if (font == FONT_MONO) {
        return utf8_chars(s, n) * ui_mono_width();
    }
    return text_width_n(face_of(font), size, s, n, (flags & RF_ITALIC) ? TEXT_ITALIC : 0);
}

static int line_h(int size)
{
    return size * 16 / 10;
}

/* -- inline layout ------------------------------------------------------------------------------ */

typedef struct {
    md_doc_t *d;
    int       x0, w;    /* the box lines are laid in */
    int       y;        /* the current line's top */
    int       lh, base; /* line height, and the baseline's place in it */
    int       size, font, role, flags;
    int       x;        /* the pen */
    int       first_run, first_box;
    int       align;    /* 0 left, 1 centre, 2 right */
    int       space;    /* a space is due before the next word */
    int       lines;
    int       used;     /* anything on the current line */
} il_t;

static void il_begin(il_t *L, md_doc_t *d, int x, int y, int w, int size, int font, int role)
{
    memset(L, 0, sizeof(*L));
    L->d    = d;
    L->x0   = x;
    L->x    = x;
    L->w    = w > 8 ? w : 8;
    L->y    = y;
    L->size = size;
    L->font = font;
    L->role = role;
    L->lh   = line_h(size);
    text_metrics_t m;
    text_metrics(face_regular, size, &m);
    L->base      = (L->lh + m.cap) / 2;
    L->first_run = d->nruns;
    L->first_box = d->nboxes;
}

static void il_newline(il_t *L)
{
    md_doc_t *d   = L->d;
    const int end = L->x;
    if (end > d->widest) {
        d->widest = end;
    }
    if (L->align != 0 && !d->measure) {
        const int shift = L->align == 1 ? (L->x0 + L->w - end) / 2 : L->x0 + L->w - end;
        for (int i = L->first_run; i < d->nruns && shift > 0; i++) {
            d->runs[i].x += shift;
        }
        for (int i = L->first_box; i < d->nboxes && shift > 0; i++) {
            d->boxes[i].x += shift;
        }
    }
    L->y += L->lh;
    L->x         = L->x0;
    L->space     = 0;
    L->used      = 0;
    L->first_run = d->nruns;
    L->first_box = d->nboxes;
    L->lines++;
}

/* One piece, already known to fit (or alone on its line), at the pen. */
static void il_put(il_t *L, const char *s, int n, int w, int font, int flags, int role, int link, int code)
{
    md_doc_t *d = L->d;
    if (d->measure) {
        L->x += w;
        L->used = 1;
        return;
    }
    run_t *last = d->nruns > L->first_run ? &d->runs[d->nruns - 1] : NULL;
    const uint32_t off = put(d, s, (size_t)n);
    if (last != NULL && last->font == font && last->flags == flags && last->role == role && last->link == link &&
        last->code == code && last->off + last->len == off && last->x + last->w == L->x) {
        last->len += (uint32_t)n;
        last->w = (int16_t)(last->w + w);
    } else {
        d->runs = grow(d, d->runs, &d->cruns, d->nruns + 1, sizeof(run_t));
        if (d->nruns >= d->cruns) {
            return;
        }
        d->runs[d->nruns++] = (run_t){ .x = L->x, .y = L->y + L->base, .off = off, .len = (uint32_t)n, .w = (int16_t)w,
                                       .link = (int16_t)link, .font = (uint8_t)font, .size = (uint8_t)L->size,
                                       .flags = (uint8_t)flags, .role = (uint8_t)role, .code = (int16_t)code };
    }
    if (flags & RF_CODE) {
        /* The span's background: one box, grown as its words are placed. */
        box_t *b = d->nboxes > L->first_box ? &d->boxes[d->nboxes - 1] : NULL;
        if (b != NULL && b->kind == BX_INLINE && b->block == code && b->x + b->w - 3 == L->x) {
            b->w += w;
        } else {
            b = add_box(d, BX_INLINE, L->x - 3, L->y + 2, w + 6, L->lh - 3);
            if (b != NULL) {
                b->block = (int16_t)code;
            }
        }
    }
    L->x += w;
    L->used = 1;
}

/* A word: on this line after a space if it fits, else on the next; a word
 * longer than a whole line is broken where it must be. */
static void il_word(il_t *L, const char *s, int n, int font, int flags, int role, int link, int code)
{
    if (n <= 0) {
        return;
    }
    const int size = L->size;
    int       w    = width_of(font, size, s, n, flags);
    int       sw   = L->space && L->used ? width_of(font, size, " ", 1, flags) : 0;
    if (L->used && L->x + sw + w > L->x0 + L->w) {
        il_newline(L);
        sw = 0;
    }
    if (sw > 0) {
        /* Joined to the word before when they are one style - a link's
         * underline goes on under it - and only a gap when not. */
        const md_doc_t *d    = L->d;
        const run_t    *last = !d->measure && d->nruns > L->first_run ? &d->runs[d->nruns - 1] : NULL;
        if (last != NULL && last->font == font && last->flags == flags && last->role == role && last->link == link &&
            last->code == code) {
            il_put(L, " ", 1, sw, font, flags, role, link, code);
        } else {
            L->x += sw;
        }
    }
    L->space = 0;
    while (w > L->x0 + L->w - L->x && n > 0) {
        /* Too long for what is left of the line: as much as fits. */
        int fit = 0;
        for (int i = 1; i <= n; i++) {
            if (i < n && ((unsigned char)s[i] & 0xC0) == 0x80) {
                continue;
            }
            if (width_of(font, size, s, i, flags) > L->x0 + L->w - L->x) {
                break;
            }
            fit = i;
        }
        if (fit == 0) {
            if (L->used) {
                il_newline(L);
                continue;
            }
            fit = 1;
            while (fit < n && ((unsigned char)s[fit] & 0xC0) == 0x80) {
                fit++;
            }
        }
        il_put(L, s, fit, width_of(font, size, s, fit, flags), font, flags, role, link, code);
        il_newline(L);
        s += fit, n -= fit;
        w = width_of(font, size, s, n, flags);
    }
    if (n > 0) {
        il_put(L, s, n, w, font, flags, role, link, code);
    }
}

static int is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static int is_punct(char c)
{
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

/* Text in words, a space wherever there was white space. */
static void il_text(il_t *L, const char *s, int n, int font, int flags, int role, int link, int code)
{
    int i = 0;
    while (i < n) {
        if (is_space(s[i])) {
            L->space = 1;
            i++;
            continue;
        }
        int j = i;
        while (j < n && !is_space(s[j])) {
            j++;
        }
        il_word(L, s + i, j - i, font, flags, role, link, code);
        i = j;
    }
}

static int il_end(il_t *L)
{
    if (L->used || L->lines == 0) {
        il_newline(L);
    }
    return L->lines * L->lh;
}

/* -- inline tokens --------------------------------------------------------------------------------- */

enum { T_TEXT, T_DELIM, T_CODE, T_LSTART, T_LEND, T_BREAK };

typedef struct {
    uint8_t     kind, ch, can_open, can_close;
    int16_t     cnt;
    int         link;
    const char *p;
    int         n;
} tok_t;

typedef struct {
    int open, close, bit;
} pair_t;

typedef struct {
    tok_t  *t;
    int     n, cap;
    pair_t *pairs;
    int     np, pcap;
    int     oom;
} toks_t;

static tok_t *tok(md_doc_t *d, toks_t *T, int kind, const char *p, int n)
{
    T->t = grow(d, T->t, &T->cap, T->n + 1, sizeof(tok_t));
    if (T->n >= T->cap) {
        T->oom = 1;
        return NULL;
    }
    tok_t *k = &T->t[T->n++];
    *k       = (tok_t){ .kind = (uint8_t)kind, .p = p, .n = n, .link = -1 };
    return k;
}

static int starts_with(const char *s, int n, const char *p)
{
    const int k = (int)strlen(p);
    return n >= k && memcmp(s, p, (size_t)k) == 0;
}

/* Where the link whose text opens at s[0] == '[' ends: *close is the ']',
 * *url and *ulen what is between the parentheses, *after past them. */
static int find_link(const char *s, int n, int *close, const char **url, int *ulen, int *after)
{
    int depth = 0, i = 0;
    for (; i < n; i++) {
        if (s[i] == '\\') {
            i++;
        } else if (s[i] == '`') {
            /* A code span's brackets are not the link's. */
            int j = i + 1;
            while (j < n && s[j] != '`') {
                j++;
            }
            i = j < n ? j : i;
        } else if (s[i] == '[') {
            depth++;
        } else if (s[i] == ']' && --depth == 0) {
            break;
        } else if (s[i] == '\n' && i + 1 < n && s[i + 1] == '\n') {
            return 0;
        }
    }
    if (i >= n - 1 || s[i + 1] != '(') {
        return 0;
    }
    *close  = i;
    int j   = i + 2, par = 1;
    for (; j < n; j++) {
        if (s[j] == '\\') {
            j++;
        } else if (s[j] == '(') {
            par++;
        } else if (s[j] == ')' && --par == 0) {
            break;
        } else if (s[j] == '\n') {
            return 0;
        }
    }
    if (j >= n) {
        return 0;
    }
    const char *u = s + i + 2;
    int         l = j - (i + 2);
    while (l > 0 && *u == ' ') {
        u++, l--;
    }
    /* A title after the address: "url "title"" - the address is the first word. */
    for (int k = 0; k < l; k++) {
        if (u[k] == ' ') {
            l = k;
            break;
        }
    }
    if (l >= 2 && u[0] == '<' && u[l - 1] == '>') {
        u++, l -= 2;
    }
    *url   = u;
    *ulen  = l;
    *after = j + 1;
    return 1;
}

/* A bare address from s: how long it is, its last stops and unmatched
 * closing parentheses left to the sentence. */
static int bare_url(const char *s, int n)
{
    int i = 0, par = 0;
    while (i < n && !is_space(s[i]) && s[i] != '<' && s[i] != '`') {
        par += s[i] == '(' ? 1 : s[i] == ')' ? -1 : 0;
        i++;
    }
    while (i > 0 && (s[i - 1] == '.' || s[i - 1] == ',' || s[i - 1] == ':' || s[i - 1] == ';' || s[i - 1] == '!' ||
                     s[i - 1] == '?' || s[i - 1] == '\'' || s[i - 1] == '"' || s[i - 1] == '*' || s[i - 1] == '_' ||
                     (s[i - 1] == ')' && par < 0))) {
        par += s[i - 1] == ')' ? 1 : 0;
        i--;
    }
    return i;
}

static const struct {
    const char *name, *text;
} entities[] = { { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&#39;", "'" },
                 { "&apos;", "'" }, { "&nbsp;", " " }, { "&mdash;", "\xE2\x80\x94" }, { "&ndash;", "\xE2\x80\x93" },
                 { "&hellip;", "\xE2\x80\xA6" }, { "&copy;", "\xC2\xA9" }, { "&rarr;", "\xE2\x86\x92" } };

static void tokenize(md_doc_t *d, toks_t *T, const char *s, int n)
{
    int ts = 0, i = 0;
    int lend[8], lresume[8], nl = 0; /* links open: where their text ends, where to go on */
#define FLUSH()                                   \
    do {                                          \
        if (i > ts) {                             \
            tok(d, T, T_TEXT, s + ts, i - ts);    \
        }                                         \
    } while (0)
    while (i < n && !T->oom) {
        if (nl > 0 && i == lend[nl - 1]) {
            FLUSH();
            tok(d, T, T_LEND, NULL, 0);
            i  = lresume[--nl];
            ts = i;
            continue;
        }
        const char c = s[i];
        if (c == '\\' && i + 1 < n && (s[i + 1] == '\n' || is_punct(s[i + 1]))) {
            FLUSH();
            if (s[i + 1] == '\n') {
                tok(d, T, T_BREAK, NULL, 0);
            } else {
                tok(d, T, T_TEXT, s + i + 1, 1);
            }
            i += 2;
            ts = i;
            continue;
        }
        if (c == '`') {
            int k = 0;
            while (i + k < n && s[i + k] == '`') {
                k++;
            }
            int j = i + k, found = -1;
            while (j < n) {
                if (s[j] == '`') {
                    int m = 0;
                    while (j + m < n && s[j + m] == '`') {
                        m++;
                    }
                    if (m == k) {
                        found = j;
                        break;
                    }
                    j += m;
                } else {
                    j++;
                }
            }
            if (found < 0) {
                i += k;
                continue;
            }
            FLUSH();
            const char *p = s + i + k;
            int         l = found - (i + k);
            if (l >= 2 && p[0] == ' ' && p[l - 1] == ' ') {
                p++, l -= 2;
            }
            tok(d, T, T_CODE, p, l);
            i  = found + k;
            ts = i;
            continue;
        }
        if (c == '*' || c == '_' || c == '~') {
            int k = 0;
            while (i + k < n && s[i + k] == c) {
                k++;
            }
            const char prev = i > 0 ? s[i - 1] : ' ', next = i + k < n ? s[i + k] : ' ';
            const int  left  = !is_space(next) && (!is_punct(next) || is_space(prev) || is_punct(prev));
            const int  right = !is_space(prev) && (!is_punct(prev) || is_space(next) || is_punct(next));
            if (c == '~' && k != 2) {
                i += k;
                continue;
            }
            FLUSH();
            tok_t *t = tok(d, T, T_DELIM, s + i, k);
            if (t != NULL) {
                t->ch  = (uint8_t)c;
                t->cnt = (int16_t)k;
                if (c == '_') {
                    t->can_open  = left && (!right || is_punct(prev));
                    t->can_close = right && (!left || is_punct(next));
                } else {
                    t->can_open  = left;
                    t->can_close = right;
                }
            }
            i += k;
            ts = i;
            continue;
        }
        if ((c == '[' || (c == '!' && i + 1 < n && s[i + 1] == '[')) && nl < 8) {
            const int   at = c == '!' ? i + 1 : i;
            int         close, ulen, after;
            const char *url;
            if (find_link(s + at, n - at, &close, &url, &ulen, &after)) {
                FLUSH();
                tok_t *t = tok(d, T, T_LSTART, NULL, 0);
                if (t != NULL) {
                    t->link = add_span(d, &d->links, &d->nlinks, &d->clinks, url, (size_t)ulen, 1);
                }
                lend[nl]    = at + close;
                lresume[nl] = at + after;
                nl++;
                i  = at + 1;
                ts = i;
                continue;
            }
        }
        if (c == '<') {
            int j = i + 1;
            while (j < n && s[j] != '>' && !is_space(s[j]) && s[j] != '<') {
                j++;
            }
            if (j < n && s[j] == '>') {
                const char *u = s + i + 1;
                const int   l = j - i - 1;
                if (starts_with(u, l, "http://") || starts_with(u, l, "https://") || starts_with(u, l, "mailto:")) {
                    FLUSH();
                    tok_t *t = tok(d, T, T_LSTART, NULL, 0);
                    if (t != NULL) {
                        t->link = add_span(d, &d->links, &d->nlinks, &d->clinks, u, (size_t)l, 1);
                    }
                    tok(d, T, T_TEXT, u, l);
                    tok(d, T, T_LEND, NULL, 0);
                    i  = j + 1;
                    ts = i;
                    continue;
                }
                if (l >= 2 && (u[0] | 0x20) == 'b' && (u[1] | 0x20) == 'r' && (l == 2 || u[2] == '/' || u[2] == ' ')) {
                    FLUSH();
                    tok(d, T, T_BREAK, NULL, 0);
                    i  = j + 1;
                    ts = i;
                    continue;
                }
            }
        }
        if (c == 'h' && (i == 0 || is_space(s[i - 1]) || s[i - 1] == '(') && nl == 0 &&
            (starts_with(s + i, n - i, "https://") || starts_with(s + i, n - i, "http://"))) {
            const int l = bare_url(s + i, n - i);
            if (l > 8) {
                FLUSH();
                tok_t *t = tok(d, T, T_LSTART, NULL, 0);
                if (t != NULL) {
                    t->link = add_span(d, &d->links, &d->nlinks, &d->clinks, s + i, (size_t)l, 1);
                }
                tok(d, T, T_TEXT, s + i, l);
                tok(d, T, T_LEND, NULL, 0);
                i += l;
                ts = i;
                continue;
            }
        }
        if (c == '&') {
            int done = 0;
            for (unsigned e = 0; e < sizeof(entities) / sizeof(entities[0]) && !done; e++) {
                if (starts_with(s + i, n - i, entities[e].name)) {
                    FLUSH();
                    tok(d, T, T_TEXT, entities[e].text, (int)strlen(entities[e].text));
                    i += (int)strlen(entities[e].name);
                    ts   = i;
                    done = 1;
                }
            }
            if (done) {
                continue;
            }
        }
        if (c == ' ' && i + 1 < n && s[i + 1] == ' ') {
            /* Two spaces or more, then a new line: a break. */
            int j = i;
            while (j < n && s[j] == ' ') {
                j++;
            }
            if (j < n && s[j] == '\n') {
                FLUSH();
                tok(d, T, T_BREAK, NULL, 0);
                i  = j + 1;
                ts = i;
                continue;
            }
        }
        i++;
    }
    FLUSH();
    while (nl > 0) {
        tok(d, T, T_LEND, NULL, 0);
        nl--;
    }
#undef FLUSH
}

/* Pairs each closing delimiter with the nearest opener of its kind before it. */
static void pair_up(md_doc_t *d, toks_t *T)
{
    for (int c = 0; c < T->n; c++) {
        tok_t *cl = &T->t[c];
        if (cl->kind != T_DELIM || !cl->can_close) {
            continue;
        }
        while (cl->cnt > 0) {
            int o = c - 1;
            while (o >= 0 && !(T->t[o].kind == T_DELIM && T->t[o].ch == cl->ch && T->t[o].can_open && T->t[o].cnt > 0)) {
                o--;
            }
            if (o < 0) {
                break;
            }
            const int use = cl->cnt >= 2 && T->t[o].cnt >= 2 ? 2 : 1;
            if (cl->ch == '~' && use != 2) {
                break;
            }
            T->pairs = grow(d, T->pairs, &T->pcap, T->np + 1, sizeof(pair_t));
            if (T->np >= T->pcap) {
                return;
            }
            T->pairs[T->np++] = (pair_t){ o, c, cl->ch == '~' ? RF_STRIKE : use == 2 ? 0x100 : RF_ITALIC };
            T->t[o].cnt = (int16_t)(T->t[o].cnt - use);
            cl->cnt     = (int16_t)(cl->cnt - use);
            for (int k = o + 1; k < c; k++) {
                if (T->t[k].kind == T_DELIM) {
                    T->t[k].can_open = 0;
                }
            }
        }
    }
}

/* A paragraph's text, laid out from the pen of L. */
static void il_markdown(il_t *L, const char *s, int n)
{
    md_doc_t *d = L->d;
    toks_t    T = { 0 };
    tokenize(d, &T, s, n);
    pair_up(d, &T);
    int link = -1;
    for (int k = 0; k < T.n; k++) {
        const tok_t *t     = &T.t[k];
        int          flags = L->flags, bold = 0;
        for (int p = 0; p < T.np; p++) {
            if (T.pairs[p].open < k && k < T.pairs[p].close) {
                if (T.pairs[p].bit == 0x100) {
                    bold = 1;
                } else {
                    flags |= T.pairs[p].bit;
                }
            }
        }
        const int font = bold ? FONT_BOLD : L->font;
        const int role = link >= 0 || (link == -2) ? R_LINK : L->role;
        if (link != -1) {
            flags |= RF_LINK;
        }
        switch (t->kind) {
        case T_TEXT: il_text(L, t->p, t->n, font, flags, role, link >= 0 ? link : -1, -1); break;
        case T_DELIM:
            if (t->cnt > 0) {
                il_word(L, t->p, t->cnt, font, flags, role, link >= 0 ? link : -1, -1);
            }
            break;
        case T_CODE: {
            const int id = d->spans++;
            il_text(L, t->p, t->n, FONT_MONO, (flags & ~RF_ITALIC) | RF_CODE, link != -1 ? R_LINK : R_CODE,
                    link >= 0 ? link : -1, id);
            break;
        }
        case T_LSTART: link = t->link >= 0 ? t->link : -2; break;
        case T_LEND: link = -1; break;
        case T_BREAK: il_newline(L); break;
        default: break;
        }
    }
    kfree(T.t);
    kfree(T.pairs);
}

/* -- code ------------------------------------------------------------------------------------------- */

enum { LANG_NONE, LANG_C, LANG_HASH, LANG_SQL, LANG_JSON };

static int lang_of(const char *s, int n)
{
    static const char *const c[] = { "c", "h", "cpp", "c++", "cc", "hpp", "js", "javascript", "jsx", "ts", "typescript",
                                     "tsx", "java", "go", "rust", "rs", "cs", "csharp", "swift", "kotlin", "kt", "scala",
                                     "dart", "php", "zig", "asm", "nasm", "glsl", "css", "scss", "objc", "nysh" };
    static const char *const h[] = { "py", "python", "sh", "bash", "shell", "zsh", "console", "ruby", "rb", "yaml",
                                     "yml", "toml", "perl", "r", "make", "makefile", "dockerfile", "ini", "conf",
                                     "powershell", "ps1", "nim", "elixir", "ex", "julia" };
    static const char *const q[] = { "sql", "lua", "haskell", "hs", "elm" };
    char lang[24];
    int  k = 0;
    for (; k < n && k < 23; k++) {
        lang[k] = (char)(s[k] >= 'A' && s[k] <= 'Z' ? s[k] + 32 : s[k]);
    }
    lang[k] = '\0';
    for (unsigned i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        if (strcmp(lang, c[i]) == 0) {
            return LANG_C;
        }
    }
    for (unsigned i = 0; i < sizeof(h) / sizeof(h[0]); i++) {
        if (strcmp(lang, h[i]) == 0) {
            return LANG_HASH;
        }
    }
    for (unsigned i = 0; i < sizeof(q) / sizeof(q[0]); i++) {
        if (strcmp(lang, q[i]) == 0) {
            return LANG_SQL;
        }
    }
    return strcmp(lang, "json") == 0 || strcmp(lang, "jsonc") == 0 ? LANG_JSON : LANG_NONE;
}

static const char *const keywords[] = {
    "if", "else", "for", "while", "do", "return", "switch", "case", "default", "break", "continue", "goto",
    "struct", "union", "enum", "typedef", "static", "const", "extern", "sizeof", "inline", "volatile", "class",
    "public", "private", "protected", "new", "delete", "this", "try", "catch", "throw", "finally", "import",
    "export", "from", "package", "func", "fn", "let", "var", "mut", "val", "def", "lambda", "async", "await",
    "yield", "function", "interface", "implements", "extends", "type", "impl", "trait", "match", "where", "use",
    "pub", "mod", "crate", "self", "super", "null", "true", "false", "nil", "None", "True", "False", "and", "or",
    "not", "in", "is", "with", "as", "pass", "raise", "except", "elif", "global", "assert", "then", "fi", "done",
    "esac", "local", "echo", "export", "unsafe", "defer", "go", "chan", "select", "end", "begin", "module",
    "namespace", "template", "typename", "virtual", "override", "constexpr", "nullptr", "undefined", "of",
    "SELECT", "FROM", "WHERE", "INSERT", "INTO", "VALUES", "UPDATE", "SET", "DELETE", "CREATE", "TABLE", "JOIN",
    "ON", "AND", "OR", "NOT", "NULL", "ORDER", "BY", "GROUP", "LIMIT", "AS", "PRIMARY", "KEY", "local", "elseif",
};
static const char *const types[] = { "void", "char", "short", "int", "long", "unsigned", "signed", "float", "double",
                                     "bool", "size_t", "ssize_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t",
                                     "int8_t", "int16_t", "int32_t", "int64_t", "uintptr_t", "string", "String",
                                     "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "f32", "f64", "usize",
                                     "isize", "str", "byte", "rune", "Vec", "Option", "Result", "Self", "auto",
                                     "boolean", "number", "any", "dict", "list", "tuple", "set", "INTEGER", "TEXT",
                                     "VARCHAR" };

static int listed(const char *const *list, int count, const char *s, int n)
{
    for (int i = 0; i < count; i++) {
        if ((int)strlen(list[i]) == n && memcmp(list[i], s, (size_t)n) == 0) {
            return 1;
        }
    }
    return 0;
}

static int ident(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$';
}

/* The class of each byte of a line; *state carries a block comment over lines. */
static void highlight(const char *s, int n, int lang, int *state, uint8_t *cls)
{
    if (lang == LANG_NONE) {
        memset(cls, S_TEXT, (size_t)n);
        return;
    }
    int i = 0;
    while (i < n) {
        if (*state == 1) {
            const int start = i;
            while (i < n && !(s[i] == '*' && i + 1 < n && s[i + 1] == '/')) {
                i++;
            }
            if (i < n) {
                i += 2, *state = 0;
            }
            memset(cls + start, S_COM, (size_t)(i - start));
            continue;
        }
        const char c = s[i];
        if ((lang == LANG_C && c == '/' && i + 1 < n && s[i + 1] == '/') ||
            (lang == LANG_HASH && c == '#') || (lang == LANG_SQL && c == '-' && i + 1 < n && s[i + 1] == '-')) {
            memset(cls + i, S_COM, (size_t)(n - i));
            return;
        }
        if (lang == LANG_C && c == '/' && i + 1 < n && s[i + 1] == '*') {
            *state = 1;
            cls[i] = cls[i + 1] = S_COM;
            i += 2;
            continue;
        }
        if (lang == LANG_C && c == '#' && (i == 0 || s[i - 1] == ' ')) {
            /* The preprocessor: a directive, as a keyword. */
            int j = i + 1;
            while (j < n && ident(s[j])) {
                j++;
            }
            memset(cls + i, S_KEY, (size_t)(j - i));
            i = j;
            continue;
        }
        if (c == '"' || c == '\'' || (c == '`' && lang != LANG_SQL)) {
            int j = i + 1;
            while (j < n && s[j] != c) {
                j += s[j] == '\\' ? 2 : 1;
            }
            j = j < n ? j + 1 : n;
            memset(cls + i, S_STR, (size_t)(j - i));
            i = j;
            continue;
        }
        if (c >= '0' && c <= '9' && (i == 0 || !ident(s[i - 1]))) {
            int j = i;
            while (j < n && (ident(s[j]) || s[j] == '.')) {
                j++;
            }
            memset(cls + i, S_NUM, (size_t)(j - i));
            i = j;
            continue;
        }
        if (ident(c)) {
            int j = i;
            while (j < n && ident(s[j])) {
                j++;
            }
            int k = S_TEXT;
            if (lang != LANG_JSON && listed(keywords, (int)(sizeof(keywords) / sizeof(keywords[0])), s + i, j - i)) {
                k = S_KEY;
            } else if (lang == LANG_JSON && ((j - i == 4 && (memcmp(s + i, "true", 4) == 0 || memcmp(s + i, "null", 4) == 0)) ||
                                             (j - i == 5 && memcmp(s + i, "false", 5) == 0))) {
                k = S_KEY;
            } else if (lang != LANG_JSON && listed(types, (int)(sizeof(types) / sizeof(types[0])), s + i, j - i)) {
                k = S_TYPE;
            } else {
                int m = j;
                while (m < n && s[m] == ' ') {
                    m++;
                }
                if (m < n && s[m] == '(' && lang != LANG_JSON) {
                    k = S_FUNC;
                }
            }
            memset(cls + i, (int)k, (size_t)(j - i));
            i = j;
            continue;
        }
        cls[i++] = is_punct(c) ? S_PUNCT : S_TEXT;
    }
}

#define CODE_HEAD 32
#define CODE_PAD  14
#define CODE_LH   19

static uint8_t cls_buf[4096];
static char    exp_buf[4096];

/* A fenced block: a bar with its language and a Copy button, then its
 * lines, coloured, wrapped at the block's width. */
static int code_block(md_doc_t *d, int x, int y, int w, const char *lang, int langn, const char *const *lines,
                      const int *lens, int nlines)
{
    if (d->measure) {
        int widest = 0;
        for (int i = 0; i < nlines; i++) {
            const int cw = utf8_chars(lines[i], lens[i]) * ui_mono_width();
            widest       = cw > widest ? cw : widest;
        }
        widest += 2 * CODE_PAD;
        d->widest = widest > d->widest ? widest : d->widest;
        return 0;
    }
    /* The text, for Copy: the lines as they were. */
    const int block = d->ncodes;
    {
        d->codes = grow(d, d->codes, &d->ccodes, d->ncodes + 1, sizeof(span_t));
        if (d->ncodes >= d->ccodes) {
            return 0;
        }
        const uint32_t off = (uint32_t)d->nstore;
        uint32_t       len = 0;
        for (int i = 0; i < nlines; i++) {
            put(d, lines[i], (size_t)lens[i]);
            len += (uint32_t)lens[i];
            if (i + 1 < nlines) {
                put(d, "\n", 1);
                len++;
            }
        }
        d->codes[d->ncodes++] = (span_t){ off, len };
    }
    box_t *bg = add_box(d, BX_CODE, x, y, w, 0);
    const int bgi = d->nboxes - 1;
    if (bg != NULL) {
        bg->block = (int16_t)block;
    }
    /* The bar: the language, and the button. */
    il_t L;
    il_begin(&L, d, x + CODE_PAD, y + (CODE_HEAD - line_h(12)) / 2, w - 2 * CODE_PAD - 80, 12, FONT_REG, R_MUTED);
    if (langn > 0) {
        il_word(&L, lang, langn, FONT_REG, 0, R_MUTED, -1, -1);
    }
    box_t *copy = add_box(d, BX_COPY, x + w - 82, y + (CODE_HEAD - 24) / 2, 74, 24);
    if (copy != NULL) {
        copy->block = (int16_t)block;
    }
    const int lang_id = lang_of(lang, langn);
    const int cols    = (w - 2 * CODE_PAD) / ui_mono_width() > 8 ? (w - 2 * CODE_PAD) / ui_mono_width() : 8;
    int       cy      = y + CODE_HEAD + 10, state = 0;
    for (int i = 0; i < nlines; i++) {
        /* Tabs as spaces, to the next multiple of four. */
        int n = 0;
        for (int k = 0, col = 0; k < lens[i] && n < (int)sizeof(exp_buf) - 4; k++) {
            if (lines[i][k] == '\t') {
                do {
                    exp_buf[n++] = ' ';
                } while (++col % 4 != 0);
            } else {
                exp_buf[n++] = lines[i][k];
                col += ((unsigned char)lines[i][k] & 0xC0) != 0x80;
            }
        }
        const char *s = exp_buf;
        highlight(s, n, lang_id, &state, cls_buf);
        int col = 0, k = 0;
        int cx  = x + CODE_PAD;
        if (n == 0) {
            cy += CODE_LH;
            continue;
        }
        while (k < n) {
            /* A run: the same class, on one visual line. */
            const int start = k;
            int       chars = 0;
            const int cl    = cls_buf[k];
            while (k < n && cls_buf[k] == cl && col + chars < cols) {
                k++;
                while (k < n && ((unsigned char)s[k] & 0xC0) == 0x80) {
                    k++;
                }
                chars++;
            }
            const char *p = s + start;
            const int   l = k - start;
            if (cl != S_TEXT || p[0] != ' ' || l > 1) {
                const uint32_t off = put(d, p, (size_t)l);
                d->runs = grow(d, d->runs, &d->cruns, d->nruns + 1, sizeof(run_t));
                if (d->nruns < d->cruns) {
                    d->runs[d->nruns++] = (run_t){ .x = cx, .y = cy + 13, .off = off, .len = (uint32_t)l,
                                                   .w = (int16_t)(chars * ui_mono_width()), .link = -1,
                                                   .font = FONT_MONO, .size = 13, .role = (uint8_t)cl, .code = -1 };
                }
            }
            cx += chars * ui_mono_width();
            col += chars;
            if (col >= cols && k < n) {
                col = 0;
                cx  = x + CODE_PAD;
                cy += CODE_LH;
            }
        }
        cy += CODE_LH;
    }
    const int h = cy + 10 - y;
    if (bgi >= 0 && bgi < d->nboxes) {
        d->boxes[bgi].h = h;
    }
    if (x + w > d->widest) {
        d->widest = x + w;
    }
    return h;
}

/* -- blocks ----------------------------------------------------------------------------------------- */

typedef struct {
    const char *p;
    int         n;
} ln_t;

typedef struct {
    md_doc_t *d;
    int       y;
    int       role; /* the text's: muted in a quote */
    int       depth;
    int       tight; /* inside a list item: blocks closer together */
    char     *buf;  /* a paragraph's lines, joined */
    int       cbuf;
} bl_t;

static int indent_of(ln_t l)
{
    int k = 0;
    for (int i = 0; i < l.n; i++) {
        if (l.p[i] == ' ') {
            k++;
        } else if (l.p[i] == '\t') {
            k += 4 - k % 4;
        } else {
            break;
        }
    }
    return k;
}

static ln_t strip(ln_t l, int k)
{
    int i = 0, col = 0;
    while (i < l.n && col < k && (l.p[i] == ' ' || l.p[i] == '\t')) {
        col += l.p[i] == '\t' ? 4 - col % 4 : 1;
        i++;
    }
    return (ln_t){ l.p + i, l.n - i };
}

static int blank(ln_t l)
{
    for (int i = 0; i < l.n; i++) {
        if (!is_space(l.p[i])) {
            return 0;
        }
    }
    return 1;
}

static int is_fence(ln_t t, char *fc, int *fl)
{
    if (t.n < 3 || (t.p[0] != '`' && t.p[0] != '~')) {
        return 0;
    }
    int k = 0;
    while (k < t.n && t.p[k] == t.p[0]) {
        k++;
    }
    if (k < 3) {
        return 0;
    }
    if (t.p[0] == '`') {
        for (int i = k; i < t.n; i++) {
            if (t.p[i] == '`') {
                return 0;
            }
        }
    }
    *fc = t.p[0];
    *fl = k;
    return 1;
}

static int is_rule(ln_t t)
{
    if (t.n < 3 || (t.p[0] != '-' && t.p[0] != '*' && t.p[0] != '_')) {
        return 0;
    }
    int k = 0;
    for (int i = 0; i < t.n; i++) {
        if (t.p[i] == t.p[0]) {
            k++;
        } else if (!is_space(t.p[i])) {
            return 0;
        }
    }
    return k >= 3;
}

static int heading_level(ln_t t)
{
    int k = 0;
    while (k < t.n && t.p[k] == '#') {
        k++;
    }
    return k >= 1 && k <= 6 && (k == t.n || t.p[k] == ' ' || t.p[k] == '\t') ? k : 0;
}

/* A list marker at the start of t: its kind (1 bullet, 2 numbered), how
 * wide it is with the spaces after it, and a number's value. */
static int list_marker(ln_t t, int *width, int *num)
{
    int k = 0, kind = 0;
    if (t.n >= 1 && (t.p[0] == '-' || t.p[0] == '*' || t.p[0] == '+')) {
        k = 1, kind = 1;
    } else {
        int v = 0;
        while (k < t.n && k < 9 && t.p[k] >= '0' && t.p[k] <= '9') {
            v = v * 10 + (t.p[k] - '0');
            k++;
        }
        if (k == 0 || k >= t.n || (t.p[k] != '.' && t.p[k] != ')')) {
            return 0;
        }
        k++, kind = 2;
        if (num != NULL) {
            *num = v;
        }
    }
    if (k < t.n && t.p[k] != ' ' && t.p[k] != '\t') {
        return 0;
    }
    int sp = 0;
    while (k + sp < t.n && t.p[k + sp] == ' ' && sp < 4) {
        sp++;
    }
    if (k + sp >= t.n) {
        sp = 1; /* an empty item */
    }
    *width = k + (sp > 0 ? sp : 1);
    return kind;
}

/* A table's delimiter row: | --- | :---: |. */
static int delim_row(ln_t t, int *aligns, int max)
{
    ln_t s   = strip(t, 3);
    int  n   = 0, dash = 0, colon_l = 0, colon_r = 0, any = 0, pipes = 0;
    int  i   = 0;
    if (s.n > 0 && s.p[0] == '|') {
        i = 1, pipes++;
    }
    for (; i <= s.n; i++) {
        const char c = i < s.n ? s.p[i] : '|';
        if (c == '|') {
            if (i < s.n) {
                pipes++;
            }
            if (any) {
                if (!dash) {
                    return 0;
                }
                if (n < max) {
                    aligns[n] = colon_l && colon_r ? 1 : colon_r ? 2 : 0;
                }
                n++;
            }
            dash = colon_l = colon_r = any = 0;
        } else if (c == '-') {
            dash = 1, any = 1;
        } else if (c == ':') {
            if (dash) {
                colon_r = 1;
            } else {
                colon_l = 1;
            }
            any = 1;
        } else if (!is_space(c)) {
            return 0;
        }
    }
    return pipes > 0 && n > 0 ? n : 0;
}

/* The cells of a row, between its pipes. */
static int cells_of(ln_t t, ln_t *out, int max)
{
    ln_t s = strip(t, 3);
    int  i = 0, n = 0;
    while (s.n > 0 && is_space(s.p[s.n - 1])) {
        s.n--;
    }
    if (s.n > 0 && s.p[0] == '|') {
        i = 1;
    }
    int start = i, code = 0;
    for (; i <= s.n; i++) {
        const char c = i < s.n ? s.p[i] : '|';
        if (c == '`') {
            code = !code;
        }
        if (c == '\\' && i + 1 < s.n) {
            i++;
            continue;
        }
        if (c == '|' && !code) {
            if (!(i == s.n && start == s.n)) {
                ln_t cell = { s.p + start, i - start };
                while (cell.n > 0 && is_space(cell.p[0])) {
                    cell.p++, cell.n--;
                }
                while (cell.n > 0 && is_space(cell.p[cell.n - 1])) {
                    cell.n--;
                }
                if (n < max) {
                    out[n] = cell;
                }
                n++;
            }
            start = i + 1;
        }
    }
    return n < max ? n : max;
}

static int starts_block(ln_t l)
{
    if (indent_of(l) > 3) {
        return 0;
    }
    ln_t t = strip(l, 3);
    char fc;
    int  fl, w;
    return is_fence(t, &fc, &fl) || heading_level(t) || is_rule(t) || (t.n > 0 && t.p[0] == '>') ||
           list_marker(t, &w, NULL);
}

static void blocks(bl_t *B, const ln_t *ln, int n, int x, int w);

/* Lines joined into B->buf with new lines between, for the inline level. */
static int join(bl_t *B, const ln_t *ln, int n)
{
    int total = 0;
    for (int i = 0; i < n; i++) {
        total += ln[i].n + 1;
    }
    if (total + 1 > B->cbuf) {
        int c = B->cbuf > 0 ? B->cbuf : 1024;
        while (c < total + 1) {
            c *= 2;
        }
        char *p = kmalloc((size_t)c);
        if (p == NULL) {
            B->d->oom = 1;
            return 0;
        }
        kfree(B->buf);
        B->buf  = p;
        B->cbuf = c;
    }
    int o = 0;
    for (int i = 0; i < n; i++) {
        memcpy(B->buf + o, ln[i].p, (size_t)ln[i].n);
        o += ln[i].n;
        if (i + 1 < n) {
            B->buf[o++] = '\n';
        }
    }
    B->buf[o] = '\0';
    return o;
}

static int inline_block(bl_t *B, const ln_t *ln, int n, int x, int w, int size, int font, int role, int align)
{
    il_t L;
    il_begin(&L, B->d, x, B->y, w, size, font, role);
    L.align = align;
    /* Joined into a buffer of its own: a table's cells and a heading come
     * through here while a paragraph of the same lines may be pending. */
    const int len = join(B, ln, n);
    char     *own = kmalloc((size_t)len + 1);
    if (own == NULL) {
        B->d->oom = 1;
        return 0;
    }
    memcpy(own, B->buf, (size_t)len + 1);
    il_markdown(&L, own, len);
    kfree(own);
    return il_end(&L);
}

#define MAX_COLS 16

static void table(bl_t *B, const ln_t *ln, int n, int x, int w, const int *aligns, int ncols)
{
    md_doc_t *d   = B->d;
    const int pad = 10, size = d->st.size;
    ncols         = ncols > MAX_COLS ? MAX_COLS : ncols;
    /* How wide each column would be, with nothing wrapped. */
    int nat[MAX_COLS] = { 0 };
    {
        const int was = d->measure, saved_widest = d->widest;
        d->measure = 1;
        for (int r = 0; r < n; r++) {
            if (r == 1) {
                continue; /* the delimiters */
            }
            ln_t cells[MAX_COLS];
            const int nc = cells_of(ln[r], cells, MAX_COLS);
            for (int c = 0; c < nc && c < ncols; c++) {
                d->widest = 0;
                il_t L;
                il_begin(&L, d, 0, 0, 1 << 20, size, r == 0 ? FONT_BOLD : FONT_REG, R_TEXT);
                il_markdown(&L, cells[c].p, cells[c].n);
                il_end(&L);
                const int cw = d->widest + 2 * pad;
                nat[c]       = cw > nat[c] ? cw : nat[c];
            }
        }
        d->measure = was;
        d->widest  = saved_widest;
    }
    int total = 0;
    for (int c = 0; c < ncols; c++) {
        nat[c] = nat[c] < 40 ? 40 : nat[c];
        total += nat[c];
    }
    int colw[MAX_COLS];
    if (total > w) {
        /* Narrow ones keep their width; the wide share what is left. */
        int fixed = 0, wide = 0;
        const int fair = w / ncols;
        for (int c = 0; c < ncols; c++) {
            if (nat[c] <= fair) {
                fixed += nat[c];
            } else {
                wide += nat[c];
            }
        }
        for (int c = 0; c < ncols; c++) {
            colw[c] = nat[c] <= fair ? nat[c] : (int)((int64_t)nat[c] * (w - fixed) / (wide > 0 ? wide : 1));
            colw[c] = colw[c] < 40 ? 40 : colw[c];
        }
    } else {
        for (int c = 0; c < ncols; c++) {
            colw[c] = nat[c];
        }
    }
    int tw = 0;
    for (int c = 0; c < ncols; c++) {
        tw += colw[c];
    }
    if (d->measure) {
        d->widest = x + tw > d->widest ? x + tw : d->widest;
        return;
    }
    const int top = B->y;
    for (int r = 0; r < n; r++) {
        if (r == 1) {
            continue;
        }
        ln_t      cells[MAX_COLS];
        const int nc = cells_of(ln[r], cells, MAX_COLS);
        if (r == 0) {
            add_box(d, BX_HEAD, x, B->y, tw, 0);
        }
        const int head_box = d->nboxes - 1;
        int       row_h = 0, cx = x;
        const int y0    = B->y;
        for (int c = 0; c < ncols; c++) {
            if (c < nc) {
                B->y         = y0 + 7;
                const int h  = inline_block(B, &cells[c], 1, cx + pad, colw[c] - 2 * pad, size,
                                            r == 0 ? FONT_BOLD : FONT_REG, B->role, aligns[c]);
                row_h        = h > row_h ? h : row_h;
            }
            cx += colw[c];
        }
        row_h += 14;
        if (r == 0 && head_box >= 0) {
            d->boxes[head_box].h = row_h;
        }
        B->y = y0 + row_h;
        add_box(d, BX_LINE, x, B->y - 1, tw, 1);
    }
    add_box(d, BX_LINE, x, top, tw, 1);
    d->widest = x + tw > d->widest ? x + tw : d->widest;
}

static void bullet(md_doc_t *d, int depth, int x, int y, int size)
{
    const int k = depth % 3;
    const int r = size >= 14 ? 3 : 2;
    add_box(d, k == 0 ? BX_DOT : k == 1 ? BX_RING : BX_SQUARE, x - r, y - r, 2 * r, 2 * r);
}

static void blocks(bl_t *B, const ln_t *ln, int n, int x, int w)
{
    md_doc_t *d = B->d;
    const int size = d->st.size, gap = B->tight ? size / 3 : size * 3 / 4 + 2;
    int       first = 1, after_heading = 0;
    int       i     = 0;
    while (i < n && !d->oom) {
        if (blank(ln[i])) {
            i++;
            continue;
        }
        const ln_t l   = ln[i];
        const int  ind = indent_of(l);
        const ln_t t   = strip(l, 3);
        char       fc;
        int        fl, mw, num = 1, level;
        if (ind <= 3 && is_fence(t, &fc, &fl)) {
            B->y += first ? 0 : gap;
            const char *info = t.p + fl;
            int         il   = t.n - fl;
            while (il > 0 && *info == ' ') {
                info++, il--;
            }
            int ll = 0;
            while (ll < il && !is_space(info[ll]) && info[ll] != '{') {
                ll++;
            }
            int j = i + 1, close = -1;
            for (; j < n; j++) {
                const ln_t s = strip(ln[j], 3);
                int        k = 0;
                while (k < s.n && s.p[k] == fc) {
                    k++;
                }
                if (k >= fl && blank((ln_t){ s.p + k, s.n - k }) && indent_of(ln[j]) <= 3) {
                    close = j;
                    break;
                }
            }
            const int    nl    = (close >= 0 ? close : n) - (i + 1);
            const char **lines = kmalloc(sizeof(char *) * (size_t)(nl > 0 ? nl : 1));
            int         *lens  = kmalloc(sizeof(int) * (size_t)(nl > 0 ? nl : 1));
            if (lines == NULL || lens == NULL) {
                kfree(lines);
                kfree(lens);
                d->oom = 1;
                return;
            }
            int keep = nl;
            for (int k = 0; k < nl; k++) {
                const ln_t s = strip(ln[i + 1 + k], ind);
                lines[k]     = s.p;
                lens[k]      = s.n;
            }
            /* A last empty line before the end of a stream is not code. */
            while (keep > 0 && close < 0 && lens[keep - 1] == 0) {
                keep--;
            }
            B->y += code_block(d, x, B->y, w, info, ll, lines, lens, keep);
            kfree(lines);
            kfree(lens);
            i = close >= 0 ? close + 1 : n;
        } else if (ind <= 3 && (level = heading_level(t)) > 0) {
            static const int scale[7] = { 0, 170, 143, 121, 107, 100, 93 };
            B->y += first ? 0 : (level <= 2 ? gap + size : gap + size / 2);
            ln_t h = { t.p + level, t.n - level };
            while (h.n > 0 && is_space(h.p[0])) {
                h.p++, h.n--;
            }
            while (h.n > 0 && (h.p[h.n - 1] == '#' || is_space(h.p[h.n - 1]))) {
                h.n--;
            }
            B->y += inline_block(B, &h, 1, x, w, size * scale[level] / 100, FONT_BOLD,
                                 level == 6 ? R_MUTED : B->role, 0);
            after_heading = 1;
            i++;
            first = 0;
            continue;
        } else if (ind <= 3 && is_rule(t)) {
            B->y += first ? size / 2 : gap + size / 2;
            add_box(d, BX_RULE, x, B->y, w, 1);
            B->y += size / 2;
            i++;
        } else if (ind <= 3 && B->depth < 16 && t.n > 0 && t.p[0] == '>') {
            B->y += first ? 0 : gap;
            int j = i;
            while (j < n && !blank(ln[j]) && indent_of(ln[j]) <= 3 && strip(ln[j], 3).n > 0 && strip(ln[j], 3).p[0] == '>') {
                j++;
            }
            ln_t *sub = kmalloc(sizeof(ln_t) * (size_t)(j - i));
            if (sub == NULL) {
                d->oom = 1;
                return;
            }
            for (int k = i; k < j; k++) {
                ln_t s = strip(ln[k], 3);
                s.p++, s.n--;
                if (s.n > 0 && s.p[0] == ' ') {
                    s.p++, s.n--;
                }
                sub[k - i] = s;
            }
            const int y0   = B->y, role = B->role;
            B->role        = R_MUTED;
            B->depth++;
            blocks(B, sub, j - i, x + 18, w - 18);
            B->depth--;
            B->role = role;
            add_box(d, BX_QUOTE, x + 2, y0, 3, B->y - y0);
            kfree(sub);
            i = j;
        } else if (ind <= 3 && B->depth < 16 && list_marker(t, &mw, &num) != 0) {
            B->y += first ? 0 : after_heading ? gap / 2 : gap;
            const int kind = list_marker(t, &mw, &num);
            /* The gutter: room for the widest number this list may reach. */
            const int gutter = kind == 1 ? size + 8 : size + 14;
            int       item   = 0;
            int       base   = num;
            while (i < n && !d->oom) {
                if (blank(ln[i])) {
                    /* Between items: the list goes on if another follows. */
                    int j = i;
                    while (j < n && blank(ln[j])) {
                        j++;
                    }
                    if (j < n && indent_of(ln[j]) <= ind + 1 && list_marker(strip(ln[j], 3), &mw, NULL) == kind) {
                        i = j;
                        continue;
                    }
                    break;
                }
                const int iind = indent_of(ln[i]);
                const ln_t it  = strip(ln[i], 3);
                if (iind > ind + 1 || list_marker(it, &mw, NULL) != kind) {
                    break;
                }
                const int content = iind + mw;
                /* The item: its first line, then whatever is indented past its marker. */
                int j = i + 1;
                while (j < n) {
                    if (blank(ln[j])) {
                        int k = j;
                        while (k < n && blank(ln[k])) {
                            k++;
                        }
                        if (k < n && indent_of(ln[k]) > iind) {
                            j = k;
                            continue;
                        }
                        break;
                    }
                    const int ji = indent_of(ln[j]);
                    if (ji > iind) {
                        j++;
                        continue;
                    }
                    /* Not indented: a lazy line of the paragraph, unless it starts something. */
                    if (!blank(ln[j - 1]) && !starts_block(ln[j]) && ji <= 3) {
                        j++;
                        continue;
                    }
                    break;
                }
                ln_t *sub = kmalloc(sizeof(ln_t) * (size_t)(j - i));
                if (sub == NULL) {
                    d->oom = 1;
                    return;
                }
                /* The first line without its marker - or its contents would be the list again. */
                ln_t head = strip(ln[i], iind);
                const int skip = mw < head.n ? mw : head.n;
                head.p += skip;
                head.n -= skip;
                sub[0] = head;
                for (int k = i + 1; k < j; k++) {
                    const int ki = indent_of(ln[k]);
                    sub[k - i]   = strip(ln[k], ki < content ? ki : content);
                }
                if (item > 0) {
                    B->y += size / 4;
                }
                const int y0 = B->y;
                text_metrics_t m;
                text_metrics(face_regular, size, &m);
                const int mid = y0 + (line_h(size) + m.cap) / 2;
                if (kind == 1) {
                    bullet(d, B->depth, x + gutter / 2 - 1, mid - m.cap / 2, size);
                } else if (!d->measure) {
                    char nb[16];
                    const int nn = ksnprintf(nb, sizeof(nb), "%d.", base + item);
                    il_t L;
                    il_begin(&L, d, x, y0, gutter - 6, size, FONT_REG, B->role == R_MUTED ? R_MUTED : R_TEXT);
                    L.align = 2;
                    il_word(&L, nb, nn, FONT_REG, 0, B->role, -1, -1);
                    il_end(&L);
                }
                B->depth++;
                const int tight = B->tight;
                B->tight        = 1;
                blocks(B, sub, j - i, x + gutter, w - gutter);
                B->tight = tight;
                B->depth--;
                if (B->y == y0) {
                    B->y += line_h(size); /* an empty item still takes its line */
                }
                kfree(sub);
                item++;
                i = j;
            }
        } else if (ind <= 3 && i + 1 < n && memchr(l.p, '|', (size_t)l.n) != NULL) {
            int aligns[MAX_COLS] = { 0 };
            const int ncols = delim_row(ln[i + 1], aligns, MAX_COLS);
            if (ncols == 0) {
                goto paragraph;
            }
            B->y += first ? 0 : gap;
            int j = i + 2;
            while (j < n && !blank(ln[j]) && memchr(ln[j].p, '|', (size_t)ln[j].n) != NULL) {
                j++;
            }
            table(B, ln + i, j - i, x, w, aligns, ncols);
            i = j;
        } else {
        paragraph:
            B->y += first ? 0 : after_heading ? gap / 2 : gap;
            int j = i + 1;
            while (j < n && !blank(ln[j]) && !starts_block(ln[j]) &&
                   !(j + 1 < n && memchr(ln[j].p, '|', (size_t)ln[j].n) != NULL && delim_row(ln[j + 1], NULL, 0) > 0)) {
                j++;
            }
            ln_t *sub = kmalloc(sizeof(ln_t) * (size_t)(j - i));
            if (sub == NULL) {
                d->oom = 1;
                return;
            }
            for (int k = i; k < j; k++) {
                sub[k - i] = strip(ln[k], indent_of(ln[k]));
            }
            B->y += inline_block(B, sub, j - i, x, w, size, FONT_REG, B->role, 0);
            kfree(sub);
            i = j;
        }
        first         = 0;
        after_heading = 0;
    }
}

/* -- the document ------------------------------------------------------------------------------------ */

void md_style_default(md_style_t *s)
{
    memset(s, 0, sizeof(*s));
    s->size      = 14;
    s->text      = UI_TEXT;
    s->muted     = UI_TEXT2;
    /* Links in the accent, a step darker on light ink to stay readable;
     * code on ink-0, the deepest panel; inline code in facet-2. */
    s->link      = ui_light ? (gfx_lerp(GFX_RGB(ui_accent), GFX_RGB(UI_TEXT), 110) & 0xFFFFFF) : ui_accent;
    s->code_bg   = UI_GLASS;
    s->code_text = UI_FACET2;
    s->line      = UI_LINE;
}

/* Lines of plain text, as they were typed: each wrapped, none joined. */
static void plain(md_doc_t *d, const char *text, size_t len, int width)
{
    il_t L;
    il_begin(&L, d, 0, 0, width, d->st.size, FONT_REG, R_TEXT);
    size_t i = 0;
    while (i <= len) {
        size_t j = i;
        while (j < len && text[j] != '\n') {
            j++;
        }
        if (j > i) {
            /* Spaces kept as typed, a word at a time. */
            size_t k = i;
            while (k < j) {
                size_t e = k;
                while (e < j && text[e] != ' ') {
                    e++;
                }
                il_word(&L, text + k, (int)(e - k), FONT_REG, 0, R_TEXT, -1, -1);
                while (e < j && text[e] == ' ') {
                    L.space = 1;
                    e++;
                }
                k = e;
            }
        }
        il_newline(&L);
        if (j >= len) {
            break;
        }
        i = j + 1;
    }
    d->height = L.y;
}

md_doc_t *md_layout(const char *text, size_t len, int width, const md_style_t *style)
{
    md_doc_t *d = kzalloc(sizeof(md_doc_t));
    if (d == NULL) {
        return NULL;
    }
    if (style != NULL) {
        d->st = *style;
    } else {
        md_style_default(&d->st);
    }
    d->st.size = d->st.size > 0 ? d->st.size : 14;
    d->width   = width;
    if (d->st.plain) {
        plain(d, text, len, width);
        return d;
    }
    /* The lines; a CR before a LF is dropped. */
    int count = 1;
    for (size_t i = 0; i < len; i++) {
        count += text[i] == '\n';
    }
    ln_t *ln = kmalloc(sizeof(ln_t) * (size_t)count);
    if (ln == NULL) {
        kfree(d);
        return NULL;
    }
    int    n = 0;
    size_t s = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || text[i] == '\n') {
            int l = (int)(i - s);
            if (l > 0 && text[s + (size_t)l - 1] == '\r') {
                l--;
            }
            ln[n++] = (ln_t){ text + s, l };
            s       = i + 1;
        }
    }
    bl_t B = { .d = d, .role = R_TEXT };
    blocks(&B, ln, n, 0, width);
    kfree(ln);
    kfree(B.buf);
    d->height = B.y;
    return d;
}

void md_free(md_doc_t *d)
{
    if (d == NULL) {
        return;
    }
    kfree(d->runs);
    kfree(d->boxes);
    kfree(d->store);
    kfree(d->links);
    kfree(d->codes);
    kfree(d);
}

int md_height(const md_doc_t *d)
{
    return d != NULL ? d->height : 0;
}

int md_width(const md_doc_t *d)
{
    return d != NULL ? d->widest : 0;
}

const char *md_link_url(const md_doc_t *d, int i)
{
    return d != NULL && i >= 0 && i < d->nlinks ? d->store + d->links[i].off : "";
}

int md_code(const md_doc_t *d, int block, const char **text, size_t *len)
{
    if (d == NULL || block < 0 || block >= d->ncodes) {
        return 0;
    }
    *text = d->store + d->codes[block].off;
    *len  = d->codes[block].len;
    return 1;
}

int md_code_count(const md_doc_t *d)
{
    return d != NULL ? d->ncodes : 0;
}

int md_hit(const md_doc_t *d, int x, int y, md_hit_t *out)
{
    out->kind  = MD_HIT_NONE;
    out->index = -1;
    if (d == NULL) {
        return 0;
    }
    for (int i = 0; i < d->nboxes; i++) {
        const box_t *b = &d->boxes[i];
        if (b->kind == BX_COPY && rect_contains(rect_make(b->x, b->y, b->w, b->h), x, y)) {
            out->kind  = MD_HIT_COPY;
            out->index = b->block;
            return 1;
        }
    }
    for (int i = 0; i < d->nruns; i++) {
        const run_t *r = &d->runs[i];
        if ((r->flags & RF_LINK) && r->link >= 0 &&
            rect_contains(rect_make(r->x, r->y - r->size - 2, r->w, r->size + 8), x, y)) {
            out->kind  = MD_HIT_LINK;
            out->index = r->link;
            return 1;
        }
    }
    return 0;
}

/* -- drawing --------------------------------------------------------------------------------------- */

static uint32_t role_color(const md_doc_t *d, int role)
{
    static const uint32_t dark[]  = { 0xdfe2ea, 0xc792ea, 0x7fdbca, 0xa5e07a, 0x6b7089, 0xf7b267, 0x82aaff, 0xa9afc0 };
    static const uint32_t light[] = { 0x1d1f27, 0x8839ef, 0x0f7b6c, 0x3f8a1f, 0x8c8fa1, 0xc4610f, 0x1e66f5, 0x5c6170 };
    switch (role) {
    case R_TEXT: return d->st.text;
    case R_MUTED: return d->st.muted;
    case R_LINK: return d->st.link;
    case R_CODE: return d->st.code_text;
    default: break;
    }
    const int k = role - S_TEXT;
    return k >= 0 && k < 8 ? (ui_light ? light[k] : dark[k]) : d->st.text;
}

static void copy_glyph(canvas_t *c, int x, int y, uint32_t color)
{
    gfx_rrect_stroke(c, x + 3, y, 8, 9, 2, color);
    gfx_rrect_stroke(c, x + 4, y + 1, 6, 7, 1, color);
    gfx_fill(c, x, y + 3, 2, 8, color);
    gfx_fill(c, x, y + 10, 8, 2, color);
}

void md_draw(canvas_t *c, const md_doc_t *d, int ox, int oy, const md_hit_t *hover, int copied)
{
    if (d == NULL) {
        return;
    }
    const int vy0 = c->clip.y - c->oy - oy - 24, vy1 = c->clip.y + c->clip.h - c->oy - oy + 24;
    for (int i = 0; i < d->nboxes; i++) {
        const box_t *b = &d->boxes[i];
        if (b->y + b->h < vy0 || b->y > vy1) {
            continue;
        }
        const int x = ox + b->x, y = oy + b->y;
        switch (b->kind) {
        case BX_CODE:
            /* An ink-0 panel, its corners cut, the language over a line. */
            gfx_chamfer(c, x, y, b->w, b->h, FACET_CARD, CORNERS_ALL, GFX_RGB(d->st.code_bg));
            gfx_chamfer_stroke(c, x, y, b->w, b->h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_LINE));
            gfx_fill(c, x + 1, y + CODE_HEAD, b->w - 2, 1, GFX_RGB(UI_LINE));
            break;
        case BX_INLINE: gfx_chamfer(c, x, y, b->w, b->h, 2, CORNERS_ALL, gfx_rgba(UI_INK, ui_light ? 16 : 20)); break;
        case BX_QUOTE: gfx_fill(c, x, y, b->w, b->h, GFX_RGB(UI_FACET2)); break;
        case BX_RULE:
        case BX_LINE: gfx_fill(c, x, y, b->w, b->h, GFX_RGB(d->st.line)); break;
        case BX_HEAD: gfx_fill(c, x, y, b->w, b->h, gfx_rgba(UI_INK, 10)); break;
        case BX_DOT: gfx_diamond(c, x + b->w / 2, y + b->h / 2, b->w / 2 + 1, GFX_RGB(d->st.muted)); break;
        case BX_SQUARE: gfx_fill(c, x, y, b->w, b->h, GFX_RGB(d->st.text)); break;
        case BX_RING: gfx_diamond_stroke(c, x + b->w / 2, y + b->h / 2, b->w / 2 + 1, GFX_RGB(d->st.muted)); break;
        case BX_COPY: {
            const int on = hover != NULL && hover->kind == MD_HIT_COPY && hover->index == b->block;
            const int done = copied == b->block;
            if (on) {
                gfx_chamfer(c, x, y, b->w, b->h, FACET_CHIP, CORNERS_ALL, GFX_RGB(UI_CARD));
            }
            const uint32_t ink = GFX_RGB(on || done ? d->st.text : d->st.muted);
            if (done) {
                ui_glyph(c, GLYPH_CHECK, x + 15, y + b->h / 2, 12, ink);
            } else {
                copy_glyph(c, x + 9, y + b->h / 2 - 6, ink);
            }
            text_draw(c, face_regular, 12, x + 28, y + b->h / 2 + 4, ink, done ? "Copied" : "Copy");
            break;
        }
        default: break;
        }
    }
    static char tmp[1024];
    const int   mono_ascent = font_8_16.ascent;
    for (int i = 0; i < d->nruns; i++) {
        const run_t *r = &d->runs[i];
        if (r->y + 8 < vy0 || r->y - r->size - 8 > vy1) {
            continue;
        }
        const int x = ox + r->x, y = oy + r->y;
        const int n = r->len < sizeof(tmp) - 1 ? (int)r->len : (int)sizeof(tmp) - 1;
        memcpy(tmp, d->store + r->off, (size_t)n);
        tmp[n]               = '\0';
        const int      on    = hover != NULL && hover->kind == MD_HIT_LINK && hover->index == r->link && r->link >= 0;
        const uint32_t color = GFX_RGB(role_color(d, r->role));
        if (r->font == FONT_MONO && mono_face() != NULL) {
            text_draw_cells(c, mono_face(), MONO_SIZE, (int32_t)x * 64, y, color, tmp, n,
                            (int32_t)ui_mono_width() * 64);
        } else if (r->font == FONT_MONO) {
            ui_mono(c, x, y - mono_ascent, tmp, n, color);
        } else {
            text_draw_ex(c, face_of(r->font), r->size, x, y, color, tmp, (r->flags & RF_ITALIC) ? TEXT_ITALIC : 0, 0);
        }
        if (r->flags & RF_STRIKE) {
            gfx_fill(c, x, y - r->size * 3 / 10, r->w, 1, color);
        }
        if ((r->flags & RF_LINK) && !(r->flags & RF_CODE)) {
            gfx_fill(c, x, y + 2, r->w, 1, on ? color : gfx_rgba(role_color(d, r->role), 110));
        }
    }
}
