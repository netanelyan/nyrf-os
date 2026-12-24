/* Styles. See include/kernel/web.h.
 *
 * A rule is one selector - a list of them is several rules sharing their
 * declarations - kept in a bucket by its rightmost part: its id, else its
 * first class, else its tag, else the universal bucket. An element looks
 * only in the buckets it could match: its id's, each of its classes', its
 * tag's, and the universal one; so a page with five thousand rules costs
 * each element a handful. Selectors match right to left.
 *
 * What a selector may hold: tags, *, .class, #id, [attr], [attr=v] (and
 * ~= ^= $= *=), :first-child, :last-child, :link, :root and :not() of one
 * of those; combinators ' ', '>', '+', '~'. A rule with anything else - a
 * :hover, a ::before - never matches: drawing what a page means only on
 * hover, or content it generates, is worse than leaving it out.
 *
 * The cascade: the browser's defaults, then the old presentational
 * attributes (bgcolor, width, align), then the page's rules by specificity
 * and order (!important after), then style="". Custom properties inherit,
 * and var() is replaced before a value is read. */

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/string.h>
#include <kernel/web.h>

enum {
    P_NONE, P_DISPLAY, P_COLOR, P_BACKGROUND, P_BACKGROUND_COLOR, P_FONT, P_FONT_SIZE, P_FONT_WEIGHT, P_FONT_STYLE,
    P_FONT_FAMILY, P_TEXT_ALIGN, P_TEXT_DECORATION, P_TEXT_DECORATION_LINE, P_MARGIN, P_MARGIN_TOP, P_MARGIN_RIGHT,
    P_MARGIN_BOTTOM, P_MARGIN_LEFT, P_PADDING, P_PADDING_TOP, P_PADDING_RIGHT, P_PADDING_BOTTOM, P_PADDING_LEFT,
    P_BORDER, P_BORDER_TOP, P_BORDER_RIGHT, P_BORDER_BOTTOM, P_BORDER_LEFT, P_BORDER_WIDTH, P_BORDER_COLOR,
    P_BORDER_RADIUS, P_WIDTH, P_MAX_WIDTH, P_MIN_WIDTH, P_HEIGHT, P_LINE_HEIGHT, P_WHITE_SPACE, P_LIST_STYLE,
    P_LIST_STYLE_TYPE, P_VISIBILITY, P_POSITION, P_LEFT, P_TOP, P_FLOAT, P_VERTICAL_ALIGN, P_TEXT_INDENT, P_CLIP,
    P_MARGIN_INLINE, P_PADDING_INLINE, P_MARGIN_BLOCK, P_PADDING_BLOCK, P_OPACITY, P_FLEX_DIRECTION, P_FLEX_WRAP,
    P_FLEX_FLOW, P_JUSTIFY_CONTENT, P_ALIGN_ITEMS, P_GAP, P_ROW_GAP, P_COLUMN_GAP, P_FLEX, P_FLEX_GROW, P_FLEX_SHRINK,
    P_FLEX_BASIS, P_GRID_TEMPLATE_COLUMNS, P_MAX_HEIGHT, P_OVERFLOW, P_TEXT_TRANSFORM, P_BACKGROUND_IMAGE, P_CONTENT,
    P_ALL, P_RIGHT, P_BOTTOM, P_CLEAR, P_INSET, P_GRID_TEMPLATE_AREAS, P_GRID_TEMPLATE, P_GRID_AREA, P_GRID_COLUMN,
    P_GRID_ROW, P_CUSTOM, P_COUNT
};

static const struct {
    const char *name;
    uint8_t     id;
} props[] = {
    { "display", P_DISPLAY }, { "color", P_COLOR }, { "background", P_BACKGROUND },
    { "background-color", P_BACKGROUND_COLOR }, { "font", P_FONT }, { "font-size", P_FONT_SIZE },
    { "font-weight", P_FONT_WEIGHT }, { "font-style", P_FONT_STYLE }, { "font-family", P_FONT_FAMILY },
    { "text-align", P_TEXT_ALIGN }, { "text-decoration", P_TEXT_DECORATION },
    { "text-decoration-line", P_TEXT_DECORATION_LINE }, { "margin", P_MARGIN }, { "margin-top", P_MARGIN_TOP },
    { "margin-right", P_MARGIN_RIGHT }, { "margin-bottom", P_MARGIN_BOTTOM }, { "margin-left", P_MARGIN_LEFT },
    { "padding", P_PADDING }, { "padding-top", P_PADDING_TOP }, { "padding-right", P_PADDING_RIGHT },
    { "padding-bottom", P_PADDING_BOTTOM }, { "padding-left", P_PADDING_LEFT }, { "border", P_BORDER },
    { "border-top", P_BORDER_TOP }, { "border-right", P_BORDER_RIGHT }, { "border-bottom", P_BORDER_BOTTOM },
    { "border-left", P_BORDER_LEFT }, { "border-width", P_BORDER_WIDTH }, { "border-color", P_BORDER_COLOR },
    { "border-radius", P_BORDER_RADIUS }, { "width", P_WIDTH }, { "max-width", P_MAX_WIDTH },
    { "min-width", P_MIN_WIDTH }, { "height", P_HEIGHT }, { "line-height", P_LINE_HEIGHT },
    { "white-space", P_WHITE_SPACE }, { "list-style", P_LIST_STYLE }, { "list-style-type", P_LIST_STYLE_TYPE },
    { "visibility", P_VISIBILITY }, { "position", P_POSITION }, { "left", P_LEFT }, { "top", P_TOP },
    { "float", P_FLOAT }, { "vertical-align", P_VERTICAL_ALIGN }, { "text-indent", P_TEXT_INDENT },
    { "clip", P_CLIP }, { "margin-inline", P_MARGIN_INLINE }, { "padding-inline", P_PADDING_INLINE },
    { "margin-block", P_MARGIN_BLOCK }, { "padding-block", P_PADDING_BLOCK },
    { "margin-inline-start", P_MARGIN_LEFT }, { "margin-inline-end", P_MARGIN_RIGHT },
    { "padding-inline-start", P_PADDING_LEFT }, { "padding-inline-end", P_PADDING_RIGHT },
    { "margin-block-start", P_MARGIN_TOP }, { "margin-block-end", P_MARGIN_BOTTOM },
    { "padding-block-start", P_PADDING_TOP }, { "padding-block-end", P_PADDING_BOTTOM },
    { "opacity", P_OPACITY },
    { "flex-direction", P_FLEX_DIRECTION }, { "flex-wrap", P_FLEX_WRAP }, { "flex-flow", P_FLEX_FLOW },
    { "justify-content", P_JUSTIFY_CONTENT }, { "align-items", P_ALIGN_ITEMS }, { "gap", P_GAP },
    { "grid-gap", P_GAP }, { "row-gap", P_ROW_GAP }, { "column-gap", P_COLUMN_GAP }, { "grid-row-gap", P_ROW_GAP },
    { "grid-column-gap", P_COLUMN_GAP }, { "flex", P_FLEX }, { "flex-grow", P_FLEX_GROW },
    { "flex-shrink", P_FLEX_SHRINK }, { "flex-basis", P_FLEX_BASIS },
    { "grid-template-columns", P_GRID_TEMPLATE_COLUMNS }, { "max-height", P_MAX_HEIGHT },
    { "overflow", P_OVERFLOW }, { "overflow-y", P_OVERFLOW }, { "text-transform", P_TEXT_TRANSFORM },
    { "background-image", P_BACKGROUND_IMAGE }, { "content", P_CONTENT }, { "all", P_ALL },
    { "right", P_RIGHT }, { "bottom", P_BOTTOM }, { "clear", P_CLEAR }, { "inset", P_INSET },
    { "grid-template-areas", P_GRID_TEMPLATE_AREAS }, { "grid-template", P_GRID_TEMPLATE }, { "grid-area", P_GRID_AREA },
    { "grid-column", P_GRID_COLUMN }, { "grid-row", P_GRID_ROW },
};

typedef struct decl {
    uint8_t      prop, important;
    const char  *name; /* a custom property's */
    const char  *value;
    struct decl *next;
} decl_t;

typedef struct {
    const char *tag, *id;
    const char *cls[4];
    int         ncls;
    struct {
        const char *name, *value;
        uint8_t     op;
    } attr[2];
    int     nattr;
    uint8_t first, last, link, root;
    uint8_t first_type, last_type, only, empty;
    uint8_t nth_kind;     /* 1 nth-child, 2 nth-last-child, 3 nth-of-type, 4 nth-last-of-type */
    int16_t nth_a, nth_b; /* an+b */
    uint8_t not_kind; /* :not() of one simple selector: 1 tag, 2 class, 3 id, 4 attribute */
    const char *not_value;
    uint8_t comb; /* to the part on the left: ' ', '>', '+', '~' */
} part_t;

typedef struct rule {
    part_t      *parts;
    int          nparts;
    uint8_t      pseudo; /* 1 ::before, 2 ::after: the rule styles generated content */
    int16_t      mq;     /* the @media it is inside, or -1 */
    uint8_t      nanc;   /* how many of anc[] */
    uint16_t     anc[4]; /* an id, class or tag some ancestor must have: its hash */
    uint32_t     spec, order;
    decl_t      *decls;
    struct rule *next;
} rule_t;

#define BUCKETS 2048

/* An @media block's query, kept so that a window made wider or narrower
 * can ask it again: its rules are all kept, used while it holds. */
#define MQ_MAX 768
typedef struct {
    const char *q;
    uint16_t    n;
    int16_t     parent; /* the @media this one is inside, or -1 */
    uint8_t     ok;     /* it holds, and so do those it is inside */
} mq_t;

struct css {
    arena_t  *a;
    int       vw;
    /* While a page is styled, how many of the element's ancestors have each
     * id, class and tag (by hash): a rule asking for an ancestor none has
     * is passed over without walking up the tree to find so. */
    uint16_t *anc;
    mq_t    *mq;
    int      nmq;
    int16_t  cur_mq; /* the @media being read */
    int      zoom; /* percent; 0 is 100 */
    rule_t  *bucket[BUCKETS];
    rule_t  *universal;
    rule_t  *pbucket[BUCKETS]; /* those for ::before and ::after, asked for apart */
    rule_t  *puniversal;
    uint32_t order;
    uint8_t  pseudo; /* the selector being read ends in ::before (1) or ::after (2) */
};

/* Custom properties, inherited: each element's on top of its parent's. */
typedef struct var {
    const char *name, *value;
    uint32_t    h, len; /* the name's */
    struct var *next;
} var_t;

static uint32_t name_hash(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    }
    return h;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

/* The leading digits of s, as a number: "120px" and "120" are 120. */
static int strtol_simple(const char *s)
{
    int v = 0;
    for (; *s >= '0' && *s <= '9' && v < 100000; s++) {
        v = v * 10 + (*s - '0');
    }
    return v;
}

static int space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

static uint32_t hash(char kind, const char *s, size_t n)
{
    uint32_t h = 2166136261u ^ (uint8_t)kind;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    }
    return h % BUCKETS;
}

css_t *css_new(arena_t *a, int viewport_w)
{
    css_t *c = arena_alloc(a, sizeof(css_t));
    if (c != NULL) {
        c->a      = a;
        c->vw     = viewport_w;
        c->cur_mq = -1;
    }
    return c;
}

/* -- selectors ---------------------------------------------------------------------------------- */

static int ident_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
           (uint8_t)c >= 0x80 || c == '\\';
}

/* An identifier, its escapes undone, into the arena. */
static const char *ident(css_t *c, const char **pp, const char *e, int fold)
{
    char        buf[128];
    size_t      n = 0;
    const char *p = *pp;
    while (p < e && ident_char(*p) && n + 1 < sizeof(buf)) {
        if (*p == '\\' && p + 1 < e) {
            p++;
        }
        buf[n++] = fold ? lower(*p) : *p;
        p++;
    }
    *pp = p;
    return n > 0 ? arena_strndup(c->a, buf, n) : NULL;
}

/* One compound selector, up to a combinator: 0 if it is one this cannot match. */
static int compound(css_t *c, const char **pp, const char *e, part_t *pt, uint32_t *spec)
{
    const char *p = *pp;
    int         any = 0;
    while (p < e) {
        if (*p == '*') {
            p++, any = 1;
        } else if (*p == '#') {
            p++;
            pt->id = ident(c, &p, e, 0);
            *spec += 65536, any = 1;
        } else if (*p == '.') {
            p++;
            const char *cl = ident(c, &p, e, 0);
            if (cl == NULL) {
                return 0;
            }
            if (pt->ncls < 4) {
                pt->cls[pt->ncls++] = cl;
            }
            *spec += 256, any = 1;
        } else if (*p == '[') {
            p++;
            while (p < e && space(*p)) {
                p++;
            }
            const char *name = ident(c, &p, e, 1);
            uint8_t     op   = 0;
            const char *val  = NULL;
            while (p < e && space(*p)) {
                p++;
            }
            if (p < e && *p != ']') {
                if (*p == '=') {
                    op = 1, p++;
                } else if (p + 1 < e && p[1] == '=') {
                    op = *p == '~' ? 2 : *p == '^' ? 3 : *p == '$' ? 4 : *p == '*' ? 5 : *p == '|' ? 3 : 9;
                    p += 2;
                } else {
                    return 0;
                }
                while (p < e && space(*p)) {
                    p++;
                }
                if (p < e && (*p == '"' || *p == '\'')) {
                    const char q = *p++, *s = p;
                    while (p < e && *p != q) {
                        p++;
                    }
                    val = arena_strndup(c->a, s, (size_t)(p - s));
                    p += p < e;
                } else {
                    val = ident(c, &p, e, 0);
                }
                while (p < e && *p != ']') {
                    p++; /* flags like " i" */
                }
            }
            p += p < e;
            if (name == NULL || op == 9) {
                return 0;
            }
            if (pt->nattr < 2) {
                pt->attr[pt->nattr].name  = name;
                pt->attr[pt->nattr].value = val;
                pt->attr[pt->nattr].op    = op;
                pt->nattr++;
            }
            *spec += 256, any = 1;
        } else if (*p == ':') {
            p++;
            const int two = p < e && *p == ':';
            p += two;
            const char *name = ident(c, &p, e, 1);
            if (name == NULL) {
                return 0;
            }
            if (strcmp(name, "before") == 0 || strcmp(name, "after") == 0) {
                /* Generated content: only at the end of a selector. */
                while (p < e && space(*p)) {
                    p++;
                }
                if (p < e) {
                    return 0;
                }
                pt->not_kind = 0;
                *pp          = p;
                c->pseudo    = name[0] == 'b' ? 1 : 2;
                return 1;
            }
            if (two) {
                return 0; /* ::marker, ::placeholder, ::selection */
            }
            if (strcmp(name, "first-of-type") == 0) {
                pt->first_type = 1;
            } else if (strcmp(name, "last-of-type") == 0) {
                pt->last_type = 1;
            } else if (strcmp(name, "only-child") == 0) {
                pt->only = 1;
            } else if (strcmp(name, "empty") == 0) {
                pt->empty = 1;
            } else if ((strcmp(name, "nth-child") == 0 || strcmp(name, "nth-last-child") == 0 ||
                        strcmp(name, "nth-of-type") == 0 || strcmp(name, "nth-last-of-type") == 0) &&
                       p < e && *p == '(') {
                /* an+b, odd, even */
                pt->nth_kind = name[4] == 'c' ? 1 : name[4] == 'l' ? (name[9] == 'c' ? 2 : 4) : 3;
                p++;
                char   buf[24];
                size_t k = 0;
                while (p < e && *p != ')' && k + 1 < sizeof(buf)) {
                    if (!space(*p)) {
                        buf[k++] = lower(*p);
                    }
                    p++;
                }
                buf[k] = '\0';
                if (p >= e || strstr(buf, " of ") != NULL) {
                    return 0;
                }
                p++;
                int a = 0, b = 0;
                if (strcmp(buf, "odd") == 0) {
                    a = 2, b = 1;
                } else if (strcmp(buf, "even") == 0) {
                    a = 2, b = 0;
                } else {
                    const char *q = buf, *nn = strchr(buf, 'n');
                    if (nn != NULL) {
                        const int sign = *q == '-' ? -1 : 1;
                        q += *q == '-' || *q == '+';
                        a = q == nn ? 1 : 0;
                        while (q < nn && *q >= '0' && *q <= '9') {
                            a = a * 10 + (*q++ - '0');
                        }
                        a *= sign;
                        q = nn + 1;
                    }
                    const int sign = *q == '-' ? -1 : 1;
                    q += *q == '-' || *q == '+';
                    while (*q >= '0' && *q <= '9') {
                        b = b * 10 + (*q++ - '0');
                    }
                    b *= sign;
                }
                pt->nth_a = (int16_t)a;
                pt->nth_b = (int16_t)b;
                *spec += 256, any = 1;
                continue;
            } else if (strcmp(name, "first-child") == 0) {
                pt->first = 1;
            } else if (strcmp(name, "last-child") == 0) {
                pt->last = 1;
            } else if (strcmp(name, "link") == 0 || strcmp(name, "any-link") == 0) {
                pt->link = 1;
            } else if (strcmp(name, "root") == 0) {
                pt->root = 1;
            } else if (strcmp(name, "not") == 0 && p < e && *p == '(') {
                p++;
                while (p < e && space(*p)) {
                    p++;
                }
                if (p < e && *p == ':') {
                    /* :not(:focus), :not(:hover)...: nothing here is focused or hovered, so: true. */
                    int depth_n = 1;
                    while (p < e && depth_n > 0) {
                        p++;
                        depth_n += p < e && *p == '(' ? 1 : p < e && *p == ')' ? -1 : 0;
                    }
                    p += p < e;
                    *spec += 256, any = 1;
                    continue;
                }
                if (p < e && *p == '.') {
                    p++, pt->not_kind = 2;
                } else if (p < e && *p == '#') {
                    p++, pt->not_kind = 3;
                } else if (p < e && *p == '[') {
                    p++, pt->not_kind = 4;
                } else {
                    pt->not_kind = 1;
                }
                pt->not_value = ident(c, &p, e, pt->not_kind == 1 || pt->not_kind == 4);
                while (p < e && space(*p)) {
                    p++;
                }
                if (pt->not_kind == 4) {
                    while (p < e && *p != ']') {
                        p++;
                    }
                    p += p < e;
                }
                if (p >= e || *p != ')' || pt->not_value == NULL) {
                    return 0;
                }
                p++;
            } else if (strcmp(name, "where") == 0 || strcmp(name, "is") == 0) {
                return 0;
            } else {
                return 0; /* :hover, :focus, :nth-child... */
            }
            *spec += 256, any = 1;
            if (p < e && *p == '(') {
                return 0;
            }
        } else if (ident_char(*p)) {
            pt->tag = ident(c, &p, e, 1);
            *spec += 1, any = 1;
        } else {
            break;
        }
    }
    *pp = p;
    return any;
}

