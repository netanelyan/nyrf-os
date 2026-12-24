/* nysh - the nyrf shell - internals shared between its modules.
 *
 *   kernel/shell/shell.c      the main loop, running a line: history and
 *                             alias expansion, variables, ; && ||, the
 *                             command table, exit status and timing, the
 *                             status bar
 *   kernel/shell/editor.c     the line editor: cursor movement and editing
 *                             keys, syntax highlighting, autosuggestions from
 *                             history, tab completion with a menu, reverse
 *                             history search
 *   kernel/shell/prompt.c     prompt themes - the oh-my-zsh part
 *   kernel/shell/ui.c         drawing helpers: boxes, bars, sparklines
 *   kernel/shell/cmd_*.c      the commands, by group
 *
 * Everything here runs in the one shell task, which is also the terminal's
 * only writer, so none of it locks.
 */
#ifndef NYRF_NYSH_H
#define NYRF_NYSH_H

#include <stddef.h>
#include <kernel/input.h>
#include <kernel/terminal.h>
#include <stdint.h>

#define NYSH_VERSION "1.0"
#define NYSH_LINE_MAX 512
#define NYSH_ARGV_MAX 16

/* -- styling -----------------------------------------------------------------
 *
 * SGR sequences as string literals, so they concatenate at compile time:
 * term_puts(C_GREEN "ok" C_RESET). Colours are palette indices, so they
 * follow the theme. */

#define C_RESET   "\x1b[0m"
#define C_BOLD    "\x1b[1m"
#define C_DIM     "\x1b[2m"
#define C_ITALIC  "\x1b[3m"
#define C_UNDER   "\x1b[4m"
#define C_INVERSE "\x1b[7m"
#define C_NOBOLD  "\x1b[22m"
#define C_BLACK   "\x1b[30m"
#define C_RED     "\x1b[31m"
#define C_GREEN   "\x1b[32m"
#define C_YELLOW  "\x1b[33m"
#define C_BLUE    "\x1b[34m"
#define C_MAGENTA "\x1b[35m"
#define C_CYAN    "\x1b[36m"
#define C_WHITE   "\x1b[37m"
#define C_DEFAULT "\x1b[39m"
#define C_GREY    "\x1b[90m"
#define C_BRED    "\x1b[91m"
#define C_BGREEN  "\x1b[92m"
#define C_BYELLOW "\x1b[93m"
#define C_BBLUE   "\x1b[94m"
#define C_BMAGENTA "\x1b[95m"
#define C_BCYAN   "\x1b[96m"
#define C_BWHITE  "\x1b[97m"

/* -- glyphs, as UTF-8 ---------------------------------------------------------- */

#define G_PL_RIGHT      "\xEE\x82\xB0" /* U+E0B0  solid arrow right */
#define G_PL_RIGHT_THIN "\xEE\x82\xB1" /* U+E0B1 */
#define G_PL_LEFT       "\xEE\x82\xB2" /* U+E0B2  solid arrow left */
#define G_PL_LEFT_THIN  "\xEE\x82\xB3" /* U+E0B3 */
#define G_PL_ROUND_R    "\xEE\x82\xB4" /* U+E0B4  half disc, bulging right */
#define G_PL_ROUND_L    "\xEE\x82\xB6" /* U+E0B6  half disc, bulging left */
#define G_PL_SLANT_R    "\xEE\x82\xBC" /* U+E0BC  upper-left triangle */
#define G_PL_SLANT_L    "\xEE\x82\xBA" /* U+E0BA  lower-right triangle */
#define G_BRANCH        "\xEE\x82\xA0" /* U+E0A0 */
#define G_LOCK          "\xEE\x82\xA2" /* U+E0A2 */
#define G_FOLDER        "\xEE\x9C\x80" /* U+E700, drawn by glyph.c */
#define G_FILE          "\xEE\x9C\x81" /* U+E701 */
#define G_FILE_TEXT     "\xEE\x9C\x82" /* U+E702 */
#define G_CHEVRON       "\xE2\x9D\xAF" /* ❯ */
#define G_ARROW         "\xE2\x9E\x9C" /* ➜ */
#define G_CHECK         "\xE2\x9C\x94" /* ✔ */
#define G_CROSS         "\xE2\x9C\x98" /* ✘ */
#define G_BOLT          "\xE2\x9A\xA1" /* ⚡ */
#define G_STAR          "\xE2\x98\x85" /* ★ */
#define G_DOT           "\xE2\x97\x8F" /* ● */
#define G_RING          "\xE2\x97\x8B" /* ○ */
#define G_DIAMOND       "\xE2\x97\x86" /* ◆ */
#define G_TRIANGLE      "\xE2\x96\xB6" /* ▶ */
#define G_SMALL_TRI     "\xE2\x96\xB8" /* ▸ */
#define G_LAMBDA        "\xCE\xBB"     /* λ */
#define G_HOME          "\xE2\x8C\x82" /* ⌂ */
#define G_TRIGRAM       "\xE2\x98\xB0" /* ☰ */
#define G_HEART         "\xE2\x99\xA5" /* ♥ */
#define G_MIDDOT        "\xC2\xB7"     /* · */
#define G_ELLIPSIS      "\xE2\x80\xA6" /* … */
#define G_UP            "\xE2\x86\x91" /* ↑ */
#define G_DOWN          "\xE2\x86\x93" /* ↓ */
#define G_RIGHTARROW    "\xE2\x86\x92" /* → */
#define G_MICRO         "\xC2\xB5"     /* µ */
#define G_PLUSMINUS     "\xC2\xB1"     /* ± */
#define G_TIMES         "\xC3\x97"     /* × */
#define G_DEGREE        "\xC2\xB0"     /* ° */

