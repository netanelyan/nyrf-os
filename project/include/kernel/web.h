/* The web engine (kernel/web/): what the browser (kernel/gui/app_web.c)
 * turns a page into.
 *
 *   html.c    bytes to a tree: a tokenizer and the tree-building rules a
 *             browser applies to real pages (implied ends, void elements,
 *             raw text in script and style), entities, Latin-1 pages
 *   css.c     styles: the browser's own defaults, the page's <style> and
 *             <link rel=stylesheet>, style="" and the old attributes
 *             (bgcolor, width, align); selectors by tag, class, id,
 *             descendant and child; @media against the window's width
 *   layout.c  boxes: blocks, lines of words, lists, tables, images, form
 *             fields; into a display list of rectangles, text and images,
 *             sorted top to bottom for drawing and hit-testing
 *
 * Everything for a page lives in one arena, freed with it. Laying out only
 * measures text (it never draws), so a page is built on a task of its own;
 * the desktop's task only draws the display list. */
#ifndef NYRF_WEB_H
#define NYRF_WEB_H

#include <kernel/gfx.h>
#include <stddef.h>
#include <stdint.h>

/* -- the arena ----------------------------------------------------------------------------- */

typedef struct arena_block arena_block_t;
typedef struct {
    arena_block_t *head;
    size_t         used; /* bytes, for about:memory */
} arena_t;

void *arena_alloc(arena_t *a, size_t n); /* zeroed */
char *arena_strndup(arena_t *a, const char *s, size_t n);
void  arena_free(arena_t *a);

/* -- the tree (html.c) --------------------------------------------------------------------- */

enum {
    TAG_NONE, TAG_HTML, TAG_HEAD, TAG_BODY, TAG_TITLE, TAG_META, TAG_LINK, TAG_STYLE, TAG_SCRIPT, TAG_NOSCRIPT,
    TAG_TEMPLATE, TAG_SVG, TAG_IFRAME, TAG_OBJECT, TAG_BASE, TAG_DIV, TAG_P, TAG_SPAN, TAG_A, TAG_B, TAG_STRONG,
    TAG_I, TAG_EM, TAG_U, TAG_S, TAG_STRIKE, TAG_DEL, TAG_INS, TAG_SMALL, TAG_BIG, TAG_CODE, TAG_KBD, TAG_SAMP,
    TAG_TT, TAG_VAR, TAG_PRE, TAG_BR, TAG_HR, TAG_H1, TAG_H2, TAG_H3, TAG_H4, TAG_H5, TAG_H6, TAG_UL, TAG_OL,
    TAG_LI, TAG_DL, TAG_DT, TAG_DD, TAG_IMG, TAG_TABLE, TAG_THEAD, TAG_TBODY, TAG_TFOOT, TAG_TR, TAG_TD, TAG_TH,
    TAG_CAPTION, TAG_COL, TAG_COLGROUP, TAG_BLOCKQUOTE, TAG_FORM, TAG_INPUT, TAG_BUTTON, TAG_SELECT, TAG_OPTION,
    TAG_TEXTAREA, TAG_LABEL, TAG_NAV, TAG_HEADER, TAG_FOOTER, TAG_MAIN, TAG_SECTION, TAG_ARTICLE, TAG_ASIDE,
    TAG_FIGURE, TAG_FIGCAPTION, TAG_CENTER, TAG_FONT, TAG_SUP, TAG_SUB, TAG_ABBR, TAG_CITE, TAG_Q, TAG_MARK,
    TAG_TIME, TAG_ADDRESS, TAG_DETAILS, TAG_SUMMARY, TAG_PICTURE, TAG_SOURCE, TAG_VIDEO, TAG_AUDIO, TAG_CANVAS,
    TAG_FIELDSET, TAG_LEGEND, TAG_WBR, TAG_MENU, TAG_DIALOG, TAG_HGROUP, TAG_OPTGROUP, TAG_MAP, TAG_AREA,
    TAG_EMBED, TAG_COUNT
};

