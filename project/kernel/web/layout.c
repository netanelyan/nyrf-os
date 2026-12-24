/* Layout: boxes, lines and words. See include/kernel/web.h.
 *
 * Block boxes stack down the page, their vertical margins collapsing
 * between siblings; inline content goes into lines, word by word, a line
 * ending when the next word would cross the edge. A line's height is its
 * tallest item's, each text item's from its font and line-height; its
 * items sit on one baseline, and the line is shifted as text-align says.
 * A block inside an inline element ends the line, takes its place, and the
 * line starts again after it.
 *
 * Flex containers lay their items out in a row or a column: each item's
 * size from its basis (or width, or its widest), lines broken where they
 * wrap, free room shared by flex-grow or taken back by flex-shrink (never
 * below the item's narrowest), placed as justify-content says, and set in
 * the line as align-items does - an item measured first by laying it out
 * aside and undoing it, then laid out where it goes. Grids are a number of
 * equal columns, filled row by row, each row as tall as its tallest.
 *
 * Tables take two passes: each cell's narrowest (its longest word) and
 * widest (everything on one line) widths, columns sized between the two to
 * fill the table, then the rows laid out, a row as tall as its tallest
 * cell. Floats are laid out in the flow; positioned boxes where they fall.
 *
 * The output is items - rectangles, text, images, form fields - in page
 * coordinates; the app draws the ones in view. */

#include <kernel/gui.h>
#include <kernel/heap.h>
#include <kernel/image.h>
#include <kernel/string.h>
#include <kernel/ttf.h>
#include <kernel/web.h>

#define MONO_W 8
#define MONO_H 16
#define DEPTH_MAX 90 /* boxes in boxes: deeper than any page needs, within a task's stack */
#define IT_INLINE_BLOCK 100 /* a place kept in a line, filled once the line is done */

/* A size this file makes up itself - a picture's own, a field's - at the page's zoom. */
static int zoom_px(const page_t *p, int v)
{
    return p->zoom > 0 && p->zoom != 100 ? v * p->zoom / 100 : v;
}

static int memchr_simple(const char *p, char c, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i] == c) {
            return 1;
        }
    }
    return 0;
}

static void ksnprintf_simple(char *out, size_t cap, const char *s)
{
    size_t k = strlen(s);
    k        = k < cap - 1 ? k : cap - 1;
    memcpy(out, s, k);
    out[k] = '\0';
}

static int layout_block(void *x, node_t *n, int left, int top, int avail, int list_index);

typedef struct {
    page_t *p;
    int     link; /* the <a> being laid out, or -1 */
    int     depth;
    int     force_h; /* the next block's height at least this: a stretched flex item */
    node_t *tnode;   /* the text node whose words are being laid out */
    /* Floats laid out so far, in page coordinates: lines and some boxes keep
     * clear of those beside them. */
    struct {
        int x, y, w, h, side;
    } fl[48];
    int nfl;
    /* The box an absolutely positioned one is placed against: the nearest
     * positioned ancestor's, or the page's. */
    int cb_left, cb_top, cb_w;
    /* What this layout has measured already: flex items are laid out aside
     * to be measured, and a flex box in a flex box would measure its items
     * again for every level above it. */
    struct mcache *mc;
    struct icache *ic;
} lctx_t;

#define CACHE_SLOTS 4096

struct mcache {
    node_t *n;
    int     avail, h;
};

struct icache {
    node_t *n;
    int     mn, mx;
};

static unsigned slot_of(const node_t *n, int k)
{
    const uintptr_t v = (uintptr_t)n >> 4;
    return (unsigned)((v ^ (v >> 13) ^ (unsigned)k * 2654435761u) & (CACHE_SLOTS - 1));
}

static int block_at(lctx_t *x, node_t *n, int left, int top, int avail);

typedef struct {
    int left, width;
    int y, x;
    int line_start;
    int ascent, descent;
    int any;
    int align;
    int indent;
    int space_pending;
    int space_breaks; /* the space waiting was in text that may wrap: a line may end there */
    int pending_margin;
    int ws;
    int ll, lr; /* the line being filled: its edges, floats beside it allowed for */
} flow_t;

/* -- items ------------------------------------------------------------------------------------ */

static item_t *add(page_t *p, int kind)
{
    if (p->nitems == p->cap) {
        const int cap = p->cap ? p->cap * 2 : 1024;
        item_t   *n   = kmalloc(sizeof(item_t) * (size_t)cap);
        if (n == NULL) {
            return NULL;
        }
        memcpy(n, p->items, sizeof(item_t) * (size_t)p->nitems);
        kfree(p->items);
        p->items = n;
        p->cap   = cap;
    }
    item_t *it = &p->items[p->nitems++];
    memset(it, 0, sizeof(*it));
    it->kind  = (uint8_t)kind;
    it->link  = -1;
    it->image = -1;
    it->node  = p->layout_el; /* scripts: the element a click on it lands on */
    return it;
}

static int new_link(page_t *p, node_t *a)
{
    if (p->nlinks == p->link_cap) {
        const int cap = p->link_cap ? p->link_cap * 2 : 128;
        link_t   *n   = kmalloc(sizeof(link_t) * (size_t)cap);
        if (n == NULL) {
            return -1;
        }
        memcpy(n, p->links, sizeof(link_t) * (size_t)p->nlinks);
        kfree(p->links);
        p->links    = n;
        p->link_cap = cap;
    }
    link_t     *l    = &p->links[p->nlinks];
    const char *href = node_attr(a, "href");
    size_t      k    = href != NULL ? strlen(href) : 0;
    k                = k < sizeof(l->href) - 1 ? k : sizeof(l->href) - 1;
    memcpy(l->href, href != NULL ? href : "", k);
    l->href[k] = '\0';
    l->node    = a;
    return p->nlinks++;
}

static image_t *image_of(page_t *p, node_t *img)
{
    for (int i = 0; i < p->nimages; i++) {
        if (p->images[i].node == img) {
            return &p->images[i];
        }
    }
    if (p->nimages >= 160) {
        return NULL;
    }
    if (p->nimages == p->image_cap) {
        const int cap = p->image_cap ? p->image_cap * 2 : 32;
        image_t  *n   = kmalloc(sizeof(image_t) * (size_t)cap);
        if (n == NULL) {
            return NULL;
        }
        memcpy(n, p->images, sizeof(image_t) * (size_t)p->nimages);
        kfree(p->images);
        p->images    = n;
        p->image_cap = cap;
    }
    image_t *im = &p->images[p->nimages++];
    memset(im, 0, sizeof(*im));
    im->node        = img;
    if (img->tag == TAG_SVG) {
        /* Inline: its markup is its one text child (html.c), drawn at the size laid out. */
        if (img->first != NULL && img->first->type == NODE_TEXT && img->first->text != NULL) {
            im->svg     = img->first->text;
            im->svg_len = strlen(img->first->text);
        }
        int w = 0, h = 0;
        if (im->svg != NULL) {
            svg_size(im->svg, im->svg_len, &w, &h);
        }
        im->w = w;
        im->h = h;
        return im;
    }
    const char *src = node_attr(img, "src");
    /* A lazy-loading page keeps the real address elsewhere. */
    const char *lazy = node_attr(img, "data-src");
    if ((src == NULL || strncmp(src, "data:", 5) == 0) && lazy != NULL) {
        src = lazy;
    }
    size_t k = src != NULL ? strlen(src) : 0;
    k        = k < sizeof(im->src) - 1 ? k : sizeof(im->src) - 1;
    memcpy(im->src, src != NULL ? src : "", k);
    const char *alt = node_attr(img, "alt");
    k               = alt != NULL ? strlen(alt) : 0;
    k               = k < sizeof(im->alt) - 1 ? k : sizeof(im->alt) - 1;
    memcpy(im->alt, alt != NULL ? alt : "", k);
    int v = 0;
    for (const char *w = node_attr(img, "width"); w != NULL && *w >= '0' && *w <= '9'; w++) {
        v = v * 10 + (*w - '0');
    }
    im->w = v;
    v     = 0;
    for (const char *h = node_attr(img, "height"); h != NULL && *h >= '0' && *h <= '9'; h++) {
        v = v * 10 + (*h - '0');
    }
    im->h = v;
    return im;
}

/* -- text ---------------------------------------------------------------------------------------- */

static face_t *face_for(const style_t *s)
{
    return s->bold == 1 ? face_bold : s->bold == 2 ? face_light : face_regular;
}

static int font_of(const style_t *s)
{
    return s->mono ? FONT_MONO : s->bold == 1 ? FONT_BOLD : s->bold == 2 ? FONT_LIGHT : FONT_REGULAR;
}

static int cps(const char *t, int n)
{
    int c = 0;
    for (int i = 0; i < n; i++) {
        c += ((uint8_t)t[i] & 0xC0) != 0x80;
    }
    return c;
}

static int measure(const style_t *s, const char *t, int n)
{
    if (s->mono) {
        return cps(t, n) * MONO_W;
    }
    return text_width_n(face_for(s), s->font_size, t, n, 0);
}

static void metrics(const style_t *s, int *asc, int *desc, int *lh)
{
    if (s->mono) {
        *asc  = 12;
        *desc = 4;
    } else {
        text_metrics_t m;
        text_metrics(face_for(s), s->font_size, &m);
        *asc  = m.ascent;
        *desc = m.descent;
    }
    const int normal = (*asc + *desc) * 115 / 100;
    *lh              = s->line_height != 0 ? s->font_size * s->line_height / 100 : normal;
    if (s->mono && *lh < MONO_H + 2) {
        *lh = MONO_H + 2;
    }
}

/* -- lines ----------------------------------------------------------------------------------------- */

static void take_margin(flow_t *f)
{
    if (!f->any && f->pending_margin > 0) {
        f->y += f->pending_margin;
        f->pending_margin = 0;
    }
}

static void finish_line(lctx_t *x, flow_t *f, int forced_lh)
{
    page_t *p = x->p;
    if (!f->any) {
        if (forced_lh > 0) {
            take_margin(f);
            f->y += forced_lh;
        }
        f->space_pending = 0;
        f->x             = f->left;
        return;
    }
    const int asc = f->ascent, desc = f->descent;
    const int used  = f->x - f->ll;
    const int room  = f->lr - f->ll;
    const int shift = f->align == AL_CENTER ? (room - used) / 2 : f->align == AL_RIGHT ? room - used : 0;
    for (int i = f->line_start; i < p->nitems; i++) {
        item_t *it = &p->items[i];
        it->x += shift > 0 ? shift : 0;
        if (it->kind == IT_TEXT) {
            it->y = f->y;
            it->h = asc + desc;
            it->base += (int16_t)asc; /* base held the item's own offset from the baseline */
        } else if (it->kind == IT_RECT) {
            it->y = f->y + asc - it->base; /* an inline background: base is its ascent */
        } else {
            it->y = f->y + asc - it->base; /* images and fields sit on the baseline */
        }
    }
    /* Inline blocks, now that their places are known. */
    const int end = p->nitems;
    for (int i = f->line_start; i < end; i++) {
        item_t *it = &p->items[i];
        if (it->kind == IT_INLINE_BLOCK && it->field != NULL) {
            node_t   *n  = it->field;
            const int mt = n->style->margin[0] == LEN_AUTO ? 0 : n->style->margin[0];
            const int ix = it->x, iy = it->y + mt, iw = it->w, saved = x->link;
            it->field    = NULL;
            x->link      = it->link;
            block_at(x, n, ix, iy, iw);
            x->link = saved;
        }
    }
    f->y += asc + desc;
    f->x             = f->left;
    f->line_start    = p->nitems;
    f->ascent        = 0;
    f->descent       = 0;
    f->any           = 0;
    f->indent        = 0;
    f->space_pending = 0;
}

/* Where a line at f->y may go, between the floats beside it; moved down
 * below them if what is left is too narrow to be of use. */
