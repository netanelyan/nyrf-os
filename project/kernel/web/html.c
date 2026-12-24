/* HTML: bytes to a tree. See include/kernel/web.h.
 *
 * Not the whole of the HTML5 parsing algorithm, but the parts real pages
 * lean on: elements that end themselves (a <p> before a block, an <li>
 * before the next, cells and rows), void elements, the raw text of script,
 * style, textarea and title, comments and doctypes, character references
 * by name and number, and an end tag that matches nothing being ignored
 * rather than closing everything. */

#include <kernel/heap.h>
#include <kernel/string.h>
#include <kernel/web.h>

/* -- the arena ------------------------------------------------------------------------------ */

#define ARENA_CHUNK (256 * 1024)

struct arena_block {
    arena_block_t *next;
    size_t         used, cap;
    uint8_t        data[];
};

void *arena_alloc(arena_t *a, size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (a->head == NULL || a->head->used + n > a->head->cap) {
        const size_t cap = n > ARENA_CHUNK ? n : ARENA_CHUNK;
        arena_block_t *b = kmalloc(sizeof(arena_block_t) + cap);
        if (b == NULL) {
            return NULL;
        }
        b->next = a->head;
        b->used = 0;
        b->cap  = cap;
        a->head = b;
    }
    void *p = a->head->data + a->head->used;
    a->head->used += n;
    a->used += n;
    memset(p, 0, n);
    return p;
}

char *arena_strndup(arena_t *a, const char *s, size_t n)
{
    char *d = arena_alloc(a, n + 1);
    if (d != NULL) {
        memcpy(d, s, n);
        d[n] = '\0';
    }
    return d;
}

void arena_free(arena_t *a)
{
    while (a->head != NULL) {
        arena_block_t *next = a->head->next;
        kfree(a->head);
        a->head = next;
    }
    a->used = 0;
}

/* -- tags -------------------------------------------------------------------------------------- */

static const char *const tag_names[TAG_COUNT] = {
    "", "html", "head", "body", "title", "meta", "link", "style", "script", "noscript", "template", "svg", "iframe",
    "object", "base", "div", "p", "span", "a", "b", "strong", "i", "em", "u", "s", "strike", "del", "ins", "small",
    "big", "code", "kbd", "samp", "tt", "var", "pre", "br", "hr", "h1", "h2", "h3", "h4", "h5", "h6", "ul", "ol",
    "li", "dl", "dt", "dd", "img", "table", "thead", "tbody", "tfoot", "tr", "td", "th", "caption", "col",
    "colgroup", "blockquote", "form", "input", "button", "select", "option", "textarea", "label", "nav", "header",
    "footer", "main", "section", "article", "aside", "figure", "figcaption", "center", "font", "sup", "sub", "abbr",
    "cite", "q", "mark", "time", "address", "details", "summary", "picture", "source", "video", "audio", "canvas",
    "fieldset", "legend", "wbr", "menu", "dialog", "hgroup", "optgroup", "map", "area", "embed",
};

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

int tag_of(const char *name, size_t n)
{
    for (int t = 1; t < TAG_COUNT; t++) {
        const char *s = tag_names[t];
        size_t      i = 0;
        while (i < n && s[i] != '\0' && lower(name[i]) == s[i]) {
            i++;
        }
        if (i == n && s[i] == '\0') {
            return t;
        }
    }
    return TAG_NONE;
}

static int is_void(int t)
{
    return t == TAG_BR || t == TAG_HR || t == TAG_IMG || t == TAG_INPUT || t == TAG_META || t == TAG_LINK ||
           t == TAG_WBR || t == TAG_SOURCE || t == TAG_AREA || t == TAG_BASE || t == TAG_COL || t == TAG_EMBED;
}