#define NODE_ELEMENT 1
#define NODE_TEXT    2

typedef struct attr {
    const char  *name; /* lower case */
    const char  *value;
    struct attr *next;
} attr_t;

typedef struct style style_t;

/* Generated content (::before, ::after with a content of words) is in the
 * tree as elements named "::before" and "::after", their tag TAG_NONE: a
 * script walking the tree should pass them over. */
typedef struct node {
    uint8_t      type;
    uint8_t      tag;
    const char  *name;   /* the tag's name, lower case: for selectors on tags this does not know */
    char        *text;   /* a text node's, UTF-8 */
    attr_t      *attrs;
    struct node *parent, *first, *last, *next;
    style_t     *style;
    /* Form fields: what the page's visitor has typed or chosen. */
    char        *value;
    int          checked;
    /* Scripts (dom.c): the box a block was laid out in, in the layout
     * numbered bgen (page_t's layout_gen). */
    int32_t      bx, by, bw, bh;
    uint32_t     bgen;
} node_t;

typedef struct {
    arena_t *arena;
    node_t  *root;
    char     title[160];
    char     base[1024];  /* <base href>, or the page's own address */
    int      latin1;
    node_t  *fragment;    /* html_parse_fragment(): what is being parsed into */
} doc_t;

/* Parses len bytes of HTML into d (whose arena and base are set). */
void        html_parse(doc_t *d, const char *html, size_t len);
/* The same as children of parent, for innerHTML: no <html>, <head> or <body> of its own. */
void        html_parse_fragment(doc_t *d, node_t *parent, const char *html, size_t len);
const char *node_attr(const node_t *n, const char *name);
int         tag_of(const char *name, size_t n);

/* -- styles (css.c) ------------------------------------------------------------------------ */

enum { D_INLINE, D_BLOCK, D_NONE, D_LIST_ITEM, D_TABLE, D_ROW, D_CELL, D_INLINE_BLOCK, D_ROW_GROUP, D_CAPTION,
       D_FLEX, D_GRID };
enum { FX_ROW, FX_COLUMN };
enum { J_START, J_CENTER, J_END, J_BETWEEN, J_AROUND, J_EVENLY };
enum { AI_STRETCH, AI_START, AI_CENTER, AI_END };
enum { AL_LEFT, AL_CENTER, AL_RIGHT, AL_JUSTIFY };
enum { LS_DISC, LS_CIRCLE, LS_SQUARE, LS_DECIMAL, LS_NONE, LS_ALPHA, LS_ROMAN };
enum { WS_NORMAL, WS_PRE, WS_NOWRAP, WS_PRE_WRAP };
enum { POS_STATIC, POS_RELATIVE, POS_ABSOLUTE, POS_FIXED, POS_STICKY };

#define LEN_AUTO (-32768)

/* A grid's columns and named areas (grid-template-*), on the container. */
#define GRID_TRACKS 16
enum { GT_FR, GT_PX, GT_PCT, GT_AUTO };
typedef struct {
    uint8_t     ncols;              /* tracks named */
    uint8_t     auto_fill;          /* repeat(auto-fill, minmax(min, 1fr)): as many as fit */
    int16_t     fill_min;
    uint8_t     kind[GRID_TRACKS];  /* GT_* */
    int16_t     val[GRID_TRACKS];   /* fr x100, px, or percent */
    uint8_t     arows, acols;       /* grid-template-areas: its matrix */
    const char *area[12][GRID_TRACKS];
} grid_def_t;