#define G_H     "\xE2\x94\x80" /* ─ */
#define G_V     "\xE2\x94\x82" /* │ */
#define G_TL    "\xE2\x95\xAD" /* ╭ */
#define G_TR    "\xE2\x95\xAE" /* ╮ */
#define G_BR    "\xE2\x95\xAF" /* ╯ */
#define G_BL    "\xE2\x95\xB0" /* ╰ */
#define G_TEE_L "\xE2\x94\x9C" /* ├ */
#define G_TEE_R "\xE2\x94\xA4" /* ┤ */
#define G_FULL  "\xE2\x96\x88" /* █ */
#define G_SHADE "\xE2\x96\x91" /* ░ */

/* -- the command table ---------------------------------------------------------- */

/* Candidates for tab completion, with storage of their own: some are made up
 * on the spot (task IDs), so they cannot just point into a table. */
#define COMPLETION_MAX 64
typedef struct {
    int         count;
    const char *item[COMPLETION_MAX];
    const char *desc[COMPLETION_MAX];
    char        store[2048];
    int         used;
} completion_t;

void completion_add(completion_t *c, const char *item, const char *desc);

/* Completes word argi as a command or alias name: for commands that take
 * another command, such as time and watch. */
void complete_runnable(int argi, char **argv, completion_t *out);

/* Paths: the word being completed (for a completer to read), and the files
 * and directories it could become. */
const char *nysh_completing_word(void);
void        nysh_complete_path(const char *partial, completion_t *out);

typedef struct {
    const char *name;
    const char *usage;
    const char *help;
    const char *group;
    int (*fn)(int argc, char **argv);
    /* Optional: offer arguments for word `argi` (1 = the first argument). */
    void (*complete)(int argi, char **argv, completion_t *out);
    int flags; /* CMD_* */
} command_t;

/* Takes over the whole screen and reads keys until quit: its output cannot
 * go into a pipe, where nobody would see it. */
#define CMD_FULLSCREEN 1

/* -- pipes -------------------------------------------------------------------------
 *
 * In `a | b`, a's output is captured (term_capture_begin) instead of drawn,
 * and b reads it as its input - nysh_stdin, NULL outside a pipe. */
typedef struct {
    const char *data;
    size_t      len;
    int         truncated; /* a's output was more than the pipe holds */
} nysh_input_t;

extern nysh_input_t nysh_stdin;

/* Line by line through a buffer: returns the length of the line at *pos
 * (without its \n) and advances *pos, or -1 at the end. */
int text_next_line(const char *data, size_t len, size_t *pos, const char **line);

/* The visible text of a line - escape sequences removed - and for each
 * visible byte the offset it came from in the line, when `map` is not NULL.
 * Returns the visible length, at most cap - 1. */
int text_strip(const char *line, int n, char *out, int cap, uint16_t *map);

/* Writes a line with every match of `pat` in its visible text shown in
 * inverse video, clipped to `width` visible columns when width > 0. */
void text_put_highlighted(const char *line, int n, const char *pat, int icase, int width);

/* Finds `pat` in `s` (n bytes), ASCII case folded when icase. */
int text_find(const char *s, int n, const char *pat, int from, int icase);

