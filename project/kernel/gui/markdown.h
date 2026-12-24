/* Markdown, laid out and drawn (kernel/gui/markdown.c): for Claude's
 * answers, and anything else that shows text written in it.
 *
 * md_layout() reads the text once and lays it out at a width into a list
 * of runs - pieces of one line in one style, at a place - and boxes: the
 * backgrounds of code, the bars of quotes, a table's lines, the bullets.
 * Drawing is then only those, the ones the clip reaches; hit-testing finds
 * the link or the code block's Copy button under a point. A document that
 * grows - an answer as it streams in - is laid out again whole: it costs a
 * measurement a word.
 *
 * What it reads: ATX headings, paragraphs (a line break is a space, two
 * spaces or a backslash before it a break), **bold**, *italic*, ***both***,
 * ~~struck~~, `code`, [links](url), <autolinks> and bare https:// addresses,
 * bullet and numbered lists, nested by indenting, block quotes, fenced code
 * with a language (coloured for the C family, Python and the shell, JSON
 * and SQL), GitHub's tables with their alignment, and rules. A fence left
 * open - an answer half written - is code to the end. */
#ifndef NYRF_GUI_MARKDOWN_H
#define NYRF_GUI_MARKDOWN_H

#include "widgets.h"

typedef struct {
    int      size;  /* the body text, pixels: 14 */
    uint32_t text;  /* colours, 0xRRGGBB */
    uint32_t muted; /* quotes, a code block's language */
    uint32_t link;
    uint32_t code_bg, code_text;
    uint32_t line;  /* rules, a table's lines */
    int      plain; /* the text as written: no Markdown, only wrapped - a person's message */
} md_style_t;

/* The desktop's own: body text at 14, the palette as it is now. */
void md_style_default(md_style_t *s);

typedef struct md_doc md_doc_t;

/* NULL if memory is short. */
md_doc_t *md_layout(const char *text, size_t len, int width, const md_style_t *style);
void      md_free(md_doc_t *d);
int       md_height(const md_doc_t *d);
int       md_width(const md_doc_t *d); /* the widest line: for a bubble that fits its text */

#define MD_HIT_NONE 0
#define MD_HIT_LINK 1 /* index: the link */
#define MD_HIT_COPY 2 /* index: the code block */

typedef struct {
    int kind;
    int index;
} md_hit_t;

/* What is at (x, y), in the document's own coordinates. */
int         md_hit(const md_doc_t *d, int x, int y, md_hit_t *out);
const char *md_link_url(const md_doc_t *d, int i); /* NUL-terminated, in the document */
/* A code block's text, as it was between its fences. */
int         md_code(const md_doc_t *d, int block, const char **text, size_t *len);
int         md_code_count(const md_doc_t *d);

/* At (x, y) on the canvas. hover marks what the pointer is on (NULL:
 * nothing); copied is the code block whose button says Copied, or -1. */
void md_draw(canvas_t *c, const md_doc_t *d, int x, int y, const md_hit_t *hover, int copied);

#endif /* NYRF_GUI_MARKDOWN_H */