static void add_rule(css_t *c, const char *sel, size_t n, decl_t *decls)
{
    part_t      parts[12];
    int         np   = 0;
    uint32_t    spec = 0;
    const char *p = sel, *e = sel + n;
    uint8_t     comb = 0;
    c->pseudo         = 0;
    while (p < e) {
        while (p < e && space(*p)) {
            p++;
            comb = comb == 0 && np > 0 ? ' ' : comb;
        }
        if (p >= e) {
            break;
        }
        if (*p == '>' || *p == '+' || *p == '~') {
            comb = (uint8_t)*p++;
            continue;
        }
        if (np == 12) {
            return;
        }
        memset(&parts[np], 0, sizeof(part_t));
        parts[np].comb = np > 0 ? (comb != 0 ? comb : ' ') : 0;
        if (!compound(c, &p, e, &parts[np], &spec)) {
            return;
        }
        np++;
        comb = 0;
    }
    if (np == 0) {
        return;
    }
    rule_t *r = arena_alloc(c->a, sizeof(rule_t));
    part_t *ps = arena_alloc(c->a, sizeof(part_t) * (size_t)np);
    if (r == NULL || ps == NULL) {
        return;
    }
    memcpy(ps, parts, sizeof(part_t) * (size_t)np);
    r->parts  = ps;
    r->nparts = np;
    r->spec   = spec;
    r->order  = c->order++;
    r->decls  = decls;
    r->pseudo = c->pseudo;
    r->mq     = c->cur_mq;
    /* A part joined to the one on its right by a space or > is an ancestor
     * of the element the rule styles: what it names, the element's
     * ancestors must have. */
    for (int j = np - 2; j >= 0 && r->nanc < 4; j--) {
        const part_t *a = &ps[j];
        if (ps[j + 1].comb != ' ' && ps[j + 1].comb != '>') {
            continue;
        }
        if (a->id != NULL) {
            r->anc[r->nanc++] = (uint16_t)hash('#', a->id, strlen(a->id));
        }
        for (int q = 0; q < a->ncls && r->nanc < 4; q++) {
            r->anc[r->nanc++] = (uint16_t)hash('.', a->cls[q], strlen(a->cls[q]));
        }
        if (a->tag != NULL && r->nanc < 4) {
            r->anc[r->nanc++] = (uint16_t)hash('t', a->tag, strlen(a->tag));
        }
    }
    const part_t *k  = &ps[np - 1];
    rule_t      **bk = r->pseudo ? c->pbucket : c->bucket;
    rule_t      **slot;
    if (k->id != NULL) {
        slot = &bk[hash('#', k->id, strlen(k->id))];
    } else if (k->ncls > 0) {
        slot = &bk[hash('.', k->cls[0], strlen(k->cls[0]))];
    } else if (k->tag != NULL) {
        slot = &bk[hash('t', k->tag, strlen(k->tag))];
    } else {
        slot = r->pseudo ? &c->puniversal : &c->universal;
    }
    r->next = *slot;
    *slot   = r;
}

/* -- declarations ----------------------------------------------------------------------------------- */

static int prop_of(const char *s, size_t n)
{
    for (unsigned i = 0; i < sizeof(props) / sizeof(props[0]); i++) {
        if (strlen(props[i].name) == n && strncmp(props[i].name, s, n) == 0) {
            return props[i].id;
        }
    }
    return P_NONE;
}

static decl_t *parse_decls(css_t *c, const char *s, size_t n)
{
    decl_t     *head = NULL, **tail = &head;
    const char *p = s, *e = s + n;
    while (p < e) {
        while (p < e && (space(*p) || *p == ';')) {
            p++;
        }
        const char *name = p;
        while (p < e && *p != ':' && *p != ';') {
            p++;
        }
        if (p >= e || *p != ':') {
            continue;
        }
        const char *ne = p;
        while (ne > name && space(ne[-1])) {
            ne--;
        }
        p++;
        while (p < e && space(*p)) {
            p++;
        }
        const char *v     = p;
        int         depth = 0;
        while (p < e && (depth > 0 || *p != ';')) {
            if (*p == '(') {
                depth++;
            } else if (*p == ')') {
                depth--;
            } else if (*p == '"' || *p == '\'') {
                const char q = *p++;
                while (p < e && *p != q) {
                    p++;
                }
            }
            p += p < e;
        }
        const char *ve        = p;
        int         important = 0;
        while (ve > v && space(ve[-1])) {
            ve--;
        }
        if (ve - v >= 10 && strncmp(ve - 10, "!important", 10) == 0) {
            important = 1;
            ve -= 10;
            while (ve > v && space(ve[-1])) {
                ve--;
            }
        }
        const size_t nl = (size_t)(ne - name);
        int          id = nl > 2 && name[0] == '-' && name[1] == '-' ? P_CUSTOM : prop_of(name, nl);
        if (id == P_NONE) {
            continue;
        }
        decl_t *d = arena_alloc(c->a, sizeof(decl_t));
        if (d == NULL) {
            break;
        }
        d->prop      = (uint8_t)id;
        d->important = (uint8_t)important;
        d->name      = id == P_CUSTOM ? arena_strndup(c->a, name, nl) : NULL;
        d->value     = arena_strndup(c->a, v, (size_t)(ve - v));
        *tail        = d;
        tail         = &d->next;
    }
    return head;
}

/* -- @media ------------------------------------------------------------------------------------------ */

static int calc_value(const char **pp, const char *e, int em, int vw, int *px, int *pct);

/* Media Queries 4's ranges, spaces already out: width>=1012px,
 * 640px<width<=1011.98px, height>500px. Width is the window's; height is
 * taken as a laptop's, there being no one height to a scrolling page. */
static int media_range(css_t *c, const char *f)
{
    const char *p = f, *e = f + strlen(f);
    int         vals[3], ops[2], nv = 0, no = 0, feature = -1;
    while (p < e && nv < 3) {
        if (strncmp(p, "width", 5) == 0 || strncmp(p, "height", 6) == 0) {
            feature = nv;
            vals[nv++] = p[0] == 'w' ? c->vw : 700;
            p += p[0] == 'w' ? 5 : 6;
        } else {
            int px, pct;
            if (!calc_value(&p, e, 16, c->vw, &px, &pct)) {
                return 0;
            }
            vals[nv++] = px;
        }
        if (p >= e) {
            break;
        }
        /* <, <=, >, >=, = */
        int op = 0;
        if (*p == '<' || *p == '>') {
            op = *p == '<' ? 1 : 3;
            p++;
            if (p < e && *p == '=') {
                op++, p++;
            }
        } else if (*p == '=') {
            op = 5, p++;
        } else {
            return 0;
        }
        if (no == 2) {
            return 0;
        }
        ops[no++] = op;
    }
    if (feature < 0 || nv != no + 1) {
        return 0;
    }
    for (int i = 0; i < no; i++) {
        const int a = vals[i], b = vals[i + 1];
        const int holds = ops[i] == 1 ? a < b : ops[i] == 2 ? a <= b : ops[i] == 3 ? a > b : ops[i] == 4 ? a >= b : a == b;
        if (!holds) {
            return 0;
        }
    }
    return 1;
}

static int media_matches(css_t *c, const char *q, size_t n)
{
    /* A comma is "or"; within one, everything must hold. */
    const char *p = q, *e = q + n;
    while (p < e) {
        const char *end = p;
        int         paren = 0;
        while (end < e && (paren > 0 || *end != ',')) {
            paren += *end == '(' ? 1 : *end == ')' ? -1 : 0;
            end++;
        }
        int ok = 1, neg = 0;
        for (const char *t = p; t < end && ok;) {
            while (t < end && space(*t)) {
                t++;
            }
            if (t >= end) {
                break;
            }
            if (*t == '(') {
                /* Its matching ')': calc(1120px - 1px) has one of its own. */
                const char *close = t + 1;
                for (int depth = 1; close < end; close++) {
                    depth += *close == '(' ? 1 : *close == ')' ? -1 : 0;
                    if (depth == 0) {
                        break;
                    }
                }
                char f[64];
                size_t k = 0;
                for (const char *x = t + 1; x < close && k + 1 < sizeof(f); x++) {
                    if (!space(*x)) {
                        f[k++] = lower(*x);
                    }
                }
                f[k] = '\0';
                int         v  = 0, pc;
                const char *d  = strchr(f, ':');
                if (d != NULL) {
                    d++;
                    if (!calc_value(&d, f + k, 16, c->vw, &v, &pc)) {
                        v = 0;
                    }
                }
                if (strchr(f, '<') != NULL || strchr(f, '>') != NULL || (strchr(f, '=') != NULL && strchr(f, ':') == NULL)) {
                    ok = media_range(c, f);
                } else if (strncmp(f, "min-width:", 10) == 0) {
                    ok = c->vw >= v;
                } else if (strncmp(f, "max-width:", 10) == 0) {
                    ok = c->vw <= v;
                } else if (strncmp(f, "min-height:", 11) == 0) {
                    ok = 700 >= v;
                } else if (strncmp(f, "max-height:", 11) == 0) {
                    ok = 700 <= v;
                } else if (strncmp(f, "prefers-color-scheme:", 21) == 0) {
                    ok = strstr(f, "light") != NULL;
                } else if (strncmp(f, "orientation:", 12) == 0) {
                    ok = strstr(f, "landscape") != NULL;
                } else if (strncmp(f, "hover:", 6) == 0 || strncmp(f, "pointer:", 8) == 0) {
                    ok = strstr(f, "none") == NULL && strstr(f, "coarse") == NULL;
                } else {
                    ok = 0; /* prefers-reduced-motion, resolution, and what else: no */
                }
                t = close + (close < end);
                continue;
            }
            const char *w = t;
            while (t < end && !space(*t) && *t != '(') {
                t++;
            }
            const size_t wl = (size_t)(t - w);
            if (wl == 3 && strncmp(w, "not", 3) == 0) {
                neg = 1;
            } else if ((wl == 6 && strncmp(w, "screen", 6) == 0) || (wl == 3 && strncmp(w, "all", 3) == 0) ||
                       (wl == 3 && strncmp(w, "and", 3) == 0) || (wl == 4 && strncmp(w, "only", 4) == 0)) {
                /* fine */
            } else {
                ok = 0; /* print, speech */
            }
        }
        if (ok != neg) {
            return 1;
        }
        p = end + (end < e);
    }
    return 0;
}

/* -- sheets ---------------------------------------------------------------------------------------------- */

static void media_block(css_t *c, const char *q, size_t qn, const char *body, size_t bl, int depth);

static void sheet(css_t *c, const char *s, size_t n, int depth)
{
    const char *p = s, *e = s + n;
    while (p < e) {
        while (p < e && (space(*p) || *p == ';' || *p == '}')) {
            p++;
        }
        if (p + 1 < e && p[0] == '/' && p[1] == '*') {
            const char *q = p + 2;
            while (q + 1 < e && !(q[0] == '*' && q[1] == '/')) {
                q++;
            }
            p = q + 2 <= e ? q + 2 : e;
            continue;
        }
        if (p >= e) {
            break;
        }
        /* The prelude: up to the block, or a ';' for an at-rule without one. */
        const char *pre = p;
        while (p < e && *p != '{' && !(pre[0] == '@' && *p == ';')) {
            if (*p == '/' && p + 1 < e && p[1] == '*') {
                break;
            }
            p++;
        }
        if (p >= e || *p == ';' || *p != '{') {
            p += p < e && *p == ';';
            continue;
        }
        const char *pe = p;
        const char *body = ++p;
        int         depth_b = 1;
        while (p < e && depth_b > 0) {
            if (*p == '{') {
                depth_b++;
            } else if (*p == '}') {
                depth_b--;
            } else if (*p == '"' || *p == '\'') {
                const char q = *p++;
                while (p < e && *p != q) {
                    p++;
                }
            } else if (*p == '/' && p + 1 < e && p[1] == '*') {
                p += 2;
                while (p + 1 < e && !(p[0] == '*' && p[1] == '/')) {
                    p++;
                }
                p++;
            }
            p += p < e;
        }
        const char  *be = p - (depth_b == 0 ? 1 : 0);
        const size_t bl = (size_t)(be - body);
        if (pre[0] == '@') {
            if (strncmp(pre, "@media", 6) == 0 && depth < 4) {
                media_block(c, pre + 6, (size_t)(pe - pre - 6), body, bl, depth);
            } else if ((strncmp(pre, "@supports", 9) == 0 || strncmp(pre, "@layer", 6) == 0 ||
                        strncmp(pre, "@container", 10) == 0) && depth < 4) {
                sheet(c, body, bl, depth + 1);
            }
            continue; /* @font-face, @keyframes, @page: nothing here */
        }
        decl_t *decls = parse_decls(c, body, bl);
        if (decls == NULL) {
            continue;
        }
        /* The selector list, each its own rule. */
        for (const char *s0 = pre; s0 < pe;) {
            const char *s1    = s0;
            int         paren = 0;
            while (s1 < pe && (paren > 0 || *s1 != ',')) {
                paren += *s1 == '(' ? 1 : *s1 == ')' ? -1 : 0;
                s1++;
            }
            add_rule(c, s0, (size_t)(s1 - s0), decls);
            s0 = s1 + 1;
        }
    }
}