/* Runs a full-screen pager over a buffer; returns when q is pressed. */
void nysh_page(const char *title, const char *data, size_t len);

/* -- files -------------------------------------------------------------------------
 *
 * The shell's working directory, as an absolute path, and its node. Relative
 * paths in every command are relative to it. nysh_display_path() shows a
 * path the way the prompt does: the home directory as ~. */
#define NYSH_HOME "/home/root"

const char      *nysh_cwd(void);
struct vfs_node *nysh_cwd_node(void);
int              nysh_chdir(const char *path); /* VFS_OK, or a VFS_E* */
void             nysh_display_path(const char *abs, char *out, size_t cap);

/* Runs a file's lines as commands: ~/.nyshrc at start-up, and `source`.
 * Returns the last status, or -1 if the file could not be read. */
int nysh_source(const char *path);

/* For the text commands, which read a pipe or files: the files named in
 * argv[from..] become nysh_stdin, concatenated, until nysh_input_release().
 * Returns 0, or 2 after saying what could not be read. With no files named,
 * nysh_stdin is left as it is. */
int  nysh_input_files(int argc, char **argv, int from, const char *who);
void nysh_input_release(void);

extern const command_t cmds_fs[];
extern const command_t cmds_edit[];
extern const command_t cmds_gui[];
extern const int       cmds_gui_count;
extern const command_t cmds_net[];
extern const int       cmds_net_count;
extern const command_t cmds_wifi[];
extern const int       cmds_wifi_count;
extern const command_t cmds_archive[];
extern const int       cmds_archive_count;
extern const command_t cmds_audio[];
extern const int       cmds_audio_count;
extern const command_t cmds_claude[];
extern const int       cmds_claude_count;
extern const command_t cmds_disk[];
extern const int       cmds_disk_count;
extern const command_t cmds_update[];
extern const int       cmds_update_count;
extern const command_t cmds_hw[];
extern const int       cmds_hw_count;
extern const command_t cmds_pkg[];
extern const int       cmds_pkg_count;
extern const command_t cmds_code[];
extern const int       cmds_code_count;
extern const int       cmds_edit_count;
extern const int       cmds_fs_count;

extern const command_t cmds_text[];
extern const int       cmds_text_count;

/* Each cmd_*.c exports one table; shell.c chains them. */
extern const command_t cmds_shell[];
extern const int       cmds_shell_count;
extern const command_t cmds_look[];
extern const int       cmds_look_count;
extern const command_t cmds_system[];
extern const int       cmds_system_count;
extern const command_t cmds_sched[];
extern const int       cmds_sched_count;
extern const command_t cmds_fun[];
extern const int       cmds_fun_count;

int              nysh_command_count(void);
const command_t *nysh_command_at(int i);
const command_t *nysh_command_find(const char *name);

/* -- shell state -------------------------------------------------------------- */

typedef struct {
    int      last_status;
    uint64_t last_duration_ns;
    uint64_t commands_run;
} nysh_state_t;

extern nysh_state_t nysh;

/* The prompt's look: one for every shell, so Settings can set it. */
extern int nysh_prompt_theme;

/* -- several shells -------------------------------------------------------------
 *
 * A terminal window each, a task each. The shell's code was written for one
 * and keeps its state in globals; rather than thread an instance through all
 * of it, every global that a shell keeps across a wait - its line, history,
 * directory, aliases, a full-screen command's buffers - is marked NYSH_STATE,
 * which gathers them into one region of .bss (kernel/link.ld). One lock
 * lets one shell run at a time; a shell lets it go only while it waits for a
 * key or sleeps, and the region is handed over with it: saved into the shell
 * going, loaded from the one coming. A command's scratch buffers, used
 * between two waits, need nothing. */
#define NYSH_STATE __attribute__((section(".bss.nyshstate")))

typedef struct nysh_instance nysh_instance_t;

void nysh_lock(void);
void nysh_unlock(void);

/* A new shell on terminal t, reading keys from q; its task id, or -1.
 * When its window closes (KEY_CLOSE) it ends, and calls on_exit(ctx) on its
 * way out - after the last thing it draws - to free what was made for it. */
int nysh_spawn(term_t *t, input_queue_t *q, void (*on_exit)(void *ctx), void *ctx);
/* The same, starting in dir (NULL: home), and with quiet set without the
 * banner - for a terminal inside an app, such as Code's. */