/* Elements a <p> ends before. */
static int closes_p(int t)
{
    switch (t) {
    case TAG_DIV: case TAG_P: case TAG_UL: case TAG_OL: case TAG_DL: case TAG_TABLE: case TAG_H1: case TAG_H2:
    case TAG_H3: case TAG_H4: case TAG_H5: case TAG_H6: case TAG_PRE: case TAG_BLOCKQUOTE: case TAG_FORM:
    case TAG_HR: case TAG_SECTION: case TAG_ARTICLE: case TAG_ASIDE: case TAG_NAV: case TAG_HEADER:
    case TAG_FOOTER: case TAG_MAIN: case TAG_FIGURE: case TAG_ADDRESS: case TAG_FIELDSET: case TAG_DETAILS:
    case TAG_MENU: case TAG_CENTER: case TAG_DIALOG: case TAG_HGROUP:
        return 1;
    default:
        return 0;
    }
}

/* -- character references ------------------------------------------------------------------------ */

static const struct {
    const char *name;
    uint32_t    cp;
} entities[] = {
    { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "nbsp", 0xA0 },
    { "copy", 0xA9 }, { "reg", 0xAE }, { "trade", 0x2122 }, { "mdash", 0x2014 }, { "ndash", 0x2013 },
    { "hellip", 0x2026 }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "ldquo", 0x201C }, { "rdquo", 0x201D },
    { "laquo", 0xAB }, { "raquo", 0xBB }, { "middot", 0xB7 }, { "bull", 0x2022 }, { "times", 0xD7 },
    { "divide", 0xF7 }, { "deg", 0xB0 }, { "plusmn", 0xB1 }, { "para", 0xB6 }, { "sect", 0xA7 }, { "euro", 0x20AC },
    { "pound", 0xA3 }, { "yen", 0xA5 }, { "cent", 0xA2 }, { "larr", 0x2190 }, { "rarr", 0x2192 }, { "uarr", 0x2191 },
    { "darr", 0x2193 }, { "harr", 0x2194 }, { "rArr", 0x21D2 }, { "hearts", 0x2665 }, { "check", 0x2713 },
    { "iexcl", 0xA1 }, { "iquest", 0xBF }, { "eacute", 0xE9 }, { "egrave", 0xE8 }, { "aacute", 0xE1 },
    { "agrave", 0xE0 }, { "ouml", 0xF6 }, { "uuml", 0xFC }, { "auml", 0xE4 }, { "szlig", 0xDF }, { "ccedil", 0xE7 },
    { "ntilde", 0xF1 }, { "oacute", 0xF3 }, { "iacute", 0xED }, { "uacute", 0xFA }, { "Eacute", 0xC9 },
    { "shy", 0xAD }, { "zwj", 0x200D }, { "zwnj", 0x200C }, { "thinsp", 0x2009 }, { "ensp", 0x2002 },
    { "emsp", 0x2003 }, { "minus", 0x2212 }, { "prime", 0x2032 }, { "frac12", 0xBD }, { "frac14", 0xBC },
    { "sup2", 0xB2 }, { "micro", 0xB5 }, { "infin", 0x221E }, { "ne", 0x2260 }, { "le", 0x2264 }, { "ge", 0x2265 },
};

static size_t put_utf8(char *o, uint32_t cp)
{
    if (cp < 0x80) {
        o[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (char)(0xC0 | (cp >> 6)), o[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12)), o[1] = (char)(0x80 | ((cp >> 6) & 0x3F)), o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18)), o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F)), o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* Text with its references resolved - and Latin-1 bytes made UTF-8 - into
 * out, which has room for n * 3 + 1: the length. */