/* One @media block. A query that would hold at some width a window could
 * have is kept with its rules, for a resize to ask again; one that holds
 * at none (print, a pointer this has not) is passed over. */
static void media_block(css_t *c, const char *q, size_t qn, const char *body, size_t bl, int depth)
{
    static const int widths[] = { 320, 480, 640, 800, 1000, 1200, 1500, 1900, 2600 };
    const int        now      = media_matches(c, q, qn);
    int              ever     = now;
    const int        vw       = c->vw;
    for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]) && !ever; i++) {
        c->vw = widths[i];
        ever  = media_matches(c, q, qn);
    }
    c->vw = vw;
    if (!ever) {
        return;
    }
    if (c->mq == NULL) {
        c->mq = arena_alloc(c->a, sizeof(mq_t) * MQ_MAX);
    }
    if (c->mq == NULL || c->nmq >= MQ_MAX || qn > 0xFFFF) {
        if (now) {
            sheet(c, body, bl, depth + 1); /* no room to remember it: as it is now */
        }
        return;
    }
    mq_t *m   = &c->mq[c->nmq];
    m->q      = arena_strndup(c->a, q, qn);
    m->n      = (uint16_t)qn;
    m->parent = c->cur_mq;
    m->ok     = (uint8_t)(now && (m->parent < 0 || c->mq[m->parent].ok));
    if (m->q == NULL) {
        return;
    }
    const int16_t outer = c->cur_mq;
    c->cur_mq           = (int16_t)c->nmq++;
    sheet(c, body, bl, depth + 1);
    c->cur_mq = outer;
}

int css_set_viewport(css_t *c, int viewport_w)
{
    if (c == NULL || viewport_w == c->vw) {
        return 0;
    }
    c->vw       = viewport_w;
    int changed = 0;
    for (int i = 0; i < c->nmq; i++) {
        mq_t     *m  = &c->mq[i];
        const int ok = media_matches(c, m->q, m->n) && (m->parent < 0 || c->mq[m->parent].ok);
        changed |= ok != m->ok;
        m->ok = (uint8_t)ok;
    }
    return changed;
}

void css_add(css_t *c, const char *text, size_t len)
{
    if (c != NULL) {
        sheet(c, text, len, 0);
    }
}

/* -- matching ---------------------------------------------------------------------------------------------- */

static int has_class(const node_t *n, const char *cls)
{
    const char *v = node_attr(n, "class");
    if (v == NULL) {
        return 0;
    }
    const size_t cl = strlen(cls);
    for (const char *p = v; *p != '\0';) {
        while (*p != '\0' && space(*p)) {
            p++;
        }
        const char *w = p;
        while (*p != '\0' && !space(*p)) {
            p++;
        }
        if ((size_t)(p - w) == cl && strncmp(w, cls, cl) == 0) {
            return 1;
        }
    }
    return 0;
}

static const node_t *prev_element(const node_t *n)
{
    const node_t *prev = NULL;
    if (n->parent == NULL) {
        return NULL;
    }
    for (const node_t *s = n->parent->first; s != NULL && s != n; s = s->next) {
        if (s->type == NODE_ELEMENT) {
            prev = s;
        }
    }
    return prev;
}

static int attr_ok(const node_t *n, const char *name, const char *want, uint8_t op)
{
    const char *v = node_attr(n, name);
    if (v == NULL) {
        return 0;
    }
    if (op == 0 || want == NULL) {
        return 1;
    }
    const size_t vl = strlen(v), wl = strlen(want);
    switch (op) {
    case 1: return strcmp(v, want) == 0;
    case 2: {
        for (const char *p = v; *p != '\0';) {
            while (*p == ' ') {
                p++;
            }
            const char *w = p;
            while (*p != '\0' && *p != ' ') {
                p++;
            }
            if ((size_t)(p - w) == wl && strncmp(w, want, wl) == 0) {
                return 1;
            }
        }
        return 0;
    }
    case 3: return vl >= wl && strncmp(v, want, wl) == 0;
    case 4: return vl >= wl && strcmp(v + vl - wl, want) == 0;
    case 5: return strstr(v, want) != NULL;
    default: return 0;
    }
}

static int match_part(const part_t *pt, const node_t *n)
{
    if (n->type != NODE_ELEMENT) {
        return 0;
    }
    if (pt->tag != NULL && strcmp(pt->tag, n->name) != 0) {
        return 0;
    }
    if (pt->id != NULL) {
        const char *id = node_attr(n, "id");
        if (id == NULL || strcmp(id, pt->id) != 0) {
            return 0;
        }
    }
    for (int i = 0; i < pt->ncls; i++) {
        if (!has_class(n, pt->cls[i])) {
            return 0;
        }
    }
    for (int i = 0; i < pt->nattr; i++) {
        if (!attr_ok(n, pt->attr[i].name, pt->attr[i].value, pt->attr[i].op)) {
            return 0;
        }
    }
    if (pt->first && prev_element(n) != NULL) {
        return 0;
    }
    if (pt->first_type || pt->last_type || pt->only || pt->nth_kind || pt->empty) {
        if (pt->empty) {
            for (const node_t *ch = n->first; ch != NULL; ch = ch->next) {
                if (ch->type == NODE_ELEMENT || (ch->text != NULL && ch->text[0] != '\0')) {
                    return 0;
                }
            }
        }
        /* Where it stands among its siblings: all of them, and those of its type. */
        int before = 0, after = 0, before_t = 0, after_t = 0, seen = 0;
        for (const node_t *s = n->parent != NULL ? n->parent->first : n; s != NULL; s = s->next) {
            if (s == n) {
                seen = 1;
                continue;
            }
            if (s->type != NODE_ELEMENT || (s->name != NULL && s->name[0] == ':')) {
                continue;
            }
            const int same = strcmp(s->name, n->name) == 0;
            if (!seen) {
                before++, before_t += same;
            } else {
                after++, after_t += same;
            }
        }
        if ((pt->first_type && before_t > 0) || (pt->last_type && after_t > 0) || (pt->only && (before || after))) {
            return 0;
        }
        if (pt->nth_kind) {
            const int k = pt->nth_kind == 1 ? before + 1 : pt->nth_kind == 2 ? after + 1 : pt->nth_kind == 3 ? before_t + 1 : after_t + 1;
            const int a = pt->nth_a, b = pt->nth_b;
            if (a == 0 ? k != b : (k - b) % a != 0 || (k - b) / a < 0) {
                return 0;
            }
        }
    }
    if (pt->last) {
        for (const node_t *s = n->next; s != NULL; s = s->next) {
            if (s->type == NODE_ELEMENT) {
                return 0;
            }
        }
    }
    if (pt->link && !(n->tag == TAG_A && node_attr(n, "href") != NULL)) {
        return 0;
    }
    if (pt->root && n->parent != NULL) {
        return 0;
    }
    if (pt->not_kind != 0) {
        const char *v = pt->not_value;
        const int   hit = pt->not_kind == 1   ? strcmp(n->name, v) == 0
                          : pt->not_kind == 2 ? has_class(n, v)
                          : pt->not_kind == 3 ? (node_attr(n, "id") != NULL && strcmp(node_attr(n, "id"), v) == 0)
                                              : node_attr(n, v) != NULL;
        if (hit) {
            return 0;
        }
    }
    return 1;
}

static int matches(const part_t *p, int i, const node_t *n, int budget)
{
    if (!match_part(&p[i], n)) {
        return 0;
    }
    if (i == 0) {
        return 1;
    }
    if (budget <= 0) {
        return 0;
    }
    switch (p[i].comb) {
    case '>': return n->parent != NULL && matches(p, i - 1, n->parent, budget - 1);
    case '+': {
        const node_t *prev = prev_element(n);
        return prev != NULL && matches(p, i - 1, prev, budget - 1);
    }
    case '~':
        for (const node_t *s = n->parent != NULL ? n->parent->first : NULL; s != NULL && s != n; s = s->next) {
            if (s->type == NODE_ELEMENT && matches(p, i - 1, s, budget - 1)) {
                return 1;
            }
        }
        return 0;
    default:
        for (const node_t *a = n->parent; a != NULL; a = a->parent) {
            if (matches(p, i - 1, a, budget - 1)) {
                return 1;
            }
        }
        return 0;
    }
}

/* -- values ---------------------------------------------------------------------------------------------------- */

static const struct {
    const char *name;
    uint32_t    rgb;
} named[] = {
    { "black", 0x000000 }, { "white", 0xFFFFFF }, { "red", 0xFF0000 }, { "green", 0x008000 }, { "blue", 0x0000FF },
    { "yellow", 0xFFFF00 }, { "orange", 0xFFA500 }, { "purple", 0x800080 }, { "gray", 0x808080 },
    { "grey", 0x808080 }, { "silver", 0xC0C0C0 }, { "maroon", 0x800000 }, { "navy", 0x000080 },
    { "teal", 0x008080 }, { "olive", 0x808000 }, { "lime", 0x00FF00 }, { "aqua", 0x00FFFF }, { "cyan", 0x00FFFF },
    { "fuchsia", 0xFF00FF }, { "magenta", 0xFF00FF }, { "darkgray", 0xA9A9A9 }, { "darkgrey", 0xA9A9A9 },
    { "lightgray", 0xD3D3D3 }, { "lightgrey", 0xD3D3D3 }, { "dimgray", 0x696969 }, { "whitesmoke", 0xF5F5F5 },
    { "gainsboro", 0xDCDCDC }, { "darkblue", 0x00008B }, { "darkred", 0x8B0000 }, { "darkgreen", 0x006400 },
    { "royalblue", 0x4169E1 }, { "steelblue", 0x4682B4 }, { "skyblue", 0x87CEEB }, { "lightblue", 0xADD8E6 },
    { "brown", 0xA52A2A }, { "pink", 0xFFC0CB }, { "gold", 0xFFD700 }, { "beige", 0xF5F5DC }, { "ivory", 0xFFFFF0 },
    { "crimson", 0xDC143C }, { "tomato", 0xFF6347 }, { "coral", 0xFF7F50 }, { "salmon", 0xFA8072 },
    { "khaki", 0xF0E68C }, { "indigo", 0x4B0082 }, { "violet", 0xEE82EE }, { "tan", 0xD2B48C },
    { "lightyellow", 0xFFFFE0 }, { "linen", 0xFAF0E6 }, { "aliceblue", 0xF0F8FF }, { "ghostwhite", 0xF8F8FF },
    { "slategray", 0x708090 }, { "darkslategray", 0x2F4F4F }, { "midnightblue", 0x191970 },
    { "dodgerblue", 0x1E90FF }, { "seagreen", 0x2E8B57 }, { "forestgreen", 0x228B22 }, { "firebrick", 0xB22222 },
    { "chocolate", 0xD2691E }, { "goldenrod", 0xDAA520 }, { "orangered", 0xFF4500 }, { "lavender", 0xE6E6FA },
    { "honeydew", 0xF0FFF0 }, { "mintcream", 0xF5FFFA }, { "snow", 0xFFFAFA }, { "seashell", 0xFFF5EE },
    { "lightgreen", 0x90EE90 }, { "darkorange", 0xFF8C00 }, { "darkviolet", 0x9400D3 }, { "cornflowerblue", 0x6495ED },
};

static int num(const char **pp, const char *e, int *out, int *frac100)
{
    const char *p = *pp;
    int         neg = 0, v = 0, f = 0, fd = 0, any = 0;
    if (p < e && (*p == '-' || *p == '+')) {
        neg = *p++ == '-';
    }
    while (p < e && *p >= '0' && *p <= '9') {
        v = v * 10 + (*p++ - '0');
        any = 1;
        if (v > 100000) {
            v = 100000;
        }
    }
    if (p < e && *p == '.') {
        p++;
        while (p < e && *p >= '0' && *p <= '9') {
            if (fd < 2) {
                f = f * 10 + (*p - '0');
                fd++;
            }
            p++;
            any = 1;
        }
    }
    while (fd < 2) {
        f *= 10, fd++;
    }
    if (!any) {
        return 0;
    }
    *out     = neg ? -v : v;
    *frac100 = neg ? -f : f;
    *pp      = p;
    return 1;
}

static int hexv(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* A colour as 0xAARRGGBB (alpha 255 when it gives none); ok 0 if it is not one. */
uint32_t css_color(const char *s, int *ok)
{
    *ok = 0;
    while (space(*s)) {
        s++;
    }
    size_t n = strlen(s);
    while (n > 0 && space(s[n - 1])) {
        n--;
    }
    if (n == 0) {
        return 0;
    }
    if (s[0] == '#') {
        int d[8], k = 0;
        for (size_t i = 1; i < n && k < 8; i++) {
            if ((d[k] = hexv(s[i])) < 0) {
                return 0;
            }
            k++;
        }
        *ok = 1;
        if (k == 3 || k == 4) {
            const uint32_t a = k == 4 ? (uint32_t)d[3] * 17 : 255;
            return a << 24 | (uint32_t)d[0] * 17 << 16 | (uint32_t)d[1] * 17 << 8 | (uint32_t)d[2] * 17;
        }
        if (k == 6 || k == 8) {
            const uint32_t a = k == 8 ? (uint32_t)(d[6] * 16 + d[7]) : 255;
            return a << 24 | (uint32_t)(d[0] * 16 + d[1]) << 16 | (uint32_t)(d[2] * 16 + d[3]) << 8 | (uint32_t)(d[4] * 16 + d[5]);
        }
        *ok = 0;
        return 0;
    }
    if (n >= 3 && (strncmp(s, "rgb", 3) == 0 || strncmp(s, "hsl", 3) == 0)) {
        const int   hsl = s[0] == 'h';
        const char *p = strchr(s, '('), *e = s + n;
        if (p == NULL) {
            return 0;
        }
        p++;
        int v[4] = { 0, 0, 0, 255 }, k = 0;
        while (p < e && k < 4) {
            while (p < e && (space(*p) || *p == ',' || *p == '/')) {
                p++;
            }
            int iv, fv;
            if (!num(&p, e, &iv, &fv)) {
                break;
            }
            if (p < e && *p == '%') {
                p++;
                v[k] = k == 3 ? (iv * 255 + 50) / 100 : hsl ? iv : (iv * 255 + 50) / 100;
            } else if (k == 3) {
                v[k] = (iv * 100 + fv) * 255 / 100;
            } else {
                v[k] = iv;
                while (p < e && ((*p >= 'a' && *p <= 'z'))) {
                    p++; /* deg */
                }
            }
            k++;
        }
        if (k < 3) {
            return 0;
        }
        for (int i = 0; i < 4; i++) {
            v[i] = v[i] < 0 ? 0 : v[i];
        }
        if (hsl) { /* hue in degrees, saturation and lightness in percent */
            const int h = ((v[0] % 360) + 360) % 360, sat = v[1] > 100 ? 100 : v[1], l = v[2] > 100 ? 100 : v[2];
            const int c = (100 - (2 * l - 100 < 0 ? 100 - 2 * l : 2 * l - 100)) * sat; /* x10000 */
            const int hp = h % 120 - 60;
            const int x  = c * (60 - (hp < 0 ? -hp : hp)) / 60;
            int       r = 0, g = 0, b = 0;
            if (h < 60) r = c, g = x;
            else if (h < 120) r = x, g = c;
            else if (h < 180) g = c, b = x;
            else if (h < 240) g = x, b = c;
            else if (h < 300) r = x, b = c;
            else r = c, b = x;
            const int m = l * 100 - c / 2;
            v[0] = (r + m) * 255 / 10000, v[1] = (g + m) * 255 / 10000, v[2] = (b + m) * 255 / 10000;
        }
        for (int i = 0; i < 4; i++) {
            v[i] = v[i] > 255 ? 255 : v[i] < 0 ? 0 : v[i];
        }
        *ok = 1;
        return (uint32_t)v[3] << 24 | (uint32_t)v[0] << 16 | (uint32_t)v[1] << 8 | (uint32_t)v[2];
    }
    if (n > 11 && strncmp(s, "light-dark(", 11) == 0) {
        char        first[64];
        const char *p = s + 11;
        size_t      k = 0;
        int         paren = 0;
        while (*p != '\0' && (paren > 0 || *p != ',') && k + 1 < sizeof(first)) {
            paren += *p == '(' ? 1 : *p == ')' ? -1 : 0;
            first[k++] = *p++;
        }
        first[k] = '\0';
        return css_color(first, ok); /* this browser is light */
    }
    if (n == 11 && strncmp(s, "transparent", 11) == 0) {
        *ok = 1;
        return 0;
    }
    for (unsigned i = 0; i < sizeof(named) / sizeof(named[0]); i++) {
        const size_t l = strlen(named[i].name);
        if (l == n) {
            size_t j = 0;
            while (j < n && lower(s[j]) == named[i].name[j]) {
                j++;
            }
            if (j == n) {
                *ok = 1;
                return 0xFF000000u | named[i].rgb;
            }
        }
    }
    return 0;
}

/* -- calc(), min(), max(), clamp() ------------------------------------------------------------- */

/* A value as px and a percentage of something not yet known, both x100;
 * or a plain number, for * and /. */
typedef struct {
    int64_t px, pct;
    int     scalar;
} cv_t;

static int calc_sum(const char **pp, const char *e, int em, int vw, cv_t *out, int depth);

static void calc_space(const char **pp, const char *e)
{
    while (*pp < e && space(**pp)) {
        (*pp)++;
    }
}

static int calc_pure(const cv_t *v)
{
    return v->pct == 0 && !v->scalar;
}

/* min(), max() and clamp() of values with a percentage cannot be settled
 * here: the px one is taken where there is one - min(100%, 60rem) is
 * 60rem in a column narrower than that, which layout makes it anyway. */
static int calc_func(const char **pp, const char *e, int em, int vw, cv_t *out, int depth, int kind)
{
    cv_t args[8];
    int  n = 0;
    for (;;) {
        if (n == 8 || !calc_sum(pp, e, em, vw, &args[n], depth + 1)) {
            return 0;
        }
        n++;
        calc_space(pp, e);
        if (*pp < e && **pp == ',') {
            (*pp)++;
            continue;
        }
        break;
    }
    if (*pp >= e || **pp != ')') {
        return 0;
    }
    (*pp)++;
    if (kind == 2 && n == 3) { /* clamp(min, value, max) */
        cv_t v = args[1];
        if (calc_pure(&v)) {
            if (calc_pure(&args[0]) && v.px < args[0].px) {
                v = args[0];
            }
            if (calc_pure(&args[2]) && v.px > args[2].px) {
                v = args[2];
            }
        }
        *out = v;
        return 1;
    }
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (calc_pure(&args[i]) && (best < 0 || (kind == 0 ? args[i].px < args[best].px : args[i].px > args[best].px))) {
            best = i;
        }
    }
    if (kind == 1) {
        /* max(): a percentage wins over a smaller fixed size, as it would at most widths. */
        for (int i = 0; i < n; i++) {
            if (args[i].pct != 0) {
                best = i;
                break;
            }
        }
    }
    *out = args[best >= 0 ? best : 0];
    return 1;
}

