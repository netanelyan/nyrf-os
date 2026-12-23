/* The terminal: a VT-style terminal emulator drawing straight into the
 * framebuffer, mirrored to the serial line.
 *
 * It understands enough of what xterm does for a modern interactive shell
 * and full-screen programs to work unchanged:
 *
 *   text       UTF-8, drawn from the Spleen bitmap fonts in three sizes, with
 *              Powerline separators, block elements, braille and rounded box
 *              corners drawn as anti-aliased shapes (kernel/term/glyph.c)
 *   colour     the 16 theme colours, the xterm 256-colour palette, and 24-bit
 *              truecolor; bold, dim, italic, underline, inverse, strikethrough
 *   cursor     addressing and movement, save/restore, show/hide, block / beam
 *              / underline styles, blinking
 *   editing    erase in line and display, insert and delete characters and
 *              lines, scrolling
 *   screens    the alternate screen for full-screen programs, and a
 *              scrollback buffer for the main one (Shift+PgUp / PgDn)
 *
 * The bottom row is a status bar outside the scrolling area, drawn from two
 * styled strings by term_status().
 *
 * Every byte written also goes out of COM1 unchanged, so a serial console
 * sees the same session - colours, Unicode and all.
 *
 * Single writer: only the shell task writes here (see shell.h), so nothing
 * locks.
 *
 * Drawing is incremental. What should be on screen and what is are kept
 * apart; a flush redraws only the cells that differ, in the rows that were
 * touched. Rows are kept one per physical page, and scrolling moves the row
 * pointers rather than the text.
 */
#ifndef NYRF_TERMINAL_H
#define NYRF_TERMINAL_H

#include <bootinfo.h>
#include <kernel/theme.h>

#include <stddef.h>
#include <stdint.h>

/* Takes over the framebuffer and lays out the grid for the default font. */
void term_init(const boot_info_t *bi);

/* -- several terminals -----------------------------------------------------
 *
 * Every function here acts on the calling task's terminal: the one in its
 * task-local slot (sched.h), which a task inherits from whoever created it.
 * term_init() makes the first, the primary; the desktop makes one for each
 * further terminal window, and the shell started for it binds to it. The
 * _of functions are for the desktop, about a terminal not its own. */
typedef struct term term_t;

term_t *term_primary(void);
term_t *term_current(void);
/* A new terminal with the primary's look, drawing nowhere yet. */
term_t *term_create(void);
void    term_destroy(term_t *t);
/* From now on this task writes to t. */
void    term_bind(term_t *t);

void           term_set_target_of(term_t *t, uint32_t *px, int w, int h, int stride);
void           term_request_target_of(term_t *t, uint32_t *px, int w, int h, int stride);
void           term_request_theme_of(term_t *t, const char *name);
void           term_request_font_of(term_t *t, const char *name);
void           term_set_damage_of(term_t *t, void (*damage)(void *ctx, int x, int y, int w, int h), void *ctx);
const theme_t *term_theme_of(const term_t *t);
const char    *term_title_of(const term_t *t);

/* -- where it draws -------------------------------------------------------
 *
 * The framebuffer, at first; under the desktop, a window's content: a w x h
 * block of 0x00RRGGBB pixels, `stride` apart. The grid is laid out again for
 * the new size with what is on screen kept - lines that no longer fit above
 * the cursor go to the scrollback - and damage(x, y, w, h) is told each
 * rectangle a redraw changed, so the desktop knows what to compose.
 *
 * term_set_target() switches at once, for the terminal's owner (the shell's
 * task, or kernel_main before there is one). From any other task,
 * term_request_target(): the shell's task makes the switch at its next
 * flush, which a KEY_RESIZE in its input queue brings about if it is idle.
 * px NULL is the framebuffer again. */
void term_set_target(uint32_t *px, int w, int h, int stride);
void term_request_target(uint32_t *px, int w, int h, int stride);
void term_set_damage(void (*damage)(void *ctx, int x, int y, int w, int h), void *ctx);
/* A theme or font for the terminal, from another task: made at the shell's
 * next flush, as term_request_target() is. */