struct style {
    uint8_t  display, align, list, white_space;
    uint8_t  bold, italic, underline, strike, mono, hidden, valign; /* valign: 1 sup, 2 sub */
    uint8_t  float_side;  /* 0, 1 left, 2 right: text flows around it */
    uint8_t  clear;       /* 1 left, 2 right, 3 both */
    uint8_t  position;    /* POS_* */
    int16_t  inset[4];    /* top, right, bottom, left: px, or LEN_AUTO */
    uint8_t  cell_valign; /* a table cell's content: 0 middle, 1 top, 2 bottom */
    uint8_t  transform;   /* text-transform: 1 uppercase, 2 lowercase, 3 capitalize */
    uint32_t bg2;         /* a vertical gradient's bottom colour (bg its top); 0: none */
    int16_t  font_size;   /* px */
    int16_t  line_height; /* percent of the font size; 0: normal */
    uint32_t color;       /* 0xRRGGBB */
    uint32_t bg;          /* 0xAARRGGBB; 0: none */
    int16_t  margin[4], padding[4], border[4]; /* top, right, bottom, left; margin may be LEN_AUTO */
    uint32_t border_color[4];
    int16_t  width, max_width, min_width, height; /* px, LEN_AUTO */
    int16_t  width_pct, max_width_pct;            /* percent, or -1 */
    int16_t  width_add;                           /* px added to width_pct's share: calc(100% - 2rem) */
    int16_t  max_height;                          /* px, LEN_AUTO */
    uint8_t  clip;                                /* overflow is not visible: what is outside is not drawn */
    int16_t  text_indent;
    uint8_t  radius;
    /* Flexbox and grid. A container's: */
    uint8_t  flex_inside;            /* inline-flex: 1, inline-grid: 2 (display stays inline-block) */
    uint8_t  flex_dir, flex_wrap, flex_reverse, justify, align_items;
    int16_t  gap_row, gap_col;
    uint8_t  grid_cols;              /* the columns grid-template-columns names; 0: one */
    grid_def_t *grid;                /* the tracks and areas, if it says */
    const char *grid_area, *grid_column, *grid_row; /* an item's place, as written */
    /* An item's: */
    uint8_t  grow, shrink;
    int16_t  basis, basis_pct;       /* px or LEN_AUTO; percent or -1 */
};

typedef struct css css_t;

/* The page's styles: <style> text, <link> stylesheets (fetch is called for
 * each, to return its text), all of them read into rules. */
css_t *css_new(arena_t *a, int viewport_w);
void   css_add(css_t *c, const char *text, size_t len);
/* Every node's computed style, from the defaults, the rules and its own. */
void   css_apply(css_t *c, doc_t *d);
/* Lengths in px scaled by percent when styles are applied: zoom. The
 * viewport given to css_new should then be the window's width / zoom, as
 * @media and vw see it. */
void   css_set_zoom(css_t *c, int percent);
/* The window's width (in CSS pixels) changed: 1 if any @media now holds
 * where it did not or the other way round, and the page needs css_apply. */
int    css_set_viewport(css_t *c, int viewport_w);

uint32_t css_color(const char *s, int *ok);

/* -- layout (layout.c) ---------------------------------------------------------------------- */

enum { IT_RECT, IT_TEXT, IT_IMAGE, IT_FIELD, IT_RULE, IT_BULLET, IT_BORDER };

#define FONT_REGULAR 0
#define FONT_BOLD    1
#define FONT_LIGHT   2
#define FONT_MONO    3

typedef struct {
    uint8_t     kind;
    uint8_t     font;
    uint8_t     underline, strike, italic;
    int16_t     size;
    int         x, y, w, h;   /* in the page; text: y is the top of the line box, baseline at y + base */
    int16_t     base;
    uint32_t    color;
    const char *text;
    int         len;
    int         link;         /* index into links, or -1 */
    int         image;        /* index into images, or -1 */
    node_t     *field;        /* a form field */
    uint8_t     radius;
    node_t     *node;         /* what it was made from: a text node, or the element (layout_node_at) */
    uint32_t    color2;       /* IT_RECT: a gradient's bottom colour; 0: flat */
} item_t;

typedef struct {
    char   href[1024];
    node_t *node;
} link_t;