static int calc_atom(const char **pp, const char *e, int em, int vw, cv_t *out, int depth)
{
    calc_space(pp, e);
    memset(out, 0, sizeof(*out));
    if (*pp >= e || depth > 12) {
        return 0;
    }
    const char *p = *pp;
    if (*p == '(' || (e - p > 5 && strncmp(p, "calc(", 5) == 0)) {
        *pp = p + (*p == '(' ? 1 : 5);
        if (!calc_sum(pp, e, em, vw, out, depth + 1)) {
            return 0;
        }
        calc_space(pp, e);
        if (*pp < e && **pp == ')') {
            (*pp)++;
        }
        return 1;
    }
    if (e - p > 4 && (strncmp(p, "min(", 4) == 0 || strncmp(p, "max(", 4) == 0)) {
        *pp = p + 4;
        return calc_func(pp, e, em, vw, out, depth, p[1] == 'i' ? 0 : 1);
    }
    if (e - p > 6 && strncmp(p, "clamp(", 6) == 0) {
        *pp = p + 6;
        return calc_func(pp, e, em, vw, out, depth, 2);
    }
    int iv, fv;
    if (!num(pp, e, &iv, &fv)) {
        return 0;
    }
    const int64_t x100 = (int64_t)iv * 100 + fv;
    const char   *u    = *pp;
    while (*pp < e && ((**pp >= 'a' && **pp <= 'z') || **pp == '%')) {
        (*pp)++;
    }
    const size_t ul = (size_t)(*pp - u);
    if (ul == 0) {
        out->scalar = 1, out->px = x100;
    } else if (ul == 1 && u[0] == '%') {
        out->pct = x100;
    } else if (ul == 2 && strncmp(u, "px", 2) == 0) {
        out->px = x100;
    } else if (ul == 2 && strncmp(u, "em", 2) == 0) {
        out->px = x100 * em;
    } else if (ul == 3 && strncmp(u, "rem", 3) == 0) {
        out->px = x100 * 16;
    } else if (ul == 2 && strncmp(u, "vw", 2) == 0) {
        out->px = x100 * vw / 100;
    } else if ((ul == 2 && strncmp(u, "vh", 2) == 0) || (ul == 3 && (strncmp(u, "dvh", 3) == 0 || strncmp(u, "svh", 3) == 0))) {
        out->px = x100 * 7; /* a window's height, roughly: there is no one height here */
    } else if (ul == 2 && strncmp(u, "pt", 2) == 0) {
        out->px = x100 * 4 / 3;
    } else if (ul == 2 && (strncmp(u, "ch", 2) == 0 || strncmp(u, "ex", 2) == 0)) {
        out->px = x100 * em / 2;
    } else {
        return 0;
    }
    return 1;
}

static int calc_prod(const char **pp, const char *e, int em, int vw, cv_t *out, int depth)
{
    if (!calc_atom(pp, e, em, vw, out, depth)) {
        return 0;
    }
    for (;;) {
        calc_space(pp, e);
        if (*pp >= e || (**pp != '*' && **pp != '/')) {
            return 1;
        }
        const char op = *(*pp)++;
        cv_t       r;
        if (!calc_atom(pp, e, em, vw, &r, depth)) {
            return 0;
        }
        if (op == '*') {
            const cv_t *num_side = r.scalar ? &r : out->scalar ? out : NULL;
            if (num_side == NULL) {
                return 0;
            }
            const cv_t v = num_side == &r ? *out : r;
            out->px      = v.px * num_side->px / 100;
            out->pct     = v.pct * num_side->px / 100;
            out->scalar  = v.scalar;
        } else {
            if (!r.scalar || r.px == 0) {
                return 0;
            }
            out->px  = out->px * 100 / r.px;
            out->pct = out->pct * 100 / r.px;
        }
    }
}

static int calc_sum(const char **pp, const char *e, int em, int vw, cv_t *out, int depth)
{
    if (!calc_prod(pp, e, em, vw, out, depth)) {
        return 0;
    }
    for (;;) {
        calc_space(pp, e);
        if (*pp >= e || (**pp != '+' && **pp != '-')) {
            return 1;
        }
        const char op = *(*pp)++;
        cv_t       r;
        if (!calc_prod(pp, e, em, vw, &r, depth)) {
            return 0;
        }
        out->px += op == '+' ? r.px : -r.px;
        out->pct += op == '+' ? r.pct : -r.pct;
        out->scalar = out->scalar && r.scalar;
    }
}

/* A calc()-like value at *pp: 1 and its px and percent (whole numbers) if it is one. */
static int calc_value(const char **pp, const char *e, int em, int vw, int *px, int *pct)
{
    cv_t v;
    if (!calc_atom(pp, e, em, vw, &v, 0)) {
        return 0;
    }
    *px  = (int)(v.px / 100);
    *pct = (int)(v.pct / 100);
    return 1;
}

static int is_calc(const char *v)
{
    return strncmp(v, "calc(", 5) == 0 || strncmp(v, "min(", 4) == 0 || strncmp(v, "max(", 4) == 0 ||
           strncmp(v, "clamp(", 6) == 0;
}

/* A length in px: em of em_base, rem of 16, % of pct_base (or -1: not a
 * percentage, flagged in *pct). ok 0 if it is none. */
static int length(const char **pp, const char *e, int em_base, int pct_base, int vw, int *pct, int *ok)
{
    int iv, fv;
    *ok = 0;
    if (pct != NULL) {
        *pct = -1;
    }
    while (*pp < e && space(**pp)) {
        (*pp)++;
    }
    if (e - *pp >= 4 && strncmp(*pp, "auto", 4) == 0) {
        *pp += 4;
        *ok = 2;
        return LEN_AUTO;
    }
    if (is_calc(*pp)) {
        int px, pc;
        if (!calc_value(pp, e, em_base, vw, &px, &pc)) {
            return 0;
        }
        *ok = 1;
        if (pc != 0 && pct_base >= 0) {
            return px + pc * pct_base / 100;
        }
        if (pc != 0 && px == 0 && pct != NULL) {
            *pct = pc;
            return 0;
        }
        return px;
    }
    if (!num(pp, e, &iv, &fv)) {
        return 0;
    }
    const int   x100 = iv * 100 + fv;
    const char *u    = *pp;
    while (*pp < e && ((**pp >= 'a' && **pp <= 'z') || **pp == '%')) {
        (*pp)++;
    }
    const size_t ul = (size_t)(*pp - u);
    *ok             = 1;
    if (ul == 0 || (ul == 2 && strncmp(u, "px", 2) == 0)) {
        return x100 / 100;
    }
    if (ul == 2 && strncmp(u, "em", 2) == 0) {
        return x100 * em_base / 100;
    }
    if (ul == 3 && strncmp(u, "rem", 3) == 0) {
        return x100 * 16 / 100;
    }
    if (ul == 2 && strncmp(u, "pt", 2) == 0) {
        return x100 * 4 / 300;
    }
    if (ul == 2 && strncmp(u, "ex", 2) == 0) {
        return x100 * em_base / 200;
    }
    if (ul == 2 && strncmp(u, "ch", 2) == 0) {
        return x100 * em_base / 200;
    }
    if (ul == 2 && strncmp(u, "vw", 2) == 0) {
        return x100 * vw / 10000;
    }
    if (ul == 2 && strncmp(u, "vh", 2) == 0) {
        return x100 * 800 / 10000;
    }
    if (ul == 1 && u[0] == '%') {
        if (pct != NULL) {
            *pct = x100 / 100;
        }
        return pct_base >= 0 ? x100 * pct_base / 10000 : 0;
    }
    *ok = 0;
    return 0;
}

/* -- the cascade --------------------------------------------------------------------------------------------------- */

typedef struct {
    int pos_abs, hidden_off;
    int w1, h1; /* 1px boxes: visually hidden */
} extra_t;

static const char *substitute(css_t *c, const char *v, const var_t *vars, int depth);

static int16_t clamp16(int v)
{
    if (v == LEN_AUTO) {
        return LEN_AUTO; /* "auto" is a value of its own, not a very negative length */
    }
    return (int16_t)(v > 30000 ? 30000 : v < -30000 ? -30000 : v);
}

static void set_box(int16_t *box, const char *v, int em, int vw, int allow_auto)
{
    int         vals[4], n = 0, ok, pct;
    const char *p = v, *e = v + strlen(v);
    while (n < 4) {
        const int x = length(&p, e, em, -1, vw, &pct, &ok);
        if (!ok) {
            break;
        }
        vals[n++] = ok == 2 ? (allow_auto ? LEN_AUTO : 0) : (pct >= 0 ? 0 : x);
    }
    if (n == 0) {
        return;
    }
    const int t = vals[0], r = n > 1 ? vals[1] : t, b = n > 2 ? vals[2] : t, l = n > 3 ? vals[3] : r;
    box[0] = clamp16(t), box[1] = clamp16(r), box[2] = clamp16(b), box[3] = clamp16(l);
}

static void set_border(style_t *s, int side, const char *v, int em)
{
    const char *p = v, *e = v + strlen(v);
    int         width = -1, got_color = 0, none = 0;
    uint32_t    color = 0;
    while (p < e) {
        while (p < e && space(*p)) {
            p++;
        }
        const char *w = p;
        int         paren = 0;
        while (p < e && (paren > 0 || !space(*p))) {
            paren += *p == '(' ? 1 : *p == ')' ? -1 : 0;
            p++;
        }
        char tok[64];
        const size_t tl = (size_t)(p - w) < sizeof(tok) - 1 ? (size_t)(p - w) : sizeof(tok) - 1;
        memcpy(tok, w, tl);
        tok[tl] = '\0';
        if (tl == 0) {
            continue;
        }
        int ok;
        const char *q = tok;
        const int   l = length(&q, tok + tl, em, -1, 0, NULL, &ok);
        if (ok == 1 && *q == '\0') {
            width = l;
        } else if (strcmp(tok, "thin") == 0) {
            width = 1;
        } else if (strcmp(tok, "medium") == 0) {
            width = 3;
        } else if (strcmp(tok, "thick") == 0) {
            width = 5;
        } else if (strcmp(tok, "none") == 0 || strcmp(tok, "hidden") == 0) {
            none = 1;
        } else {
            const uint32_t col = css_color(tok, &ok);
            if (ok) {
                color = col, got_color = 1;
            }
        }
    }
    for (int i = 0; i < 4; i++) {
        if (side >= 0 && side != i) {
            continue;
        }
        if (none) {
            s->border[i] = 0;
            continue;
        }
        s->border[i]       = (int16_t)(width >= 0 ? width : 3);
        s->border_color[i] = got_color ? color : 0xFF000000u | s->color;
    }
}

static int has_word(const char *v, const char *w)
{
    return strstr(v, w) != NULL;
}

static void font_size_of(style_t *s, const style_t *parent, const char *v, int vw)
{
    static const struct {
        const char *k;
        int         px;
    } kw[] = { { "xx-small", 9 }, { "x-small", 10 }, { "small", 13 }, { "medium", 16 }, { "large", 18 },
               { "x-large", 24 }, { "xx-large", 32 }, { "xxx-large", 48 } };
    for (unsigned i = 0; i < sizeof(kw) / sizeof(kw[0]); i++) {
        if (strcmp(v, kw[i].k) == 0) {
            s->font_size = (int16_t)kw[i].px;
            return;
        }
    }
    if (strcmp(v, "smaller") == 0) {
        s->font_size = (int16_t)(parent->font_size * 5 / 6);
        return;
    }
    if (strcmp(v, "larger") == 0) {
        s->font_size = (int16_t)(parent->font_size * 6 / 5);
        return;
    }
    int         ok, pct;
    const char *p  = v;
    const int   px = length(&p, v + strlen(v), parent->font_size, parent->font_size, vw, &pct, &ok);
    if (ok == 1 && px > 0) {
        s->font_size = (int16_t)(px < 6 ? 6 : px > 120 ? 120 : px);
    }
}

/* -- grids ---------------------------------------------------------------------------------- */

static grid_def_t *grid_of(css_t *c, style_t *s)
{
    if (s->grid == NULL) {
        s->grid = arena_alloc(c->a, sizeof(grid_def_t));
    }
    return s->grid;
}