void term_request_theme(const char *name);
void term_request_font(const char *name);
int  term_on_framebuffer(void);

/* The framebuffer's size, wherever the terminal is drawing. */
void term_display_size(int *w, int *h);

void term_write(const char *s, size_t n);
void term_puts(const char *s);
int  term_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Screen only, not mirrored: for the line editor, whose every keystroke
 * redraws the line - far more than the serial copy needs, which gets a
 * plain echo instead (see editor.c). */
void term_write_local(const char *s, size_t n);

/* Diverts all output into buf, up to cap bytes, until term_capture_end(),
 * which returns how much was written and sets *truncated if more was
 * offered than fit. For the shell's pipes. */
void   term_capture_begin(char *buf, size_t cap);
size_t term_capture_end(int *truncated);
int    term_capturing(void);

/* Draws whatever is written but not yet on screen. Output is drawn at most
 * once a frame (16 ms), so a burst of lines costs a few redraws rather than
 * one per line; whoever is about to wait - the shell, before reading a key -
 * calls this so the last of it is not left undrawn. */
void term_flush(void);

/* The text area, not counting the status bar. */
int term_cols(void);
int term_rows(void);
void term_cursor(int *row, int *col);

/* The status bar: `left` from the left edge, `right` against the right edge,
 * both with SGR colour sequences, over the theme's bar colours. Screen only,
 * never mirrored to serial. */
void term_status(const char *left, const char *right);

/* -- appearance ----------------------------------------------------------- */

/* Switches font size and lays the grid out again. The screen and scrollback
 * are cleared, since their lines were wrapped for the old width. Returns 0
 * if there is no such font. */
int         term_set_font(const char *name);
const char *term_font_name(void);
void        term_cell_size(int *w, int *h);
void        term_screen_size(int *w, int *h);

/* Recolours everything on screen, at once. Returns 0 if there is no such
 * theme. */
int            term_set_theme(const char *name);
const theme_t *term_theme(void);

/* POC 1's graded test pattern over the whole framebuffer, to check colour
 * order and stride by eye; term_redraw() then puts the terminal back. */
void term_test_pattern(void);
void term_redraw(void);

/* -- scrollback ----------------------------------------------------------- */

/* Moves the view `lines` further back into history (negative: forward).
 * Any output, and term_scroll_reset(), returns to the live screen. */
void term_scroll_view(int lines);

/* The mouse. The pointer is drawn over everything at pixel (x, y), or
 * hidden at (-1, -1); it moves on the next flush. term_cell_at() gives the
 * cell under a pixel, clamped to the text area, and returns whether the
 * pixel was inside it. */
void term_pointer(int x, int y);
int  term_cell_at(int x, int y, int *row, int *col);
int  term_alt_screen(void); /* a full-screen program is running */

/* The selection, in on-screen cells: from one cell to another, inclusive,
 * in either order. Output, or scrolling the view, ends it. The text is
 * UTF-8 with lines joined by \n and the blanks at their ends dropped; its
 * length is returned. term_word_at() gives the run of non-blank cells
 * around a cell, for a double click. */
void   term_select(int r0, int c0, int r1, int c1);
void   term_select_clear(void);
int    term_selecting(void);
size_t term_select_text(char *buf, size_t cap);
void   term_word_at(int row, int col, int *from, int *to);
void term_scroll_reset(void);
int  term_scroll_offset(void);
int  term_scrollback_lines(void);

/* -- the cursor's blink ---------------------------------------------------
 *
 * The terminal has no timer of its own; the shell calls term_blink() every
 * half second or so while it waits, and term_cursor_wake() on every key, so
 * the cursor is solid while typing and blinks when idle. */
void term_blink(void);
void term_cursor_wake(void);

/* The title last set with OSC 0 or 2, for the status bar. */
const char *term_title(void);

#endif /* NYRF_TERMINAL_H */
