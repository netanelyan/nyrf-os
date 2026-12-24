/* Code: what its parts share. Not for other apps: Code is reached from
 * outside through app_code and code_open_path() (widgets.h).
 *
 * Its look is Facet's (DESIGN.md, and its section 6 for Code's own
 * layout): a spine of modes down the right edge, the drawers beside it, the
 * open files as chips, the console as a sheet that rises, problems in a
 * margin rail.
 *
 * The pieces, each a file here:
 *
 *   buf.c       the text: a gap buffer, its lines, edits, undo and redo
 *   lang.c      languages: which a file is, their comments and brackets, and
 *               a tokenizer for each that carries its state from line to line
 *   regex.c     regular expressions, for finding
 *   view.c      an editor: cursors and selections, every editing command,
 *               folding, wrapping, scrolling, drawing, the mouse
 *   ui.c        the themes, text fields and the look the rest shares
 *   glyph.c     Code's glyphs, from Facet's chamfers and diamonds
 *   palette.c   the command palette, Quick Open, Go to Line and Symbol
 *   side.c      the drawer: Files, Find and Run, and the Outline
 *   panel.c     the console: terminals, Problems, Output, References
 *   intel.c     the index of C symbols, completions, signatures, hovers
 *   diag.c      problems from cc, on a task of its own
 *   ai.c        Claude: completions as you type, inline edits, the chat
 *   chat.c      the conversation drawer, and its Markdown
 *   app_code.c  the window: layout, the spine, chips, groups, the status
 *               line, keys, settings and what is remembered between sessions
 *
 * Everything here runs on the desktop's task, except what says otherwise:
 * the tasks that index, search, compile and talk to Claude hand their
 * results back through jobs (code_job_t) the desktop's tick collects.
 *
 * There is one Code window; its state is the global `C`. */
#ifndef NYRF_GUI_CODE_H
#define NYRF_GUI_CODE_H

#include "../widgets.h"

#include <kernel/claude.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/string.h>
#include <kernel/vfs.h>
#include <stddef.h>
#include <stdint.h>

#define CODE_DIR      "/home/root/.config/code"
#define CODE_SETTINGS CODE_DIR "/settings"
#define CODE_STATE    CODE_DIR "/state"

/* -- the look ------------------------------------------------------------------------------ */

/* Token kinds, for colours. */
enum {
    TK_TEXT,
    TK_KEYWORD,  /* control flow: if, for, return */
    TK_STORAGE,  /* types and their modifiers: int, static, struct, def */
    TK_TYPE,     /* a type's name: point_t, FILE, a class */
    TK_FUNCTION, /* a name called or defined */
    TK_VARIABLE,
    TK_CONSTANT, /* NULL, true, an enumerator, a MACRO */
    TK_STRING,
    TK_ESCAPE,
    TK_NUMBER,
    TK_COMMENT,
    TK_PREPROC,  /* #include, #define */
    TK_OPERATOR,
    TK_BRACKET,  /* ( ) [ ] { } - coloured by depth */
    TK_PUNCT,
    TK_TAG,      /* HTML's */
    TK_ATTR,
    TK_PROPERTY, /* CSS properties, JSON keys */
    TK_HEADING,
    TK_EMPH,
    TK_STRONG,
    TK_LINK,
    TK_CODE,     /* Markdown's inline code */
    TK_REGEX,
    TK_LABEL,
    TK_INVALID,
    TK_COUNT
};

typedef struct {
    int dark;
    uint32_t bg, fg, fg2, fg3;       /* editor ground; text; secondary; faint */
    uint32_t bar, bar_fg, bar_fg2;   /* activity bar, sidebar, panel, title, status */
    uint32_t border, sash;
    uint32_t tab_bg, tab_active, tab_fg, tab_fg_active, tab_border_top;
    uint32_t accent, accent_fg;
    uint32_t hover, select, select_fg, select_inactive;
    uint32_t input_bg, input_border, input_fg, placeholder;
    uint32_t widget, widget_border, widget_shadow;
    uint32_t line_num, line_num_active, line_hl;
    uint32_t sel_bg, sel_bg_inactive, word_hl, find_match, find_hl;
    uint32_t indent_guide, indent_guide_active, whitespace;
    uint32_t cursor, bracket_match;
    uint32_t error, warning, info, ok;
    uint32_t added, removed, added_line, removed_line;
    uint32_t ghost, badge, badge_fg;
    uint32_t scroll, scroll_hover;
    uint32_t button, button_fg, button2, button2_fg;
    uint32_t tok[TK_COUNT];
    uint32_t brackets[3];
} code_theme_t;

extern const code_theme_t *T;
extern const code_theme_t  code_dark, code_light;
void     code_theme_use(const code_theme_t *base); /* T: base, with the person's accent */
uint32_t code_mix(uint32_t b, uint32_t a, int t);  /* b towards a by t/256 */

/* Fonts: JetBrains Mono for code, Inter for the rest. */
extern face_t *code_face;

/* Code's glyphs (glyph.c), by name. The numbers are only names now: they
 * were the code points of the icon font Code once used. */