/* One track: 200px, 1fr, 25%, auto, minmax(0, 1fr), fit-content(..). */
static void track(css_t *c, const char *t, size_t n, int em, uint8_t *kind, int16_t *val)
{
    char buf[96];
    n = n < sizeof(buf) - 1 ? n : sizeof(buf) - 1;
    memcpy(buf, t, n);
    buf[n] = '\0';
    if (strncmp(buf, "minmax(", 7) == 0) {
        /* The larger end decides: an fr or auto there makes the track flexible. */
        const char *comma = strchr(buf, ',');
        if (comma != NULL) {
            const char *b = comma + 1;
            while (*b == ' ') {
                b++;
            }
            const size_t bl = strlen(b) > 0 && b[strlen(b) - 1] == ')' ? strlen(b) - 1 : strlen(b);
            track(c, b, bl, em, kind, val);
            if (*kind == GT_AUTO) {
                track(c, buf + 7, (size_t)(comma - buf - 7), em, kind, val);
                if (*kind != GT_PX) {
                    *kind = GT_AUTO;
                }
            }
            return;
        }
    }
    const char *p = buf, *e = buf + strlen(buf);
    int         iv, fv;
    if (strstr(buf, "fr") != NULL && num(&p, e, &iv, &fv)) {
        *kind = GT_FR;
        *val  = (int16_t)(iv * 100 + fv);
        return;
    }
    int       pct, ok;
    const int l = length(&p, e, em, -1, c->vw, &pct, &ok);
    if (ok == 1 && pct >= 0) {
        *kind = GT_PCT, *val = (int16_t)pct;
    } else if (ok == 1) {
        *kind = GT_PX, *val = clamp16(l);
    } else {
        *kind = GT_AUTO, *val = 0;
    }
}

/* grid-template-columns: its tracks, repeat() unrolled. */
static void grid_columns(css_t *c, style_t *s, const char *v, int em)
{
    grid_def_t *g = grid_of(c, s);
    if (g == NULL) {
        return;
    }
    g->ncols     = 0;
    g->auto_fill = 0;
    for (const char *p = v; *p != '\0' && g->ncols < GRID_TRACKS;) {
        while (*p == ' ') {
            p++;
        }
        if (*p == '[') { /* line names */
            while (*p != '\0' && *p != ']') {
                p++;
            }
            p += *p == ']';
            continue;
        }
        const char *w     = p;
        int         depth = 0;
        while (*p != '\0' && (depth > 0 || *p != ' ')) {
            depth += *p == '(' ? 1 : *p == ')' ? -1 : 0;
            p++;
        }
        const size_t wl = (size_t)(p - w);
        if (wl == 0) {
            break;
        }
        if (strncmp(w, "repeat(", 7) == 0) {
            const char *q = w + 7;
            while (*q == ' ') {
                q++;
            }
            int count = 0;
            if (strncmp(q, "auto-fill", 9) == 0 || strncmp(q, "auto-fit", 8) == 0) {
                count = -1;
            } else {
                while (*q >= '0' && *q <= '9') {
                    count = count * 10 + (*q++ - '0');
                }
            }
            const char *comma = strchr(q, ',');
            if (comma == NULL) {
                continue;
            }
            const char *t = comma + 1;
            while (*t == ' ') {
                t++;
            }
            const size_t tl = (size_t)(w + wl - 1 - t); /* up to repeat's ')' */
            uint8_t      k;
            int16_t      vv;
            track(c, t, tl, em, &k, &vv);
            if (count < 0) {
                /* As many as fit, each at least its minmax's minimum. */
                int16_t mn = 0;
                if (strncmp(t, "minmax(", 7) == 0) {
                    uint8_t k2;
                    track(c, t + 7, (size_t)(strchr(t, ',') - t - 7), em, &k2, &mn);
                    mn = k2 == GT_PX ? mn : 0;
                } else if (k == GT_PX) {
                    mn = vv;
                }
                g->auto_fill = 1;
                g->fill_min  = mn > 0 ? mn : 160;
                g->kind[0]   = k == GT_PX && strncmp(t, "minmax(", 7) != 0 ? GT_PX : GT_FR;
                g->val[0]    = g->kind[0] == GT_PX ? vv : 100;
                g->ncols     = 1;
                break;
            }
            for (int i = 0; i < count && g->ncols < GRID_TRACKS; i++) {
                g->kind[g->ncols] = k;
                g->val[g->ncols]  = vv;
                g->ncols++;
            }
            continue;
        }
        track(c, w, wl, em, &g->kind[g->ncols], &g->val[g->ncols]);
        g->ncols++;
    }
    s->grid_cols = (uint8_t)(g->ncols < 1 ? 1 : g->ncols > 12 ? 12 : g->ncols);
}

/* grid-template-areas: "a a" "b c", each row a string of names. */
static void grid_areas(css_t *c, style_t *s, const char *v)
{
    grid_def_t *g = grid_of(c, s);
    if (g == NULL) {
        return;
    }
    g->arows = g->acols = 0;
    for (const char *p = v; *p != '\0' && g->arows < 12;) {
        while (*p != '\0' && *p != '"' && *p != '\'') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char q = *p++;
        int        col = 0;
        while (*p != '\0' && *p != q) {
            while (*p == ' ') {
                p++;
            }
            const char *w = p;
            while (*p != '\0' && *p != q && *p != ' ') {
                p++;
            }
            if (p > w && col < GRID_TRACKS) {
                g->area[g->arows][col++] = w[0] == '.' ? NULL : arena_strndup(c->a, w, (size_t)(p - w));
            }
        }
        p += *p == q;
        g->acols = (uint8_t)(col > g->acols ? col : g->acols);
        g->arows++;
    }
}

/* inherit, initial, unset and revert. An inherited property takes its
 * parent's for all but initial; the others are reset, or for inherit the
 * parent's. revert keeps the browser's own, already in place. all: does
 * the boxes' part of it, what pages mean when they reset a button. */
static void keyword(style_t *s, const style_t *parent, int prop, const char *v)
{
    const int inherit = strcmp(v, "inherit") == 0, initial = strcmp(v, "initial") == 0, revert = strcmp(v, "revert") == 0;
    if (revert) {
        return;
    }
    switch (prop) {
    case P_COLOR: s->color = initial ? 0x1D2027 : parent->color; break;
    case P_FONT:
    case P_FONT_SIZE:
        s->font_size = initial ? 16 : parent->font_size;
        if (prop == P_FONT) {
            s->bold = initial ? 0 : parent->bold, s->italic = initial ? 0 : parent->italic, s->mono = initial ? 0 : parent->mono;
            s->line_height = initial ? 0 : parent->line_height;
        }
        break;
    case P_FONT_WEIGHT: s->bold = initial ? 0 : parent->bold; break;
    case P_FONT_STYLE: s->italic = initial ? 0 : parent->italic; break;
    case P_FONT_FAMILY: s->mono = initial ? 0 : parent->mono; break;
    case P_TEXT_ALIGN: s->align = initial ? AL_LEFT : parent->align; break;
    case P_LINE_HEIGHT: s->line_height = initial ? 0 : parent->line_height; break;
    case P_WHITE_SPACE: s->white_space = initial ? WS_NORMAL : parent->white_space; break;
    case P_TEXT_TRANSFORM: s->transform = initial ? 0 : parent->transform; break;
    case P_VISIBILITY: s->hidden = initial ? 0 : parent->hidden; break;
    case P_BACKGROUND:
    case P_BACKGROUND_COLOR:
        s->bg  = inherit ? parent->bg : 0;
        s->bg2 = inherit ? parent->bg2 : 0;
        break;
    case P_PADDING:
    case P_MARGIN:
    case P_BORDER:
        for (int i = 0; i < 4; i++) {
            int16_t *box = prop == P_PADDING ? s->padding : prop == P_MARGIN ? s->margin : s->border;
            box[i]       = inherit ? (prop == P_PADDING ? parent->padding[i] : prop == P_MARGIN ? parent->margin[i] : parent->border[i]) : 0;
        }
        break;
    case P_ALL:
        s->bg = s->bg2 = 0;
        s->radius      = 0;
        for (int i = 0; i < 4; i++) {
            s->padding[i] = s->margin[i] = s->border[i] = 0;
        }
        s->font_size = parent->font_size, s->bold = parent->bold, s->color = parent->color, s->align = parent->align;
        if (initial) {
            s->display = D_INLINE;
        }
        break;
    default: break;
    }
}

/* linear-gradient(...): its first and last colours, top to bottom; a
 * gradient across, or a radial one, as their mean. 1 if it is one. */
static int gradient(const char *v, uint32_t *top, uint32_t *bottom)
{
    const int radial = strstr(v, "radial-gradient(") != NULL || strstr(v, "conic-gradient(") != NULL;
    const char *g    = strstr(v, "linear-gradient(");
    g                = g != NULL ? g : strstr(v, "radial-gradient(");
    g                = g != NULL ? g : strstr(v, "conic-gradient(");
    if (g == NULL) {
        return 0;
    }
    g = strchr(g, '(') + 1;
    uint32_t cols[8];
    int      n = 0, across = 0, up = 0, depth = 0;
    for (const char *a = g; *a != '\0' && depth >= 0 && n < 8;) {
        while (*a == ' ') {
            a++;
        }
        const char *ae = a;
        while (*ae != '\0' && !(depth == 0 && (*ae == ',' || *ae == ')'))) {
            depth += *ae == '(' ? 1 : *ae == ')' ? -1 : 0;
            ae++;
        }
        char   arg[96];
        size_t k = (size_t)(ae - a) < sizeof(arg) - 1 ? (size_t)(ae - a) : sizeof(arg) - 1;
        memcpy(arg, a, k);
        arg[k] = '\0';
        if (strncmp(arg, "to ", 3) == 0 || strstr(arg, "deg") != NULL || strstr(arg, "turn") != NULL) {
            across = strstr(arg, "right") != NULL || strstr(arg, "left") != NULL || strncmp(arg, "90deg", 5) == 0 ||
                     strncmp(arg, "270deg", 6) == 0;
            up = strstr(arg, "top") != NULL || strncmp(arg, "0deg", 4) == 0 || strncmp(arg, "360deg", 6) == 0;
        } else {
            /* A colour stop: the colour, and perhaps where. */
            char  *sp = arg;
            int    paren = 0;
            while (*sp != '\0' && (paren > 0 || *sp != ' ')) {
                paren += *sp == '(' ? 1 : *sp == ')' ? -1 : 0;
                sp++;
            }
            *sp = '\0';
            int            ok;
            const uint32_t col = css_color(arg, &ok);
            if (ok) {
                cols[n++] = col;
            }
        }
        if (*ae != ',') {
            break;
        }
        a = ae + 1;
    }
    if (n == 0) {
        return 0;
    }
    uint32_t a = cols[0], b = cols[n - 1];
    if (up) {
        const uint32_t t = a;
        a                = b, b = t;
    }
    if (across || radial) {
        const uint32_t m = ((a >> 1) & 0x7F7F7F7Fu) + ((b >> 1) & 0x7F7F7F7Fu);
        a = b = m;
    }
    *top    = a;
    *bottom = b;
    return 1;
}