static void line_bounds(lctx_t *x, flow_t *f)
{
    for (int guard = 0; guard < 12; guard++) {
        int l = f->left, r = f->left + f->width, below = 1 << 30;
        for (int i = 0; i < x->nfl; i++) {
            const int fy = x->fl[i].y, fb = x->fl[i].y + x->fl[i].h;
            if (fb <= f->y || fy >= f->y + 16 || x->fl[i].x >= r || x->fl[i].x + x->fl[i].w <= l) {
                continue;
            }
            if (x->fl[i].side == 1) {
                l = x->fl[i].x + x->fl[i].w > l ? x->fl[i].x + x->fl[i].w : l;
            } else {
                r = x->fl[i].x < r ? x->fl[i].x : r;
            }
            below = fb < below ? fb : below;
        }
        if (r - l >= 48 || r - l >= f->width || below == 1 << 30) {
            f->ll = l;
            f->lr = r > l ? r : l + 1;
            return;
        }
        f->y = below;
    }
    f->ll = f->left;
    f->lr = f->left + f->width;
}

static void begin_item(flow_t *f, lctx_t *x)
{
    if (!f->any) {
        take_margin(f);
        f->line_start = x->p->nitems;
        line_bounds(x, f);
        f->x = f->ll + f->indent;
    }
}

static void grow_line(flow_t *f, int asc, int desc)
{
    f->ascent  = asc > f->ascent ? asc : f->ascent;
    f->descent = desc > f->descent ? desc : f->descent;
}

/* One word (or a piece of preformatted line), at the pen. */
static void word(lctx_t *x, flow_t *f, const style_t *s, const char *t, int n)
{
    page_t   *p = x->p;
    const int sw = f->space_pending && f->any ? measure(s, " ", 1) : 0;
    int       w  = measure(s, t, n);
    const int wrap = f->ws == WS_NORMAL || f->ws == WS_PRE_WRAP;
    if (f->any && (wrap || (f->space_pending && f->space_breaks)) && f->x + sw + w > f->lr) {
        finish_line(x, f, 0);
    }
    /* Longer than a whole line: cut where it fits. */
    while (wrap && w > (f->any ? f->lr - f->ll : f->width) && n > 1) {
        begin_item(f, x);
        if (w <= f->lr - f->ll) {
            break; /* below the floats, it fits after all */
        }
        const int room = f->lr - f->x;
        int       fit  = 0;
        if (s->mono) {
            int c = 0;
            for (int i = 0; i < n && (c + 1) * MONO_W <= room; i++) {
                if (((uint8_t)t[i] & 0xC0) != 0x80) {
                    c++;
                }
                fit = i + 1;
            }
            while (fit < n && ((uint8_t)t[fit] & 0xC0) == 0x80) {
                fit++;
            }
        } else {
            char tmp[256];
            const int k = n < 255 ? n : 255;
            memcpy(tmp, t, (size_t)k);
            tmp[k] = '\0';
            fit    = text_fit(face_for(s), s->font_size, tmp, room);
        }
        if (fit <= 0) {
            if (f->any) {
                finish_line(x, f, 0);
                continue;
            }
            fit = 1;
            while (fit < n && ((uint8_t)t[fit] & 0xC0) == 0x80) {
                fit++;
            }
        }
        /* Fewer than all of it, always: text_fit and measure can differ by a
         * pixel, and the whole word again would come straight back here. */
        if (fit >= n) {
            fit = n - 1;
            while (fit > 1 && ((uint8_t)t[fit] & 0xC0) == 0x80) {
                fit--;
            }
        }
        word(x, f, s, t, fit);
        finish_line(x, f, 0);
        t += fit;
        n -= fit;
        w = measure(s, t, n);
    }
    begin_item(f, x);
    int asc, desc, lh;
    metrics(s, &asc, &desc, &lh);
    const int half = (lh - asc - desc) / 2;
    const int lift = s->valign == 1 ? s->font_size / 2 : s->valign == 2 ? -s->font_size / 4 : 0;
    grow_line(f, asc + half + lift, desc + (lh - asc - desc - half) - lift);

    /* Joined to the last item, if it is the same text run going on. */
    item_t   *last = p->nitems > f->line_start ? &p->items[p->nitems - 1] : NULL;
    const int gap  = f->space_pending && f->any ? sw : 0;
    if (last != NULL && last->kind == IT_TEXT && last->text + last->len + (gap ? 1 : 0) == t &&
        last->font == font_of(s) && last->size == s->font_size && last->color == s->color &&
        last->link == x->link && last->underline == s->underline && last->strike == s->strike && s->bg == 0 &&
        lift == 0) {
        last->len += (gap ? 1 : 0) + n;
        last->w = f->x + gap + w - last->x;
        f->x += gap + w;
        f->space_pending = 0;
        f->any           = 1;
        return;
    }
    if (s->bg != 0 && (s->bg >> 24) > 0) {
        item_t *r = add(p, IT_RECT);
        if (r != NULL) {
            r->x     = f->x + gap - 2;
            r->w     = w + 4;
            r->h     = asc + desc + 2;
            r->base  = (int16_t)(asc + 1);
            r->color = s->bg;
            r->radius = 3;
        }
    }
    item_t *it = add(p, IT_TEXT);
    if (it == NULL) {
        return;
    }
    it->font      = (uint8_t)font_of(s);
    it->size      = s->font_size;
    it->x         = f->x + gap;
    it->w         = w;
    it->base      = (int16_t)(-lift);
    it->color     = s->color;
    it->text      = t;
    it->len       = n;
    it->link      = x->link;
    it->underline = s->underline;
    it->strike    = s->strike;
    it->italic    = s->italic;
    it->node      = x->tnode;
    f->x += gap + w;
    f->space_pending = 0;
    f->any           = 1;
}

static int is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

static void text(lctx_t *x, flow_t *f, const style_t *s, const char *t)
{
    if (s->hidden || t == NULL) {
        return;
    }
    if (s->white_space == WS_PRE || s->white_space == WS_PRE_WRAP) {
        const int saved = f->ws;
        f->ws           = s->white_space;
        int lh, a, d;
        metrics(s, &a, &d, &lh);
        for (const char *p = t; *p != '\0';) {
            const char *e = p;
            while (*e != '\0' && *e != '\n') {
                e++;
            }
            /* Tabs to the next of every eight columns: in a copy, in the arena. */
            if (e > p) {
                if (memchr_simple(p, '\t', (size_t)(e - p))) {
                    char  *buf = arena_alloc(&x->p->layout_arena, (size_t)(e - p) * 8 + 1);
                    size_t o   = 0;
                    for (const char *c = p; c < e && buf != NULL; c++) {
                        if (*c == '\t') {
                            do {
                                buf[o++] = ' ';
                            } while (o % 8 != 0);
                        } else {
                            buf[o++] = *c;
                        }
                    }
                    if (buf != NULL) {
                        word(x, f, s, buf, (int)o);
                    }
                } else if (s->white_space == WS_PRE_WRAP) {
                    for (const char *w = p; w < e;) {
                        const char *we = w;
                        while (we < e && *we != ' ') {
                            we++;
                        }
                        if (we > w) {
                            word(x, f, s, w, (int)(we - w));
                        }
                        if (we < e) {
                            f->space_pending = 1;
                            we++;
                        }
                        w = we;
                    }
                } else {
                    word(x, f, s, p, (int)(e - p));
                }
            }
            if (*e == '\n') {
                finish_line(x, f, lh);
                e++;
            }
            p = e;
        }
        f->ws = saved;
        return;
    }
    /* Normal text: every run of white space is one space. */
    const size_t len = strlen(t);
    char        *buf = arena_alloc(&x->p->layout_arena, len + 1);
    if (buf == NULL) {
        return;
    }
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        if (is_space(t[i])) {
            if (o == 0 || buf[o - 1] != ' ') {
                buf[o++] = ' ';
            }
        } else if ((uint8_t)t[i] == 0xC2 && i + 1 < len && (uint8_t)t[i + 1] == 0xA0) {
            buf[o++] = (char)0xC2, buf[o++] = (char)0xA0; /* a no-break space stays one, unbroken */
            i++;
        } else {
            buf[o++] = t[i];
        }
    }
    buf[o] = '\0';
    if (s->transform != 0) {
        /* text-transform, on ASCII letters: what pages use it for (headings, buttons). */
        int start = 1;
        for (size_t i = 0; i < o; i++) {
            char *ch = &buf[i];
            if (s->transform == 1 && *ch >= 'a' && *ch <= 'z') {
                *ch = (char)(*ch - 32);
            } else if (s->transform == 2 && *ch >= 'A' && *ch <= 'Z') {
                *ch = (char)(*ch + 32);
            } else if (s->transform == 3 && start && *ch >= 'a' && *ch <= 'z') {
                *ch = (char)(*ch - 32);
            }
            start = *ch == ' ' || *ch == '-';
        }
    }
    const int was = f->ws;
    f->ws         = s->white_space;
    for (size_t i = 0; i < o;) {
        if (buf[i] == ' ') {
            f->space_pending = 1;
            f->space_breaks  = s->white_space == WS_NORMAL || s->white_space == WS_PRE_WRAP;
            i++;
            continue;
        }
        size_t j = i;
        while (j < o && buf[j] != ' ') {
            j++;
        }
        word(x, f, s, buf + i, (int)(j - i));
        i = j;
    }
    f->ws = was;
}

/* -- boxes in a line: images, fields ----------------------------------------------------------------- */

static void inline_box(lctx_t *x, flow_t *f, int kind, int w, int h, int baseline_from_top, item_t **out)
{
    *out = NULL;
    if (w <= 0 || h <= 0) {
        return;
    }
    const int sw = f->space_pending && f->any ? 4 : 0;
    if (f->any && f->ws != WS_NOWRAP && f->x + sw + w > f->lr) {
        finish_line(x, f, 0);
    }
    begin_item(f, x);
    grow_line(f, baseline_from_top, h - baseline_from_top);
    item_t *it = add(x->p, kind);
    if (it == NULL) {
        return;
    }
    it->x    = f->x + (f->any ? sw : 0);
    it->w    = w;
    it->h    = h;
    it->base = (int16_t)baseline_from_top;
    it->link = x->link;
    it->node = x->tnode;
    f->x     = it->x + w;
    f->any   = 1;
    f->space_pending = 0;
    *out     = it;
}

static int number_attr(const node_t *n, const char *name, int def)
{
    const char *v = node_attr(n, name);
    if (v == NULL || *v < '0' || *v > '9') {
        return def;
    }
    int k = 0;
    for (; *v >= '0' && *v <= '9' && k < 100000; v++) {
        k = k * 10 + (*v - '0');
    }
    return k;
}

static void image(lctx_t *x, flow_t *f, node_t *n)
{
    image_t *im = image_of(x->p, n);
    if (im == NULL || n->style->hidden) {
        return;
    }
    int w = im->w, h = im->h;
    if (n->style->width != LEN_AUTO) {
        w = n->style->width;
    }
    if (n->style->height != LEN_AUTO) {
        h = n->style->height;
    }
    if (im->w > 0 && n->style->width == LEN_AUTO) {
        w = zoom_px(x->p, im->w);
    }
    if (im->h > 0 && n->style->height == LEN_AUTO) {
        h = zoom_px(x->p, im->h);
    }
    if (im->pixels != NULL) {
        const int iw = zoom_px(x->p, im->pixels->w), ih = zoom_px(x->p, im->pixels->h);
        if (w == 0 && h == 0) {
            w = iw, h = ih;
        } else if (w == 0) {
            w = h * iw / (ih > 0 ? ih : 1);
        } else if (h == 0) {
            h = w * ih / (iw > 0 ? iw : 1);
        }
    }
    if (n->style->width_pct > 0) {
        const int nw = f->width * n->style->width_pct / 100;
        h            = w > 0 ? h * nw / w : h;
        w            = nw;
    }
    if (w > f->width && w > 0) { /* never wider than its column: scaled down, as max-width: 100% */
        h = h * f->width / w;
        w = f->width;
    }
    if (n->tag == TAG_SVG && (w == 0 || h == 0)) {
        /* An icon with no size anywhere: as big as the text around it. */
        const int em = n->style->font_size;
        w            = w > 0 ? w : h > 0 ? h : em;
        h            = h > 0 ? h : w;
    }
    if (im->pixels == NULL && (w == 0 || h == 0)) {
        /* Not loaded, no size given: its words, if it has any, in grey. */
        if (im->failed && im->alt[0] != '\0') {
            style_t s = *n->style;
            s.color   = 0x808590;
            s.italic  = 1;
            x->tnode  = n;
            text(x, f, &s, arena_strndup(&x->p->layout_arena, im->alt, strlen(im->alt)));
        }
        return;
    }
    item_t *it;
    inline_box(x, f, IT_IMAGE, w, h, h, &it);
    if (it != NULL) {
        it->image = (int)(im - x->p->images);
        it->node  = n;
    }
}