#define IC_FILES       0xeaf0
#define IC_SEARCH      0xea6d
#define IC_LIST_TREE   0xeb86
#define IC_CLASS       0xeb5b
#define IC_METHOD      0xea8c
#define IC_FIELD       0xeb5f
#define IC_VARIABLE    0xea88
#define IC_STRUCT      0xea91
#define IC_ENUM        0xea95
#define IC_ENUM_MEMBER 0xeb5e
#define IC_CONSTANT    0xeb5d
#define IC_KEYWORD     0xeb62
#define IC_SNIPPET     0xeb66
#define IC_TEXT        0xea93
#define IC_SYMFILE     0xeb60
#define IC_MISC        0xeb63
#define IC_NAMESPACE   0xea8b
#define IC_PROPERTY    0xeb65
#define IC_PARAMETER   0xea92
#define IC_INTERFACE   0xeb61
#define IC_CHEVRON_R   0xeab6
#define IC_CHEVRON_D   0xeab4
#define IC_CHEVRON_U   0xeab7
#define IC_CHEVRON_L   0xeab5
#define IC_CLOSE       0xea76
#define IC_DOT         0xea71
#define IC_ERROR       0xea87
#define IC_WARNING     0xea6c
#define IC_INFO        0xea74
#define IC_GEAR        0xeaf8
#define IC_TERMINAL    0xea85
#define IC_SPLIT       0xeb56
#define IC_ELLIPSIS    0xea7c
#define IC_NEW_FILE    0xea7f
#define IC_NEW_FOLDER  0xea80
#define IC_REFRESH     0xeb37
#define IC_COLLAPSE    0xeac5
#define IC_SPARKLE     0xec10
#define IC_COPILOT     0xec1e
#define IC_PLAY        0xeb2c
#define IC_RUN         0xead3
#define IC_TRASH       0xea81
#define IC_EDIT        0xea73
#define IC_CASE        0xeab1
#define IC_WORD        0xeb7e
#define IC_REGEX       0xeb38
#define IC_REPLACE     0xeb3d
#define IC_REPLACE_ALL 0xeb3c
#define IC_ARROW_UP    0xeaa1
#define IC_ARROW_DOWN  0xea9a
#define IC_ARROW_RIGHT 0xea9c
#define IC_CHECK       0xeab2
#define IC_ADD         0xea60
#define IC_CHAT        0xeac7
#define IC_SEND        0xec0f
#define IC_STOP        0xead7
#define IC_PRESERVE    0xeb2e
#define IC_FILE_CODE   0xeae9
#define IC_FILE        0xea7b
#define IC_FOLDER      0xea83
#define IC_FOLDER_OPEN 0xeaf7
#define IC_BELL        0xeaa2
#define IC_ACCOUNT     0xeb99
#define IC_CLEAR_ALL   0xeabf
#define IC_LIGHTBULB   0xea61
#define IC_COPY        0xebcc
#define IC_INSERT      0xec11
#define IC_DISCARD     0xeae2
#define IC_HISTORY     0xea82
#define IC_LAYOUT_SIDE 0xebf3
#define IC_LAYOUT_PANEL 0xebf2
#define IC_LAYOUT_RIGHT 0xebf4
#define IC_CLOSE_ALL   0xeac1
#define IC_MAXIMIZE    0xeb4c
#define IC_KEBAB       0xeb10
#define IC_WAND        0xebcf
#define IC_PASS        0xebb3
#define IC_CIRCLE      0xebb5
#define IC_SYNC        0xea77
#define IC_OUTPUT      0xeb9d
#define IC_JSON        0xeb0f
#define IC_MARKDOWN    0xeb1d
#define IC_MINUS       0xf001

/* One glyph, size pixels, centred on (cx, cy). */
void icon(canvas_t *c, uint32_t cp, int cx, int cy, int size, uint32_t color);
/* A dot, and a ring: state - chosen, unsaved, a bullet - where r was a diamond's. */
void code_dot(canvas_t *c, int cx, int cy, int r, uint32_t color);
void code_ring(canvas_t *c, int cx, int cy, int r, uint32_t color);

/* UI text: Inter at 13 for most of it, 11 for the capitals of headers. */
#define UI_SIZE 13
int  ui_text(canvas_t *c, int x, int baseline, uint32_t color, const char *s, int max_w);
int  ui_text_bold(canvas_t *c, int x, int baseline, uint32_t color, const char *s, int max_w);
int  code_text_w(const char *s);
/* The baseline that centres a line of UI text in a box from y, h high. */
int  ui_baseline(int y, int h);
/* A tiny label: 11 pixels, capitals, spaced (DESIGN.md 4). Its width. */
int  code_caps(canvas_t *c, int x, int baseline, uint32_t color, const char *s);
int  code_caps_w(const char *s);
/* A field's ground and edge, Facet's: focused, the accent's bar inside. */
void code_field_frame(canvas_t *c, rect_t r, int focused);

/* -- jobs: work on a task of its own ------------------------------------------------------- */

/* A job is shared by the desktop and its task. The task sets done when it
 * has finished; if the desktop gave up on it meanwhile (orphan), the task
 * frees it instead. Both look at the flags with preemption off. */
typedef struct code_job {
    volatile int done, orphan, cancel;
    void (*run)(struct code_job *j);  /* on the task */
    void (*free)(struct code_job *j); /* what it holds, not the job */
    void *data;
} code_job_t;

int  job_start(code_job_t *j, const char *name, int prio); /* 0 if no task could be made */
/* Done with it: freed now, or by its task when it ends. */
void job_release(code_job_t *j);
void code_wake(void); /* from any task: the desktop's tick should look again */

/* -- the text ------------------------------------------------------------------------------- */