int nysh_spawn_in(term_t *t, input_queue_t *q, const char *dir, int quiet, void (*on_exit)(void *ctx), void *ctx);

/* Runs a line as if typed: expansion, sequencing, commands. Returns the last
 * command's status. */
int nysh_run_line(const char *line);

/* Ctrl+C, for commands that run a while. nysh_interrupted() checks without
 * waiting; nysh_sleep_ms() sleeps, and returns 1 early if Ctrl+C comes. Keys
 * other than Ctrl+C typed meanwhile are kept for the line editor. Once seen,
 * an interrupt stays set until the line ends, so ; and && stop too, and the
 * command should return NYSH_INTERRUPTED. */
#define NYSH_INTERRUPTED 130

/* What nysh_getkey() returns when the middle or right mouse button asks for
 * the clipboard - the last selection - to be pasted. */
#define KEY_PASTE 0x1F0

const char *nysh_clipboard(size_t *len);
/* The same clipboard, for the desktop's apps to copy into. */
void        nysh_set_clipboard(const char *s, size_t n);

/* A note in the status bar for a couple of seconds: "copied 42 characters". */
void nysh_toast(const char *text);

int  nysh_interrupted(void);
int  nysh_sleep_ms(uint64_t ms);
int  nysh_sleep_until(uint64_t tick); /* the same, to an absolute timer_ticks() */
void nysh_interrupt_clear(void);

/* Runs a line from inside a command (time, repeat, watch): ; && || and
 * pipes, but no history expansion, no OSC 133 marks - which would nest and
 * end a script's view of the outer command early - and no effect on what
 * the prompt reports as the last command's duration. */
int nysh_exec(const char *line);

/* The next key, waiting at most timeout_ms (-1: forever) while keeping the
 * status bar and the cursor blink going. Returns 0 on timeout. */
uint16_t nysh_getkey(int64_t timeout_ms);

/* Redraws the status bar now. */
void nysh_status_update(void);

/* -- plugins: features that can be switched on and off --------------------- */

#define PLUGIN_HIGHLIGHT  0  /* syntax highlighting as you type */
#define PLUGIN_SUGGEST    1  /* autosuggestions from history */
#define PLUGIN_TRANSIENT  2  /* rewrite finished prompts compactly */
#define PLUGIN_RPROMPT    3  /* the right-hand prompt */
#define PLUGIN_CORRECT    4  /* "did you mean" for unknown commands */
#define PLUGIN_COUNT      5

typedef struct {
    const char *name;
    const char *help;
} plugin_info_t;

extern const plugin_info_t plugin_info[PLUGIN_COUNT];
int  plugin_enabled(int id);
void plugin_set(int id, int on);
int  plugin_by_name(const char *name);

/* -- history -------------------------------------------------------------------- */

int         history_count(void);            /* entries held */
const char *history_get(int back);          /* 1 = the most recent */
int         history_status(int back);
uint64_t    history_number(int back);       /* its number in `history` */
void        history_add(const char *line, int status);
const char *history_by_number(uint64_t n);

/* -- aliases and variables ---------------------------------------------------------- */

const char *alias_lookup(const char *name);
int         alias_set(const char *name, const char *value);
int         alias_unset(const char *name);
int         alias_count(void);
void        alias_at(int i, const char **name, const char **value);

/* $NAME: user variables set with `export`, then the built-in ones. */
int         var_get(const char *name, char *out, size_t cap);
int         var_set(const char *name, const char *value);
int         var_count(void);
void        var_at(int i, const char **name, const char **value);

/* -- the prompt ------------------------------------------------------------------- */

typedef struct {
    char top[768];        /* printed once, above the editing line; may be empty */
    char left[512];       /* before the input, on the editing line */
    int  left_w;          /* its width in cells */
    char right[384];      /* against the right edge of the editing line */
    int  right_w;
    char transient[256];  /* what a finished prompt is rewritten to */
    int  transient_w;
} prompt_t;

typedef struct {
    const char *name;
    const char *help;
} prompt_theme_info_t;

extern const prompt_theme_info_t prompt_themes[];
extern const int                 prompt_theme_count;

void prompt_build(prompt_t *p);
int  prompt_theme_by_name(const char *name);

/* The width a prompt lays itself out to; 0 means the terminal's. Set by the
 * `prompt` gallery, which draws each theme indented. */
extern int prompt_width;

/* -- the line editor ------------------------------------------------------------ */

/* Reads one line, with the prompt and full editing. Returns its length, or
 * -1 if it was cancelled with Ctrl+C. */