/* All the text below n, spaces folded: a button's label. */
static void flat_text(const node_t *n, char *out, size_t cap, size_t *o)
{
    for (const node_t *c = n->first; c != NULL && *o + 1 < cap; c = c->next) {
        if (c->type == NODE_TEXT) {
            for (const char *t = c->text; *t != '\0' && *o + 1 < cap; t++) {
                if (is_space(*t)) {
                    if (*o > 0 && out[*o - 1] != ' ') {
                        out[(*o)++] = ' ';
                    }
                } else {
                    out[(*o)++] = *t;
                }
            }
        } else if (c->style == NULL || c->style->display != D_NONE) {
            flat_text(c, out, cap, o);
        }
    }
    out[*o] = '\0';
}

/* A field's own width, before its column limits it; and its height. */
static int field_size(const page_t *pg, node_t *n, int *hp)
{
    const style_t *s    = n->style;
    const char    *type = node_attr(n, "type");
    int            w = 0, h = s->font_size + 14;
    char           label[128];
    size_t         o = 0;
    label[0]         = '\0';
    if (n->tag == TAG_BUTTON) {
        flat_text(n, label, sizeof(label), &o);
        w = measure(s, label, (int)strlen(label)) + 28;
    } else if (n->tag == TAG_SELECT) {
        int widest = 40;
        for (const node_t *op = n->first; op != NULL; op = op->next) {
            if (op->tag == TAG_OPTION) {
                o = 0;
                flat_text(op, label, sizeof(label), &o);
                const int ow = measure(s, label, (int)strlen(label));
                widest       = ow > widest ? ow : widest;
            }
        }
        w = widest + 36;
    } else if (n->tag == TAG_TEXTAREA) {
        w = zoom_px(pg, number_attr(n, "cols", 40) * 8 + 16);
        h = zoom_px(pg, number_attr(n, "rows", 3) * 20 + 12);
    } else if (type != NULL && (strcmp(type, "checkbox") == 0 || strcmp(type, "radio") == 0)) {
        w = h = zoom_px(pg, 16);
    } else if (type != NULL && (strcmp(type, "submit") == 0 || strcmp(type, "button") == 0 ||
                                strcmp(type, "reset") == 0 || strcmp(type, "image") == 0)) {
        const char *v = node_attr(n, "value");
        ksnprintf_simple(label, sizeof(label), v != NULL ? v : strcmp(type, "reset") == 0 ? "Reset" : "Submit");
        w = measure(s, label, (int)strlen(label)) + 28;
    } else {
        const int size = number_attr(n, "size", 0);
        w              = zoom_px(pg, size > 0 ? size * 8 + 20 : 220);
    }
    if (s->width != LEN_AUTO && s->width > 0) {
        w = s->width;
    }
    if (s->height != LEN_AUTO && s->height > 8 && s->height < 2000) {
        h = s->height;
    }
    *hp = h;
    return w;
}

static void field(lctx_t *x, flow_t *f, node_t *n)
{
    const style_t *s = n->style;
    int            h;
    int            w = field_size(x->p, n, &h);
    if (s->width_pct > 0) {
        w = f->width * s->width_pct / 100;
    }
    w = w > f->width ? f->width : w;
    item_t *it;
    const char *type     = node_attr(n, "type");
    const int   check    = n->tag == TAG_INPUT && type != NULL && (strcmp(type, "checkbox") == 0 || strcmp(type, "radio") == 0);
    const int   baseline = check ? h - 2 : h / 2 + s->font_size * 5 / 16; /* where draw_field puts its text */
    inline_box(x, f, IT_FIELD, w, h, baseline, &it);
    if (it != NULL) {
        it->field = n;
        it->node  = n;
        it->size  = s->font_size;
        it->color = s->color;
    }
}

/* A picture's or a field's width for intrinsic sizing: what the page asks,
 * or what is known of the picture by now, or what the field will be. */
static int replaced_width(const page_t *pg, node_t *n)
{
    const style_t *st = n->style;
    if (n->tag != TAG_IMG && n->tag != TAG_SVG) {
        int h;
        return field_size(pg, n, &h);
    }
    if (st->width != LEN_AUTO && st->width > 0) {
        return st->width;
    }
    for (int i = 0; i < pg->nimages; i++) {
        const image_t *im = &pg->images[i];
        if (im->node != n) {
            continue;
        }
        if (im->w > 0) {
            return zoom_px(pg, im->w);
        }
        if (im->pixels != NULL) {
            if (st->height != LEN_AUTO && st->height > 0 && im->pixels->h > 0) {
                return st->height * im->pixels->w / im->pixels->h;
            }
            return zoom_px(pg, im->pixels->w);
        }
    }
    if (n->tag == TAG_SVG) {
        return st->font_size;
    }
    return zoom_px(pg, number_attr(n, "width", 0));
}

/* -- floats and positioned boxes ------------------------------------------------------------------ */

static void intrinsic_width(const page_t *pg, node_t *n, int *minw, int *maxw);

/* intrinsic_width, remembered for this layout. */
static void iwidth(lctx_t *x, node_t *n, int *minw, int *maxw)
{
    if (x->ic != NULL) {
        struct icache *c = &x->ic[slot_of(n, 0)];
        if (c->n == n) {
            *minw = c->mn, *maxw = c->mx;
            return;
        }
        intrinsic_width(x->p, n, minw, maxw);
        c->n = n, c->mn = *minw, c->mx = *maxw;
        return;
    }
    intrinsic_width(x->p, n, minw, maxw);
}

static int margin_of(const style_t *st, int side)
{
    return st->margin[side] == LEN_AUTO ? 0 : st->margin[side];
}

/* A box's width as a float or an absolute box: what it asks, else as wide
 * as its contents, at most room. */
static int shrink_width(lctx_t *x, node_t *ch, int room)
{
    const style_t *st = ch->style;
    int            mn, mx;
    iwidth(x, ch, &mn, &mx);
    int w = st->width != LEN_AUTO && st->width > 0 ? st->width
            : st->width_pct > 0                    ? room * st->width_pct / 100 + st->width_add
                                                   : mx;
    const int maxw = st->max_width != LEN_AUTO ? st->max_width : st->max_width_pct > 0 ? room * st->max_width_pct / 100 : 0;
    w              = maxw > 0 && w > maxw ? maxw : w;
    w              = st->min_width != LEN_AUTO && w < st->min_width ? st->min_width : w;
    return w > room ? room : w < 1 ? 1 : w;
}

/* The lowest bottom of the floats on side (1 left, 2 right, 3 either) that
 * reach below y: where clear puts a box. */
static int floats_bottom(const lctx_t *x, int side, int y)
{
    int b = y;
    for (int i = 0; i < x->nfl; i++) {
        if ((x->fl[i].side & side) && x->fl[i].y + x->fl[i].h > b) {
            b = x->fl[i].y + x->fl[i].h;
        }
    }
    return b;
}

/* The room beside the floats at [y, y + h) within [left, left + width). */
static void room_beside(const lctx_t *x, int left, int width, int y, int h, int *l, int *r, int *below)
{
    *l     = left;
    *r     = left + width;
    *below = 1 << 30;
    for (int i = 0; i < x->nfl; i++) {
        const int fy = x->fl[i].y, fb = x->fl[i].y + x->fl[i].h;
        if (fb <= y || fy >= y + h || x->fl[i].x >= *r || x->fl[i].x + x->fl[i].w <= *l) {
            continue;
        }
        if (x->fl[i].side == 1) {
            *l = x->fl[i].x + x->fl[i].w > *l ? x->fl[i].x + x->fl[i].w : *l;
        } else {
            *r = x->fl[i].x < *r ? x->fl[i].x : *r;
        }
        *below = fb < *below ? fb : *below;
    }
}

/* A float: at the top of the line, beside the floats already there - below
 * them if it does not fit - and its place kept for the lines after it. */
static void place_float(lctx_t *x, flow_t *f, node_t *ch)
{
    const style_t *st = ch->style;
    const int      ml = margin_of(st, 3), mr = margin_of(st, 1), mt = margin_of(st, 0), mb = margin_of(st, 2);
    const int      w  = shrink_width(x, ch, f->width - ml - mr > 1 ? f->width - ml - mr : 1);
    int            y  = f->y + (f->any ? 0 : f->pending_margin);
    if (st->clear) {
        y = floats_bottom(x, st->clear, y);
    }
    int l = f->left, r = f->left + f->width;
    for (int guard = 0; guard < 12; guard++) {
        int below;
        room_beside(x, f->left, f->width, y, 1, &l, &r, &below);
        if (r - l >= w + ml + mr || below == 1 << 30) {
            break;
        }
        y = below;
    }
    const int bx = st->float_side == 1 ? l : r - w - ml - mr;
    const int saved_link = x->link;
    const int h = layout_block(x, ch, bx, y + mt, w + ml + mr, -1);
    x->link     = saved_link;
    if (x->nfl < 48) {
        x->fl[x->nfl].x    = bx;
        x->fl[x->nfl].y    = y;
        x->fl[x->nfl].w    = w + ml + mr;
        x->fl[x->nfl].h    = h + mt + mb;
        x->fl[x->nfl].side = st->float_side;
        x->nfl++;
    }
}

/* An absolutely positioned box, out of the flow: against its containing
 * block if it says where, else where it would have been. A box fixed to
 * the window's foot - a cookie notice, a chat button - is not shown: a page
 * here has no window's foot to keep it at. */
static void place_abs(lctx_t *x, node_t *ch, int static_x, int static_y)
{
    const style_t *st    = ch->style;
    const int      fixed = st->position == POS_FIXED;
    if (fixed && st->inset[0] == LEN_AUTO && st->inset[2] != LEN_AUTO) {
        return;
    }
    const int cbl = fixed ? 0 : x->cb_left, cbt = fixed ? 0 : x->cb_top, cbw = fixed ? x->p->width : x->cb_w;
    const int ml = margin_of(st, 3), mr = margin_of(st, 1), mt = margin_of(st, 0);
    int       w;
    if (st->width == LEN_AUTO && st->width_pct <= 0 && st->inset[1] != LEN_AUTO && st->inset[3] != LEN_AUTO) {
        w = cbw - st->inset[1] - st->inset[3] - ml - mr; /* left and right both: stretched between */
    } else {
        w = shrink_width(x, ch, cbw - ml - mr > 1 ? cbw - ml - mr : 1);
    }
    w            = w < 1 ? 1 : w;
    const int bx = st->inset[3] != LEN_AUTO ? cbl + st->inset[3]
                   : st->inset[1] != LEN_AUTO ? cbl + cbw - st->inset[1] - w - ml - mr
                                              : static_x;
    const int by = st->inset[0] != LEN_AUTO ? cbt + st->inset[0] : static_y;
    const int saved_link = x->link, saved_fl = x->nfl;
    layout_block(x, ch, bx, by + mt, w + ml + mr, -1);
    x->link = saved_link;
    x->nfl  = saved_fl; /* its floats are its own */
}

static int out_of_flow(const style_t *st)
{
    return st->position == POS_ABSOLUTE || st->position == POS_FIXED;
}

/* -- blocks ------------------------------------------------------------------------------------------- */

static void flow(lctx_t *x, node_t *n, flow_t *f);
static void intrinsic_width(const page_t *pg, node_t *n, int *minw, int *maxw);
static int  table(lctx_t *x, node_t *n, int left, int top, int width);

static int block_level(int d)
{
    return d == D_BLOCK || d == D_LIST_ITEM || d == D_TABLE || d == D_ROW || d == D_CELL || d == D_ROW_GROUP ||
           d == D_CAPTION || d == D_FLEX || d == D_GRID;
}

static int flex(lctx_t *x, node_t *n, int left, int top, int width);
static int grid(lctx_t *x, node_t *n, int left, int top, int width);