/* A gap buffer: the text in one block with a hole at the place being
 * edited, so typing moves nothing but the hole. Lines are kept as the
 * offsets they start at. Offsets are bytes of UTF-8, in the text as if
 * the gap were not there. */
typedef struct {
    char     *a;
    uint32_t  cap, gs, ge; /* the gap is [gs, ge) of a */
    uint32_t  len;
    uint32_t *ls;          /* where each line starts */
    int       nlines, lcap;
    uint32_t  version;     /* every change */
} buf_t;

int      buf_init(buf_t *b, const char *text, uint32_t len);
void     buf_free(buf_t *b);
int      buf_insert(buf_t *b, uint32_t off, const char *s, uint32_t n); /* 0 if out of memory */
void     buf_delete(buf_t *b, uint32_t off, uint32_t n);
char     buf_at(const buf_t *b, uint32_t off);
void     buf_copy(const buf_t *b, uint32_t off, uint32_t n, char *out);
char    *buf_dup(const buf_t *b, uint32_t off, uint32_t n); /* kmalloc'd, NUL ended */
uint32_t buf_line_start(const buf_t *b, int line);
uint32_t buf_line_end(const buf_t *b, int line); /* before its \n */
int      buf_line_of(const buf_t *b, uint32_t off);
/* The line's bytes in one piece, valid until the text changes (the gap is
 * moved out of the way if need be). */
const char *buf_line(buf_t *b, int line, int *n);

/* -- documents ------------------------------------------------------------------------------ */

typedef struct {
    uint32_t a, h; /* anchor and head: the head is where the cursor is */
    int32_t  col;  /* the visual column up and down aim for; -1 none */
} sel_t;

static inline uint32_t sel_min(const sel_t *s)
{
    return s->a < s->h ? s->a : s->h;
}

static inline uint32_t sel_max(const sel_t *s)
{
    return s->a > s->h ? s->a : s->h;
}

typedef struct {
    uint32_t off, ndel, nins;
    char    *del, *ins;
} edit_t;

#define EK_NONE   0
#define EK_TYPE   1 /* typing: a run of it undoes as one */
#define EK_DELETE 2
#define EK_OTHER  3

typedef struct {
    edit_t *e;
    int     n, cap;
    sel_t  *before, *after;
    int     nbefore, nafter;
    int     kind;
    size_t  bytes;
    uint32_t id;    /* the text it leaves: a document is clean at its saved id */
} txn_t;

/* A problem: from cc, or another source. */
#define SEV_ERROR   1
#define SEV_WARNING 2
#define SEV_INFO    3

typedef struct {
    uint32_t a, b; /* the range, mapped through edits */
    int      line, col;
    int      sev;
    char     msg[200];
} diag_t;

typedef struct {
    int start, end; /* lines: the first, which stays shown, and the last hidden */
} fold_t;

typedef struct {
    uint32_t lex;   /* the tokenizer's state at the start of the line */
    int16_t  depth; /* how deep in brackets */
} lstate_t;

typedef struct doc {
    char     path[VFS_PATH_MAX]; /* "" while untitled */
    char     name[VFS_NAME_MAX];
    int      untitled;           /* Untitled-n */
    buf_t    b;
    int      lang;
    int      crlf;               /* lines end in \r\n on disk */
    int      tab_size, spaces;   /* as detected, or the settings' */
    uint32_t saved_id;           /* the history's top when it was saved */
    int      untitled_dirty;
    int      refs;               /* tabs showing it */

    txn_t   *undo, *redo;
    int      nundo, nredo, capundo, capredo;
    size_t   undo_bytes;
    int      merge;              /* the last transaction may take more typing */
    int      last_kind;
    uint64_t last_ms;
    int      in_txn;

    lstate_t *ls;                /* the tokenizer's state at each line, known up to ls_valid */
    int       ls_cap, ls_valid;

    fold_t   *folds;             /* what can be folded, by brackets or indentation */
    int       nfolds;
    uint32_t  folds_version;     /* b.version they were found for */
    int      *collapsed;         /* first lines of the folded ones, sorted */
    int       ncollapsed, capcollapsed;

    diag_t   *diags;
    int       ndiags;
    uint32_t  diag_version;      /* b.version they came from */
    uint64_t  diag_due;          /* when to ask cc again, after typing stops */

    uint64_t  mtime;
    int       deleted;           /* the file went away from under it */
    int       binary;            /* not shown: NULs or not UTF-8 */
    int       large;             /* too big for the slower features */
    char     *original;          /* the text as it was opened or saved: for diffs */
    uint32_t  original_len;
    uint32_t  indexed_version;
} doc_t;

doc_t *doc_open(const char *path, char *why, size_t cap); /* read from disk; NULL and why */
doc_t *doc_new_untitled(void);
doc_t *doc_find(const char *path);                         /* one already open */
void   doc_release(doc_t *d);                              /* a tab let it go */
int    doc_save(doc_t *d, char *why, size_t cap);          /* 1 on success */
int    doc_save_async(doc_t *d, char *why, size_t cap);    /* a large file, by a task: 1 if started */
int    doc_saving(const doc_t *d);
void   doc_save_tick(void);
#define SAVE_ASYNC (256u << 10) /* larger than this, a file is saved by a task */
int    doc_dirty(const doc_t *d);
int    doc_reload(doc_t *d);                               /* from disk, as an edit that can be undone */
void   doc_set_lang(doc_t *d, int lang);
int    doc_open_anyway(doc_t *d);                          /* a binary file, read as text after all */
void   doc_lines_moved(doc_t *d, int line, int delta);     /* folds after line move by delta lines */
char  *doc_text(doc_t *d, uint32_t *len);                  /* the whole text, kmalloc'd */
uint32_t doc_len(const doc_t *d);