static void apply(css_t *c, style_t *s, const style_t *parent, int prop, const char *v, extra_t *x)
{
    int         ok, pct;
    const char *e  = v + strlen(v);
    const int   em = s->font_size;
    if (strcmp(v, "inherit") == 0 || strcmp(v, "initial") == 0 || strcmp(v, "unset") == 0 || strcmp(v, "revert") == 0) {
        keyword(s, parent, prop, v);
        return;
    }
    switch (prop) {
    case P_DISPLAY:
        if (strncmp(v, "none", 4) == 0) {
            s->display = D_NONE;
        } else if (strncmp(v, "inline-block", 12) == 0 || strncmp(v, "inline-flex", 11) == 0 ||
                   strncmp(v, "inline-grid", 11) == 0 || strncmp(v, "inline-table", 12) == 0) {
            s->display     = D_INLINE_BLOCK;
            s->flex_inside = strncmp(v, "inline-flex", 11) == 0 ? 1 : strncmp(v, "inline-grid", 11) == 0 ? 2 : 0;
        } else if (strncmp(v, "inline", 6) == 0 || strncmp(v, "contents", 8) == 0) {
            s->display = D_INLINE;
        } else if (strncmp(v, "list-item", 9) == 0) {
            s->display = D_LIST_ITEM;
        } else if (strncmp(v, "table-row-group", 15) == 0 || strncmp(v, "table-header-group", 18) == 0 ||
                   strncmp(v, "table-footer-group", 18) == 0) {
            s->display = D_ROW_GROUP;
        } else if (strncmp(v, "table-row", 9) == 0) {
            s->display = D_ROW;
        } else if (strncmp(v, "table-cell", 10) == 0) {
            s->display = D_CELL;
        } else if (strncmp(v, "table-caption", 13) == 0) {
            s->display = D_CAPTION;
        } else if (strncmp(v, "table", 5) == 0) {
            s->display = D_TABLE;
        } else if (strncmp(v, "flex", 4) == 0) {
            s->display = D_FLEX;
        } else if (strncmp(v, "grid", 4) == 0) {
            s->display = D_GRID;
        } else {
            s->display = D_BLOCK; /* block, flow-root */
        }
        break;
    case P_FLEX_DIRECTION:
    case P_FLEX_WRAP:
    case P_FLEX_FLOW:
        if (prop != P_FLEX_WRAP) {
            s->flex_dir     = strstr(v, "column") != NULL ? FX_COLUMN : strstr(v, "row") != NULL ? FX_ROW : s->flex_dir;
            s->flex_reverse = strstr(v, "-reverse") != NULL && strstr(v, "wrap-reverse") == NULL;
        }
        if (prop != P_FLEX_DIRECTION) {
            s->flex_wrap = strstr(v, "nowrap") != NULL ? 0 : strstr(v, "wrap") != NULL ? 1 : s->flex_wrap;
        }
        break;
    case P_JUSTIFY_CONTENT:
        s->justify = strstr(v, "between") != NULL ? J_BETWEEN : strstr(v, "around") != NULL ? J_AROUND
                     : strstr(v, "evenly") != NULL ? J_EVENLY : strstr(v, "center") != NULL ? J_CENTER
                     : strstr(v, "end") != NULL || strstr(v, "right") != NULL ? J_END : J_START;
        break;
    case P_ALIGN_ITEMS:
        s->align_items = strstr(v, "center") != NULL ? AI_CENTER : strstr(v, "end") != NULL ? AI_END
                         : strstr(v, "start") != NULL || strstr(v, "baseline") != NULL ? AI_START : AI_STRETCH;
        break;
    case P_GAP:
    case P_ROW_GAP:
    case P_COLUMN_GAP: {
        const char *p  = v;
        const int   g1 = length(&p, e, em, -1, c->vw, &pct, &ok);
        if (ok != 1) {
            break;
        }
        int g2 = g1, ok2 = 0;
        if (prop == P_GAP) {
            const int t = length(&p, e, em, -1, c->vw, &pct, &ok2);
            g2          = ok2 == 1 ? t : g1;
        }
        if (prop != P_COLUMN_GAP) {
            s->gap_row = clamp16(g1 < 0 ? 0 : g1 > 200 ? 200 : g1);
        }
        if (prop != P_ROW_GAP) {
            const int g = prop == P_COLUMN_GAP ? g1 : g2;
            s->gap_col  = clamp16(g < 0 ? 0 : g > 200 ? 200 : g);
        }
        break;
    }
    case P_FLEX: {
        if (strcmp(v, "none") == 0) {
            s->grow = 0, s->shrink = 0, s->basis = LEN_AUTO, s->basis_pct = -1;
            break;
        }
        if (strcmp(v, "auto") == 0) {
            s->grow = 1, s->shrink = 1, s->basis = LEN_AUTO, s->basis_pct = -1;
            break;
        }
        /* grow [shrink] [basis]: a lone number makes the basis 0. */
        const char *p = v;
        int         iv, fv;
        while (*p == ' ') {
            p++;
        }
        if (num(&p, e, &iv, &fv) && (*p == ' ' || *p == '\0')) {
            s->grow   = (uint8_t)(iv > 20 ? 20 : iv < 0 ? 0 : iv == 0 && fv > 0 ? 1 : iv);
            s->basis  = 0;
            s->basis_pct = -1;
            while (*p == ' ') {
                p++;
            }
            const char *q = p;
            if (num(&q, e, &iv, &fv) && (*q == ' ' || *q == '\0')) {
                s->shrink = (uint8_t)(iv > 20 ? 20 : iv < 0 ? 0 : iv);
                p         = q;
            }
            const int b = length(&p, e, em, -1, c->vw, &pct, &ok);
            if (ok == 1) {
                s->basis = pct >= 0 ? LEN_AUTO : clamp16(b), s->basis_pct = (int16_t)pct;
            } else if (ok == 2) {
                s->basis = LEN_AUTO;
            }
        }
        break;
    }
    case P_FLEX_GROW:
    case P_FLEX_SHRINK: {
        const char *p = v;
        int         iv, fv;
        if (num(&p, e, &iv, &fv)) {
            const uint8_t n = (uint8_t)(iv > 20 ? 20 : iv < 0 ? 0 : iv == 0 && fv > 0 ? 1 : iv);
            if (prop == P_FLEX_GROW) {
                s->grow = n;
            } else {
                s->shrink = n;
            }
        }
        break;
    }
    case P_FLEX_BASIS: {
        const char *p = v;
        const int   b = length(&p, e, em, -1, c->vw, &pct, &ok);
        if (ok == 1) {
            s->basis = pct >= 0 ? LEN_AUTO : clamp16(b), s->basis_pct = (int16_t)pct;
        } else {
            s->basis = LEN_AUTO, s->basis_pct = -1;
        }
        break;
    }
    case P_GRID_TEMPLATE_AREAS: grid_areas(c, s, v); break;
    case P_GRID_TEMPLATE: {
        /* rows / columns, with the areas' strings among the rows. */
        const char *slash = NULL;
        int         depth = 0;
        for (const char *q = v; *q != '\0'; q++) {
            depth += *q == '(' ? 1 : *q == ')' ? -1 : 0;
            if (*q == '/' && depth == 0) {
                slash = q;
            }
        }
        if (strchr(v, '"') != NULL || strchr(v, '\'') != NULL) {
            grid_areas(c, s, v);
        }
        if (slash != NULL) {
            grid_columns(c, s, slash + 1, em);
        }
        break;
    }
    case P_GRID_AREA: s->grid_area = v; break;
    case P_GRID_COLUMN: s->grid_column = v; break;
    case P_GRID_ROW: s->grid_row = v; break;
    case P_GRID_TEMPLATE_COLUMNS: {
        if (strcmp(v, "none") != 0) {
            grid_columns(c, s, v, em);
            break;
        }
        /* How many columns: repeat(n, ...) says; auto-fill with a minimum is
         * as many as fit the viewport; otherwise one a track named. */
        int         n = 0;
        const char *r = strstr(v, "repeat(");
        if (r != NULL) {
            const char *p = r + 7;
            int         iv, fv;
            if (num(&p, e, &iv, &fv)) {
                n = iv;
            } else {
                const char *mm = strstr(r, "minmax(");
                if (mm != NULL) {
                    const char *q   = mm + 7;
                    const int   min = length(&q, e, em, -1, c->vw, &pct, &ok);
                    n               = ok == 1 && min > 0 ? c->vw / (min + 16) : 3;
                } else {
                    n = 3;
                }
            }
        } else {
            int depth = 0, in_word = 0;
            for (const char *p = v; *p != '\0'; p++) {
                depth += *p == '(' || *p == '[';
                depth -= *p == ')' || *p == ']';
                const int sp = *p == ' ';
                if (!sp && !in_word && depth <= 1 && *p != '[' && *p != ']' && depth == (*p == '(')) {
                    n++;
                }
                in_word = !sp;
            }
        }
        s->grid_cols = (uint8_t)(n < 1 ? 1 : n > 12 ? 12 : n);
        break;
    }
    case P_COLOR: {
        const uint32_t col = css_color(v, &ok);
        if (ok && (col >> 24) > 40) {
            s->color = col & 0xFFFFFF;
        }
        break;
    }
    case P_BACKGROUND_IMAGE:
    case P_BACKGROUND:
    case P_BACKGROUND_COLOR: {
        if (strcmp(v, "none") == 0) {
            if (prop != P_BACKGROUND_IMAGE) {
                s->bg = 0;
            }
            s->bg2 = 0;
            break;
        }
        uint32_t gt, gb;
        if (prop != P_BACKGROUND_COLOR && gradient(v, &gt, &gb)) {
            s->bg  = gt;
            s->bg2 = gt != gb ? gb : 0;
            break;
        }
        if (prop == P_BACKGROUND_IMAGE) {
            break; /* url(): pictures behind boxes are not drawn */
        }
        /* The colour among the shorthand's words, if there is one. */
        const char *p = v;
        while (p < e) {
            while (p < e && space(*p)) {
                p++;
            }
            const char *w     = p;
            int         paren = 0;
            while (p < e && (paren > 0 || !space(*p))) {
                paren += *p == '(' ? 1 : *p == ')' ? -1 : 0;
                p++;
            }
            char         tok[96];
            const size_t tl = (size_t)(p - w) < sizeof(tok) - 1 ? (size_t)(p - w) : sizeof(tok) - 1;
            memcpy(tok, w, tl);
            tok[tl]            = '\0';
            const uint32_t col = css_color(tok, &ok);
            if (ok) {
                s->bg = col;
            }
        }
        break;
    }
    case P_FONT: {
        /* [style] [weight] size[/line-height] family */
        if (has_word(v, "bold") || has_word(v, "600") || has_word(v, "700") || has_word(v, "800") || has_word(v, "900")) {
            s->bold = 1;
        }
        s->italic = has_word(v, "italic") || has_word(v, "oblique");
        for (const char *p = v; p < e; p++) {
            if ((*p >= '0' && *p <= '9') || *p == '.') {
                const char *q = p;
                const int   px = length(&q, e, parent->font_size, parent->font_size, c->vw, &pct, &ok);
                if (ok == 1 && q > p && (q[-1] == 'x' || q[-1] == 'm' || q[-1] == '%' || q[-1] == 't') && px > 0) {
                    s->font_size = (int16_t)(px < 6 ? 6 : px > 120 ? 120 : px);
                    break;
                }
                while (p < e && !space(*p)) {
                    p++;
                }
            }
        }
        s->mono = has_word(v, "mono") || has_word(v, "courier") || has_word(v, "consolas") || has_word(v, "menlo");
        break;
    }
    case P_FONT_SIZE: font_size_of(s, parent, v, c->vw); break;
    case P_FONT_WEIGHT: {
        int w = 400;
        if (strcmp(v, "bold") == 0 || strcmp(v, "bolder") == 0) {
            w = 700;
        } else if (strcmp(v, "lighter") == 0) {
            w = 300;
        } else if (v[0] >= '0' && v[0] <= '9') {
            w = 0;
            for (const char *p = v; *p >= '0' && *p <= '9'; p++) {
                w = w * 10 + (*p - '0');
            }
        }
        s->bold = w >= 600 ? 1 : w <= 300 ? 2 : 0;
        break;
    }
    case P_FONT_STYLE: s->italic = strcmp(v, "italic") == 0 || strcmp(v, "oblique") == 0; break;
    case P_FONT_FAMILY:
        s->mono = has_word(v, "mono") || has_word(v, "Mono") || has_word(v, "ourier") || has_word(v, "onsolas") ||
                  has_word(v, "enlo") || has_word(v, "Code");
        break;
    case P_TEXT_ALIGN:
        s->align = has_word(v, "center") ? AL_CENTER : has_word(v, "right") || has_word(v, "end") ? AL_RIGHT
                 : has_word(v, "justify")                                                ? AL_JUSTIFY
                                                                                         : AL_LEFT;
        break;
    case P_TEXT_DECORATION:
    case P_TEXT_DECORATION_LINE:
        s->underline = has_word(v, "underline");
        s->strike    = has_word(v, "line-through");
        break;
    case P_MARGIN: set_box(s->margin, v, em, c->vw, 1); break;
    case P_PADDING: set_box(s->padding, v, em, c->vw, 0); break;
    case P_MARGIN_INLINE:
    case P_PADDING_INLINE:
    case P_MARGIN_BLOCK:
    case P_PADDING_BLOCK: {
        int16_t box[4] = { 0, 0, 0, 0 };
        set_box(box, v, em, c->vw, prop == P_MARGIN_INLINE || prop == P_MARGIN_BLOCK);
        int16_t *dst = prop == P_MARGIN_INLINE || prop == P_MARGIN_BLOCK ? s->margin : s->padding;
        if (prop == P_MARGIN_INLINE || prop == P_PADDING_INLINE) {
            dst[3] = box[0], dst[1] = box[1];
        } else {
            dst[0] = box[0], dst[2] = box[1];
        }
        break;
    }
    case P_MARGIN_TOP: case P_MARGIN_RIGHT: case P_MARGIN_BOTTOM: case P_MARGIN_LEFT: {
        const char *p = v;
        const int   l = length(&p, e, em, -1, c->vw, &pct, &ok);
        if (ok) {
            s->margin[prop - P_MARGIN_TOP] = ok == 2 ? LEN_AUTO : clamp16(pct >= 0 ? 0 : l);
        }
        break;
    }
    case P_PADDING_TOP: case P_PADDING_RIGHT: case P_PADDING_BOTTOM: case P_PADDING_LEFT: {
        const char *p = v;
        const int   l = length(&p, e, em, -1, c->vw, &pct, &ok);
        if (ok == 1) {
            s->padding[prop - P_PADDING_TOP] = clamp16(pct >= 0 ? 0 : l);
        }
        break;
    }
    case P_BORDER: set_border(s, -1, v, em); break;
    case P_BORDER_TOP: case P_BORDER_RIGHT: case P_BORDER_BOTTOM: case P_BORDER_LEFT:
        set_border(s, prop - P_BORDER_TOP, v, em);
        break;
    case P_BORDER_WIDTH: set_box(s->border, v, em, c->vw, 0); break;
    case P_BORDER_COLOR: {
        const uint32_t col = css_color(v, &ok);
        if (ok) {
            for (int i = 0; i < 4; i++) {
                s->border_color[i] = col;
            }
        }
        break;
    }
    case P_BORDER_RADIUS: {
        const char *p = v;
        const int   r = length(&p, e, em, -1, c->vw, &pct, &ok);
        if (ok == 1) {
            s->radius = (uint8_t)(r < 0 ? 0 : r > 40 ? 40 : r);
        }
        break;
    }
    case P_WIDTH: case P_MAX_WIDTH: case P_MIN_WIDTH: case P_HEIGHT: {
        const char *p = v;
        if (strncmp(v, "fit-content", 11) == 0 || strncmp(v, "max-content", 11) == 0 ||
            strncmp(v, "min-content", 11) == 0) {
            if (prop == P_WIDTH) {
                s->width = LEN_AUTO, s->width_pct = -1;
            }
            break;
        }
        if (is_calc(v)) {
            int px, pc;
            if (!calc_value(&p, e, em, c->vw, &px, &pc)) {
                break;
            }
            if (prop == P_WIDTH) {
                s->width     = pc != 0 ? LEN_AUTO : clamp16(px);
                s->width_pct = (int16_t)(pc != 0 ? pc : -1);
                s->width_add = clamp16(pc != 0 ? px : 0);
            } else if (prop == P_MAX_WIDTH) {
                s->max_width     = pc != 0 ? LEN_AUTO : clamp16(px);
                s->max_width_pct = (int16_t)(pc != 0 ? pc : -1);
            } else if (prop == P_MIN_WIDTH) {
                s->min_width = pc != 0 ? LEN_AUTO : clamp16(px);
            } else if (pc == 0) {
                s->height = clamp16(px);
            }
            break;
        }
        if (strcmp(v, "none") == 0) {
            if (prop == P_MAX_WIDTH) {
                s->max_width = LEN_AUTO, s->max_width_pct = -1;
            }
            break;
        }
        const int l = length(&p, e, em, -1, c->vw, &pct, &ok);
        if (!ok) {
            break;
        }
        if (prop == P_WIDTH) {
            s->width     = ok == 2 || pct >= 0 ? LEN_AUTO : clamp16(l);
            s->width_pct = (int16_t)(ok == 1 && pct >= 0 ? pct : -1);
            s->width_add = 0;
            x->w1        = ok == 1 && pct < 0 && l <= 1;
        } else if (prop == P_MAX_WIDTH) {
            s->max_width     = pct >= 0 || ok == 2 ? LEN_AUTO : clamp16(l);
            s->max_width_pct = (int16_t)(pct >= 0 ? pct : -1);
        } else if (prop == P_MIN_WIDTH) {
            s->min_width = pct >= 0 || ok == 2 ? LEN_AUTO : clamp16(l);
        } else {
            s->height = pct >= 0 || ok == 2 ? LEN_AUTO : clamp16(l);
            x->h1     = ok == 1 && pct < 0 && l <= 1;
        }
        break;
    }
    case P_TEXT_TRANSFORM:
        s->transform = strcmp(v, "uppercase") == 0 ? 1 : strcmp(v, "lowercase") == 0 ? 2 : strcmp(v, "capitalize") == 0 ? 3 : 0;
        break;
    case P_MAX_HEIGHT: {
        const char *p = v;
        const int   l = length(&p, e, em, -1, c->vw, &pct, &ok);
        s->max_height = ok == 1 && pct < 0 && l > 0 ? clamp16(l) : LEN_AUTO;
        break;
    }
    case P_OVERFLOW:
        /* overflow: hidden auto; the second word is overflow-y's. */
        s->clip = strstr(v, "hidden") != NULL || strstr(v, "auto") != NULL || strstr(v, "scroll") != NULL ||
                  strstr(v, "clip") != NULL;
        break;
    case P_LINE_HEIGHT: {
        if (strcmp(v, "normal") == 0) {
            s->line_height = 0;
            break;
        }
        const char *p = v;
        int         iv, fv;
        if (num(&p, e, &iv, &fv)) {
            const int x100 = iv * 100 + fv;
            if (*p == '\0') {
                s->line_height = (int16_t)x100;
            } else if (*p == '%') {
                s->line_height = (int16_t)(x100 / 100);
            } else {
                const char *q  = v;
                const int   px = length(&q, e, em, -1, c->vw, &pct, &ok);
                if (ok == 1 && em > 0) {
                    s->line_height = (int16_t)(px * 100 / em);
                }
            }
            s->line_height = s->line_height > 400 ? 400 : s->line_height < 80 && s->line_height != 0 ? 80 : s->line_height;
        }
        break;
    }
    case P_WHITE_SPACE:
        s->white_space = strncmp(v, "pre-wrap", 8) == 0 || strncmp(v, "break-spaces", 12) == 0 ? WS_PRE_WRAP
                         : strncmp(v, "pre-line", 8) == 0                                       ? WS_NORMAL
                         : strncmp(v, "pre", 3) == 0                                            ? WS_PRE
                         : strncmp(v, "nowrap", 6) == 0                                         ? WS_NOWRAP
                                                                                                : WS_NORMAL;
        break;
    case P_LIST_STYLE:
    case P_LIST_STYLE_TYPE:
        if (has_word(v, "none")) {
            s->list = LS_NONE;
        } else if (has_word(v, "decimal")) {
            s->list = LS_DECIMAL;
        } else if (has_word(v, "circle")) {
            s->list = LS_CIRCLE;
        } else if (has_word(v, "square")) {
            s->list = LS_SQUARE;
        } else if (has_word(v, "alpha") || has_word(v, "latin")) {
            s->list = LS_ALPHA;
        } else if (has_word(v, "roman")) {
            s->list = LS_ROMAN;
        } else if (has_word(v, "disc")) {
            s->list = LS_DISC;
        }
        break;
    case P_VISIBILITY: s->hidden = strcmp(v, "hidden") == 0 || strcmp(v, "collapse") == 0; break;
    case P_POSITION:
        x->pos_abs  = strcmp(v, "absolute") == 0 || strcmp(v, "fixed") == 0;
        s->position = strcmp(v, "relative") == 0 ? POS_RELATIVE : strcmp(v, "absolute") == 0 ? POS_ABSOLUTE
                      : strcmp(v, "fixed") == 0  ? POS_FIXED     : strcmp(v, "sticky") == 0   ? POS_STICKY
                                                                                              : POS_STATIC;
        break;
    case P_LEFT:
    case P_TOP:
    case P_RIGHT:
    case P_BOTTOM: {
        const char *p = v;
        const int   l = length(&p, e, em, -1, c->vw, &pct, &ok);
        if ((prop == P_LEFT || prop == P_TOP) && ok == 1 && pct < 0 && l <= -500) {
            x->hidden_off = 1; /* moved off the page: hidden, for screen readers only */
        }
        const int side = prop == P_TOP ? 0 : prop == P_RIGHT ? 1 : prop == P_BOTTOM ? 2 : 3;
        /* A percentage is of a box not known here: 0% is 0, the rest left alone. */
        s->inset[side] = ok == 1 && (pct < 0 || pct == 0) ? clamp16(pct == 0 ? 0 : l) : LEN_AUTO;
        break;
    }
    case P_INSET: {
        int16_t box[4] = { LEN_AUTO, LEN_AUTO, LEN_AUTO, LEN_AUTO };
        set_box(box, v, em, c->vw, 1);
        for (int i = 0; i < 4; i++) {
            s->inset[i] = box[i];
        }
        break;
    }
    case P_CLEAR:
        s->clear = strcmp(v, "left") == 0 ? 1 : strcmp(v, "right") == 0 ? 2 : strcmp(v, "both") == 0 ? 3 : 0;
        break;
    case P_CLIP:
        if (strstr(v, "rect(0") != NULL || strstr(v, "rect(1px") != NULL) {
            x->hidden_off = 1;
        }
        break;
    case P_OPACITY:
        if (v[0] == '0' && (v[1] == '\0' || (v[1] == '.' && v[2] == '0' && v[3] == '\0'))) {
            s->hidden = 1; /* see-through entirely: there, but not seen */
        }
        break;
    case P_FLOAT: s->float_side = strcmp(v, "left") == 0 ? 1 : strcmp(v, "right") == 0 ? 2 : 0; break;
    case P_VERTICAL_ALIGN:
        s->valign      = strcmp(v, "super") == 0 ? 1 : strcmp(v, "sub") == 0 ? 2 : 0;
        s->cell_valign = strcmp(v, "top") == 0 || strcmp(v, "baseline") == 0 || strcmp(v, "text-top") == 0 ? 1
                         : strcmp(v, "bottom") == 0 || strcmp(v, "text-bottom") == 0                   ? 2
                                                                                                        : 0;
        break;
    case P_TEXT_INDENT: {
        const char *p = v;
        const int   l = length(&p, e, em, -1, c->vw, &pct, &ok);
        if (ok == 1) {
            s->text_indent = clamp16(pct >= 0 ? 0 : l);
        }
        break;
    }
    default: break;
    }
}