/* A block child in a flow: the line ends, the block takes its place. */
static void place_block(lctx_t *x, flow_t *f, node_t *ch, int list_index)
{
    finish_line(x, f, 0);
    const style_t *st  = ch->style;
    const int      mt  = st->margin[0] == LEN_AUTO ? 0 : st->margin[0];
    const int      mb  = st->margin[2] == LEN_AUTO ? 0 : st->margin[2];
    int            gap = mt > f->pending_margin ? mt : f->pending_margin;
    if (st->clear) {
        const int below = floats_bottom(x, st->clear, f->y + gap);
        gap             = below - f->y > gap ? below - f->y : gap;
    }
    /* A table, a flex box, a box that clips: never under a float, beside it,
     * or below it if there is not room. */
    int left = f->left, width = f->width;
    if (x->nfl > 0 && (st->display == D_TABLE || st->display == D_FLEX || st->display == D_GRID || st->clip)) {
        for (int guard = 0; guard < 12; guard++) {
            int l, r, below;
            room_beside(x, f->left, f->width, f->y + gap, 24, &l, &r, &below);
            if (below == 1 << 30 || r - l >= f->width) {
                break;
            }
            if (r - l >= 200 || r - l >= f->width * 2 / 3) {
                left = l, width = r - l;
                break;
            }
            gap = below - f->y;
        }
    }
    const int h = layout_block(x, ch, left, f->y + gap, width, list_index);
    f->y += gap + h;
    f->pending_margin = mb;
    f->line_start     = x->p->nitems;
}

static void flow(lctx_t *x, node_t *n, flow_t *f)
{
    if (++x->depth > DEPTH_MAX) {
        x->depth--;
        return;
    }
    int counter = 0;
    if (n->tag == TAG_OL) {
        counter = number_attr(n, "start", 1) - 1;
    }
    /* A <details> that is closed shows its <summary> only; a summary has
     * the triangle that says which. */
    const int closed = n->tag == TAG_DETAILS && node_attr(n, "open") == NULL;
    if (n->tag == TAG_SUMMARY && n->parent != NULL && n->parent->tag == TAG_DETAILS) {
        /* A triangle, drawn: a bullet whose font field says open (2) or closed (1). */
        const int sz = n->style->font_size * 6 / 10;
        item_t   *it;
        x->tnode = n;
        inline_box(x, f, IT_BULLET, sz + sz / 2, sz, sz, &it);
        if (it != NULL) {
            it->font  = (uint8_t)(node_attr(n->parent, "open") != NULL ? 2 : 1);
            it->color = n->style->color;
            it->node  = n;
        }
    }
    for (node_t *ch = n->first; ch != NULL; ch = ch->next) {
        if (closed && ch->tag != TAG_SUMMARY) {
            continue;
        }
        if (ch->type == NODE_TEXT) {
            x->tnode = ch;
            text(x, f, n->style, ch->text);
            continue;
        }
        const style_t *st = ch->style;
        if (st == NULL || st->display == D_NONE) {
            continue;
        }
        if (out_of_flow(st)) {
            place_abs(x, ch, f->any ? f->x : f->left + f->indent, f->y + (f->any ? 0 : f->pending_margin));
            continue;
        }
        if (st->float_side != 0) {
            place_float(x, f, ch);
            continue;
        }
        if (ch->tag == TAG_SVG && !block_level(st->display)) {
            const int saved = x->link;
            image(x, f, ch);
            x->link = saved;
            continue;
        }
        if (block_level(st->display)) {
            if (st->display == D_LIST_ITEM) {
                counter = number_attr(ch, "value", counter + 1);
            }
            place_block(x, f, ch, st->display == D_LIST_ITEM ? counter : 0);
            continue;
        }
        switch (ch->tag) {
        case TAG_BR: {
            int a, d, lh;
            metrics(n->style, &a, &d, &lh);
            finish_line(x, f, lh);
            break;
        }
        case TAG_IMG: case TAG_INPUT: case TAG_SELECT: case TAG_TEXTAREA: {
            /* A <button> is not among them: it is laid out as the box it is. */
            node_t *outer = x->p->layout_el;
            x->p->layout_el = ch;
            if (ch->tag == TAG_IMG) {
                image(x, f, ch);
            } else {
                field(x, f, ch);
            }
            x->p->layout_el = outer;
            break;
        }
        case TAG_WBR: break;
        default: {
            const int saved = x->link;
            if (ch->tag == TAG_A && node_attr(ch, "href") != NULL) {
                x->link = new_link(x->p, ch);
            }
            if (st->display == D_INLINE_BLOCK) {
                /* A block of its own in the line: as wide as it asks or as its contents,
                 * as tall as laying it out once - aside, then undone - says; laid out for
                 * real where the finished line puts it. */
                int mn, mx;
                iwidth(x, ch, &mn, &mx);
                int w = st->width != LEN_AUTO && st->width > 0 ? st->width
                        : st->width_pct > 0                    ? f->width * st->width_pct / 100
                                                               : mx;
                const int maxw = st->max_width != LEN_AUTO ? st->max_width
                                 : st->max_width_pct > 0   ? f->width * st->max_width_pct / 100
                                                           : 0;
                w = maxw > 0 && w > maxw ? maxw : w;
                w = st->min_width != LEN_AUTO && w < st->min_width ? st->min_width : w;
                w = w > f->width ? f->width : w < 1 ? 1 : w;
                const int saved_items = x->p->nitems, saved_links = x->p->nlinks, saved_fl = x->nfl;
                const int ml0 = st->margin[3] == LEN_AUTO ? 0 : st->margin[3], mr0 = st->margin[1] == LEN_AUTO ? 0 : st->margin[1];
                w                     = w + ml0 + mr0 > f->width ? f->width - ml0 - mr0 : w;
                w                     = w < 1 ? 1 : w;
                const int h           = block_at(x, ch, 0, 0, w + ml0 + mr0);
                /* Its baseline is its last line's: the lowest text laid out. */
                int base = -1, base_y = -1;
                for (int i = saved_items; i < x->p->nitems; i++) {
                    const item_t *t = &x->p->items[i];
                    if (t->kind == IT_TEXT && t->y >= base_y) {
                        base_y = t->y;
                        base   = t->y + t->base;
                    }
                }
                x->p->nitems          = saved_items;
                x->p->nlinks          = saved_links;
                x->nfl                = saved_fl;
                const int mlr = (st->margin[1] == LEN_AUTO ? 0 : st->margin[1]) + (st->margin[3] == LEN_AUTO ? 0 : st->margin[3]);
                const int mt  = st->margin[0] == LEN_AUTO ? 0 : st->margin[0];
                const int mtb = mt + (st->margin[2] == LEN_AUTO ? 0 : st->margin[2]);
                item_t   *it;
                inline_box(x, f, IT_INLINE_BLOCK, w + mlr, h + mtb, base >= 0 && base <= h ? mt + base : h + mtb, &it);
                if (it != NULL) {
                    it->field = ch; /* laid out when the line is done: its margins inside the place kept */
                }
                x->link = saved;
                break;
            }
            const int lead  = (st->margin[3] == LEN_AUTO ? 0 : st->margin[3]) + st->padding[3] + st->border[3];
            const int trail = (st->margin[1] == LEN_AUTO ? 0 : st->margin[1]) + st->padding[1] + st->border[1];
            if (lead > 0 && lead < 200) {
                begin_item(f, x);
                f->x += lead;
            }
            node_t *outer = x->p->layout_el;
            x->p->layout_el = ch;
            flow(x, ch, f);
            x->p->layout_el = outer;
            if (trail > 0 && trail < 200 && f->any) {
                f->x += trail;
            }
            x->link = saved;
            break;
        }
        }
    }
    x->depth--;
}

static const char *roman(int n, char *buf)
{
    static const struct {
        int         v;
        const char *s;
    } r[] = { { 1000, "m" }, { 900, "cm" }, { 500, "d" }, { 400, "cd" }, { 100, "c" }, { 90, "xc" }, { 50, "l" },
              { 40, "xl" }, { 10, "x" }, { 9, "ix" }, { 5, "v" }, { 4, "iv" }, { 1, "i" } };
    size_t o = 0;
    for (unsigned i = 0; i < sizeof(r) / sizeof(r[0]) && n > 0 && o < 12; i++) {
        while (n >= r[i].v && o < 12) {
            for (const char *c = r[i].s; *c != '\0'; c++) {
                buf[o++] = *c;
            }
            n -= r[i].v;
        }
    }
    buf[o] = '\0';
    return buf;
}

static void marker(lctx_t *x, const style_t *s, int content_left, int first_item, int top, int index)
{
    page_t *p = x->p;
    if (s->list == LS_NONE) {
        return;
    }
    int base_y = top, size = s->font_size, asc, desc, lh;
    metrics(s, &asc, &desc, &lh);
    base_y = top + (lh - asc - desc) / 2 + asc;
    for (int i = first_item; i < p->nitems; i++) {
        if (p->items[i].kind == IT_TEXT) {
            base_y = p->items[i].y + p->items[i].base;
            size   = p->items[i].size;
            break;
        }
    }
    if (s->list == LS_DECIMAL || s->list == LS_ALPHA || s->list == LS_ROMAN) {
        char *buf = arena_alloc(&p->layout_arena, 16);
        if (buf == NULL) {
            return;
        }
        if (s->list == LS_DECIMAL) {
            int    v = index, k = 0;
            char   rev[12];
            do {
                rev[k++] = (char)('0' + v % 10);
                v /= 10;
            } while (v > 0 && k < 11);
            int o = 0;
            while (k > 0) {
                buf[o++] = rev[--k];
            }
            buf[o++] = '.';
            buf[o]   = '\0';
        } else if (s->list == LS_ALPHA) {
            buf[0] = (char)('a' + (index - 1) % 26), buf[1] = '.', buf[2] = '\0';
        } else {
            roman(index, buf);
            const size_t l = strlen(buf);
            buf[l] = '.', buf[l + 1] = '\0';
        }
        style_t ms   = *s;
        ms.font_size = (int16_t)size;
        ms.underline = 0;
        const int w  = measure(&ms, buf, (int)strlen(buf));
        item_t   *it = add(p, IT_TEXT);
        if (it != NULL) {
            it->font  = (uint8_t)font_of(&ms);
            it->size  = (int16_t)size;
            it->x     = content_left - w - 8;
            it->y     = base_y - asc;
            it->h     = asc + desc;
            it->base  = (int16_t)asc;
            it->w     = w;
            it->color = s->color;
            it->text  = buf;
            it->len   = (int)strlen(buf);
        }
        return;
    }
    item_t *it = add(p, IT_BULLET);
    if (it != NULL) {
        const int d = size >= 14 ? 6 : 5;
        it->x       = content_left - 16;
        it->y       = base_y - size * 35 / 100 - d / 2;
        it->w = it->h = d;
        it->color     = s->color;
        it->base      = (int16_t)s->list;
    }
}

static int block_at(lctx_t *x, node_t *n, int left, int top, int avail)
{
    return layout_block(x, n, left, top, avail, -1);
}