/* Every open document, for search, the index and the rest. */
#define DOCS_MAX 64
extern doc_t *docs[DOCS_MAX];
extern int    ndocs;

/* Edits: begin, replace as many times as needed, end. A transaction of
 * typing continues the last one if nothing happened in between. */
struct view;
void doc_begin(doc_t *d, int kind, struct view *v);
void doc_replace(doc_t *d, uint32_t off, uint32_t ndel, const char *ins, uint32_t nins);
void doc_end(doc_t *d, struct view *v);
void doc_break(doc_t *d); /* the next edit starts a transaction of its own */
int  doc_undo(doc_t *d, struct view *v);
int  doc_redo(doc_t *d, struct view *v);
/* A whole replacement, as one transaction: for reloads, formatting and Claude. */
void doc_set_text(doc_t *d, struct view *v, const char *text, uint32_t len);

/* Where an offset goes when an edit replaces ndel bytes at off with nins. */
static inline uint32_t pos_map(uint32_t p, uint32_t off, uint32_t ndel, uint32_t nins, int after)
{
    if (p < off || (p == off && !after)) {
        return p;
    }
    if (p >= off + ndel) {
        return p - ndel + nins;
    }
    return after ? off + nins : off;
}

/* The tokenizer's state at the start of a line, and the bracket depth. */
lstate_t doc_lstate(doc_t *d, int line);
void     doc_folds_update(doc_t *d);
int      doc_fold_at(doc_t *d, int line);  /* the foldable range starting on line, or -1 */
int      doc_is_collapsed(const doc_t *d, int line);
void     doc_toggle_fold(doc_t *d, int line, int on); /* on: 1 fold, 0 unfold, -1 toggle */
int      doc_line_hidden(const doc_t *d, int line);   /* inside a fold */

/* -- languages ------------------------------------------------------------------------------- */

enum {
    LANG_PLAIN, LANG_C, LANG_PYTHON, LANG_JS, LANG_TS, LANG_JSON, LANG_LUA, LANG_MARKDOWN, LANG_HTML, LANG_CSS,
    LANG_SHELL, LANG_MAKE, LANG_ASM, LANG_COUNT
};

typedef struct {
    const char *name;           /* as the status bar shows it */
    const char *id;             /* for settings and fences: "c", "python" */
    const char *line_comment;   /* NULL if none */
    const char *block_open, *block_close;
    const char *closers;        /* pairs to close as they are typed: "()[]{}\"\"''" */
    int         indent_colon;   /* a line ending in : opens a block (Python) */
    int         fold_indent;    /* folds by indentation rather than brackets */
    int         words_case;     /* keywords are case-blind (asm) */
    const char *const *keywords; /* for completion */
} lang_t;

extern const lang_t langs[LANG_COUNT];
int  lang_for_path(const char *path, const char *first_line);
int  lang_by_id(const char *id);

typedef struct {
    uint16_t x, n;
    uint8_t  k;
} tok_t;

#define TOKS_MAX 600
/* A line of a language: its tokens, and the state after it from the state
 * before. Tokens cover the line without gaps. Returns how many. */
int lang_tokenize(int lang, const char *s, int n, uint32_t *state, tok_t *t, int max);

/* -- regular expressions ------------------------------------------------------------------- */

#define RX_ICASE 1
#define RX_WORD  2 /* whole words */
#define RX_LIT   4 /* the pattern is plain text */

typedef struct rx rx_t;
rx_t *rx_compile(const char *pat, int flags, char *err, size_t cap);
void  rx_free(rx_t *r);
/* The first match in s[from, n): 1 and its span (and the groups'). */
int   rx_search(rx_t *r, const char *s, int n, int from, int *ms, int *me);
int   rx_groups(const rx_t *r, int *gs, int *ge, int max); /* of the last match */
/* The replacement for the last match: $1 and $& filled in. */
int   rx_expand(const rx_t *r, const char *s, const char *rep, char *out, int cap);

/* -- the editor ---------------------------------------------------------------------------- */

/* A region of rows that is not the text: deleted lines of a diff, the box
 * of an inline edit, a peek at a definition. Shown above its line. */
#define ZONE_DELETED 1
#define ZONE_PROMPT  2
#define ZONE_PEEK    3
#define ZONE_GHOST   4 /* the lines of a suggestion after its first */

typedef struct {
    int   line, rows, kind;
    void *data;
} zone_t;

#define VIEW_TEXT     0
#define VIEW_SETTINGS 1

typedef struct view {
    int      kind;
    doc_t   *doc;
    sel_t   *sel;
    int      nsel, capsel, primary;
    int64_t  scroll_y, target_y; /* pixels */
    int      scroll_x, target_x;
    rect_t   r;                  /* the text area, last drawn: content coordinates */
    rect_t   area;               /* the whole editor: gutter, text, minimap */
    int      gutter_w;
    int      rows_visible;

    /* Rows, when they are not lines one to one: wrapping, folds, zones. */
    int     *first_row; /* nlines + 1 */
    int      nrows, map_cap;
    uint32_t map_version;
    int      map_dirty, map_wrap;
    zone_t   zones[8];
    int      nzones;

    int      drag;               /* the mouse selecting: 1 chars, 2 words, 3 lines, 4 a box */
    sel_t    drag_from;
    int      box_line0, box_col0;
    uint64_t blink_t0;
    int      preview;            /* a preview tab: replaced by the next one opened */
    int      pinned_col;
    int      hover_line;         /* the gutter's fold chevrons show while over it */
} view_t;