typedef struct {
    node_t    *node;          /* its <img>: kept across layouts, so pictures stay loaded */
    char       src[1024];
    char       alt[128];
    int        w, h;          /* asked for by the page; 0 if not */
    surface_t *pixels;        /* once loaded, the decoded picture */
    int        failed;
    /* An SVG's source - inline, in the arena, or fetched and owned - so it
     * is drawn again at whatever size it is shown. */
    const char *svg;
    size_t      svg_len;
    int         svg_owned;
} image_t;

typedef struct {
    arena_t  arena;
    doc_t    doc;
    item_t  *items;
    int      nitems, cap;
    link_t  *links;
    int      nlinks, link_cap;
    image_t *images;
    int      nimages, image_cap;
    int      width, height;   /* laid out for, and the result's height */
    uint32_t bg;              /* the page's background */
    node_t  *focus;           /* the field typing goes into */
    int      zoom;            /* percent; 0 is 100 */
    css_t   *css;             /* its rules, in its arena: kept to style it again at another zoom */
    /* Scripts: the page's (script.c), or NULL; and layout's own. */
    void    *script;
    arena_t  layout_arena;    /* text as one layout cut it up: freed by the next */
    node_t  *layout_el;       /* the element being laid out, for item_t's node */
    uint32_t layout_gen;      /* layouts so far */
} page_t;

/* Lays the document out at width; the items and links replace what was. */
void layout_page(page_t *p, int width);
/* The first item with y + h > top, for drawing from. */
int  layout_first_visible(const page_t *p, int top);
/* What is at (x, y) in the page: a link (index), or -1; and the field. */
int  layout_hit(const page_t *p, int x, int y, node_t **field);
/* The element drawn topmost at (x, y) in the page - a text's parent, a
 * picture, a box - or NULL: where a click lands. */
node_t *layout_node_at(const page_t *p, int x, int y);

/* &amp;, &#8217; and the rest resolved, Latin-1 bytes made UTF-8 if latin1:
 * into out, which has room for n * 3 + 1. The length. */
size_t html_unescape(const char *s, size_t n, char *out, int latin1);

/* -- fetching (fetch.c) ------------------------------------------------------------------------ */

#include <kernel/http.h>

/* A request of the browser's: http_send() with the cookie jar on every hop
 * of a redirect (followed here), Referer and Origin as browsers send them,
 * file:// and data: addresses, and a cache of this session's pictures and
 * style sheets. */
typedef struct {
    const char *method;       /* NULL: GET */
    const char *url;
    const void *body;
    size_t      body_len;
    const char *content_type; /* the body's; NULL: application/x-www-form-urlencoded */
    const char *site;         /* the page it is for, or the form's: Referer, SameSite; NULL if typed */
    int         navigation;   /* the page itself (1), or something in it (0) */
    const char *accept;       /* NULL: what a page or a resource is usually asked with */
    const char *headers;      /* more, each ending in "\r\n"; NULL for none */
    size_t      max;          /* 0: 8 MiB */
    uint64_t    timeout_ms;   /* 0: 20 s */
    int         cache;        /* a GET that may be answered from, and kept in, the cache */
    /* Streaming, as http_send() does it: on_head decides once the head is in. */
    int       (*on_head)(void *ctx, int status, const char *head);
    int       (*on_data)(void *ctx, const uint8_t *p, size_t n);
    void       *ctx;
    char       *hop;          /* URL_MAX bytes, or NULL: each hop's address, before it is asked for */
} fetch_req_t;

/* 0, or -1 and r->error says why; r->url is where it ended up. */
int    web_fetch(const fetch_req_t *q, http_response_t *r);
/* A response kept in the cache as if a GET of url had brought it. */
void   web_cache_keep(const char *url, const http_response_t *r);
/* ref as a link on the page at base takes it - http(s), file:, about:,
 * data: and view-source: too - into out: 1, or 0 if it goes nowhere. */
int    web_resolve(const char *base, const char *ref, char *out, size_t cap);
void   web_cache_clear(void);
size_t web_cache_bytes(void);