static int layout_block(void *xv, node_t *n, int left, int top, int avail, int list_index)
{
    lctx_t        *x  = xv;
    page_t        *p  = x->p;
    const style_t *st = n->style;
    const int      force = x->force_h; /* this block's, not its children's */
    x->force_h           = 0;
    if (++x->depth > DEPTH_MAX) {
        x->depth--;
        return 0;
    }
    node_t *outer_el = p->layout_el;
    p->layout_el     = n;
    const int ml = st->margin[3] == LEN_AUTO ? 0 : st->margin[3];
    const int mr = st->margin[1] == LEN_AUTO ? 0 : st->margin[1];
    int       w  = avail - ml - mr;
    if (st->width != LEN_AUTO && st->width > 0) {
        w = st->width;
    } else if (st->width_pct > 0) {
        w = avail * st->width_pct / 100 + st->width_add;
    }
    if (st->display == D_TABLE && st->width == LEN_AUTO && st->width_pct <= 0) {
        /* A table with no width of its own: as wide as its contents want, if there is room. */
        int mn, mx;
        iwidth(x, n, &mn, &mx);
        mx = mx < mn ? mn : mx;
        w  = mx < w ? mx : w;
    }
    int maxw = st->max_width != LEN_AUTO ? st->max_width : st->max_width_pct > 0 ? avail * st->max_width_pct / 100 : 0;
    if (maxw > 0 && w > maxw) {
        w = maxw;
    }
    if (st->min_width != LEN_AUTO && w < st->min_width) {
        w = st->min_width;
    }
    w = w > avail - ml - mr && avail - ml - mr > 40 ? avail - ml - mr : w;
    w = w < 8 ? 8 : w;
    int box_left = left + ml;
    const int centred = n->parent != NULL && n->parent->style != NULL && n->parent->style->align == AL_CENTER &&
                        (st->width != LEN_AUTO || st->width_pct > 0) && st->margin[1] == 0 && st->margin[3] == 0;
    if ((st->margin[3] == LEN_AUTO && st->margin[1] == LEN_AUTO && w < avail) || (centred && w < avail)) {
        box_left = left + (avail - w) / 2;
    } else if (st->margin[3] == LEN_AUTO && st->margin[1] != LEN_AUTO && w < avail) {
        box_left = left + avail - w - mr;
    }
    const int bl = st->border[3], br = st->border[1], bt = st->border[0], bb = st->border[2];
    const int pl = st->padding[3], pr = st->padding[1], pt = st->padding[0], pb = st->padding[2];
    /* A positioned box is what its absolute descendants are placed against. */
    const int saved_cb[3] = { x->cb_left, x->cb_top, x->cb_w };
    if (st->position != POS_STATIC) {
        x->cb_left = box_left + bl;
        x->cb_top  = top + bt;
        x->cb_w    = w - bl - br;
    }
    /* A box that holds its floats - it clips, it is a cell, a flex item, a
     * block in a line - grows to them, and they stay inside it. */
    const int holds = st->clip || st->display == D_CELL || st->display == D_INLINE_BLOCK || st->display == D_FLEX ||
                      st->display == D_GRID || n->tag == TAG_BODY || n->tag == TAG_HTML ||
                      (n->parent != NULL && n->parent->style != NULL &&
                       (n->parent->style->display == D_FLEX || n->parent->style->display == D_GRID));
    const int nfl0 = x->nfl;

    int bg_item = -1;
    if (st->bg != 0 && (st->bg >> 24) > 0 && !st->hidden) {
        item_t *r = add(p, IT_RECT);
        if (r != NULL) {
            r->color  = st->bg;
            r->color2 = st->bg2;
            r->radius = st->radius;
            r->node   = n;
            bg_item   = p->nitems - 1;
        }
    }
    const int first = p->nitems;
    int       content_h;
    const int cl = box_left + bl + pl, cw = w - bl - pl - pr - br > 8 ? w - bl - pl - pr - br : 8;
    const int is_flex = st->display == D_FLEX || (st->display == D_INLINE_BLOCK && st->flex_inside == 1);
    const int is_grid = st->display == D_GRID || (st->display == D_INLINE_BLOCK && st->flex_inside == 2);
    content_h         = -1;
    if (n->tag == TAG_IMG || n->tag == TAG_SVG || n->tag == TAG_INPUT || n->tag == TAG_SELECT ||
        n->tag == TAG_TEXTAREA) {
        /* A picture or a field as a block, or as a flex item: itself, on a line of its own. */
        flow_t f     = { 0 };
        f.left       = cl;
        f.width      = cw;
        f.y          = top + bt + pt;
        f.x          = cl;
        f.line_start = p->nitems;
        f.align      = st->align;
        f.ws         = WS_NOWRAP;
        if (n->tag == TAG_IMG || n->tag == TAG_SVG) {
            image(x, &f, n);
        } else {
            field(x, &f, n);
        }
        finish_line(x, &f, 0);
        content_h = f.y - (top + bt + pt);
    } else if (st->display == D_TABLE) {
        content_h = table(x, n, cl, top + bt + pt, cw);
    } else if (is_flex) {
        content_h = flex(x, n, cl, top + bt + pt, cw);
    } else if (is_grid) {
        content_h = grid(x, n, cl, top + bt + pt, cw);
    }
    if (content_h < 0) {
        flow_t f = { 0 };
        f.left       = cl;
        f.width      = cw;
        f.y          = top + bt + pt;
        f.x          = cl;
        f.line_start = p->nitems;
        f.align      = st->align;
        f.indent     = st->text_indent;
        f.ws         = st->white_space;
        flow(x, n, &f);
        finish_line(x, &f, 0);
        content_h = f.y - (top + bt + pt);
        if (holds) {
            for (int i = nfl0; i < x->nfl; i++) {
                const int fb = x->fl[i].y + x->fl[i].h - (top + bt + pt);
                content_h    = fb > content_h ? fb : content_h;
            }
        }
        /* The last child's bottom margin, kept inside a box that has its own edge. */
        if (pb > 0 || bb > 0 || st->bg != 0) {
            content_h += f.pending_margin;
        }
    }
    if (n->tag == TAG_HR) {
        content_h = 0;
    }
    if (content_h >= 0 && (is_flex || is_grid || st->display == D_TABLE)) {
        /* Absolute children of a flex box, a grid, a table: out of its
         * layout, placed now, from the content box's corner. */
        for (node_t *ch = n->first; ch != NULL; ch = ch->next) {
            if (ch->type == NODE_ELEMENT && ch->style != NULL && ch->style->display != D_NONE && out_of_flow(ch->style)) {
                place_abs(x, ch, cl, top + bt + pt);
            }
        }
    }
    int h = bt + pt + content_h + pb + bb;
    if (st->height != LEN_AUTO && st->height > h && st->height < 4000) {
        h = st->height;
    }
    /* A box that may not grow past a height, or that clips at the one it
     * has: what falls below it is not drawn. Scrolling inside a box is not
     * done; its first part shows, as a box with no scroll bar would. */
    int clip_at = -1;
    if (st->max_height != LEN_AUTO && h > st->max_height && (st->clip || st->max_height >= 40)) {
        h       = st->max_height;
        clip_at = top + h;
    } else if (st->clip && st->height != LEN_AUTO && st->height > 0 && st->height < h - bt - pb) {
        h       = st->height;
        clip_at = top + h;
    }
    if (clip_at >= 0) {
        int o = first;
        for (int i = first; i < p->nitems; i++) {
            item_t *it = &p->items[i];
            if (it->y >= clip_at || (it->kind == IT_TEXT && it->y + it->h > clip_at)) {
                continue;
            }
            if (it->y + it->h > clip_at && (it->kind == IT_RECT || it->kind == IT_IMAGE)) {
                it->h = clip_at - it->y;
            }
            p->items[o++] = *it;
        }
        p->nitems = o;
    }
    if (force > h && force < 4000) {
        h = force;
    }
    if (bg_item >= 0) {
        item_t *r = &p->items[bg_item];
        r->x      = box_left;
        r->y      = top;
        r->w      = w;
        r->h      = h;
    }
    const int sides[4][4] = { { box_left, top, w, bt }, { box_left + w - br, top, br, h },
                              { box_left, top + h - bb, w, bb }, { box_left, top, bl, h } };
    const int even = st->radius > 0 && st->border[0] > 0 && st->border[0] <= 4 && st->border[0] == st->border[1] &&
                     st->border[0] == st->border[2] && st->border[0] == st->border[3] &&
                     st->border_color[0] == st->border_color[1] && st->border_color[0] == st->border_color[2] &&
                     st->border_color[0] == st->border_color[3] && (st->border_color[0] >> 24) > 0;
    if (even && !st->hidden) {
        item_t *r = add(p, IT_BORDER);
        if (r != NULL) {
            r->x = box_left, r->y = top, r->w = w, r->h = h;
            r->color  = st->border_color[0];
            r->radius = st->radius;
            r->size   = st->border[0];
            r->node   = n;
        }
    }
    for (int i = 0; i < 4 && !even; i++) {
        if (st->border[i] > 0 && (st->border_color[i] >> 24) > 0 && !st->hidden) {
            item_t *r = add(p, IT_RECT);
            if (r != NULL) {
                r->x     = sides[i][0];
                r->y     = sides[i][1];
                r->w     = sides[i][2];
                r->h     = sides[i][3];
                r->color = st->border_color[i];
                r->node  = n;
            }
        }
    }
    /* A marker for an item with something in it to see: an empty one, or one
     * whose contents are all hidden, is left out rather than a bare bullet. */
    int visible = 0;
    for (int i = first; i < p->nitems && !visible; i++) {
        visible = p->items[i].kind == IT_TEXT || p->items[i].kind == IT_IMAGE || p->items[i].kind == IT_FIELD;
    }
    if (st->display == D_LIST_ITEM && list_index >= 0 && visible && !st->hidden) {
        marker(x, st, cl, first, top + bt + pt, list_index);
    }
    if (n->tag == TAG_BODY || n->tag == TAG_HTML) {
        if (st->bg != 0 && p->bg == 0) {
            p->bg = st->bg;
        }
    }
    if (st->position == POS_RELATIVE || st->position == POS_STICKY) {
        /* Moved after it is laid out, its place in the flow kept. */
        const int dx = st->position == POS_STICKY ? 0 : st->inset[3] != LEN_AUTO ? st->inset[3] : st->inset[1] != LEN_AUTO ? -st->inset[1] : 0;
        const int dy = st->position == POS_STICKY ? 0 : st->inset[0] != LEN_AUTO ? st->inset[0] : st->inset[2] != LEN_AUTO ? -st->inset[2] : 0;
        for (int i = bg_item >= 0 ? bg_item : first; (dx != 0 || dy != 0) && i < p->nitems; i++) {
            p->items[i].x += dx;
            p->items[i].y += dy;
        }
    }
    x->cb_left = saved_cb[0], x->cb_top = saved_cb[1], x->cb_w = saved_cb[2];
    if (holds) {
        x->nfl = nfl0; /* its floats end with it */
    }
    /* Scripts: where this block is, for getBoundingClientRect (dom.c). */
    n->bx = box_left, n->by = top, n->bw = w, n->bh = h;
    n->bgen       = p->layout_gen;
    p->layout_el  = outer_el;
    x->depth--;
    return h;
}

/* -- tables --------------------------------------------------------------------------------------------- */

typedef struct {
    int min, max, line;
} span_t;

static void intrinsic(const page_t *pg, node_t *n, span_t *s, int depth);
static int  flex_row(const style_t *st);
static void flex_row_span(const page_t *pg, node_t *n, span_t *s, int depth);

static void intrinsic_text(const style_t *st, const char *t, span_t *s)
{
    if (t == NULL || st->hidden) {
        return;
    }
    const int pre = st->white_space == WS_PRE || st->white_space == WS_NOWRAP;
    const int sw  = measure(st, " ", 1);
    int       run = 0; /* unbreakable text so far: in this text only - the spaces around it may break */
    for (const char *p = t; *p != '\0';) {
        if (is_space(*p)) {
            if (*p == '\n' && st->white_space == WS_PRE) {
                s->max  = s->line > s->max ? s->line : s->max;
                s->line = 0;
                run     = 0;
            } else if (s->line > 0) {
                s->line += sw;
                run += pre ? sw : 0;
            }
            p++;
            continue;
        }
        const char *e = p;
        while (*e != '\0' && !is_space(*e)) {
            e++;
        }
        const int w = measure(st, p, (int)(e - p));
        s->line += w;
        if (!pre) {
            s->min = w > s->min ? w : s->min;
        } else {
            run += w;
            s->min = run > s->min ? run : s->min;
        }
        p = e;
    }
}