view_t *view_new(doc_t *d);
void    view_free(view_t *v);
void    view_draw(view_t *v, canvas_t *c, rect_t r, int focused);
int     view_key(view_t *v, const gui_event_t *e);   /* 1 if it was taken */
void    view_mouse(view_t *v, const gui_event_t *e, int mods);
void    view_wheel(view_t *v, int notches, int horizontal);
int     view_tick(view_t *v, uint64_t now);           /* 1: draw again (scrolling) */
void    view_reveal(view_t *v, int center);
void    view_goto(view_t *v, int line, int col, int center);
void    view_select(view_t *v, uint32_t a, uint32_t h);
void    view_set_sel(view_t *v, const sel_t *s, int n);
void    view_normalize(view_t *v);
void    view_edited(view_t *v, uint32_t off, uint32_t ndel, uint32_t nins); /* map cursors */
int     view_line_of_y(view_t *v, int y, int *seg);
uint32_t view_offset_at(view_t *v, int x, int y);
int     view_cursor_xy(view_t *v, uint32_t off, int *x, int *y); /* content coordinates; 0 if not shown */
void    view_insert_text(view_t *v, const char *s, uint32_t n, int kind); /* at every cursor */
void    view_word_at(view_t *v, uint32_t off, uint32_t *a, uint32_t *b);
int     view_col_of(view_t *v, int line, uint32_t off);
uint32_t view_off_of_col(view_t *v, int line, int col);
void    view_layout_dirty(view_t *v);
int     view_add_zone(view_t *v, int line, int rows, int kind, void *data);
void    view_clear_zones(view_t *v, int kind);
void    view_copy(view_t *v, int cut);
void    view_paste(view_t *v);
void    view_find_next(view_t *v, int back);
void    view_command(view_t *v, int cmd);

/* Editor commands, for the palette and the keys. */
enum {
    VC_UNDO = 1, VC_REDO, VC_SELECT_ALL, VC_COPY, VC_CUT, VC_PASTE, VC_DELETE_LINE, VC_MOVE_UP, VC_MOVE_DOWN,
    VC_COPY_UP, VC_COPY_DOWN, VC_INSERT_BELOW, VC_INSERT_ABOVE, VC_COMMENT, VC_BLOCK_COMMENT, VC_INDENT,
    VC_OUTDENT, VC_ADD_NEXT, VC_ADD_ALL, VC_CURSOR_UP, VC_CURSOR_DOWN, VC_FOLD, VC_UNFOLD, VC_FOLD_ALL,
    VC_UNFOLD_ALL, VC_JUMP_BRACKET, VC_EXPAND_LINE, VC_TRIM, VC_UPPER, VC_LOWER, VC_DUP_SEL, VC_SORT,
    VC_JOIN, VC_TRANSPOSE, VC_CURSORS_AT_ENDS,
};

/* Measures of the editor: the code font's size, its cell and line. */
typedef struct {
    int     size, line_h, ascent;
    int32_t cell26; /* the width of a character, 26.6 */
    int     cell;   /* rounded */
} metrics_t;
extern metrics_t M;
void metrics_update(int size);

/* -- text fields ---------------------------------------------------------------------------- */

typedef struct {
    char *s;
    int   n, cap;
    int   cur, anchor;
    int   scroll;
    int   multi;   /* Enter is a new line (Shift+Enter in the chat) */
    int   mono;
    const char *placeholder;
    int   secret;  /* shown as dots: an API key */
} field_t;

void field_init(field_t *f, int cap);
void field_free(field_t *f);
void field_set(field_t *f, const char *s);
int  field_key(field_t *f, const gui_event_t *e); /* 1 if taken; Enter and Escape are not */
void field_draw(field_t *f, canvas_t *c, rect_t r, int focused);
int  field_height(field_t *f, int width, int max_lines); /* for the chat's input, which grows */
void field_click(field_t *f, rect_t r, int x, int y, int shift);

/* -- the workbench --------------------------------------------------------------------------- */

#define GROUPS_MAX 2
#define TABS_MAX   32

typedef struct {
    view_t *tab[TABS_MAX];
    int     n, cur;
    int     mru[TABS_MAX]; /* tab indexes, most recent first */
    rect_t  r;
} group_t;

/* What has the keys. */
enum { F_EDITOR, F_SIDEBAR, F_PANEL, F_CHAT, F_QUICK, F_FIND, F_DIALOG, F_INLINE, F_RENAME, F_SETTINGS };

/* Mouse targets: drawn, then hit-tested, in one list. */
typedef struct {
    rect_t r;
    int    id, a, b;
    int    cursor;
} hit_t;

#define HITS_MAX 1200

/* Settings, as in ~/.config/code/settings. */
typedef struct {
    int  theme;       /* 0 follows the desktop, 1 dark, 2 light */
    int  font_size;
    int  tab_size;
    int  spaces;
    int  wrap;
    int  minimap;
    int  whitespace;  /* 0 none, 1 in selections, 2 all */
    int  line_numbers;
    int  auto_save;   /* 0 off, 1 after a second, 2 on focus change */
    int  trim_on_save;
    int  final_newline;
    int  ai_complete;
    int  bracket_colors;
    int  guides;
    int  blink;
    int  smooth;
    int  diagnostics;
    int  sticky_scroll;
} settings_t;