/* var(--name, fallback), replaced from the custom properties in force. */
static const char *substitute(css_t *c, const char *v, const var_t *vars, int depth)
{
    const char *at = strstr(v, "var(");
    if (at == NULL || depth > 6) {
        return v;
    }
    char   out[512];
    size_t o = 0;
    for (const char *p = v; *p != '\0' && o + 1 < sizeof(out);) {
        if (strncmp(p, "var(", 4) != 0) {
            out[o++] = *p++;
            continue;
        }
        p += 4;
        while (space(*p)) {
            p++;
        }
        const char *name = p;
        while (*p != '\0' && *p != ',' && *p != ')' && !space(*p)) {
            p++;
        }
        const size_t nl = (size_t)(p - name);
        while (space(*p)) {
            p++;
        }
        const char *fallback = NULL;
        size_t      fl       = 0;
        if (*p == ',') {
            p++;
            while (space(*p)) {
                p++;
            }
            fallback  = p;
            int paren = 0;
            while (*p != '\0' && (paren > 0 || *p != ')')) {
                paren += *p == '(' ? 1 : *p == ')' ? -1 : 0;
                p++;
            }
            fl = (size_t)(p - fallback);
        }
        p += *p == ')';
        const char    *val = NULL;
        const uint32_t h   = name_hash(name, nl);
        for (const var_t *x = vars; x != NULL && val == NULL; x = x->next) {
            if (x->h == h && x->len == nl && strncmp(x->name, name, nl) == 0) {
                val = x->value;
            }
        }
        char fb[256];
        if (val == NULL && fallback != NULL) {
            const size_t k = fl < sizeof(fb) - 1 ? fl : sizeof(fb) - 1;
            memcpy(fb, fallback, k);
            fb[k] = '\0';
            val   = fb;
        }
        if (val != NULL) {
            const char *inner = substitute(c, val, vars, depth + 1);
            for (const char *q = inner; *q != '\0' && o + 1 < sizeof(out); q++) {
                out[o++] = *q;
            }
        }
    }
    return arena_strndup(c->a, out, o);
}

/* -- the defaults, and the old attributes ----------------------------------------------------------------------- */

static void defaults(style_t *s, const node_t *n, const style_t *parent)
{
    const int f = parent->font_size;
    switch (n->tag) {
    case TAG_HEAD: case TAG_TITLE: case TAG_META: case TAG_LINK: case TAG_STYLE: case TAG_SCRIPT:
    case TAG_TEMPLATE: case TAG_BASE: case TAG_SOURCE: case TAG_MAP: case TAG_AREA:
    case TAG_IFRAME: case TAG_OBJECT: case TAG_EMBED: case TAG_VIDEO: case TAG_AUDIO: case TAG_CANVAS:
    case TAG_OPTION: case TAG_OPTGROUP: case TAG_COL: case TAG_COLGROUP: case TAG_DIALOG:
        s->display = D_NONE;
        break;
    case TAG_HTML: case TAG_DIV: case TAG_NAV: case TAG_HEADER: case TAG_FOOTER: case TAG_MAIN: case TAG_SECTION:
    case TAG_ARTICLE: case TAG_ASIDE: case TAG_FIGCAPTION: case TAG_DETAILS: case TAG_SUMMARY: case TAG_HGROUP:
    case TAG_NOSCRIPT: case TAG_LEGEND: case TAG_FORM:
        s->display = D_BLOCK;
        break;
    case TAG_BODY:
        s->display = D_BLOCK;
        for (int i = 0; i < 4; i++) {
            s->margin[i] = 8;
        }
        break;
    case TAG_P: case TAG_DL:
        s->display   = D_BLOCK;
        s->margin[0] = s->margin[2] = (int16_t)f;
        break;
    case TAG_H1: case TAG_H2: case TAG_H3: case TAG_H4: case TAG_H5: case TAG_H6: {
        static const int16_t size100[6] = { 200, 150, 117, 100, 83, 67 }, marg100[6] = { 67, 83, 100, 133, 167, 233 };
        const int            h          = n->tag - TAG_H1;
        s->display                      = D_BLOCK;
        s->bold                         = 1;
        s->font_size                    = (int16_t)(f * size100[h] / 100);
        s->margin[0] = s->margin[2] = (int16_t)(s->font_size * marg100[h] / 100);
        break;
    }
    case TAG_UL: case TAG_OL: case TAG_MENU: {
        s->display = D_BLOCK;
        int nested = 0;
        for (const node_t *a = n->parent; a != NULL; a = a->parent) {
            nested += a->tag == TAG_UL || a->tag == TAG_OL;
        }
        s->margin[0] = s->margin[2] = (int16_t)(nested ? 0 : f);
        s->padding[3] = 40;
        s->list = n->tag == TAG_OL ? LS_DECIMAL : nested == 0 ? LS_DISC : nested == 1 ? LS_CIRCLE : LS_SQUARE;
        if (n->tag == TAG_OL) {
            const char *t = node_attr(n, "type");
            s->list = t != NULL && (t[0] == 'a' || t[0] == 'A') ? LS_ALPHA : t != NULL && (t[0] == 'i' || t[0] == 'I') ? LS_ROMAN : LS_DECIMAL;
        }
        break;
    }
    case TAG_LI: s->display = D_LIST_ITEM; break;
    case TAG_DT: s->display = D_BLOCK; break;
    case TAG_DD:
        s->display   = D_BLOCK;
        s->margin[3] = 40;
        break;
    case TAG_BLOCKQUOTE: case TAG_FIGURE:
        s->display   = D_BLOCK;
        s->margin[0] = s->margin[2] = (int16_t)f;
        s->margin[1] = s->margin[3] = 40;
        break;
    case TAG_PRE:
        s->display     = D_BLOCK;
        s->mono        = 1;
        s->white_space = WS_PRE;
        s->margin[0] = s->margin[2] = (int16_t)f;
        break;
    case TAG_ADDRESS: s->display = D_BLOCK, s->italic = 1; break;
    case TAG_CENTER: s->display = D_BLOCK, s->align = AL_CENTER; break;
    case TAG_HR:
        s->display   = D_BLOCK;
        s->margin[0] = s->margin[2] = 8;
        s->border[0]       = 1;
        s->border_color[0] = 0xFFD0D3DA;
        break;
    case TAG_FIELDSET:
        s->display = D_BLOCK;
        s->margin[0] = s->margin[2] = 8;
        for (int i = 0; i < 4; i++) {
            s->padding[i] = 10, s->border[i] = 1, s->border_color[i] = 0xFFC8CBD2;
        }
        break;
    case TAG_TABLE:
        s->display = D_TABLE;
        s->align   = AL_LEFT; /* as browsers do for the pages that lean on it: a table does not inherit <center> */
        break;
    case TAG_CAPTION: s->display = D_CAPTION, s->align = AL_CENTER; break;
    case TAG_THEAD: case TAG_TBODY: case TAG_TFOOT: s->display = D_ROW_GROUP; break;
    case TAG_TR: s->display = D_ROW; break;
    case TAG_TD: case TAG_TH:
        s->display = D_CELL;
        for (int i = 0; i < 4; i++) {
            s->padding[i] = 2;
        }
        if (n->tag == TAG_TH) {
            s->bold = 1, s->align = AL_CENTER;
        }
        break;
    case TAG_B: case TAG_STRONG: s->bold = 1; break;
    case TAG_I: case TAG_EM: case TAG_CITE: case TAG_VAR: s->italic = 1; break;
    case TAG_U: case TAG_INS: s->underline = 1; break;
    case TAG_S: case TAG_STRIKE: case TAG_DEL: s->strike = 1; break;
    case TAG_SMALL: s->font_size = (int16_t)(f * 5 / 6); break;
    case TAG_BIG: s->font_size = (int16_t)(f * 6 / 5); break;
    case TAG_CODE: case TAG_KBD: case TAG_SAMP: case TAG_TT: s->mono = 1; break;
    case TAG_SUP: s->valign = 1, s->font_size = (int16_t)(f * 3 / 4); break;
    case TAG_SUB: s->valign = 2, s->font_size = (int16_t)(f * 3 / 4); break;
    case TAG_MARK: s->bg = 0xFFFFF0A0; break;
    case TAG_A:
        if (node_attr(n, "href") != NULL) {
            s->color     = 0x2B63D9;
            s->underline = 1;
        }
        break;
    case TAG_IMG: case TAG_SVG: case TAG_INPUT: case TAG_SELECT: case TAG_TEXTAREA:
        s->display = D_INLINE_BLOCK;
        break;
    case TAG_BUTTON:
        /* A box its contents - an icon, words - are laid out in, dressed as
         * the browser dresses one; a page's rules restyle it as they like. */
        s->display   = D_INLINE_BLOCK;
        s->font_size = (int16_t)(f * 13 / 16 < 11 ? 11 : f * 13 / 16);
        s->align     = AL_CENTER;
        s->bg        = 0xFFF1F2F5;
        s->radius    = 6;
        s->padding[0] = s->padding[2] = 4;
        s->padding[1] = s->padding[3] = 10;
        for (int i = 0; i < 4; i++) {
            s->border[i] = 1, s->border_color[i] = 0xFFC3C7D0;
        }
        break;
    default: break;
    }
    if (n->tag == TAG_INPUT) {
        const char *t = node_attr(n, "type");
        if (t != NULL && strcmp(t, "hidden") == 0) {
            s->display = D_NONE;
        }
    }
    if (node_attr(n, "hidden") != NULL) {
        s->display = D_NONE;
    }
}

/* bgcolor, color, width, align: what pages wrote before CSS, and some still do. */
static void attributes(css_t *c, style_t *s, const node_t *n, const style_t *parent)
{
    int         ok;
    const char *v;
    if ((v = node_attr(n, "bgcolor")) != NULL) {
        const uint32_t col = css_color(v[0] == '#' || v[0] > '9' ? v : v, &ok);
        if (!ok && strlen(v) == 6) {
            char h[8] = "#";
            memcpy(h + 1, v, 7);
            const uint32_t c2 = css_color(h, &ok);
            if (ok) {
                s->bg = c2;
            }
        } else if (ok) {
            s->bg = col;
        }
    }
    if (n->tag == TAG_FONT || n->tag == TAG_BODY) {
        if ((v = node_attr(n, n->tag == TAG_FONT ? "color" : "text")) != NULL) {
            const uint32_t col = css_color(v, &ok);
            if (ok) {
                s->color = col & 0xFFFFFF;
            }
        }
        if (n->tag == TAG_FONT && (v = node_attr(n, "size")) != NULL) {
            static const int sizes[8] = { 10, 13, 16, 18, 24, 32, 48, 48 };
            int k = v[0] == '+' || v[0] == '-' ? 3 + (v[0] == '+' ? 1 : -1) * (v[1] - '0') : v[0] - '0';
            k     = k < 1 ? 1 : k > 7 ? 7 : k;
            s->font_size = (int16_t)sizes[k - 1];
        }
        if (n->tag == TAG_FONT && (v = node_attr(n, "face")) != NULL) {
            s->mono = has_word(v, "ourier") || has_word(v, "mono");
        }
    }
    if ((v = node_attr(n, "align")) != NULL && n->tag != TAG_IMG) {
        s->align = has_word(v, "center") || has_word(v, "middle") ? AL_CENTER : has_word(v, "right") ? AL_RIGHT : AL_LEFT;
        if (n->tag == TAG_TABLE && has_word(v, "center")) {
            s->margin[1] = s->margin[3] = LEN_AUTO;
        }
    }
    if ((v = node_attr(n, "width")) != NULL &&
        (n->tag == TAG_TABLE || n->tag == TAG_TD || n->tag == TAG_TH || n->tag == TAG_IMG || n->tag == TAG_HR)) {
        const char *p = v;
        int         pct;
        const int   l = length(&p, v + strlen(v), s->font_size, -1, c->vw, &pct, &ok);
        if (ok == 1) {
            s->width     = pct >= 0 ? LEN_AUTO : clamp16(l);
            s->width_pct = (int16_t)(pct >= 0 ? pct : -1);
        }
    }
    if ((v = node_attr(n, "height")) != NULL && n->tag == TAG_IMG) {
        s->height = clamp16(strtol_simple(v));
    }
    if (n->tag == TAG_TABLE && (v = node_attr(n, "border")) != NULL && v[0] != '0') {
        for (int i = 0; i < 4; i++) {
            s->border[i] = 1, s->border_color[i] = 0xFF9AA0AA;
        }
    }
    if ((n->tag == TAG_TD || n->tag == TAG_TH) && n->parent != NULL) {
        /* cellpadding, from the table above */
        const node_t *t = n->parent;
        while (t != NULL && t->tag != TAG_TABLE) {
            t = t->parent;
        }
        if (t != NULL && (v = node_attr(t, "cellpadding")) != NULL) {
            const int p = strtol_simple(v);
            for (int i = 0; i < 4; i++) {
                s->padding[i] = clamp16(p);
            }
        }
        if (t != NULL && (v = node_attr(t, "border")) != NULL && v[0] != '0') {
            for (int i = 0; i < 4; i++) {
                s->border[i] = 1, s->border_color[i] = 0xFFC0C4CC;
            }
        }
        /* valign, the cell's own or its row's. */
        if ((v = node_attr(n, "valign")) != NULL || (n->parent != NULL && (v = node_attr(n->parent, "valign")) != NULL)) {
            s->cell_valign = has_word(v, "top") || has_word(v, "baseline") ? 1 : has_word(v, "bottom") ? 2 : 0;
        }
        if (node_attr(n, "nowrap") != NULL) {
            s->white_space = WS_NOWRAP;
        }
    }
    (void)parent;
}

/* -- every node ---------------------------------------------------------------------------------------------------- */

typedef struct {
    const rule_t *r;
    uint32_t      key; /* specificity, then order */
} hit_t;