size_t html_unescape(const char *s, size_t n, char *out, int latin1)
{
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        const uint8_t c = (uint8_t)s[i];
        if (c == '&') {
            size_t j = i + 1;
            if (j < n && s[j] == '#') {
                uint32_t cp  = 0;
                int      hex = j + 1 < n && (s[j + 1] == 'x' || s[j + 1] == 'X');
                j += hex ? 2 : 1;
                const size_t start = j;
                for (; j < n && j - start < 8; j++) {
                    const char ch = s[j];
                    const int  v  = ch >= '0' && ch <= '9' ? ch - '0'
                                    : hex && ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                                    : hex && ch >= 'A' && ch <= 'F' ? ch - 'A' + 10
                                                                    : -1;
                    if (v < 0) {
                        break;
                    }
                    cp = cp * (hex ? 16 : 10) + (uint32_t)v;
                }
                if (j > start) {
                    if (j < n && s[j] == ';') {
                        j++;
                    }
                    if (cp == 0 || cp > 0x10FFFF) {
                        cp = 0xFFFD;
                    }
                    /* Windows-1252's quotes and dashes, as browsers read &#146; and the like. */
                    static const uint16_t w1252[32] = { 0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
                                                        0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
                                                        0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
                                                        0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178 };
                    if (cp >= 0x80 && cp < 0xA0 && w1252[cp - 0x80] != 0) {
                        cp = w1252[cp - 0x80];
                    }
                    o += put_utf8(out + o, cp);
                    i = j;
                    continue;
                }
            } else {
                size_t k = j;
                while (k < n && k - j < 10 && ((s[k] >= 'a' && s[k] <= 'z') || (s[k] >= 'A' && s[k] <= 'Z') ||
                                               (s[k] >= '0' && s[k] <= '9'))) {
                    k++;
                }
                int found = 0;
                for (unsigned e = 0; e < sizeof(entities) / sizeof(entities[0]) && !found; e++) {
                    const size_t el = strlen(entities[e].name);
                    if (el == k - j && memcmp(s + j, entities[e].name, el) == 0) {
                        o += put_utf8(out + o, entities[e].cp);
                        i     = k < n && s[k] == ';' ? k + 1 : k;
                        found = 1;
                    }
                }
                if (found) {
                    continue;
                }
            }
            out[o++] = '&';
            i++;
            continue;
        }
        if (c >= 0x80 && latin1) {
            o += put_utf8(out + o, c);
        } else {
            out[o++] = (char)c;
        }
        i++;
    }
    out[o] = '\0';
    return o;
}

/* The same into the arena. */
static char *decode(doc_t *d, const char *s, size_t n)
{
    char *out = arena_alloc(d->arena, n * 3 + 1);
    if (out != NULL) {
        html_unescape(s, n, out, d->latin1);
    }
    return out;
}

/* -- building ---------------------------------------------------------------------------------- */

#define DEPTH_MAX 256

typedef struct {
    doc_t  *d;
    node_t *stack[DEPTH_MAX];
    int     depth;
} builder_t;

static node_t *cur(builder_t *b)
{
    return b->stack[b->depth - 1];
}

static void append(node_t *parent, node_t *n)
{
    n->parent = parent;
    if (parent->last != NULL) {
        parent->last->next = n;
    } else {
        parent->first = n;
    }
    parent->last = n;
}

static int open_index(builder_t *b, int tag, int stop_at_table)
{
    for (int i = b->depth - 1; i > 0; i--) {
        if (b->stack[i]->tag == tag) {
            return i;
        }
        if (stop_at_table && (b->stack[i]->tag == TAG_TABLE || b->stack[i]->tag == TAG_UL ||
                              b->stack[i]->tag == TAG_OL)) {
            return -1;
        }
    }
    return -1;
}

static void close_to(builder_t *b, int index)
{
    if (index > 0) {
        b->depth = index;
    }
}

static void text(builder_t *b, const char *s, size_t n)
{
    if (n == 0) {
        return;
    }
    node_t *parent = cur(b);
    /* Text straight after text: one node. */
    if (parent->last != NULL && parent->last->type == NODE_TEXT) {
        node_t      *t   = parent->last;
        char        *add = decode(b->d, s, n);
        const size_t a = strlen(t->text), c = strlen(add);
        char        *joined = arena_alloc(b->d->arena, a + c + 1);
        if (joined != NULL) {
            memcpy(joined, t->text, a);
            memcpy(joined + a, add, c + 1);
            t->text = joined;
        }
        return;
    }
    node_t *t = arena_alloc(b->d->arena, sizeof(node_t));
    if (t == NULL) {
        return;
    }
    t->type = NODE_TEXT;
    t->text = decode(b->d, s, n);
    append(parent, t);
}