extern settings_t S;
void settings_read(void);
void settings_write(void);

/* The find widget, one per window, over the editor that has it. */
typedef struct {
    int     open, replace;
    field_t q, r;
    int     focus_r;          /* the replace field has the keys */
    int     icase, word, regex, preserve;
    rx_t   *rx;
    char    error[64];
    int     count, current;   /* matches, and which is selected (1-based) */
    uint32_t version;         /* of the text the count is for */
    uint32_t *starts, *ends;  /* the matches, for the scrollbar and drawing */
    int     nmatch, capmatch;
    view_t *view;
} find_t;

/* The quick input: the palette, Quick Open and the rest. */
typedef struct {
    char    label[160];
    char    detail[160];
    char    keys[32];
    uint32_t icon;
    int     a, b;            /* for the one who opened it */
    int     score;
    uint8_t hl[64];          /* letters matched, as offsets into label */
    int     nhl;
    int     separator;       /* a line above it, with detail as its label */
} qitem_t;

#define QUICK_CMDS    1
#define QUICK_FILES   2
#define QUICK_LINE    3
#define QUICK_SYMBOL  4
#define QUICK_PICK    5 /* a list given by the one who asked */
#define QUICK_FOLDER  6
#define QUICK_INPUT   7 /* a line of text: a name, a path */
#define QUICK_WSYMBOL 8

typedef struct {
    int      open, mode;
    field_t  f;
    qitem_t *items;
    int      n, cap, sel, top;
    char     title[96];
    char     prompt[160];
    void   (*pick)(int a, int b, const char *text);
    int      pick_ctx;
} quick_t;

/* A modal question: Save, Don't Save, Cancel. */
typedef struct {
    int  open;
    char title[160], text[256];
    const char *buttons[3];
    int  nbuttons, primary;
    void (*answer)(int button, int ctx);
    int  ctx;
} dialog_t;

typedef struct {
    char     text[200];
    int      sev;
    uint64_t until;
    const char *action;
    void   (*act)(void);
} toast_t;

/* The sidebar's views. */
#define SIDE_EXPLORER 0
#define SIDE_SEARCH   1
#define SIDE_OUTLINE  2
#define SIDE_CLAUDE   3
#define SIDE_RUN      4

/* The panel's. */
#define PANEL_PROBLEMS 0
#define PANEL_OUTPUT   1
#define PANEL_TERMINAL 2
#define PANEL_REFS     3

typedef struct code {
    window_t *w;
    int       cw, ch;            /* the content's size */
    char      folder[VFS_PATH_MAX];

    group_t   groups[GROUPS_MAX];
    int       ngroups, active;   /* the group in front */
    int       split_x;           /* where the groups meet, in pixels from the editors' left */

    int       side, side_open, side_w;
    int       panel, panel_open, panel_h, panel_max;
    int       chat_open, chat_w;
    int       focus;

    hit_t     hits[HITS_MAX];
    int       nhits;
    int       hover_id, hover_a, hover_b;
    int       capture;           /* a drag in progress: its hit id */
    int       cap_a, cap_b, cap_x, cap_y, cap_v;
    int       mx, my;            /* the pointer */
    uint64_t  hover_since;

    find_t    find;
    quick_t   quick;
    dialog_t  dialog;
    toast_t   toasts[3];
    int       ntoasts;

    uint64_t  now;
    int       blink_on;
    uint64_t  chord_until;       /* Ctrl+K pressed: a second key may follow */
    int       zoom;
    char      clip_note[32];

    /* The light or dark look Code last drew with, to notice the desktop's change. */
    int       drawn_light;
    int       closing_after_save;
} code_t;

extern code_t *C;