static void intrinsic(const page_t *pg, node_t *n, span_t *s, int depth)
{
    if (depth > 60) {
        return;
    }
    for (node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type == NODE_TEXT) {
            intrinsic_text(n->style, c->text, s);
            continue;
        }
        const style_t *st = c->style;
        if (st == NULL || st->display == D_NONE || out_of_flow(st)) {
            continue;
        }
        if (c->tag == TAG_BR) {
            s->max  = s->line > s->max ? s->line : s->max;
            s->line = 0;
            continue;
        }
        if (c->tag == TAG_IMG || c->tag == TAG_SVG || c->tag == TAG_INPUT || c->tag == TAG_SELECT ||
            c->tag == TAG_TEXTAREA) {
            const int w = replaced_width(pg, c);
            s->line += w;
            s->min = w > s->min ? w : s->min;
            continue;
        }
        if (block_level(st->display)) {
            s->max  = s->line > s->max ? s->line : s->max;
            s->line = 0;
            span_t inner = { 0, 0, 0 };
            if (flex_row(st)) {
                flex_row_span(pg, c, &inner, depth + 1);
            } else {
                /* A table within: its widest row, cells side by side - as any block. */
                intrinsic(pg, c, &inner, depth + 1);
            }
            inner.max = inner.line > inner.max ? inner.line : inner.max;
            const int edge = st->padding[1] + st->padding[3] + st->border[1] + st->border[3] +
                             (st->margin[1] == LEN_AUTO ? 0 : st->margin[1]) + (st->margin[3] == LEN_AUTO ? 0 : st->margin[3]);
            int mn = inner.min + edge, mx = inner.max + edge;
            if (st->width != LEN_AUTO && st->width > 0) {
                mn = mx = st->width;
            }
            s->min = mn > s->min ? mn : s->min;
            s->max = mx > s->max ? mx : s->max;
            continue;
        }
        if (st->display == D_CELL) {
            span_t cell = { 0, 0, 0 };
            intrinsic(pg, c, &cell, depth + 1);
            cell.max = cell.line > cell.max ? cell.line : cell.max;
            s->line += cell.max + st->padding[1] + st->padding[3];
            s->min += cell.min;
            continue;
        }
        intrinsic(pg, c, s, depth + 1);
    }
}

static int flex_row(const style_t *st)
{
    return (st->display == D_FLEX || (st->display == D_INLINE_BLOCK && st->flex_inside == 1)) && st->flex_dir == FX_ROW;
}

/* A flex row's children side by side: their widths added up, and its
 * narrowest the widest of theirs if it wraps, all of them if not. */
static int blank(const char *t);

static void flex_row_span(const page_t *pg, node_t *n, span_t *s, int depth)
{
    /* With text of its own it is laid out as a flow (flex_items), so it is
     * measured as one. */
    for (node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type == NODE_TEXT && !blank(c->text)) {
            intrinsic(pg, n, s, depth);
            return;
        }
    }
    int count = 0;
    for (node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type != NODE_ELEMENT || c->style == NULL || c->style->display == D_NONE) {
            continue;
        }
        span_t inner = { 0, 0, 0 };
        if (flex_row(c->style)) {
            flex_row_span(pg, c, &inner, depth + 1);
        } else {
            intrinsic(pg, c, &inner, depth + 1);
        }
        inner.max = inner.line > inner.max ? inner.line : inner.max;
        const style_t *st   = c->style;
        const int      edge = st->padding[1] + st->padding[3] + st->border[1] + st->border[3] +
                         (st->margin[1] == LEN_AUTO ? 0 : st->margin[1]) + (st->margin[3] == LEN_AUTO ? 0 : st->margin[3]);
        int mn = inner.min + edge, mx = inner.max + edge;
        if (st->width != LEN_AUTO && st->width > 0) {
            mn = mx = st->width;
        }
        s->max += mx;
        s->min = n->style->flex_wrap ? (mn > s->min ? mn : s->min) : s->min + mn;
        count++;
    }
    if (count > 1) {
        s->max += n->style->gap_col * (count - 1);
        if (!n->style->flex_wrap) {
            s->min += n->style->gap_col * (count - 1);
        }
    }
}

static void intrinsic_width(const page_t *pg, node_t *n, int *minw, int *maxw)
{
    span_t s = { 0, 0, 0 };
    if (n->tag == TAG_IMG || n->tag == TAG_SVG || n->tag == TAG_INPUT || n->tag == TAG_SELECT ||
        n->tag == TAG_TEXTAREA) {
        const style_t *st   = n->style;
        const int      edge = st->padding[1] + st->padding[3] + st->border[1] + st->border[3];
        *minw = *maxw = replaced_width(pg, n) + edge;
        return;
    }
    if (flex_row(n->style)) {
        flex_row_span(pg, n, &s, 0);
    } else {
        intrinsic(pg, n, &s, 0);
    }
    s.max            = s.line > s.max ? s.line : s.max;
    const style_t *st = n->style;
    const int      edge = st->padding[1] + st->padding[3] + st->border[1] + st->border[3];
    *minw              = s.min + edge;
    *maxw              = s.max + edge + 1;
}

/* -- flex and grid ---------------------------------------------------------------------------------------- */

#define FLEX_MAX 96

typedef struct {
    node_t *n;
    int     base, w, minw, ml, mr, mt, mb, auto_l, auto_r, h;
} fitem_t;

static int blank(const char *t)
{
    for (; t != NULL && *t != '\0'; t++) {
        if (!is_space(*t)) {
            return 0;
        }
    }
    return 1;
}

/* A container's items: its element children shown, in order (or reversed).
 * -1 if it has text of its own outside them, which is left to the flow. */
static int flex_items(node_t *n, fitem_t *it, int reverse)
{
    int k = 0;
    for (node_t *c = n->first; c != NULL; c = c->next) {
        if (c->type == NODE_TEXT) {
            if (!blank(c->text)) {
                return -1;
            }
            continue;
        }
        if (c->style == NULL || c->style->display == D_NONE || out_of_flow(c->style)) {
            continue;
        }
        if (k == FLEX_MAX) {
            return -1;
        }
        memset(&it[k], 0, sizeof(it[k]));
        it[k++].n = c;
    }
    for (int i = 0; reverse && i < k / 2; i++) {
        const fitem_t t = it[i];
        it[i]           = it[k - 1 - i];
        it[k - 1 - i]   = t;
    }
    return k;
}

static int flex_in(lctx_t *x, node_t *n, fitem_t *items, int left, int top, int width);

/* How tall an item is at a width: laid out aside, then undone. */
static int measure_block(lctx_t *x, node_t *c, int avail)
{
    struct mcache *slot = x->mc != NULL ? &x->mc[slot_of(c, avail)] : NULL;
    if (slot != NULL && slot->n == c && slot->avail == avail) {
        return slot->h;
    }
    page_t   *p = x->p;
    const int ni = p->nitems, nl = p->nlinks, nf = x->nfl;
    const int h  = layout_block(x, c, 0, 0, avail, -1);
    p->nitems    = ni;
    p->nlinks    = nl;
    x->nfl       = nf;
    if (slot != NULL) {
        slot->n = c, slot->avail = avail, slot->h = h;
    }
    return h;
}

/* A container's own list of items: each call its own, since containers
 * nest and the inner one is laid out while the outer goes through its list. */
static fitem_t *item_list(void)
{
    return kmalloc(sizeof(fitem_t) * FLEX_MAX);
}

static int flex(lctx_t *x, node_t *n, int left, int top, int width)
{
    fitem_t *items = item_list();
    if (items == NULL) {
        return -1;
    }
    const int r = flex_in(x, n, items, left, top, width);
    kfree(items);
    return r;
}

static int flex_in(lctx_t *x, node_t *n, fitem_t *items, int left, int top, int width)
{
    const style_t *st = n->style;
    const int      k  = flex_items(n, items, st->flex_reverse);
    if (k <= 0) {
        return k; /* -1: the flow lays it out; 0: nothing in it */
    }
    for (int i = 0; i < k; i++) {
        const style_t *is = items[i].n->style;
        items[i].auto_l   = is->margin[3] == LEN_AUTO;
        items[i].auto_r   = is->margin[1] == LEN_AUTO;
        items[i].ml       = items[i].auto_l ? 0 : is->margin[3];
        items[i].mr       = items[i].auto_r ? 0 : is->margin[1];
        items[i].mt       = is->margin[0] == LEN_AUTO ? 0 : is->margin[0];
        items[i].mb       = is->margin[2] == LEN_AUTO ? 0 : is->margin[2];
    }

    if (st->flex_dir == FX_COLUMN) {
        /* A column: one below the other, as wide as the container if they
         * stretch, as their contents if not. */
        int y = top;
        for (int i = 0; i < k; i++) {
            fitem_t       *f  = &items[i];
            const style_t *is = f->n->style;
            int            avail = width, at = left;
            if (st->align_items != AI_STRETCH && is->width == LEN_AUTO && is->width_pct < 0) {
                int mn, mx;
                iwidth(x, f->n, &mn, &mx);
                avail = mx + f->ml + f->mr < width ? mx + f->ml + f->mr : width;
                at    = st->align_items == AI_CENTER ? left + (width - avail) / 2
                        : st->align_items == AI_END  ? left + width - avail
                                                     : left;
            }
            y += f->mt;
            y += layout_block(x, f->n, at, y, avail, -1) + f->mb + (i + 1 < k ? st->gap_row : 0);
        }
        return y - top;
    }

    /* A row: each item's size to begin with, and the narrowest it may get. */
    for (int i = 0; i < k; i++) {
        fitem_t       *f  = &items[i];
        const style_t *is = f->n->style;
        int            mn, mx;
        iwidth(x, f->n, &mn, &mx);
        int b = is->basis != LEN_AUTO       ? is->basis
                : is->basis_pct >= 0        ? width * is->basis_pct / 100
                : is->width != LEN_AUTO     ? is->width
                : is->width_pct > 0         ? width * is->width_pct / 100
                                            : mx;
        const int maxw = is->max_width != LEN_AUTO ? is->max_width : is->max_width_pct > 0 ? width * is->max_width_pct / 100 : 0;
        b              = maxw > 0 && b > maxw ? maxw : b;
        b              = is->min_width != LEN_AUTO && b < is->min_width ? is->min_width : b;
        f->base        = b < 0 ? 0 : b;
        f->minw        = is->min_width != LEN_AUTO ? is->min_width : mn < f->base ? mn : f->base;
        f->w           = f->base;
    }

    int line_top = top;
    for (int i0 = 0; i0 < k;) {
        /* The items on this line: all of them, or as many as fit if it wraps. */
        int i1 = i0, used = 0;
        while (i1 < k) {
            const int outer = items[i1].base + items[i1].ml + items[i1].mr + (i1 > i0 ? st->gap_col : 0);
            if (st->flex_wrap && i1 > i0 && used + outer > width) {
                break;
            }
            used += outer;
            i1++;
        }
        int free = width - used;
        if (free > 0) {
            int grow = 0, autos = 0;
            for (int i = i0; i < i1; i++) {
                grow += items[i].n->style->grow;
                autos += items[i].auto_l + items[i].auto_r;
            }
            if (grow > 0) {
                int given = 0;
                for (int i = i0; i < i1; i++) {
                    const int g = free * items[i].n->style->grow / grow;
                    items[i].w += g;
                    given += g;
                }
                free -= given;
            } else if (autos > 0) {
                /* Auto margins take the room: an item pushed to the far side. */
                for (int i = i0; i < i1; i++) {
                    if (items[i].auto_l) {
                        items[i].ml += free / autos;
                    }
                    if (items[i].auto_r) {
                        items[i].mr += free / autos;
                    }
                }
                free = 0;
            }
        } else if (free < 0) {
            /* Too wide: each gives back in proportion to its size and its
             * flex-shrink, never under its narrowest. Twice, for what the
             * floored ones could not give. */
            for (int pass = 0; pass < 2 && free < 0; pass++) {
                int64_t weight = 0;
                for (int i = i0; i < i1; i++) {
                    if (items[i].w > items[i].minw) {
                        weight += (int64_t)items[i].n->style->shrink * items[i].w;
                    }
                }
                if (weight == 0) {
                    break;
                }
                int taken = 0;
                for (int i = i0; i < i1; i++) {
                    if (items[i].w <= items[i].minw) {
                        continue;
                    }
                    int cut = (int)((int64_t)(-free) * items[i].n->style->shrink * items[i].w / weight);
                    cut     = items[i].w - cut < items[i].minw ? items[i].w - items[i].minw : cut;
                    items[i].w -= cut;
                    taken += cut;
                }
                free += taken;
            }
            free = free < 0 ? 0 : free;
        }

        /* Where the line starts, and the room between items. */
        const int cnt = i1 - i0;
        int       x0 = 0, between = st->gap_col;
        switch (st->justify) {
        case J_CENTER: x0 = free / 2; break;
        case J_END: x0 = free; break;
        case J_BETWEEN: between += cnt > 1 ? free / (cnt - 1) : 0; break;
        case J_AROUND: between += free / cnt, x0 = free / cnt / 2; break;
        case J_EVENLY: between += free / (cnt + 1), x0 = free / (cnt + 1); break;
        default: break;
        }

        /* How tall each is at its width, and so the line. */
        int line_h = 0;
        for (int i = i0; i < i1; i++) {
            items[i].h      = measure_block(x, items[i].n, items[i].w + (items[i].auto_l ? 0 : items[i].ml) + (items[i].auto_r ? 0 : items[i].mr));
            const int outer = items[i].mt + items[i].h + items[i].mb;
            line_h          = outer > line_h ? outer : line_h;
        }
        int at = left + x0;
        for (int i = i0; i < i1; i++) {
            const fitem_t *f     = &items[i];
            const int      outer = f->mt + f->h + f->mb;
            int            y     = line_top + f->mt;
            if (st->align_items == AI_CENTER) {
                y += (line_h - outer) / 2;
            } else if (st->align_items == AI_END) {
                y += line_h - outer;
            } else if (st->align_items == AI_STRETCH && f->n->style->height == LEN_AUTO) {
                x->force_h = line_h - f->mt - f->mb;
            }
            /* An auto margin is room before or after the box, not part of it. */
            layout_block(x, f->n, at + (f->auto_l ? f->ml : 0), y, f->w + (f->auto_l ? 0 : f->ml) + (f->auto_r ? 0 : f->mr), -1);
            x->force_h = 0;
            at += f->w + f->ml + f->mr + between;
        }
        line_top += line_h + (i1 < k ? st->gap_row : 0);
        i0 = i1;
    }
    return line_top - top;
}