static void start(builder_t *b, node_t *n)
{
    const int t = n->tag;
    /* What this ends, implicitly. */
    if (closes_p(t)) {
        const int p = open_index(b, TAG_P, 1);
        if (p > 0) {
            close_to(b, p);
        }
    }
    if (t == TAG_LI) {
        const int li = open_index(b, TAG_LI, 1);
        if (li > 0) {
            close_to(b, li);
        }
    } else if (t == TAG_DT || t == TAG_DD) {
        const int a = open_index(b, TAG_DT, 1), c = open_index(b, TAG_DD, 1);
        const int i = a > c ? a : c;
        if (i > 0) {
            close_to(b, i);
        }
    } else if (t == TAG_TR) {
        const int i = open_index(b, TAG_TR, 0), tb = open_index(b, TAG_TABLE, 0);
        if (i > 0 && i > tb) {
            close_to(b, i);
        }
    } else if (t == TAG_TD || t == TAG_TH) {
        const int a = open_index(b, TAG_TD, 0), c = open_index(b, TAG_TH, 0), tb = open_index(b, TAG_TABLE, 0);
        const int i = a > c ? a : c;
        if (i > 0 && i > tb) {
            close_to(b, i);
        }
    } else if (t == TAG_OPTION) {
        const int i = open_index(b, TAG_OPTION, 0);
        if (i > 0 && i == b->depth - 1) {
            close_to(b, i);
        }
    } else if (t == TAG_A) {
        const int i = open_index(b, TAG_A, 0);
        if (i > 0) {
            close_to(b, i); /* links do not nest */
        }
    } else if (t == TAG_THEAD || t == TAG_TBODY || t == TAG_TFOOT) {
        for (int k = b->depth - 1; k > 0 && b->stack[k]->tag != TAG_TABLE; k--) {
            if (b->stack[k]->tag == TAG_THEAD || b->stack[k]->tag == TAG_TBODY || b->stack[k]->tag == TAG_TFOOT) {
                close_to(b, k);
                break;
            }
        }
    }
    append(cur(b), n);
    if (!is_void(t) && b->depth < DEPTH_MAX) {
        b->stack[b->depth++] = n;
    }
}

static void end(builder_t *b, int tag, const char *name, size_t nl)
{
    for (int i = b->depth - 1; i > 0; i--) {
        node_t *n = b->stack[i];
        if (tag != TAG_NONE ? n->tag == tag : (n->tag == TAG_NONE && strlen(n->name) == nl && memcmp(n->name, name, nl) == 0)) {
            close_to(b, i);
            return;
        }
        /* An end tag does not reach past a table, unless it is the table's. */
        if (n->tag == TAG_TABLE && tag != TAG_TABLE) {
            return;
        }
    }
}

static int name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
           c == ':';
}

static int space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

/* Case-blind search for an end tag like "</script". */
static const char *find_end(const char *s, const char *e, const char *tag)
{
    const size_t tl = strlen(tag);
    for (const char *p = s; p + tl + 2 <= e; p++) {
        if (p[0] == '<' && p[1] == '/') {
            size_t k = 0;
            while (k < tl && lower(p[2 + k]) == tag[k]) {
                k++;
            }
            if (k == tl && (p + 2 + tl == e || !name_char(p[2 + tl]))) {
                return p;
            }
        }
    }
    return e;
}