void code_redraw(void);
void code_toast(int sev, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void code_toast_action(int sev, const char *action, void (*act)(void), const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
view_t *code_view(void);            /* the editor in front, or NULL */
doc_t  *code_doc(void);
void    code_focus(int f);
void    code_open_file(const char *path, int line, int col, int preview); /* in the active group */
void    code_open_folder(const char *path);
void    code_close_tab(int g, int i, int force);
void    code_status_changed(void);
void    code_dialog(const char *title, const char *text, const char *b0, const char *b1, const char *b2,
                    void (*answer)(int button, int ctx), int ctx);
int     hit_add(rect_t r, int id, int a, int b, int cursor);
int     hit_hover(int id, int a, int b); /* is the pointer over this one */
void    code_display_path(const char *abs, char *out, size_t cap); /* relative to the folder, or ~ */
void    code_doc_edited(doc_t *d, uint32_t off, uint32_t ndel, uint32_t nins);
void    code_run_command(const char *id);
void    code_settings_changed(void);
void    code_reveal_in_explorer(const char *path);

/* -- the parts --------------------------------------------------------------------------------- */

/* palette.c */
void quick_open(int mode, const char *initial);
void quick_pick(const char *title, const qitem_t *items, int n, void (*pick)(int a, int b, const char *text));
void quick_input(const char *title, const char *prompt, const char *initial,
                 void (*done)(int a, int b, const char *text), int ctx);
void quick_close(void);
void quick_draw(canvas_t *c);
int  quick_key(const gui_event_t *e);
void quick_mouse(const gui_event_t *e, int id, int a);
int  fuzzy_score(const char *pat, const char *s, uint8_t *hl, int *nhl);
void quick_tick(void);
void quick_mru(int back);
void quick_files_ready(void);
void quick_note_opened(const char *path);
int  code_reopen_closed(void);

/* side.c */
void side_draw(canvas_t *c, rect_t r);
int  side_key(const gui_event_t *e);
void side_mouse(const gui_event_t *e, int id, int a, int b);
void side_tick(void);
void explorer_set_root(const char *path);
void explorer_reveal(const char *path);
void explorer_refresh(void);
void search_focus(const char *initial);
void outline_draw(canvas_t *c, rect_t r);
void side_files(char ***paths, int *n); /* every file in the folder, for Quick Open: walked on a task */
void side_files_invalidate(void);

/* panel.c */
int  run_describe(doc_t *d, char *out, size_t cap); /* what F5 will do; 0 if nothing */
int  run_have(const char *what);                    /* a language's tool exists */
void run_file(void);
void run_build(void);
void panel_draw(canvas_t *c, rect_t r);
int  panel_key_raw(const input_event_t *ev); /* the terminal's keys */
int  panel_key(const gui_event_t *e);
void panel_mouse(const gui_event_t *e, int id, int a, int b);
void panel_tick(void);
void panel_show(int which);
void terminal_new(void);
void panel_terminal_run(const char *line);      /* typed into the terminal, which is shown */
void terminals_close_all(void);
void output_append(const char *s, size_t n);
void refs_show(const char *title, const char *word);
void panel_refs_set(const char *title, void *locs, int n); /* loc_t, kmalloc'd: the panel keeps them */
int  cc_has_syntax_only(void);
int  panel_terminal_focused(void);

/* diag.c */
void diag_tick(void);
void diag_request(doc_t *d, int now);
int  diag_counts(int *errors, int *warnings);
void diag_goto_next(int back);
const diag_t *diag_at(doc_t *d, uint32_t off);
int  cc_has_run(void); /* cc -run exists */

/* intel.c */
void intel_tick(void);
void intel_doc_changed(doc_t *d);
void intel_doc_edited(doc_t *d, uint32_t off, uint32_t ndel, uint32_t nins);
int  intel_typed(view_t *v, const char *s);  /* after a character is typed: completion and signatures */
int  intel_key(view_t *v, const gui_event_t *e); /* the popup's keys; 1 if taken */
void intel_draw(view_t *v, canvas_t *c);
void intel_close(void);
int  intel_open(void);
void intel_trigger(view_t *v, int manual);
void intel_hover(view_t *v, uint32_t off, int x, int y);
void intel_hover_clear(void);
int  intel_definition(view_t *v, uint32_t off, int peek);
void intel_references(view_t *v);
void intel_rename(view_t *v);
int  intel_rename_key(const gui_event_t *e);
void intel_mouse(const gui_event_t *e, int id, int a);
void intel_peek_draw_zone(view_t *v, canvas_t *c, zone_t *z, rect_t r);
void intel_show_problem(view_t *v, const diag_t *g);
void editor_context_menu(int sx, int sy);
void intel_outline(doc_t *d, void (*emit)(const char *name, const char *detail, int kind, int line, int depth, void *ctx),
                   void *ctx);
void intel_workspace_symbols(qitem_t **items, int *n); /* kmalloc'd */
const char *intel_symbol_path(int index);
int  snippet_key(view_t *v, const gui_event_t *e);
void snippet_edited(doc_t *d, uint32_t off, uint32_t ndel, uint32_t nins);
uint32_t kind_icon(int kind);
uint32_t kind_color(int kind);

/* ai.c */
void ai_init(void);
void ai_tick(void);
void ai_typed(view_t *v);             /* a pause after typing may bring a completion */
int  ai_ghost_key(view_t *v, const gui_event_t *e); /* Tab, Escape, Ctrl+Right on a suggestion */
int  ai_ghost_draw(view_t *v, canvas_t *c, int line, int x, int y); /* its first line's width */
int  ai_ghost_line(view_t *v);         /* the line a suggestion shows on, or -1 */
void ai_ghost_clear(void);
void ai_inline_edit(view_t *v, const char *instruction);
void ai_inline_open(view_t *v);
void ai_inline_cancel(void);
int  ai_inline_key(const gui_event_t *e);
void ai_mouse(const gui_event_t *e, int id, int a);
void ai_inline_draw_zone(view_t *v, canvas_t *c, zone_t *z, rect_t r);
void ai_diff_draw_zone(view_t *v, canvas_t *c, zone_t *z, rect_t r);
void ai_ghost_draw_zone(view_t *v, canvas_t *c, zone_t *z, rect_t r);
int  ai_diff_line_kind(doc_t *d, int line); /* 1 added, in a diff waiting for an answer */
void ai_diff_accept(int yes);
int  ai_diff_pending(void);
void ai_command(const char *what);     /* explain, fix, comments, tests, summary */
void ai_fix_diag(view_t *v, const diag_t *dg);
void ai_apply_code(const char *code, size_t n, int how); /* 0 insert, 1 apply */
int  ai_status(char *out, size_t cap); /* 0 off, 1 ready, 2 busy, 3 error */
int  ai_signed_in(void);
claude_config_t *ai_config(void);
void ai_config_saved(void);
void ai_doc_edited(doc_t *d, uint32_t off, uint32_t ndel, uint32_t nins);

/* chat.c */
void chat_draw(canvas_t *c, rect_t r);
int  chat_key(const gui_event_t *e);
void chat_mouse(const gui_event_t *e, int id, int a, int b);
void chat_tick(void);
void chat_show(int on);
void chat_ask(const char *prompt, int with_file, int with_sel);
void chat_folder_changed(void);
void chat_wheel(int n);
/* The connect sheet (connect.c), over the whole window while it is up. */
void chat_show_signin(void);
int  chat_connect_up(void);
void chat_connect_draw(canvas_t *c);
int  chat_connect_event(const gui_event_t *e); /* 1: it was the sheet's */
int  chat_connect_tick(void);                   /* 1: something to draw */

/* Markdown, drawn: the chat's. Returns the height taken. */
typedef struct {
    int x, y, w;
    int measure; /* only measure */
    int block_base;
    int (*code_button)(int block, int which, rect_t r); /* hit regions for a code block's buttons */
} md_ctx_t;
int chat_md_draw(canvas_t *c, const char *s, size_t n, md_ctx_t *m);
int md_code_block(const char *s, size_t n, int which, const char **code, size_t *len, char *lang, size_t lcap);

/* Hit ids, all of them, so they do not collide. */
enum {
    H_NONE,
    H_ACTIVITY, H_ACTIVITY_GEAR, H_ACTIVITY_ACCOUNT, H_SIDE_SASH, H_SIDE_ACTION, H_SIDE_ROW, H_SIDE_SECTION,
    H_SIDE_FIELD, H_SIDE_TOGGLE, H_SIDE_SCROLL, H_SIDE_BUTTON, H_SIDE_RESULT,
    H_TAB, H_TAB_CLOSE, H_TABS_ACTION, H_TABS_EMPTY, H_GROUP_SASH, H_CRUMB,
    H_EDITOR, H_GUTTER, H_FOLD, H_MINIMAP, H_VSCROLL, H_HSCROLL,
    H_FIND_FIELD, H_FIND_TOGGLE, H_FIND_BUTTON,
    H_PANEL_SASH, H_PANEL_TAB, H_PANEL_ACTION, H_PANEL_BODY, H_PANEL_ROW, H_TERM_TAB,
    H_STATUS, H_QUICK_ITEM, H_QUICK_FIELD, H_DIALOG_BUTTON, H_TOAST, H_TOAST_ACTION,
    H_CHAT_SASH, H_CHAT_ACTION, H_CHAT_INPUT, H_CHAT_SEND, H_CHAT_CODE, H_CHAT_BODY, H_CHAT_CHIP, H_CHAT_MODEL,
    H_CHAT_KEY, H_CHAT_LINK, H_CHAT_MENTION,
    H_INLINE_FIELD, H_INLINE_BUTTON, H_DIFF_BUTTON, H_SUGGEST_ROW, H_SETTINGS, H_WATERMARK, H_PEEK,
};

/* Status bar items. */
enum { ST_PROBLEMS, ST_LINECOL, ST_INDENT, ST_ENCODING, ST_EOL, ST_LANG, ST_CLAUDE, ST_BELL, ST_RUN, ST_BRANCH };

/* find.c */
void find_open(int replace);
void find_go(int back);
int  find_key(const gui_event_t *e);
void find_draw(canvas_t *c, view_t *v);
void find_mouse(const gui_event_t *e, int id, int a);

/* app_code.c, for the parts */
void     code_widget_box(canvas_t *c, rect_t r); /* a floating card: shadow, ink-2, edge, cut corners */
void     code_button(canvas_t *c, rect_t b, const char *label, int primary, int hover);
uint32_t code_file_icon(const char *name, uint32_t *color);
void     code_settings_view(void);
void     code_activate_view(view_t *v);
int      code_mru_views(view_t **out, int max);
void     code_cmd_save(void);
void     code_cmd_save_as(void);
void     code_cmd_save_all(void);
void     code_cmd_new(void);
void     code_cmd_split(void);
void     code_cmd_close(void);
void     code_cmd_close_all(void);
void     code_cmd_zoom(int by);
void     code_cmd_toggle_side(void);
void     code_cmd_toggle_panel(void);
void     code_cmd_maximize_panel(void);
extern uint64_t code_draw_ns, code_key_ns;
void     code_bench(void);

/* view.c, for the workbench */
void view_scroll_to_y(view_t *v, rect_t track, int y, int minimap);
int  view_drag_scroll(view_t *v, int y);
int  view_drag_text(uint32_t *at);

/* Small things many parts want. */
int      utf8_next(const char *s, int n, int i);
int      utf8_prev(const char *s, int i);
int      is_word(unsigned char c);
const char *base_name(const char *path);
void     path_dir(const char *path, char *out, size_t cap);
uint64_t code_now(void);
int      lower_c(int c);
int      starts_with(const char *s, const char *p);
int      ends_with(const char *s, const char *tail);
void     clipboard_set(const char *s, size_t n);
const char *clipboard_get(size_t *n);

/* Settings' page, drawn in an editor's place. */
void settings_draw(canvas_t *c, rect_t r);
void settings_mouse(const gui_event_t *e, int id, int a, int b);
int  settings_key(const gui_event_t *e);
void settings_open(void);

#endif /* NYRF_GUI_CODE_H */