static int grid_in(lctx_t *x, node_t *n, fitem_t *items, int left, int top, int width);

static int grid(lctx_t *x, node_t *n, int left, int top, int width)
{
    fitem_t *items = item_list();
    if (items == NULL) {
        return -1;
    }
    const int r = grid_in(x, n, items, left, top, width);
    kfree(items);
    return r;
}

/* A line number of grid-column or grid-row ("2", "-1", "span 3") into a
 * start and a span over n tracks: 1 if it said where. */
static int grid_line(const char *v, int n, int *start, int *span)
{
    if (v == NULL) {
        return 0;
    }
    int  a = 0, b = 0, sa = 0, sb = 0, have_a = 0, have_b = 0;
    const char *slash = strchr(v, '/');
    for (int part = 0; part < 2; part++) {
        const char *p = part == 0 ? v : slash != NULL ? slash + 1 : NULL;
        if (p == NULL) {
            break;
        }
        while (*p == ' ') {
            p++;
        }
        int is_span = 0, neg = 0, k = 0, digits = 0;
        if (strncmp(p, "span", 4) == 0) {
            is_span = 1;
            p += 4;
            while (*p == ' ') {
                p++;
            }
        }
        if (*p == '-') {
            neg = 1, p++;
        }
        while (*p >= '0' && *p <= '9') {
            k = k * 10 + (*p++ - '0'), digits = 1;
        }
        if (!digits) {
            continue; /* a line's name, or auto */
        }
        if (neg) {
            k = n + 2 - k; /* -1 is the last line */
        }
        if (part == 0) {
            a = k, sa = is_span, have_a = 1;
        } else {
            b = k, sb = is_span, have_b = 1;
        }
    }
    if (have_a && !sa) {
        *start = a - 1;
        *span  = have_b ? (sb ? b : b - a) : 1;
    } else if (have_a && sa) {
        *start = -1;
        *span  = a;
        if (have_b && !sb) {
            *start = b - 1 - a;
        }
    } else if (have_b && !sb) {
        *start = b - 2;
        *span  = 1;
    } else {
        return 0;
    }
    if (*span < 0) {
        *start += *span;
        *span = -*span;
    }
    *span = *span < 1 ? 1 : *span;
    return 1;
}

#define GRID_ROWS 256

static int grid_in(lctx_t *x, node_t *n, fitem_t *items, int left, int top, int width)
{
    const style_t    *st = n->style;
    const grid_def_t *g  = st->grid;
    const int         k  = flex_items(n, items, 0);
    if (k <= 0) {
        return k;
    }
    /* The columns: as many as the tracks or the areas name. */
    int ncols = st->grid_cols > 0 ? st->grid_cols : 1;
    if (g != NULL && g->acols > ncols) {
        ncols = g->acols;
    }
    if (g != NULL && g->auto_fill) {
        ncols = (width + st->gap_col) / (g->fill_min + st->gap_col);
    } else if (g == NULL || g->ncols == 0) {
        while (ncols > 1 && (width - st->gap_col * (ncols - 1)) / ncols < 60) {
            ncols--; /* equal ones too narrow to read */
        }
    }
    ncols = ncols < 1 ? 1 : ncols > GRID_TRACKS ? GRID_TRACKS : ncols;

    /* Where each item goes: its area, its lines, or the next free cells. */
    uint8_t *taken = kzalloc((size_t)GRID_ROWS * GRID_TRACKS);
    int     *pr    = kmalloc(sizeof(int) * 4 * (size_t)k); /* row, col, row span, col span */
    if (taken == NULL || pr == NULL) {
        kfree(taken);
        kfree(pr);
        return -1;
    }
    int nrows = g != NULL ? g->arows : 0, cur_r = 0, cur_c = 0;
    for (int i = 0; i < k; i++) {
        const style_t *is = items[i].n->style;
        int r = -1, c = -1, rs = 1, cs = 1;
        if (is->grid_area != NULL && g != NULL && g->arows > 0) {
            char         name[48];
            const char  *v = is->grid_area;
            size_t       l = 0;
            while (v[l] != '\0' && v[l] != ' ' && v[l] != '/' && l + 1 < sizeof(name)) {
                name[l] = v[l], l++;
            }
            name[l] = '\0';
            int r0 = 99, r1 = -1, c0 = 99, c1 = -1;
            for (int a = 0; a < g->arows; a++) {
                for (int b = 0; b < g->acols; b++) {
                    if (g->area[a][b] != NULL && strcmp(g->area[a][b], name) == 0) {
                        r0 = a < r0 ? a : r0, r1 = a > r1 ? a : r1, c0 = b < c0 ? b : c0, c1 = b > c1 ? b : c1;
                    }
                }
            }
            if (r1 >= 0) {
                r = r0, c = c0, rs = r1 - r0 + 1, cs = c1 - c0 + 1;
            }
        }
        if (c < 0 && is->grid_area != NULL && strchr(is->grid_area, '/') != NULL) {
            /* row-start / column-start / row-end / column-end */
            int v[4] = { 0, 0, 0, 0 }, nv = 0;
            for (const char *p = is->grid_area; *p != '\0' && nv < 4; p++) {
                if (*p >= '0' && *p <= '9') {
                    while (*p >= '0' && *p <= '9') {
                        v[nv] = v[nv] * 10 + (*p++ - '0');
                    }
                    nv++;
                    p--;
                }
            }
            if (nv >= 2) {
                r = v[0] - 1, c = v[1] - 1;
                rs = nv >= 3 && v[2] > v[0] ? v[2] - v[0] : 1;
                cs = nv >= 4 && v[3] > v[1] ? v[3] - v[1] : 1;
            }
        }
        int ls, lsp;
        if (c < 0 && grid_line(is->grid_column, ncols, &ls, &lsp)) {
            c = ls, cs = lsp;
        }
        if (r < 0 && grid_line(is->grid_row, nrows > 0 ? nrows : 1, &ls, &lsp)) {
            r = ls, rs = lsp;
        }
        cs = cs > ncols ? ncols : cs < 1 ? 1 : cs;
        c  = c >= 0 && c + cs > ncols ? ncols - cs : c;
        if (r < 0) {
            /* The next free cells, in the order of reading. */
            for (int guard = 0; guard < GRID_ROWS * GRID_TRACKS; guard++) {
                const int tc = c >= 0 ? c : cur_c;
                if (cur_r >= GRID_ROWS - 1) {
                    break;
                }
                if (tc + cs > ncols) {
                    cur_r++, cur_c = 0;
                    continue;
                }
                int fits = 1;
                for (int q = 0; q < cs && fits; q++) {
                    fits = !taken[cur_r * GRID_TRACKS + tc + q];
                }
                if (fits) {
                    r = cur_r, c = tc;
                    cur_c = tc + cs;
                    break;
                }
                if (c >= 0) {
                    cur_r++;
                } else if (++cur_c >= ncols) {
                    cur_r++, cur_c = 0;
                }
            }
            r = r < 0 ? cur_r : r;
        }
        c  = c < 0 ? 0 : c;
        r  = r < 0 ? 0 : r >= GRID_ROWS - 1 ? GRID_ROWS - 2 : r;
        rs = r + rs > GRID_ROWS - 1 ? GRID_ROWS - 1 - r : rs;
        for (int a = r; a < r + rs; a++) {
            for (int b = c; b < c + cs; b++) {
                taken[a * GRID_TRACKS + b] = 1;
            }
        }
        pr[i * 4] = r, pr[i * 4 + 1] = c, pr[i * 4 + 2] = rs, pr[i * 4 + 3] = cs;
        nrows = r + rs > nrows ? r + rs : nrows;
    }

    /* Column widths: fixed ones as they say, auto ones as their contents,
     * the fr ones sharing what is left. */
    int       cw[GRID_TRACKS], frs = 0, used = 0;
    const int avail = width - st->gap_col * (ncols - 1);
    for (int ci = 0; ci < ncols; ci++) {
        const int kind = g != NULL && g->ncols > 0 ? g->kind[g->auto_fill ? 0 : ci < g->ncols ? ci : g->ncols - 1] : GT_FR;
        const int val  = g != NULL && g->ncols > 0 ? g->val[g->auto_fill ? 0 : ci < g->ncols ? ci : g->ncols - 1] : 100;
        cw[ci]         = 0;
        if (kind == GT_PX) {
            cw[ci] = val;
        } else if (kind == GT_PCT) {
            cw[ci] = width * val / 100;
        } else if (kind == GT_AUTO) {
            for (int i = 0; i < k; i++) {
                if (pr[i * 4 + 1] == ci && pr[i * 4 + 3] == 1) {
                    int mn, mx;
                    iwidth(x, items[i].n, &mn, &mx);
                    cw[ci] = mx > cw[ci] ? mx : cw[ci];
                }
            }
            cw[ci] = cw[ci] > avail ? avail : cw[ci];
        } else {
            frs += val > 0 ? val : 100;
            continue;
        }
        used += cw[ci];
    }
    if (frs > 0) {
        const int rest = avail - used > 0 ? avail - used : 0;
        for (int ci = 0; ci < ncols; ci++) {
            const int kind = g != NULL && g->ncols > 0 ? g->kind[g->auto_fill ? 0 : ci < g->ncols ? ci : g->ncols - 1] : GT_FR;
            const int val  = g != NULL && g->ncols > 0 ? g->val[g->auto_fill ? 0 : ci < g->ncols ? ci : g->ncols - 1] : 100;
            if (kind == GT_FR) {
                cw[ci] = (int)((int64_t)rest * (val > 0 ? val : 100) / frs);
            }
        }
    } else if (used > avail && used > 0) {
        for (int ci = 0; ci < ncols; ci++) {
            cw[ci] = (int)((int64_t)cw[ci] * avail / used); /* too wide: all of them less */
        }
    }
    int cx[GRID_TRACKS + 1];
    cx[0] = left;
    for (int ci = 0; ci < ncols; ci++) {
        cx[ci + 1] = cx[ci] + cw[ci] + st->gap_col;
    }

    /* Row heights: each as tall as its tallest item spanning it alone;
     * an item over several rows makes the last of them taller if it must. */
    int *rh = kzalloc(sizeof(int) * (size_t)(nrows + 1));
    if (rh == NULL) {
        kfree(taken);
        kfree(pr);
        return -1;
    }
    for (int i = 0; i < k; i++) {
        const int w = cx[pr[i * 4 + 1] + pr[i * 4 + 3]] - cx[pr[i * 4 + 1]] - st->gap_col;
        items[i].h  = measure_block(x, items[i].n, w > 1 ? w : 1);
        if (pr[i * 4 + 2] == 1) {
            rh[pr[i * 4]] = items[i].h > rh[pr[i * 4]] ? items[i].h : rh[pr[i * 4]];
        }
    }
    for (int i = 0; i < k; i++) {
        const int r0 = pr[i * 4], rs = pr[i * 4 + 2];
        if (rs > 1) {
            int sum = st->gap_row * (rs - 1);
            for (int a = r0; a < r0 + rs; a++) {
                sum += rh[a];
            }
            if (sum < items[i].h) {
                rh[r0 + rs - 1] += items[i].h - sum;
            }
        }
    }
    int *ry = kmalloc(sizeof(int) * (size_t)(nrows + 1));
    if (ry == NULL) {
        kfree(taken);
        kfree(pr);
        kfree(rh);
        return -1;
    }
    ry[0] = top;
    for (int a = 0; a < nrows; a++) {
        ry[a + 1] = ry[a] + rh[a] + (rh[a] > 0 && a + 1 < nrows ? st->gap_row : 0);
    }
    for (int i = 0; i < k; i++) {
        const int r0 = pr[i * 4], c0 = pr[i * 4 + 1], rs = pr[i * 4 + 2], cs = pr[i * 4 + 3];
        const int w  = cx[c0 + cs] - cx[c0] - st->gap_col;
        const int h  = ry[r0 + rs] - ry[r0] - (r0 + rs < nrows && rh[r0 + rs - 1] > 0 ? st->gap_row : 0);
        if (items[i].n->style->height == LEN_AUTO) {
            x->force_h = h; /* stretched to its area */
        }
        layout_block(x, items[i].n, cx[c0], ry[r0], w > 1 ? w : 1, -1);
        x->force_h = 0;
    }
    const int total = ry[nrows] - top;
    kfree(taken);
    kfree(pr);
    kfree(rh);
    kfree(ry);
    return total;
}