#define HITS_MAX 384

static void collect(const css_t *c, rule_t *list, const node_t *n, hit_t *hits, int *nh, int pseudo)
{
    for (rule_t *r = list; r != NULL; r = r->next) {
        if (r->mq >= 0 && !c->mq[r->mq].ok) {
            continue; /* its @media does not hold at this width */
        }
        if (c->anc != NULL && r->nanc > 0) {
            int ok = 1;
            for (int k = 0; k < r->nanc && ok; k++) {
                ok = c->anc[r->anc[k]] != 0;
            }
            if (!ok) {
                continue;
            }
        }
        if (r->pseudo == pseudo && *nh < HITS_MAX && matches(r->parts, r->nparts - 1, n, 64)) {
            int dup = 0;
            for (int i = 0; i < *nh && !dup; i++) {
                dup = hits[i].r == r;
            }
            if (!dup) {
                hits[(*nh)++] = (hit_t){ r, 0 };
            }
        }
    }
}

static void sort_hits(hit_t *h, int n)
{
    for (int i = 1; i < n; i++) { /* insertion: there are few */
        const hit_t x = h[i];
        int         j = i - 1;
        while (j >= 0 && (h[j].r->spec > x.r->spec || (h[j].r->spec == x.r->spec && h[j].r->order > x.r->order))) {
            h[j + 1] = h[j];
            j--;
        }
        h[j + 1] = x;
    }
}

/* The rules for n - its own, or those of its ::before or ::after - into
 * hits, sorted by specificity then order: how many. */
static int gather_rules(css_t *c, node_t *n, hit_t *hits, int pseudo)
{
    int nh = 0;
    if (c == NULL) {
        return 0;
    }
    rule_t **bk = pseudo ? c->pbucket : c->bucket;
    const char *id = node_attr(n, "id");
    if (id != NULL) {
        collect(c, bk[hash('#', id, strlen(id))], n, hits, &nh, pseudo);
    }
    const char *cls = node_attr(n, "class");
    for (const char *p = cls; p != NULL && *p != '\0';) {
        while (*p != '\0' && space(*p)) {
            p++;
        }
        const char *w = p;
        while (*p != '\0' && !space(*p)) {
            p++;
        }
        if (p > w) {
            collect(c, bk[hash('.', w, (size_t)(p - w))], n, hits, &nh, pseudo);
        }
    }
    collect(c, bk[hash('t', n->name, strlen(n->name))], n, hits, &nh, pseudo);
    collect(c, pseudo ? c->puniversal : c->universal, n, hits, &nh, pseudo);
    sort_hits(hits, nh);
    return nh;
}

/* The declarations of hits (and inline ones last) applied to s: font sizes
 * first - em means them - then the rest; !important last. */
static void cascade(css_t *c, style_t *s, const style_t *parent, hit_t *hits, int nh, const decl_t *inline_decls,
                    const var_t *vars, extra_t *x)
{
    for (int round = 0; round < 4; round++) {
        const int sizes = round % 2 == 0, important = round >= 2;
        for (int i = 0; i <= nh; i++) {
            for (const decl_t *d = i < nh ? hits[i].r->decls : inline_decls; d != NULL; d = d->next) {
                if (d->prop == P_CUSTOM || d->prop == P_CONTENT || (int)d->important != important) {
                    continue;
                }
                if ((d->prop == P_FONT_SIZE || d->prop == P_FONT) != sizes) {
                    continue;
                }
                apply(c, s, parent, d->prop, substitute(c, d->value, vars, 0), x);
            }
        }
    }
}

static void inherit_from(style_t *s, const style_t *parent)
{
    s->font_size   = parent->font_size;
    s->line_height = parent->line_height;
    s->color       = parent->color;
    s->bold        = parent->bold;
    s->italic      = parent->italic;
    s->mono        = parent->mono;
    s->align       = parent->align;
    s->list        = parent->list;
    s->white_space = parent->white_space;
    s->hidden      = parent->hidden;
    s->underline   = parent->underline; /* text-decoration paints through descendants */
    s->strike      = parent->strike;
    s->transform   = parent->transform;
    s->display     = D_INLINE;
    s->width = s->max_width = s->min_width = s->height = s->max_height = LEN_AUTO;
    s->width_pct = s->max_width_pct = -1;
    s->shrink    = 1;
    s->basis     = LEN_AUTO;
    s->basis_pct = -1;
    s->inset[0] = s->inset[1] = s->inset[2] = s->inset[3] = LEN_AUTO;
}

/* content: "words", attr(x), and the two put together; escapes like \201C.
 * Into out: its length. Icon fonts' private characters are left out - there
 * is no such font here to show them. */
static size_t content_text(const char *v, const node_t *n, char *out, size_t cap)
{
    size_t o = 0;
    for (const char *p = v; *p != '\0' && o + 5 < cap;) {
        if (*p == '"' || *p == '\'') {
            const char q = *p++;
            while (*p != '\0' && *p != q && o + 5 < cap) {
                if (*p == '\\' && p[1] != '\0') {
                    p++;
                    uint32_t cp = 0;
                    int      k  = 0;
                    while (k < 6 && hexv(*p) >= 0) {
                        cp = cp * 16 + (uint32_t)hexv(*p++), k++;
                    }
                    if (k == 0) {
                        cp = (uint8_t)*p++;
                    } else if (*p == ' ') {
                        p++;
                    }
                    if (cp == 0 || (cp >= 0xE000 && cp <= 0xF8FF) || cp > 0x10FFFF) {
                        continue;
                    }
                    if (cp < 0x80) {
                        out[o++] = (char)(cp == 0xA ? ' ' : cp);
                    } else if (cp < 0x800) {
                        out[o++] = (char)(0xC0 | cp >> 6), out[o++] = (char)(0x80 | (cp & 63));
                    } else if (cp < 0x10000) {
                        out[o++] = (char)(0xE0 | cp >> 12), out[o++] = (char)(0x80 | (cp >> 6 & 63)), out[o++] = (char)(0x80 | (cp & 63));
                    }
                    continue;
                }
                out[o++] = *p++;
            }
            p += *p != '\0';
        } else if (strncmp(p, "attr(", 5) == 0) {
            p += 5;
            char        name[48];
            size_t      k = 0;
            while (*p != '\0' && *p != ')' && k + 1 < sizeof(name)) {
                if (!space(*p)) {
                    name[k++] = *p;
                }
                p++;
            }
            name[k]       = '\0';
            p += *p == ')';
            const char *a = node_attr(n, name);
            for (; a != NULL && *a != '\0' && o + 1 < cap; a++) {
                out[o++] = *a;
            }
        } else if (*p == ' ') {
            p++;
        } else {
            return 0; /* counter(), url(), open-quote: not here */
        }
    }
    out[o] = '\0';
    return o;
}

static void style_node(css_t *c, node_t *n, const style_t *parent, const var_t *pvars, hit_t *hits);

/* n's ::before or ::after, as a child element of its own, if its content has words. */
static void generate(css_t *c, node_t *n, const style_t *s, const var_t *vars, hit_t *hits, int which)
{
    const int nh = gather_rules(c, n, hits, which);
    if (nh == 0) {
        return;
    }
    /* content, as the cascade would have it: the last of the most specific. */
    const char *content = NULL;
    for (int imp = 0; imp < 2; imp++) {
        for (int i = 0; i < nh; i++) {
            for (const decl_t *d = hits[i].r->decls; d != NULL; d = d->next) {
                if (d->prop == P_CONTENT && (int)d->important == imp) {
                    content = d->value;
                }
            }
        }
    }
    if (content == NULL) {
        return;
    }
    char         text[256];
    const size_t len = content_text(substitute(c, content, vars, 0), n, text, sizeof(text));
    int          ink = 0;
    for (size_t i = 0; i < len; i++) {
        ink |= !space(text[i]);
    }
    if (!ink) {
        return; /* "" and the like: a decoration this does not draw */
    }
    style_t *ps = arena_alloc(c->a, sizeof(style_t));
    node_t  *g  = arena_alloc(c->a, sizeof(node_t));
    node_t  *t  = arena_alloc(c->a, sizeof(node_t));
    if (ps == NULL || g == NULL || t == NULL) {
        return;
    }
    inherit_from(ps, s);
    extra_t x = { 0, 0, 0, 0 };
    cascade(c, ps, s, hits, nh, NULL, vars, &x);
    if (x.pos_abs || ps->display == D_NONE) {
        return; /* placed over the box: not laid out in it */
    }
    g->type  = NODE_ELEMENT;
    g->tag   = TAG_NONE;
    g->name  = which == 1 ? "::before" : "::after";
    g->style = ps;
    t->type  = NODE_TEXT;
    t->text  = arena_strndup(c->a, text, len);
    t->style = ps;
    t->parent = g;
    g->first = g->last = t;
    g->parent = n;
    if (which == 1) {
        g->next  = n->first;
        n->first = g;
        if (n->last == NULL) {
            n->last = g;
        }
    } else {
        if (n->last != NULL) {
            n->last->next = g;
        } else {
            n->first = g;
        }
        n->last = g;
    }
}

/* n's id, classes and tag counted in (by 1) or out (by -1) of the
 * ancestors its descendants are matched under. */
static void count_ancestor(css_t *c, const node_t *n, int by)
{
    if (c == NULL || c->anc == NULL || n->name == NULL) {
        return;
    }
    const char *id = node_attr(n, "id");
    if (id != NULL) {
        c->anc[hash('#', id, strlen(id))] += (uint16_t)by;
    }
    for (const char *p = node_attr(n, "class"); p != NULL && *p != '\0';) {
        while (*p != '\0' && space(*p)) {
            p++;
        }
        const char *w = p;
        while (*p != '\0' && !space(*p)) {
            p++;
        }
        if (p > w) {
            c->anc[hash('.', w, (size_t)(p - w))] += (uint16_t)by;
        }
    }
    c->anc[hash('t', n->name, strlen(n->name))] += (uint16_t)by;
}

static void style_node(css_t *c, node_t *n, const style_t *parent, const var_t *pvars, hit_t *hits)
{
    /* Styled again (a script changed the page, dom.c; a zoom; a resize): an
     * element keeps the memory of its own style, so restyling does not grow
     * the arena. */
    style_t *s = n->style != NULL ? n->style : arena_alloc(c->a, sizeof(style_t));
    if (s == NULL) {
        return;
    }
    if (n->style != NULL) {
        memset(s, 0, sizeof(*s));
    }
    n->style = s;
    /* Inherited: from the parent. The rest: initial. */
    inherit_from(s, parent);
    defaults(s, n, parent);
    attributes(c, s, n, parent);

    /* Generated content from an earlier styling (another zoom) goes first. */
    for (node_t **ch = &n->first; *ch != NULL;) {
        if ((*ch)->type == NODE_ELEMENT && (*ch)->name != NULL && (*ch)->name[0] == ':' && (*ch)->name[1] == ':') {
            *ch = (*ch)->next;
        } else {
            ch = &(*ch)->next;
        }
    }
    n->last = NULL;
    for (node_t *ch = n->first; ch != NULL; ch = ch->next) {
        n->last = ch;
    }

    /* The page's rules for it. */
    const int nh = gather_rules(c, n, hits, 0);
    decl_t *inline_decls = NULL;
    const char *st = node_attr(n, "style");
    if (st != NULL && c != NULL) {
        inline_decls = parse_decls(c, st, strlen(st));
    }
    /* Custom properties first: they are what var() reads. */
    const var_t *vars = pvars;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i <= nh; i++) {
            for (const decl_t *d = i < nh ? hits[i].r->decls : inline_decls; d != NULL; d = d->next) {
                if (d->prop == P_CUSTOM && (int)d->important == pass) {
                    var_t *v = arena_alloc(c->a, sizeof(var_t));
                    if (v != NULL) {
                        v->name  = d->name;
                        v->value = d->value;
                        v->len   = (uint32_t)strlen(d->name);
                        v->h     = name_hash(d->name, v->len);
                        v->next  = (var_t *)vars;
                        vars     = v;
                    }
                }
            }
        }
    }
    extra_t x = { 0, 0, 0, 0 };
    cascade(c, s, parent, hits, nh, inline_decls, vars, &x);
    if (x.pos_abs && (x.hidden_off || (x.w1 && x.h1) || s->hidden)) {
        s->display = D_NONE; /* "visually hidden": for screen readers, not for the screen */
    }
    /* What is not content stays out of sight, whatever a page's CSS says -
     * Tailwind's base, for one, makes every svg display: block. */
    switch (n->tag) {
    case TAG_HEAD: case TAG_TITLE: case TAG_META: case TAG_LINK: case TAG_STYLE: case TAG_SCRIPT:
    case TAG_TEMPLATE: case TAG_BASE:
        s->display = D_NONE;
        break;
    default: break;
    }
    if (s->display != D_NONE && c != NULL && n->tag != TAG_SVG && n->tag != TAG_IMG && n->tag != TAG_INPUT) {
        generate(c, n, s, vars, hits, 1);
        generate(c, n, s, vars, hits, 2);
    }
    count_ancestor(c, n, 1);
    for (node_t *ch = n->first; ch != NULL; ch = ch->next) {
        if (ch->type == NODE_ELEMENT && ch->name != NULL && ch->name[0] == ':' && ch->name[1] == ':') {
            continue; /* generated just now, already styled */
        }
        if (ch->type == NODE_ELEMENT) {
            style_node(c, ch, s, vars, hits);
        } else {
            ch->style = s;
        }
    }
    count_ancestor(c, n, -1);
}

void css_set_zoom(css_t *c, int percent)
{
    if (c != NULL) {
        c->zoom = percent < 30 ? 30 : percent > 300 ? 300 : percent;
    }
}

static int16_t zoomed(int16_t v, int z)
{
    if (v == LEN_AUTO) {
        return v;
    }
    const int r = v * z / 100;
    return (int16_t)(v > 0 && r == 0 ? 1 : r > 30000 ? 30000 : r < -30000 ? -30000 : r);
}

/* Every element's lengths scaled once, after the cascade: em and % were
 * worked out from unscaled sizes, so scaling as they were computed would
 * scale a child's twice. Text nodes share their parent's style. */
static void zoom_tree(node_t *n, int z, int depth)
{
    for (node_t *c = n; c != NULL && depth < 256; c = c->next) {
        if (c->type != NODE_ELEMENT || c->style == NULL) {
            continue;
        }
        style_t *s   = c->style;
        s->font_size = zoomed(s->font_size, z);
        for (int i = 0; i < 4; i++) {
            s->margin[i]  = zoomed(s->margin[i], z);
            s->padding[i] = zoomed(s->padding[i], z);
            s->border[i]  = zoomed(s->border[i], z);
        }
        s->width       = zoomed(s->width, z);
        s->max_width   = zoomed(s->max_width, z);
        s->min_width   = zoomed(s->min_width, z);
        s->height      = zoomed(s->height, z);
        s->text_indent = zoomed(s->text_indent, z);
        s->gap_row     = zoomed(s->gap_row, z);
        s->gap_col     = zoomed(s->gap_col, z);
        s->basis       = zoomed(s->basis, z);
        const int r    = s->radius * z / 100;
        s->radius      = (uint8_t)(r > 255 ? 255 : r);
        if (c->first != NULL) {
            zoom_tree(c->first, z, depth + 1);
        }
    }
}

void css_apply(css_t *c, doc_t *d)
{
    if (d->root == NULL) {
        return;
    }
    static const style_t initial = { .font_size = 16, .color = 0x1D2027, .display = D_BLOCK };
    hit_t *hits = kmalloc(sizeof(hit_t) * HITS_MAX);
    if (hits == NULL) {
        return;
    }
    if (c != NULL) {
        c->anc = kzalloc(sizeof(uint16_t) * BUCKETS);
    }
    style_node(c, d->root, &initial, NULL, hits);
    if (c != NULL) {
        kfree(c->anc);
        c->anc = NULL;
    }
    kfree(hits);
    if (c != NULL && c->zoom != 0 && c->zoom != 100) {
        zoom_tree(d->root, c->zoom, 0);
    }
}
