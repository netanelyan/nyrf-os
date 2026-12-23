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
 * Tables take two passes: each cell's narrowest (its longest word) and
 * widest (everything on one line) widths, columns sized between the two to
 * fill the table, then the rows laid out, a row as tall as its tallest
 * cell. Floats are laid out in the flow; positioned boxes where they fall.
 *
 * The output is items - rectangles, text, images, form fields - in page
 * coordinates; the app draws the ones in view. */

#include <kernel/gui.h>
#include <kernel/heap.h>
#include <kernel/string.h>
#include <kernel/ttf.h>
#include <kernel/web.h>

#define MONO_W 8
#define MONO_H 16
#define DEPTH_MAX 90 /* boxes in boxes: deeper than any page needs, within a task's stack */
#define IT_INLINE_BLOCK 100 /* a place kept in a line, filled once the line is done */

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
} lctx_t;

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
    const int used  = f->x - f->left;
    const int shift = f->align == AL_CENTER ? (f->width - used) / 2 : f->align == AL_RIGHT ? f->width - used : 0;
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

static void begin_item(flow_t *f, lctx_t *x)
{
    if (!f->any) {
        take_margin(f);
        f->line_start = x->p->nitems;
        f->x          = f->left + f->indent;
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
    if (f->any && (wrap || (f->space_pending && f->space_breaks)) && f->x + sw + w > f->left + f->width) {
        finish_line(x, f, 0);
    }
    /* Longer than a whole line: cut where it fits. */
    while (wrap && w > f->width && n > 1) {
        begin_item(f, x);
        const int room = f->left + f->width - f->x;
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
                    char  *buf = arena_alloc(&x->p->arena, (size_t)(e - p) * 8 + 1);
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
    char        *buf = arena_alloc(&x->p->arena, len + 1);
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
    buf[o]        = '\0';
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
    if (f->any && f->ws != WS_NOWRAP && f->x + sw + w > f->left + f->width) {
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
    if (im->pixels != NULL) {
        const int iw = im->pixels->w, ih = im->pixels->h;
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
    if (im->pixels == NULL && (w == 0 || h == 0)) {
        /* Not loaded, no size given: its words, if it has any, in grey. */
        if (im->failed && im->alt[0] != '\0') {
            style_t s = *n->style;
            s.color   = 0x808590;
            s.italic  = 1;
            text(x, f, &s, arena_strndup(&x->p->arena, im->alt, strlen(im->alt)));
        }
        return;
    }
    item_t *it;
    inline_box(x, f, IT_IMAGE, w, h, h, &it);
    if (it != NULL) {
        it->image = (int)(im - x->p->images);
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

static void field(lctx_t *x, flow_t *f, node_t *n)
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
        w = number_attr(n, "cols", 40) * 8 + 16;
        h = number_attr(n, "rows", 3) * 20 + 12;
    } else if (type != NULL && (strcmp(type, "checkbox") == 0 || strcmp(type, "radio") == 0)) {
        w = h = 16;
    } else if (type != NULL && (strcmp(type, "submit") == 0 || strcmp(type, "button") == 0 ||
                                strcmp(type, "reset") == 0 || strcmp(type, "image") == 0)) {
        const char *v = node_attr(n, "value");
        ksnprintf_simple(label, sizeof(label), v != NULL ? v : strcmp(type, "reset") == 0 ? "Reset" : "Submit");
        w = measure(s, label, (int)strlen(label)) + 28;
    } else {
        const int size = number_attr(n, "size", 0);
        w              = size > 0 ? size * 8 + 20 : 220;
    }
    if (s->width != LEN_AUTO && s->width > 0) {
        w = s->width;
    } else if (s->width_pct > 0) {
        w = f->width * s->width_pct / 100;
    }
    w = w > f->width ? f->width : w;
    item_t *it;
    inline_box(x, f, IT_FIELD, w, h, h - 5, &it);
    if (it != NULL) {
        it->field = n;
        it->size  = s->font_size;
        it->color = s->color;
    }
}

/* -- blocks ------------------------------------------------------------------------------------------- */

static void flow(lctx_t *x, node_t *n, flow_t *f);
static void intrinsic_width(node_t *n, int *minw, int *maxw);
static int  table(lctx_t *x, node_t *n, int left, int top, int width);

static int block_level(int d)
{
    return d == D_BLOCK || d == D_LIST_ITEM || d == D_TABLE || d == D_ROW || d == D_CELL || d == D_ROW_GROUP ||
           d == D_CAPTION;
}

/* A block child in a flow: the line ends, the block takes its place. */
static void place_block(lctx_t *x, flow_t *f, node_t *ch, int list_index)
{
    finish_line(x, f, 0);
    const style_t *st  = ch->style;
    const int      mt  = st->margin[0] == LEN_AUTO ? 0 : st->margin[0];
    const int      mb  = st->margin[2] == LEN_AUTO ? 0 : st->margin[2];
    const int      gap = mt > f->pending_margin ? mt : f->pending_margin;
    const int      h   = layout_block(x, ch, f->left, f->y + gap, f->width, list_index);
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
    for (node_t *ch = n->first; ch != NULL; ch = ch->next) {
        if (ch->type == NODE_TEXT) {
            text(x, f, n->style, ch->text);
            continue;
        }
        const style_t *st = ch->style;
        if (st == NULL || st->display == D_NONE) {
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
        case TAG_IMG: image(x, f, ch); break;
        case TAG_INPUT: case TAG_BUTTON: case TAG_SELECT: case TAG_TEXTAREA: field(x, f, ch); break;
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
                intrinsic_width(ch, &mn, &mx);
                int w = st->width != LEN_AUTO && st->width > 0 ? st->width
                        : st->width_pct > 0                    ? f->width * st->width_pct / 100
                                                               : mx;
                w = w > f->width ? f->width : w < 1 ? 1 : w;
                const int saved_items = x->p->nitems, saved_links = x->p->nlinks;
                const int ml0 = st->margin[3] == LEN_AUTO ? 0 : st->margin[3], mr0 = st->margin[1] == LEN_AUTO ? 0 : st->margin[1];
                w                     = w + ml0 + mr0 > f->width ? f->width - ml0 - mr0 : w;
                w                     = w < 1 ? 1 : w;
                const int h           = block_at(x, ch, 0, 0, w + ml0 + mr0);
                w += ml0 + mr0;
                w -= ml0 + mr0; /* the box's own width; its place is wider by the margins */
                x->p->nitems          = saved_items;
                x->p->nlinks          = saved_links;
                const int mlr = (st->margin[1] == LEN_AUTO ? 0 : st->margin[1]) + (st->margin[3] == LEN_AUTO ? 0 : st->margin[3]);
                const int mtb = (st->margin[0] == LEN_AUTO ? 0 : st->margin[0]) + (st->margin[2] == LEN_AUTO ? 0 : st->margin[2]);
                item_t   *it;
                inline_box(x, f, IT_INLINE_BLOCK, w + mlr, h + mtb, h + mtb, &it);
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
            flow(x, ch, f);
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
        char *buf = arena_alloc(&p->arena, 16);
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
    if (++x->depth > DEPTH_MAX) {
        x->depth--;
        return 0;
    }
    const int ml = st->margin[3] == LEN_AUTO ? 0 : st->margin[3];
    const int mr = st->margin[1] == LEN_AUTO ? 0 : st->margin[1];
    int       w  = avail - ml - mr;
    if (st->width != LEN_AUTO && st->width > 0) {
        w = st->width;
    } else if (st->width_pct > 0) {
        w = avail * st->width_pct / 100;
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

    int bg_item = -1;
    if (st->bg != 0 && (st->bg >> 24) > 0 && !st->hidden) {
        item_t *r = add(p, IT_RECT);
        if (r != NULL) {
            r->color  = st->bg;
            r->radius = st->radius;
            bg_item   = p->nitems - 1;
        }
    }
    const int first = p->nitems;
    int       content_h;
    const int cl = box_left + bl + pl, cw = w - bl - pl - pr - br > 8 ? w - bl - pl - pr - br : 8;
    if (st->display == D_TABLE) {
        content_h = table(x, n, cl, top + bt + pt, cw);
    } else {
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
        /* The last child's bottom margin, kept inside a box that has its own edge. */
        if (pb > 0 || bb > 0 || st->bg != 0) {
            content_h += f.pending_margin;
        }
    }
    if (n->tag == TAG_HR) {
        content_h = 0;
    }
    int h = bt + pt + content_h + pb + bb;
    if (st->height != LEN_AUTO && st->height > h && st->height < 4000) {
        h = st->height;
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
    for (int i = 0; i < 4; i++) {
        if (st->border[i] > 0 && (st->border_color[i] >> 24) > 0 && !st->hidden) {
            item_t *r = add(p, IT_RECT);
            if (r != NULL) {
                r->x     = sides[i][0];
                r->y     = sides[i][1];
                r->w     = sides[i][2];
                r->h     = sides[i][3];
                r->color = st->border_color[i];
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
    x->depth--;
    return h;
}

/* -- tables --------------------------------------------------------------------------------------------- */

typedef struct {
    int min, max, line;
} span_t;

static void intrinsic(node_t *n, span_t *s, int depth);

static void intrinsic_text(const style_t *st, const char *t, span_t *s)
{
    if (t == NULL || st->hidden) {
        return;
    }
    const int pre = st->white_space == WS_PRE || st->white_space == WS_NOWRAP;
    const int sw  = measure(st, " ", 1);
    for (const char *p = t; *p != '\0';) {
        if (is_space(*p)) {
            if (*p == '\n' && st->white_space == WS_PRE) {
                s->max  = s->line > s->max ? s->line : s->max;
                s->line = 0;
            } else if (s->line > 0) {
                s->line += sw;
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
            s->min = s->line > s->min ? s->line : s->min;
        }
        p = e;
    }
}

static void intrinsic(node_t *n, span_t *s, int depth)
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
        if (st == NULL || st->display == D_NONE) {
            continue;
        }
        if (c->tag == TAG_BR) {
            s->max  = s->line > s->max ? s->line : s->max;
            s->line = 0;
            continue;
        }
        if (c->tag == TAG_IMG || c->tag == TAG_INPUT || c->tag == TAG_BUTTON || c->tag == TAG_SELECT ||
            c->tag == TAG_TEXTAREA) {
            int w = st->width != LEN_AUTO ? st->width : number_attr(c, "width", c->tag == TAG_IMG ? 0 : 160);
            if (c->tag == TAG_INPUT) {
                const char *t = node_attr(c, "type");
                w = t != NULL && (strcmp(t, "checkbox") == 0 || strcmp(t, "radio") == 0) ? 16 : w;
            }
            s->line += w;
            s->min = w > s->min ? w : s->min;
            continue;
        }
        if (block_level(st->display)) {
            s->max  = s->line > s->max ? s->line : s->max;
            s->line = 0;
            span_t inner = { 0, 0, 0 };
            if (st->display == D_TABLE || st->display == D_ROW || st->display == D_ROW_GROUP) {
                /* A table within: its widest row, cells side by side. */
                intrinsic(c, &inner, depth + 1);
            } else {
                intrinsic(c, &inner, depth + 1);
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
            intrinsic(c, &cell, depth + 1);
            cell.max = cell.line > cell.max ? cell.line : cell.max;
            s->line += cell.max + st->padding[1] + st->padding[3];
            s->min += cell.min;
            continue;
        }
        intrinsic(c, s, depth + 1);
    }
}

static void intrinsic_width(node_t *n, int *minw, int *maxw)
{
    span_t s = { 0, 0, 0 };
    intrinsic(n, &s, 0);
    s.max            = s.line > s.max ? s.line : s.max;
    const style_t *st = n->style;
    const int      edge = st->padding[1] + st->padding[3] + st->border[1] + st->border[3];
    *minw              = s.min + edge;
    *maxw              = s.max + edge + 1;
}

#define COLS_MAX 64
#define ROWS_MAX 2048

typedef struct {
    node_t *cell;
    int     col, span;
} cell_ref_t;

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
    int     ncols = 0;
    span_t *col   = kzalloc(sizeof(span_t) * COLS_MAX);
    int    *cw    = kzalloc(sizeof(int) * COLS_MAX);
    if (col == NULL || cw == NULL) {
        kfree(col);
        kfree(cw);
        kfree(rows);
        return 0;
    }
    int fixed_any = 0;
    for (int r = 0; r < nrows; r++) {
        int c = 0;
        for (node_t *cell = rows[r]->first; cell != NULL && c < COLS_MAX; cell = cell->next) {
            if (cell->type != NODE_ELEMENT || cell->style == NULL || cell->style->display != D_CELL) {
                continue;
            }
            int span = number_attr(cell, "colspan", 1);
            span     = span < 1 ? 1 : span > COLS_MAX - c ? COLS_MAX - c : span;
            span_t s = { 0, 0, 0 };
            intrinsic(cell, &s, 0);
            s.max          = s.line > s.max ? s.line : s.max;
            const int edge = cell->style->padding[1] + cell->style->padding[3] + cell->style->border[1] + cell->style->border[3];
            s.min += edge;
            s.max += edge;
            if (cell->style->width != LEN_AUTO && cell->style->width > 0) {
                s.max     = cell->style->width > s.min ? cell->style->width : s.min;
                fixed_any = 1;
            } else if (cell->style->width_pct > 0) {
                const int pw = width * cell->style->width_pct / 100;
                s.max        = pw > s.min ? pw : s.min;
            }
            for (int k = 0; k < span; k++) {
                col[c + k].min = s.min / span > col[c + k].min ? s.min / span : col[c + k].min;
                col[c + k].max = s.max / span > col[c + k].max ? s.max / span : col[c + k].max;
            }
            c += span;
        }
        ncols = c > ncols ? c : ncols;
    }
    (void)fixed_any;
    int sum_min = 0, sum_max = 0;
    for (int c = 0; c < ncols; c++) {
        col[c].max = col[c].max < col[c].min ? col[c].min : col[c].max;
        sum_min += col[c].min;
        sum_max += col[c].max;
    }
    const style_t *ts = tbl->style;
    int            tw = sum_max;
    if (ts->width != LEN_AUTO && ts->width > 0) {
        tw = ts->width;
    } else if (ts->width_pct > 0) {
        tw = width * ts->width_pct / 100;
    }
    tw = tw > width ? width : tw;
    tw = tw < sum_min ? sum_min : tw;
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
    int y = top;
    if (caption != NULL) {
        y += layout_block(x, caption, left, y, tw, 0);
    }
    for (int r = 0; r < nrows; r++) {
        const int row_first = p->nitems;
        int       row_h = 0, c = 0, cx = left;
        int       cell_items[COLS_MAX][3]; /* first item, last, its height */
        int       ncell = 0;
        /* The row's background, before its cells'. */
        int row_bg = -1;
        if (rows[r]->style->bg != 0 && (rows[r]->style->bg >> 24) > 0) {
            item_t *bg = add(p, IT_RECT);
            if (bg != NULL) {
                bg->color = rows[r]->style->bg;
                row_bg    = p->nitems - 1;
            }
        }
        for (node_t *cell = rows[r]->first; cell != NULL && c < ncols; cell = cell->next) {
            if (cell->type != NODE_ELEMENT || cell->style == NULL || cell->style->display != D_CELL) {
                continue;
            }
            int span = number_attr(cell, "colspan", 1);
            span     = span < 1 ? 1 : span > ncols - c ? ncols - c : span;
            int w    = 0;
            for (int k = 0; k < span; k++) {
                w += cw[c + k];
            }
            const int first = p->nitems;
            const int h     = layout_block(x, cell, cx, y, w, 0);
            if (ncell < COLS_MAX) {
                cell_items[ncell][0] = first;
                cell_items[ncell][1] = p->nitems;
                cell_items[ncell][2] = h;
                ncell++;
            }
            row_h = h > row_h ? h : row_h;
            cx += w;
            c += span;
        }
        /* Cells shorter than the row: their backgrounds stretched, their contents in the middle. */
        for (int i = 0; i < ncell; i++) {
            const int  dy    = (row_h - cell_items[i][2]) / 2;
            const node_t *cell = NULL;
            (void)cell;
            for (int k = cell_items[i][0]; k < cell_items[i][1]; k++) {
                item_t *it = &p->items[k];
                if (k == cell_items[i][0] && it->kind == IT_RECT && it->y == y && it->h == cell_items[i][2]) {
                    it->h = row_h; /* the cell's own background */
                    continue;
                }
                it->y += dy;
            }
        }
        if (row_bg >= 0) {
            item_t *bg = &p->items[row_bg];
            bg->x = left, bg->y = y, bg->w = tw, bg->h = row_h;
        }
        (void)row_first;
        y += row_h;
    }
    kfree(col);
    kfree(cw);
    kfree(rows);
    return y - top;
}

/* -- the page -------------------------------------------------------------------------------------------------- */

void layout_page(page_t *p, int width)
{
    p->nitems = 0;
    p->nlinks = 0;
    p->bg     = 0;
    p->width  = width;
    lctx_t x  = { p, -1, 0 };
    if (p->doc.root == NULL || p->doc.root->style == NULL) {
        p->height = 0;
        return;
    }
    p->height = layout_block(&x, p->doc.root, 0, 0, width, 0) + 8;
}

int layout_first_visible(const page_t *p, int top)
{
    (void)p;
    (void)top;
    return 0;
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