#define COLS_MAX  64
#define ROWS_MAX  2048
#define CELLS_MAX 16384

/* A cell's place in the grid its table makes: rows and columns spanned,
 * found the same way for both passes. */
typedef struct {
    node_t *cell;
    int     row, col, cspan, rspan;
} place_t;

/* Where every cell goes, columns taken by a rowspan from above skipped. */
static int place_cells(node_t **rows, int nrows, place_t *out, int max, int *ncols)
{
    int left[COLS_MAX] = { 0 }; /* rows still taken in each column, by a cell above */
    int n = 0;
    *ncols = 0;
    for (int r = 0; r < nrows; r++) {
        int c = 0;
        for (node_t *cell = rows[r]->first; cell != NULL && n < max; cell = cell->next) {
            if (cell->type != NODE_ELEMENT || cell->style == NULL || cell->style->display != D_CELL) {
                continue;
            }
            while (c < COLS_MAX && left[c] > 0) {
                c++;
            }
            if (c >= COLS_MAX) {
                break;
            }
            int cs = number_attr(cell, "colspan", 1), rs = number_attr(cell, "rowspan", 1);
            cs     = cs < 1 ? 1 : cs > COLS_MAX - c ? COLS_MAX - c : cs;
            rs     = rs < 1 ? 1 : rs > nrows - r ? nrows - r : rs;
            out[n++] = (place_t){ cell, r, c, cs, rs };
            for (int k = 0; k < cs; k++) {
                left[c + k] = rs;
            }
            c += cs;
            *ncols = c > *ncols ? c : *ncols;
        }
        for (int k = 0; k < COLS_MAX; k++) {
            left[k] -= left[k] > 0;
        }
    }
    return n;
}

/* The items of a cell laid out at height h, made to fill full_h: its own
 * background and side borders stretched, its bottom border moved down, its
 * contents placed as vertical-align says. */
static void fit_cell(page_t *p, const node_t *cell, int first, int last, int top, int h, int full_h)
{
    if (full_h <= h) {
        return;
    }
    const style_t *st = cell->style;
    const int      dy = st->cell_valign == 1 ? 0 : st->cell_valign == 2 ? full_h - h : (full_h - h) / 2;
    for (int k = first; k < last; k++) {
        item_t *it = &p->items[k];
        if (it->node == cell && it->kind == IT_RECT) {
            if (it->y == top && it->h == h) {
                it->h = full_h; /* the background, or a side border */
            } else if (it->y == top + h - it->h && it->y > top) {
                it->y = top + full_h - it->h; /* the bottom border */
            }
            continue;
        }
        it->y += dy;
    }
}

static int table(lctx_t *x, node_t *tbl, int left, int top, int width)
{
    page_t *p = x->p;
    /* The rows - in the table, or in its row groups - and their cells. */
    node_t **rows  = kmalloc(sizeof(node_t *) * ROWS_MAX);
    int      nrows = 0;
    if (rows == NULL) {
        return 0;
    }
    node_t *caption = NULL;
    for (node_t *c = tbl->first; c != NULL && nrows < ROWS_MAX; c = c->next) {
        if (c->type != NODE_ELEMENT || c->style == NULL || c->style->display == D_NONE) {
            continue;
        }
        if (c->style->display == D_ROW) {
            rows[nrows++] = c;
        } else if (c->style->display == D_ROW_GROUP) {
            for (node_t *r = c->first; r != NULL && nrows < ROWS_MAX; r = r->next) {
                if (r->type == NODE_ELEMENT && r->style != NULL && r->style->display == D_ROW) {
                    rows[nrows++] = r;
                }
            }
        } else if (c->style->display == D_CAPTION) {
            caption = c;
        }
    }
    int      ncols  = 0;
    span_t  *col    = kzalloc(sizeof(span_t) * COLS_MAX);
    int     *cw     = kzalloc(sizeof(int) * COLS_MAX);
    place_t *places = kmalloc(sizeof(place_t) * CELLS_MAX);
    int     *row_y  = kmalloc(sizeof(int) * (size_t)(nrows + 1));
    struct {
        int first, last, top, h;
    } *laid = kmalloc(sizeof(*laid) * CELLS_MAX);
    if (col == NULL || cw == NULL || places == NULL || row_y == NULL || laid == NULL) {
        kfree(col);
        kfree(cw);
        kfree(places);
        kfree(row_y);
        kfree(laid);
        kfree(rows);
        return 0;
    }
    const int ncells = place_cells(rows, nrows, places, CELLS_MAX, &ncols);

    /* Each column between its narrowest and widest content. */
    for (int i = 0; i < ncells; i++) {
        node_t   *cell = places[i].cell;
        const int span = places[i].cspan;
        span_t    s    = { 0, 0, 0 };
        intrinsic(p, cell, &s, 0);
        s.max          = s.line > s.max ? s.line : s.max;
        const int edge = cell->style->padding[1] + cell->style->padding[3] + cell->style->border[1] + cell->style->border[3];
        s.min += edge;
        s.max += edge;
        if (cell->style->width != LEN_AUTO && cell->style->width > 0) {
            s.max = cell->style->width > s.min ? cell->style->width : s.min;
        } else if (cell->style->width_pct > 0) {
            const int pw = width * cell->style->width_pct / 100;
            s.max        = pw > s.min ? pw : s.min;
        }
        for (int k = 0; k < span; k++) {
            const int c = places[i].col + k;
            col[c].min  = s.min / span > col[c].min ? s.min / span : col[c].min;
            col[c].max  = s.max / span > col[c].max ? s.max / span : col[c].max;
        }
    }
    int sum_min = 0, sum_max = 0;
    for (int c = 0; c < ncols; c++) {
        col[c].max = col[c].max < col[c].min ? col[c].min : col[c].max;
        sum_min += col[c].min;
        sum_max += col[c].max;
    }
    /* The table's width was settled by its box (layout_block): fill it,
     * unless what is in it cannot be that narrow. */
    const int tw = width < sum_min ? sum_min : width;
    for (int c = 0; c < ncols; c++) {
        if (sum_max <= tw) {
            /* Room for every column's widest: what is left over, shared by width. */
            cw[c] = col[c].max + (sum_max > 0 ? (tw - sum_max) * col[c].max / sum_max : (tw / (ncols ? ncols : 1)));
        } else if (sum_max > sum_min) {
            cw[c] = col[c].min + (int)((int64_t)(col[c].max - col[c].min) * (tw - sum_min) / (sum_max - sum_min));
        } else {
            cw[c] = col[c].min;
        }
    }
    int col_x[COLS_MAX + 1];
    col_x[0] = left;
    for (int c = 0; c < ncols; c++) {
        col_x[c + 1] = col_x[c] + cw[c];
    }

    int y = top;
    if (caption != NULL) {
        y += layout_block(x, caption, left, y, tw, 0);
    }
    int at = 0; /* the next cell in places[] */
    for (int r = 0; r < nrows; r++) {
        row_y[r]  = y;
        int row_h = 0;
        /* The row's background, before its cells'. */
        int row_bg = -1;
        if (rows[r]->style->bg != 0 && (rows[r]->style->bg >> 24) > 0) {
            item_t *bg = add(p, IT_RECT);
            if (bg != NULL) {
                bg->color = rows[r]->style->bg;
                bg->node  = rows[r];
                row_bg    = p->nitems - 1;
            }
        }
        const int row_first = at;
        for (; at < ncells && places[at].row == r; at++) {
            const place_t *pl = &places[at];
            const int      w  = col_x[pl->col + pl->cspan] - col_x[pl->col];
            laid[at].first    = p->nitems;
            laid[at].top      = y;
            laid[at].h        = layout_block(x, pl->cell, col_x[pl->col], y, w, 0);
            laid[at].last     = p->nitems;
            if (pl->rspan == 1) {
                row_h = laid[at].h > row_h ? laid[at].h : row_h;
            }
        }
        /* A cell spanning down to this row: the rows it spans as tall as it, at least. */
        for (int i = 0; i < at; i++) {
            if (places[i].rspan > 1 && places[i].row + places[i].rspan - 1 == r) {
                const int need = laid[i].top + laid[i].h - y;
                row_h          = need > row_h ? need : row_h;
            }
        }
        for (int i = row_first; i < at; i++) {
            if (places[i].rspan == 1) {
                fit_cell(p, places[i].cell, laid[i].first, laid[i].last, laid[i].top, laid[i].h, row_h);
            }
        }
        for (int i = 0; i < at; i++) {
            if (places[i].rspan > 1 && places[i].row + places[i].rspan - 1 == r) {
                fit_cell(p, places[i].cell, laid[i].first, laid[i].last, laid[i].top, laid[i].h, y + row_h - laid[i].top);
            }
        }
        if (row_bg >= 0) {
            item_t *bg = &p->items[row_bg];
            bg->x = left, bg->y = y, bg->w = tw, bg->h = row_h;
        }
        y += row_h;
    }
    kfree(col);
    kfree(cw);
    kfree(places);
    kfree(row_y);
    kfree(laid);
    kfree(rows);
    return y - top;
}

/* -- the page -------------------------------------------------------------------------------------------------- */

void layout_page(page_t *p, int width)
{
    /* The last layout's text goes with it: nothing points into it once its items are replaced. */
    arena_free(&p->layout_arena);
    p->layout_gen++;
    p->layout_el = NULL;
    p->nitems = 0;
    p->nlinks = 0;
    p->bg     = 0;
    p->width  = width;
    static lctx_t zero;
    lctx_t        x = zero;
    x.p             = p;
    x.link          = -1;
    x.cb_w          = width;
    if (p->doc.root == NULL || p->doc.root->style == NULL) {
        p->height = 0;
        return;
    }
    x.mc = kzalloc(sizeof(struct mcache) * CACHE_SLOTS);
    x.ic = kzalloc(sizeof(struct icache) * CACHE_SLOTS);
    p->height = layout_block(&x, p->doc.root, 0, 0, width, 0) + 8;
    kfree(x.mc);
    kfree(x.ic);
}

int layout_first_visible(const page_t *p, int top)
{
    (void)p;
    (void)top;
    return 0;
}

node_t *layout_node_at(const page_t *p, int x, int y)
{
    for (int i = p->nitems - 1; i >= 0; i--) {
        const item_t *it = &p->items[i];
        if (it->node != NULL && x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + it->h) {
            return it->node->type == NODE_TEXT ? it->node->parent : it->node;
        }
    }
    return NULL;
}

int layout_hit(const page_t *p, int x, int y, node_t **field)
{
    *field = NULL;
    for (int i = p->nitems - 1; i >= 0; i--) {
        const item_t *it = &p->items[i];
        if (x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + it->h) {
            if (it->kind == IT_FIELD) {
                *field = it->field;
                return it->link;
            }
            if (it->link >= 0) {
                return it->link;
            }
        }
    }
    return -1;
}