void html_parse(doc_t *d, const char *s, size_t len)
{
    builder_t *b = kzalloc(sizeof(builder_t));
    if (b == NULL) {
        return;
    }
    b->d     = d;
    b->depth = 1;
    if (d->fragment != NULL) {
        /* Scripts (html_parse_fragment): into an element of the page. */
        b->stack[0] = d->fragment;
    } else {
        d->root       = arena_alloc(d->arena, sizeof(node_t));
        d->root->type = NODE_ELEMENT;
        d->root->tag  = TAG_HTML;
        d->root->name = "html";
        b->stack[0]   = d->root;
    }

    /* The character set: from a <meta> near the top, if it says. */
    for (size_t i = 0; i + 8 < len && i < 4096; i++) {
        if (lower(s[i]) == 'c' && lower(s[i + 1]) == 'h' && lower(s[i + 2]) == 'a' && lower(s[i + 3]) == 'r' &&
            lower(s[i + 4]) == 's' && lower(s[i + 5]) == 'e' && lower(s[i + 6]) == 't') {
            size_t j = i + 7;
            while (j < len && (s[j] == '=' || s[j] == '"' || s[j] == '\'' || space(s[j]))) {
                j++;
            }
            if (j + 4 < len && ((lower(s[j]) == 'i' && lower(s[j + 1]) == 's' && lower(s[j + 2]) == 'o') ||
                                (lower(s[j]) == 'w' && lower(s[j + 1]) == 'i' && lower(s[j + 2]) == 'n') ||
                                (lower(s[j]) == 'l' && lower(s[j + 1]) == 'a' && lower(s[j + 2]) == 't'))) {
                d->latin1 = 1;
            }
            break;
        }
    }

    const char *p = s, *e = s + len;
    while (p < e) {
        if (*p != '<') {
            const char *q = p;
            while (q < e && *q != '<') {
                q++;
            }
            text(b, p, (size_t)(q - p));
            p = q;
            continue;
        }
        if (p + 4 <= e && p[1] == '!' && p[2] == '-' && p[3] == '-') {
            const char *q = p + 4;
            while (q + 3 <= e && !(q[0] == '-' && q[1] == '-' && q[2] == '>')) {
                q++;
            }
            p = q + 3 <= e ? q + 3 : e;
            continue;
        }
        if (p + 1 < e && (p[1] == '!' || p[1] == '?')) {
            while (p < e && *p != '>') {
                p++;
            }
            p += p < e;
            continue;
        }
        if (p + 1 < e && p[1] == '/') {
            const char *n = p + 2, *q = n;
            while (q < e && name_char(*q)) {
                q++;
            }
            const size_t nl = (size_t)(q - n);
            while (q < e && *q != '>') {
                q++;
            }
            if (nl > 0) {
                end(b, tag_of(n, nl), n, nl);
            }
            p = q + (q < e);
            continue;
        }
        if (p + 1 >= e || !((p[1] >= 'a' && p[1] <= 'z') || (p[1] >= 'A' && p[1] <= 'Z'))) {
            text(b, p, 1); /* a '<' that starts nothing */
            p++;
            continue;
        }
        /* A start tag. */
        const char *n = p + 1, *q = n;
        while (q < e && name_char(*q)) {
            q++;
        }
        node_t *el = arena_alloc(d->arena, sizeof(node_t));
        if (el == NULL) {
            break;
        }
        el->type = NODE_ELEMENT;
        el->tag  = (uint8_t)tag_of(n, (size_t)(q - n));
        {
            char *nm = arena_strndup(d->arena, n, (size_t)(q - n));
            for (char *c = nm; c != NULL && *c != '\0'; c++) {
                *c = lower(*c);
            }
            el->name = nm != NULL ? nm : "";
        }
        attr_t **tail = &el->attrs;
        int      self_closing = 0;
        while (q < e && *q != '>') {
            if (space(*q)) {
                q++;
                continue;
            }
            if (*q == '/') {
                self_closing = 1;
                q++;
                continue;
            }
            const char *an = q;
            while (q < e && !space(*q) && *q != '=' && *q != '>' && *q != '/') {
                q++;
            }
            const size_t anl = (size_t)(q - an);
            while (q < e && space(*q)) {
                q++;
            }
            const char *av = "";
            size_t      avl = 0;
            if (q < e && *q == '=') {
                q++;
                while (q < e && space(*q)) {
                    q++;
                }
                if (q < e && (*q == '"' || *q == '\'')) {
                    const char quote = *q++;
                    av               = q;
                    while (q < e && *q != quote) {
                        q++;
                    }
                    avl = (size_t)(q - av);
                    q += q < e;
                } else {
                    av = q;
                    while (q < e && !space(*q) && *q != '>') {
                        q++;
                    }
                    avl = (size_t)(q - av);
                }
            }
            if (anl > 0) {
                attr_t *a = arena_alloc(d->arena, sizeof(attr_t));
                if (a != NULL) {
                    char *nm = arena_strndup(d->arena, an, anl);
                    for (char *c = nm; c != NULL && *c != '\0'; c++) {
                        *c = lower(*c);
                    }
                    a->name  = nm;
                    a->value = decode(d, av, avl);
                    *tail    = a;
                    tail     = &a->next;
                }
            }
        }
        p = q + (q < e);
        if (el->tag == TAG_HTML || el->tag == TAG_HEAD || el->tag == TAG_BODY) {
            /* Already there: the root is <html>; head and body join it as given. */
            if (d->fragment != NULL) {
                continue; /* a fragment has neither */
            }
            if (el->tag == TAG_HTML) {
                d->root->attrs = el->attrs;
                continue;
            }
        }
        start(b, el);
        (void)self_closing; /* <div/> is a <div>, in HTML: only void elements end at once */
        /* Raw text: up to the matching end tag, untouched. */
        if (el->tag == TAG_SCRIPT || el->tag == TAG_STYLE || el->tag == TAG_TEXTAREA || el->tag == TAG_TITLE ||
            el->tag == TAG_SVG || el->tag == TAG_TEMPLATE) {
            const char *close = find_end(p, e, el->name);
            /* A stylesheet's text is kept, for the cascade; so is an <svg>'s,
             * whole, for kernel/gfx/svg.c to draw - layout never shows it
             * as words. */
            if (el->tag == TAG_SVG) {
                const char *open = n - 1; /* from its own '<', so it is an SVG document */
                const char *stop = close;
                while (stop < e && *stop != '>') {
                    stop++;
                }
                stop += stop < e;
                node_t *t = arena_alloc(d->arena, sizeof(node_t));
                if (t != NULL) {
                    t->type = NODE_TEXT;
                    t->text = arena_strndup(d->arena, open, (size_t)(stop - open));
                    append(el, t);
                }
            } else if (el->tag == TAG_STYLE || el->tag == TAG_SCRIPT) {
                /* A script's text too, as it is: the page's scripts run it (dom.c). */
                node_t *t = arena_alloc(d->arena, sizeof(node_t));
                if (t != NULL) {
                    t->type = NODE_TEXT;
                    t->text = arena_strndup(d->arena, p, (size_t)(close - p));
                    append(el, t);
                }
            } else if (el->tag == TAG_TEXTAREA || el->tag == TAG_TITLE) {
                text(b, p, (size_t)(close - p));
            }
            if (el->tag == TAG_TITLE && el->first != NULL && el->first->text != NULL && d->title[0] == '\0') {
                /* The title, its spaces folded. */
                size_t o = 0;
                int    sp = 1;
                for (const char *c = el->first->text; *c != '\0' && o + 1 < sizeof(d->title); c++) {
                    if (space(*c)) {
                        if (!sp) {
                            d->title[o++] = ' ';
                        }
                        sp = 1;
                    } else {
                        d->title[o++] = *c;
                        sp            = 0;
                    }
                }
                while (o > 0 && d->title[o - 1] == ' ') {
                    o--;
                }
                d->title[o] = '\0';
            }
            if (cur(b) == el) {
                b->depth--;
            }
            p = close;
            while (p < e && *p != '>') {
                p++;
            }
            p += p < e;
        }
        if (el->tag == TAG_BASE) {
            const char *href = node_attr(el, "href");
            if (href != NULL && href[0] != '\0') {
                size_t k = strlen(href);
                k        = k < sizeof(d->base) - 1 ? k : sizeof(d->base) - 1;
                memcpy(d->base, href, k);
                d->base[k] = '\0';
            }
        }
    }
    kfree(b);
}

void html_parse_fragment(doc_t *d, node_t *parent, const char *html, size_t len)
{
    node_t     *root    = d->root;
    const int   latin1  = d->latin1;
    char        title[sizeof(d->title)];
    memcpy(title, d->title, sizeof(title));
    d->fragment = parent;
    d->latin1   = 0; /* a script's strings are UTF-8 already */
    html_parse(d, html, len);
    d->fragment = NULL;
    d->root     = root;
    d->latin1   = latin1;
    memcpy(d->title, title, sizeof(title));
}

const char *node_attr(const node_t *n, const char *name)
{
    for (const attr_t *a = n->attrs; a != NULL; a = a->next) {
        if (strcmp(a->name, name) == 0) {
            return a->value;
        }
    }
    return NULL;
}