/* -- scripts (script.c, dom.c) ------------------------------------------------------------------- *
 *
 * A page with scripts gets a task of its own that runs them, on nyrf's
 * JavaScript engine (kernel/js/): at load, from the loading task's hooks,
 * and afterwards for its events, timers and fetches. That task and the
 * desktop share the page through a lock: the desktop takes it around
 * everything it does with the page - drawing, input, laying out - and the
 * script task holds it while scripts run, letting go between instructions
 * whenever the desktop is waiting, so the desktop never waits long. A page
 * without scripts has none of this; every call below is then nothing. */

struct window;
struct script;

/* At load, after the page's styles, before its first layout: runs its
 * scripts, and returns with the page locked (1), or 0 if it has none to
 * run (none, or scripts are off for it). */
int  web_script_begin(page_t *p, css_t *css, const char *url);
void web_script_end(page_t *p);            /* the first layout done: the lock let go */
void web_script_loaded(page_t *p);         /* the pictures are in: the window's load event */
/* The desktop's hold on a page: recursive; what it returns (NULL for a
 * page without scripts) is what to let go of, so a page freed while it is
 * held is not touched again. */
struct script *web_script_lock(page_t *p);
void           web_script_unlock(struct script *s);
void web_script_attach(page_t *p, struct window *w); /* the window that shows it: redrawn as scripts change it */
/* The page is being let go of: 1 if its script task frees it, once it has
 * stopped (with free_page); 0 if the caller frees it now. */
int  web_script_release(page_t *p, void (*free_page)(page_t *p));

/* Input the scripts may handle. For a click, a submit and a link, the
 * browser's own action waits for the scripts to say whether to take it
 * (a web_req_t), as preventDefault() may forbid it. */
enum { WEV_CLICK, WEV_LINK, WEV_SUBMIT, WEV_INPUT, WEV_CHANGE, WEV_KEYDOWN, WEV_KEYUP, WEV_FOCUS, WEV_BLUR,
       WEV_SCROLL, WEV_RESIZE, WEV_HASH };

typedef struct {
    int      type;
    node_t  *target;  /* the element; NULL for the document */
    node_t  *field;   /* a submit's button, a link's <a> */
    int      x, y;    /* in the page */
    uint16_t key;
    int      mods;
    char     text[256]; /* a link's address, a hash */
} web_event_t;

/* 1 if the page has scripts and took the event (its default, if any, comes back as a request). */
int web_script_event(page_t *p, const web_event_t *e);
/* A press at (x, y) in the page, on field (or NULL) and link (or -1): 1 if
 * the scripts have it - and with it the choice to follow the link or
 * submit the form. */
int web_script_click(page_t *p, int x, int y, node_t *field, int link, int mods);
/* A key, for the field in focus or the page: 1 if the scripts have it
 * (Enter in a field then submits only if they let it). */
int web_script_key(page_t *p, uint16_t key, int mods);

enum { WREQ_NONE, WREQ_NAVIGATE, WREQ_SUBMIT, WREQ_SCROLL, WREQ_TITLE, WREQ_RELOAD, WREQ_BACK, WREQ_FORWARD,
       WREQ_FOCUS, WREQ_NEW_TAB };

typedef struct {
    int     type;
    node_t *node;     /* a submit's form field, a focus's field */
    int     x, y;     /* a scroll's */
    char    url[1024];
} web_req_t;

/* What the scripts ask of the browser, one at a time: 1 if r was filled. */
int web_script_request(page_t *p, web_req_t *r);
/* 1 if the scripts laid the page out again since the last call: the
 * window's find, hover and scroll want doing again. */
int web_script_relaid(page_t *p);
/* The page's console, line i of what is kept (0 the oldest): 1 and the
 * line, or 0 past the end. level is JS_LOG, JS_WARN, JS_ERROR... */
int web_script_console(page_t *p, int i, char *out, size_t cap, int *level);
/* The scroll the window shows, for the scripts' window.scrollY. */
void web_script_scrolled(page_t *p, int scroll, int view_w, int view_h);

#endif /* NYRF_WEB_H */