int editor_read(char *buf, size_t cap);

/* Whether `word` is something that can be run - for highlighting. */
int nysh_is_runnable(const char *word, size_t len);

/* $( ... ) and $(( ... )). nysh_subst_len() is the length of the one that
 * starts at p - n bytes available - or 0 if p does not start one or it is
 * never closed: what every scanner of a line uses to step over one, so a
 * ; or | inside it does not split the line. nysh_arith() evaluates an
 * expression, returning NULL or what is wrong with it. */
int         nysh_subst_len(const char *p, int n);
const char *nysh_arith(const char *expr, int64_t *out);

/* -- drawing helpers (ui.c) --------------------------------------------------------- */

/* Cells a styled UTF-8 string occupies. */
int ui_width(const char *s);

/* "label   a · b · c", the items wrapped to the screen width, every
 * continuation line indented to `indent`. */
void ui_flow(const char *label, int indent, const char *const *items, int n);

/* Appends the UTF-8 encoding of cp to buf at *len, keeping a terminator. */
void ui_put_cp(char *buf, size_t cap, size_t *len, uint32_t cp);

/* Appends a horizontal bar `width` cells wide filled to permille/1000, in
 * eighth-cell steps, coloured `color` (an SGR string) over a dim track. */
void ui_bar(char *buf, size_t cap, size_t *len, unsigned permille, int width, const char *color);

/* Appends a sparkline of n values scaled to max, one cell each. */
void ui_sparkline(char *buf, size_t cap, size_t *len, const uint64_t *v, int n, uint64_t max);

/* Appends text row `row` (0 = top) of a braille plot `rows` rows tall: n
 * values scaled to max, two per cell, four dots of height per row. */
void ui_braille(char *buf, size_t cap, size_t *len, const uint64_t *v, int n, uint64_t max,
                int rows, int row);

/* The cursor shape the shell asks for at every prompt (DECSCUSR code). */
int nysh_cursor_shape(void);

/* Prints `lines` inside a rounded box with a title, `width` cells inside
 * (0: as wide as the widest line). */
void ui_box(const char *title, const char *const *lines, int n, int width, const char *color);

/* Draws a pixel image - rows of '#' (on) and anything else (off) - two pixel
 * rows per text row with half blocks, `scale` times larger, coloured from
 * `top` to `bottom` down a truecolor gradient. `side` lines, if any, are
 * printed to its right, one per text row. */
void ui_pixels(const char *const *rows, int nrows, int scale, uint32_t top, uint32_t bottom,
               int indent, const char *const *side, int nside);

extern const char *const nysh_logo[];
extern const int         nysh_logo_rows;

/* Formats nanoseconds as a short duration: "850 ns", "12.3 µs", "4.1 ms". */
const char *ui_duration(char *buf, size_t cap, uint64_t ns);

/* Levenshtein distance, capped - for "did you mean". */
int ui_distance(const char *a, const char *b);

/* Powerline segments. Each segment is a background and foreground palette
 * index and some text; the separators between them are drawn in the colours
 * of the segments either side, which is the whole trick of the style.
 *
 *   pl_seg()   left to right, separators pointing right
 *   pl_rseg()  for the right-hand side, separators pointing left
 *   pl_end()   closes a left-hand run against the default background */
#define PL_ARROW 0
#define PL_ROUND 1
#define PL_SLANT 2

/* Colours, besides palette indices 0-255:
 *   PL_AUTO      text in the theme's background colour - what reads on any
 *                saturated segment, light theme or dark
 *   PL_FG        the theme's foreground
 *   PL_SURFACE   a neutral panel, blended from the theme's own fg and bg
 *   PL_SURFACE2  a stronger one
 *   PL_NONE      the default background (internal: no segment yet) */
#define PL_NONE     -1
#define PL_AUTO     -2
#define PL_FG       -3
#define PL_SURFACE  -4
#define PL_SURFACE2 -5

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
    int    bg;     /* the current segment's background, -1 before the first */
    int    style;
} pl_t;

void pl_init(pl_t *p, char *buf, size_t cap, int style);
void pl_seg(pl_t *p, int bg, int fg, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
void pl_rseg(pl_t *p, int bg, int fg, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
void pl_end(pl_t *p);
void pl_rend(pl_t *p); /* closes a right-hand run: the rounded style's cap */
void pl_text(pl_t *p, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#endif /* NYRF_NYSH_H */
