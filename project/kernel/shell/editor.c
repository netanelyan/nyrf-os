/* The line editor. See include/kernel/nysh.h.
 *
 * The approach is the one zsh's own line editor takes: keep the line in a
 * buffer, and after every key redraw the whole editing area from its start -
 * prompt, highlighted text, the grey suggestion, the completion menu - then
 * put the cursor back where it belongs. Redrawing everything is what makes
 * syntax highlighting simple: the colour of a word can change because of a
 * key pressed at the other end of the line, and a full redraw never has to
 * work out which cells that touched. The terminal's diffing then keeps the
 * cost to the cells that really changed.
 *
 * The editing area can wrap over several screen rows. Positions are tracked
 * as a linear cell index from the start of the prompt line, and converted to
 * rows and columns with the terminal's width, so all cursor movement is
 * relative - which is also why the same output works on a serial terminal of
 * the same width.
 */

#include <kernel/nysh.h>
#include <kernel/fmt.h>
#include <kernel/proc.h>
#include <kernel/vfs.h>
#include <kernel/input.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/terminal.h>

#include <stdarg.h>

static NYSH_STATE char  *buf;
static NYSH_STATE size_t cap;
static NYSH_STATE int    len, pos;

static NYSH_STATE prompt_t prompt;
static NYSH_STATE int      cursor_row;   /* the cursor's row, relative to the editing line's first */
static NYSH_STATE int      top_lines;    /* rows the prompt's top part took */

/* Autosuggestion: the rest of the line it would complete to. */
static NYSH_STATE char suggestion[NYSH_LINE_MAX];
static NYSH_STATE int  sugg_len;

/* History navigation. */
static NYSH_STATE int  hist_back;
static NYSH_STATE char saved_line[NYSH_LINE_MAX];
static NYSH_STATE char hist_prefix[NYSH_LINE_MAX];

/* The completion menu. */
static NYSH_STATE completion_t comp;
static NYSH_STATE int          menu_active;
static NYSH_STATE int          menu_sel;
static NYSH_STATE int          menu_word_start;

/* Reverse incremental search. */
static NYSH_STATE int  searching;
static NYSH_STATE char query[64];
static NYSH_STATE int  query_len;
static NYSH_STATE int  search_back;

/* Appended to the line by a final redraw: "^C" for a cancelled one. */
static NYSH_STATE const char *final_suffix;

/* The kill buffer, for Ctrl+K / Ctrl+U / Ctrl+W and Ctrl+Y. */
static NYSH_STATE char yank_buf[NYSH_LINE_MAX];

/* -- output, built up and written once per redraw --------------------------------- */

static char   out[16384];
static size_t out_len;

static void emit(const char *s)
{
    while (*s != '\0' && out_len + 1 < sizeof(out)) {
        out[out_len++] = *s++;
    }
}

static void emitn(const char *s, int n)
{
    for (int i = 0; i < n && out_len + 1 < sizeof(out); i++) {
        out[out_len++] = s[i];
    }
}

static void emitf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void emitf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = kvsnprintf(out + out_len, sizeof(out) - out_len, fmt, ap);
    va_end(ap);
    out_len += (size_t)n < sizeof(out) - out_len ? (size_t)n : sizeof(out) - out_len - 1;
}

static void emit_flush(void)
{
    term_write_local(out, out_len);
    out_len = 0;
}

/* -- the serial copy --------------------------------------------------------------
 *
 * The screen gets a full redraw on every key; the serial line does not. A
 * hypervisor makes each serial byte expensive, and a serial console needs no
 * syntax colours to be usable - so the serial side keeps a plain copy of the
 * line and is sent only the difference: typed characters, backspaces, or,
 * for anything more involved (history, completion, edits mid-line), one
 * plain redraw of the line. */

static NYSH_STATE char ser_line[NYSH_LINE_MAX];
static NYSH_STATE int  ser_len;

static void serial_sync(void)
{
    int same = 0;
    while (same < ser_len && same < len && ser_line[same] == buf[same]) {
        same++;
    }

    if (same == ser_len) {
        serial_write(buf + same, (size_t)(len - same));      /* appended */
    } else if (same == len) {
        for (int i = len; i < ser_len; i++) {
            serial_write("\b \b", 3);                        /* deleted at the end */
        }
    } else {
        serial_write("\r\x1b[K", 4);
        serial_write(prompt.transient, strlen(prompt.transient));
        serial_write(buf, (size_t)len);
    }
    memcpy(ser_line, buf, (size_t)len);
    ser_len = len;
}

/* -- syntax highlighting ----------------------------------------------------------- */

#define S_DEFAULT   0
#define S_CMD       1
#define S_CMD_PART  2
#define S_CMD_BAD   3
#define S_OPTION    4
#define S_NUMBER    5
#define S_STRING    6
#define S_VARIABLE  7
#define S_OPERATOR  8
#define S_COMMENT   9
#define S_HISTORY   10
#define S_MATCH     11

static const char *const style_sgr[] = {
    [S_DEFAULT]  = "\x1b[0m",
    [S_CMD]      = "\x1b[0;1;32m",
    [S_CMD_PART] = "\x1b[0;33m",
    [S_CMD_BAD]  = "\x1b[0;31m",
    [S_OPTION]   = "\x1b[0;36m",
    [S_NUMBER]   = "\x1b[0;35m",
    [S_STRING]   = "\x1b[0;33m",
    [S_VARIABLE] = "\x1b[0;96m",
    [S_OPERATOR] = "\x1b[0;1;94m",
    [S_COMMENT]  = "\x1b[0;3;90m",
    [S_HISTORY]  = "\x1b[0;95m",
    [S_MATCH]    = "\x1b[0;1;4;33m",
};

static int is_operator_at(const char *s, int i, int n)
{
    if (s[i] == ';') {
        return 1;
    }
    if (i + 1 < n && ((s[i] == '&' && s[i + 1] == '&') || (s[i] == '|' && s[i + 1] == '|'))) {
        return 2;
    }
    return s[i] == '|'; /* a pipe */
}

static int command_prefix_exists(const char *w, int n)
{
    for (int i = 0; i < nysh_command_count(); i++) {
        if (strncmp(nysh_command_at(i)->name, w, (size_t)n) == 0) {
            return 1;
        }
    }
    return 0;
}

static void classify(uint8_t *style)
{
    int expect_command = 1;
    int i = 0;

    while (i < len) {
        if (buf[i] == ' ') {
            style[i++] = S_DEFAULT;
            continue;
        }
        const int op = is_operator_at(buf, i, len);
        if (op) {
            for (int k = 0; k < op; k++) {
                style[i++] = S_OPERATOR;
            }
            expect_command = 1;
            continue;
        }
        if (buf[i] == '#') {
            while (i < len) {
                style[i++] = S_COMMENT;
            }
            break;
        }

        /* A word: up to an unquoted space or operator. */
        const int start = i;
        char quote = 0;
        while (i < len) {
            int sl;
            if (quote) {
                if (buf[i] == quote) {
                    quote = 0;
                }
            } else if (buf[i] == '\'' || buf[i] == '"') {
                quote = buf[i];
            } else if ((sl = nysh_subst_len(buf + i, len - i)) > 0) {
                i += sl; /* a whole $( ) is part of the word, spaces and pipes and all */
                continue;
            } else if (buf[i] == ' ' || is_operator_at(buf, i, len)) {
                break;
            }
            i++;
        }
        const int wl = i - start;

        int s;
        if (expect_command) {
            s = nysh_is_runnable(buf + start, (size_t)wl)          ? S_CMD
                : (start + wl == pos && command_prefix_exists(buf + start, wl)) ? S_CMD_PART
                                                                     : S_CMD_BAD;
            expect_command = 0;
        } else if (buf[start] == '-') {
            s = S_OPTION;
        } else if (buf[start] == '$') {
            s = S_VARIABLE;
        } else if (buf[start] == '!') {
            s = S_HISTORY;
        } else {
            int digits = 1;
            for (int k = start; k < i; k++) {
                if (!(buf[k] >= '0' && buf[k] <= '9') && buf[k] != '.') {
                    digits = 0;
                }
            }
            s = digits ? S_NUMBER : S_DEFAULT;
        }
        for (int k = start; k < i; k++) {
            style[k] = (uint8_t)s;
        }
        /* Quoted parts inside any word read as strings. */
        quote = 0;
        for (int k = start; k < i; k++) {
            if (quote || buf[k] == '\'' || buf[k] == '"') {
                style[k] = S_STRING;
            }
            if (quote && buf[k] == quote) {
                quote = 0;
            } else if (!quote && (buf[k] == '\'' || buf[k] == '"')) {
                quote = buf[k];
            }
        }
    }
}

static void emit_line(void)
{
    static uint8_t style[NYSH_LINE_MAX];

    if (searching) {
        /* The match, with the query in it underlined. */
        const char *hit = NULL;
        if (query_len > 0) {
            for (int i = 0; i + query_len <= len; i++) {
                if (memcmp(buf + i, query, (size_t)query_len) == 0) {
                    hit = buf + i;
                    break;
                }
            }
        }
        for (int i = 0; i < len; i++) {
            const int in = hit && buf + i >= hit && buf + i < hit + query_len;
            if (i == 0 || in != (hit && buf + i - 1 >= hit && buf + i - 1 < hit + query_len)) {
                emit(style_sgr[in ? S_MATCH : S_DEFAULT]);
            }
            emitn(buf + i, 1);
        }
        emit(C_RESET);
        return;
    }

    if (!plugin_enabled(PLUGIN_HIGHLIGHT)) {
        emitn(buf, len);
        return;
    }
    classify(style);
    int current = -1;
    for (int i = 0; i < len; i++) {
        if (style[i] != current) {
            current = style[i];
            emit(style_sgr[current]);
        }
        emitn(buf + i, 1);
    }
    emit(C_RESET);
}

/* -- autosuggestions --------------------------------------------------------------- */

static void update_suggestion(void)
{
    sugg_len = 0;
    if (!plugin_enabled(PLUGIN_SUGGEST) || len == 0 || pos != len || menu_active || searching) {
        return;
    }
    /* The most recent history entry that starts with what is typed. */
    for (int b = 1; b <= history_count(); b++) {
        const char *h  = history_get(b);
        const int   hl = (int)strlen(h);
        if (hl > len && memcmp(h, buf, (size_t)len) == 0) {
            sugg_len = hl - len;
            memcpy(suggestion, h + len, (size_t)sugg_len);
            return;
        }
    }
    /* Failing that, a command name, if exactly one fits the first word. */
    for (int i = 0; i < len; i++) {
        if (buf[i] == ' ') {
            return;
        }
    }
    const char *only = NULL;
    for (int i = 0; i < nysh_command_count(); i++) {
        const char *n = nysh_command_at(i)->name;
        if (strncmp(n, buf, (size_t)len) == 0 && (int)strlen(n) > len) {
            if (only != NULL) {
                return;
            }
            only = n;
        }
    }
    if (only != NULL) {
        sugg_len = (int)strlen(only) - len;
        memcpy(suggestion, only + len, (size_t)sugg_len);
    }
}

/* -- the completion menu ----------------------------------------------------------- */

#define MENU_MAX_ROWS 8

static int emit_menu(int cols)
{
    int lines = 0;
    if (!menu_active || comp.count == 0) {
        return 0;
    }

    int widest = 0;
    int with_desc = 0;
    for (int i = 0; i < comp.count; i++) {
        const int w = (int)strlen(comp.item[i]);
        widest = w > widest ? w : widest;
        with_desc |= comp.desc[i] != NULL;
    }

    if (with_desc) {
        /* One per row, zsh style: the name, then its description. The window
         * of rows follows the selection. */
        int first = menu_sel >= MENU_MAX_ROWS ? menu_sel - MENU_MAX_ROWS + 1 : 0;
        for (int i = first; i < comp.count && i < first + MENU_MAX_ROWS; i++) {
            const int sel = i == menu_sel;
            emitf("\r\n%s %-*s " C_RESET, sel ? "\x1b[0;1;7;36m" : "\x1b[0;36m", widest, comp.item[i]);
            if (comp.desc[i] != NULL) {
                const int room = cols - widest - 6;
                emitf(" %s-- %.*s" C_RESET, sel ? C_BOLD : C_GREY, room > 0 ? room : 0, comp.desc[i]);
            }
            lines++;
        }
        if (comp.count > MENU_MAX_ROWS) {
            emitf("\r\n" C_GREY " %d/%d" C_RESET, menu_sel >= 0 ? menu_sel + 1 : 0, comp.count);
            lines++;
        }
        return lines;
    }

    /* A grid, column-major like ls. */
    const int colw  = widest + 2;
    int       ncols = cols / colw;
    ncols           = ncols < 1 ? 1 : ncols;
    int nrows       = (comp.count + ncols - 1) / ncols;
    nrows           = nrows > MENU_MAX_ROWS ? MENU_MAX_ROWS : nrows;
    for (int r = 0; r < nrows; r++) {
        emit("\r\n");
        for (int c = 0; c < ncols; c++) {
            const int i = c * nrows + r;
            if (i >= comp.count) {
                break;
            }
            emitf("%s%-*s" C_RESET "  ", i == menu_sel ? "\x1b[0;1;7;36m" : "\x1b[0;36m", widest, comp.item[i]);
        }
        lines++;
    }
    return lines;
}

/* -- redrawing ---------------------------------------------------------------------- */

static void redraw(int final, int transient)
{
    const int cols = term_cols();

    update_suggestion();
    if (final) {
        sugg_len = 0;
    }

    /* Back to the start of the editing area, and clear everything after. */
    int up = cursor_row + (transient ? top_lines : 0);
    if (up > 0) {
        emitf("\x1b[%dA", up);
    }
    emit("\r\x1b[J");

    const char *left;
    int         left_w;
    char        search_prompt[128];
    if (searching) {
        ksnprintf(search_prompt, sizeof(search_prompt),
                  C_RESET C_MAGENTA "history search " C_RESET C_GREY "`" C_RESET C_BOLD "%.*s" C_RESET C_GREY
                  "`" C_RESET "%s ",
                  query_len, query, (len == 0 && query_len > 0) ? C_RED " no match" C_RESET : "");
        left   = search_prompt;
        left_w = ui_width(search_prompt);
    } else if (transient) {
        left   = prompt.transient;
        left_w = prompt.transient_w;
    } else {
        left   = prompt.left;
        left_w = prompt.left_w;
    }
    emit(left);

    /* The right prompt, if the line leaves room for it. Saved and restored
     * cursor, so the text after it continues from where the left prompt
     * ended. */
    if (!transient && !searching && plugin_enabled(PLUGIN_RPROMPT) && prompt.right_w > 0 &&
        left_w + len + sugg_len + 2 + prompt.right_w <= cols) {
        emitf("\x1b" "7\x1b[%dG%s\x1b" "8", cols - prompt.right_w + 1, prompt.right);
    }

    emit_line();
    if (sugg_len > 0) {
        emit(C_GREY);
        emitn(suggestion, sugg_len);
        emit(C_RESET);
    }

    const int end  = left_w + len + sugg_len;
    const int text_last_row = end == 0 ? 0 : (end - 1) / cols;

    if (final) {
        serial_sync();
        if (final_suffix != NULL) {
            emit(final_suffix);
            serial_write(final_suffix, strlen(final_suffix));
            final_suffix = NULL;
        }
        emit(C_RESET "\r\n");
        serial_write(C_RESET "\r\n", sizeof(C_RESET "\r\n") - 1);
        cursor_row = 0;
        emit_flush();
        return;
    }

    const int menu_lines = emit_menu(cols);
    int       now_row    = text_last_row + menu_lines;

    const int target     = left_w + pos;
    const int target_row = target / cols;
    const int target_col = target % cols;

    /* The cursor sits just past the last column: that row does not exist on
     * screen yet, so make it. */
    while (now_row < target_row) {
        emit("\r\n");
        now_row++;
    }
    if (now_row > target_row) {
        emitf("\x1b[%dA", now_row - target_row);
    }
    emitf("\x1b[%dG", target_col + 1);
    cursor_row = target_row;
    emit_flush();
    serial_sync();
}

/* -- editing -------------------------------------------------------------------------- */

static void insert_text(const char *s, int n)
{
    if (len + n >= (int)cap) {
        n = (int)cap - 1 - len;
    }
    if (n <= 0) {
        return;
    }
    memmove(buf + pos + n, buf + pos, (size_t)(len - pos));
    memcpy(buf + pos, s, (size_t)n);
    len += n;
    pos += n;
}

static void delete_range(int from, int to)
{
    if (from < 0) {
        from = 0;
    }
    if (to > len) {
        to = len;
    }
    if (from >= to) {
        return;
    }
    memmove(buf + from, buf + to, (size_t)(len - to));
    len -= to - from;
    if (pos > to) {
        pos -= to - from;
    } else if (pos > from) {
        pos = from;
    }
}

static void kill_range(int from, int to)
{
    if (from >= to) {
        return;
    }
    const int n = to - from;
    memcpy(yank_buf, buf + from, (size_t)n);
    yank_buf[n] = '\0';
    delete_range(from, to);
}

static int word_left(int p)
{
    while (p > 0 && buf[p - 1] == ' ') {
        p--;
    }
    while (p > 0 && buf[p - 1] != ' ') {
        p--;
    }
    return p;
}

static int word_right(int p)
{
    while (p < len && buf[p] == ' ') {
        p++;
    }
    while (p < len && buf[p] != ' ') {
        p++;
    }
    return p;
}

static void set_line(const char *s)
{
    len = (int)strlen(s);
    if (len >= (int)cap) {
        len = (int)cap - 1;
    }
    memcpy(buf, s, (size_t)len);
    pos = len;
}

static void accept_suggestion(int whole)
{
    if (sugg_len == 0) {
        return;
    }
    int n = sugg_len;
    if (!whole) {
        /* One word: through the next space. */
        int i = 0;
        while (i < sugg_len && suggestion[i] == ' ') {
            i++;
        }
        while (i < sugg_len && suggestion[i] != ' ') {
            i++;
        }
        n = i;
    }
    insert_text(suggestion, n);
}

/* -- history ------------------------------------------------------------------------- */

static void history_step(int dir)
{
    if (hist_back == 0) {
        memcpy(saved_line, buf, (size_t)len);
        saved_line[len] = '\0';
        memcpy(hist_prefix, buf, (size_t)len);
        hist_prefix[len] = '\0';
    }
    const size_t plen = strlen(hist_prefix);

    /* oh-my-zsh's up-line-or-beginning-search: with something typed, only
     * entries starting with it; with nothing, every entry. Duplicates of the
     * line already shown are skipped. */
    for (int b = hist_back + dir; b >= 1 && b <= history_count(); b += dir) {
        const char *h = history_get(b);
        if (strncmp(h, hist_prefix, plen) == 0 && !(len == (int)strlen(h) && memcmp(h, buf, (size_t)len) == 0)) {
            hist_back = b;
            set_line(h);
            return;
        }
    }
    if (dir < 0) {
        hist_back = 0;
        set_line(saved_line);
    }
}

/* -- completion ------------------------------------------------------------------------ */

static int is_word_break(char c)
{
    return c == ' ' || c == ';' || c == '&' || c == '|';
}

/* The word being completed, for completers that look at it (paths). */
static const char *completing_word = "";

const char *nysh_completing_word(void)
{
    return completing_word;
}

static void gather_candidates(int word_start, const char *prefix, int plen)
{
    memset(&comp, 0, sizeof(comp));

    /* Which word of its command is this, and what are the earlier ones? */
    int cmd_start = word_start;
    while (cmd_start > 0 && !(buf[cmd_start - 1] == ';' || buf[cmd_start - 1] == '&' || buf[cmd_start - 1] == '|')) {
        cmd_start--;
    }
    char  words_buf[NYSH_LINE_MAX];
    char *words[NYSH_ARGV_MAX + 1];
    int   nwords = 0;
    {
        int n = word_start - cmd_start;
        memcpy(words_buf, buf + cmd_start, (size_t)n);
        words_buf[n] = '\0';
        char *p      = words_buf;
        while (*p != '\0' && nwords < NYSH_ARGV_MAX) {
            while (*p == ' ') {
                *p++ = '\0';
            }
            if (*p == '\0') {
                break;
            }
            words[nwords++] = p;
            while (*p != '\0' && *p != ' ') {
                p++;
            }
        }
        words[nwords] = NULL;
    }

    completion_t all;
    memset(&all, 0, sizeof(all));
    if (nwords == 0) {
        for (int i = 0; i < nysh_command_count(); i++) {
            completion_add(&all, nysh_command_at(i)->name, nysh_command_at(i)->help);
        }
        /* The programs along $PATH that start so: kept to those, since
         * the commands alone come near what a list holds. */
        for (const char *d = proc_path(); *d != '\0';) {
            const char *end = strchr(d, ':');
            char        dir[VFS_PATH_MAX];
            ksnprintf(dir, sizeof(dir), "%.*s", end != NULL ? (int)(end - d) : (int)strlen(d), d);
            vfs_node_t  *node;
            vfs_dirent_t e;
            if (vfs_lookup(dir, NULL, &node) == VFS_OK && node->type == VFS_DIR) {
                for (uint64_t k = 0; vfs_readdir(node, k, &e) > 0; k++) {
                    if (e.type == VFS_FILE && strncmp(e.name, prefix, (size_t)plen) == 0 &&
                        nysh_command_find(e.name) == NULL) {
                        completion_add(&all, e.name, "a program");
                    }
                }
            }
            if (end == NULL) {
                break;
            }
            d = end + 1;
        }
        for (int i = 0; i < alias_count(); i++) {
            const char *n, *v;
            alias_at(i, &n, &v);
            completion_add(&all, n, v);
        }
    } else {
        const char *name  = words[0];
        const char *alias = alias_lookup(name);
        char        first[32];
        if (alias != NULL) {
            int k = 0;
            while (alias[k] != '\0' && alias[k] != ' ' && k < 31) {
                first[k] = alias[k];
                k++;
            }
            first[k] = '\0';
            name     = first;
        }
        const command_t *c = nysh_command_find(name);
        completing_word    = prefix;
        if (c != NULL && c->complete != NULL) {
            c->complete(nwords, words, &all);
        } else if (c != NULL) {
            /* No completer of its own: what an argument most often is, a
             * file - as in zsh. */
            nysh_complete_path(prefix, &all);
        }
        completing_word = "";
    }

    for (int i = 0; i < all.count; i++) {
        if (strncmp(all.item[i], prefix, (size_t)plen) == 0) {
            completion_add(&comp, all.item[i], all.desc[i]);
        }
    }
}

static void replace_word(int start, const char *with, int add_space)
{
    delete_range(start, pos);
    pos = start;
    insert_text(with, (int)strlen(with));
    if (add_space && (pos == len || buf[pos] != ' ')) {
        insert_text(" ", 1);
    }
}

static void complete(int dir)
{
    if (menu_active && comp.count > 0) {
        menu_sel = (menu_sel + dir + comp.count) % comp.count;
        replace_word(menu_word_start, comp.item[menu_sel], 0);
        return;
    }

    int start = pos;
    while (start > 0 && !is_word_break(buf[start - 1])) {
        start--;
    }
    char prefix[NYSH_LINE_MAX];
    const int plen = pos - start;
    memcpy(prefix, buf + start, (size_t)plen);
    prefix[plen] = '\0';

    gather_candidates(start, prefix, plen);
    if (comp.count == 0) {
        return;
    }
    if (comp.count == 1) {
        /* No space after a directory: the next Tab goes on into it. */
        const size_t l = strlen(comp.item[0]);
        replace_word(start, comp.item[0], l == 0 || comp.item[0][l - 1] != '/');
        return;
    }

    /* Extend to the longest common prefix first; only if that adds nothing
     * does the menu open. */
    int lcp = (int)strlen(comp.item[0]);
    for (int i = 1; i < comp.count; i++) {
        int k = 0;
        while (k < lcp && comp.item[i][k] == comp.item[0][k]) {
            k++;
        }
        lcp = k;
    }
    if (lcp > plen) {
        char common[NYSH_LINE_MAX];
        memcpy(common, comp.item[0], (size_t)lcp);
        common[lcp] = '\0';
        replace_word(start, common, 0);
        return;
    }
    menu_active     = 1;
    menu_sel        = -1;
    menu_word_start = start;
}

/* -- reverse search ------------------------------------------------------------------- */

static void search_find(int from_back)
{
    for (int b = from_back; b <= history_count(); b++) {
        const char *h = history_get(b);
        const int   hl = (int)strlen(h);
        for (int i = 0; i + query_len <= hl; i++) {
            if (memcmp(h + i, query, (size_t)query_len) == 0) {
                search_back = b;
                set_line(h);
                return;
            }
        }
    }
    if (from_back == 1 || search_back == 0) {
        len = pos = 0; /* nothing matches at all */
    }
}

/* -- the main loop --------------------------------------------------------------------- */

int editor_read(char *line, size_t capacity)
{
    buf = line;
    cap = capacity;
    len = pos = 0;
    hist_back = 0;
    menu_active = 0;
    searching = 0;
    cursor_row = 0;

    prompt_build(&prompt);
    top_lines = 0;
    for (const char *p = prompt.top; *p != '\0'; p++) {
        top_lines += *p == '\n';
    }

    /* OSC 133 A marks the prompt's start, B where input begins: what lets a
     * script on the serial line tell a prompt from output. */
    /* The serial side gets the prompt's top part and its compact form; the
     * screen gets the whole thing. */
    term_puts("\x1b]133;A\x07");
    serial_write(prompt.top, strlen(prompt.top));
    serial_write(prompt.transient, strlen(prompt.transient));
    ser_len = 0;
    emitf("\x1b[%d q", nysh_cursor_shape());
    emit(prompt.top);
    redraw(0, 0);
    term_puts("\x1b]133;B\x07");

    for (;;) {
        const uint16_t key = nysh_getkey(-1);

        /* Scrollback is not editing: no redraw, which would snap the view
         * back to the bottom. */
        if (key == KEY_SHIFT_PGUP || key == KEY_PGUP) {
            term_scroll_view(term_rows() / 2);
            continue;
        }
        if (key == KEY_SHIFT_PGDN || key == KEY_PGDN) {
            term_scroll_view(-(term_rows() / 2));
            continue;
        }

        if (searching) {
            if (key >= 0x20 && key < 0x7F && query_len < (int)sizeof(query) - 1) {
                query[query_len++] = (char)key;
                search_find(1);
            } else if (key == '\b' && query_len > 0) {
                query_len--;
                search_find(1);
            } else if (key == 0x12) {         /* Ctrl+R: the next older match */
                search_find(search_back + 1);
            } else if (key == 0x07 || key == 0x03) { /* Ctrl+G, Ctrl+C: give up */
                searching = 0;
                set_line(saved_line);
            } else if (key == '\n') {
                searching = 0;
                redraw(1, plugin_enabled(PLUGIN_TRANSIENT));
                buf[len] = '\0';
                return len;
            } else {
                searching = 0; /* anything else: keep the match and edit it */
                if (key == KEY_LEFT || key == KEY_RIGHT || key == 0x1B) {
                    /* the key's only job was to leave the search */
                }
            }
            redraw(0, 0);
            continue;
        }

        if (menu_active && key != '\t' && key != KEY_SHIFT_TAB) {
            menu_active = 0;
            if (key == '\n' || key == 0x1B) {
                if (key == '\n' && menu_sel >= 0 && (pos == len || buf[pos] != ' ')) {
                    insert_text(" ", 1);
                }
                redraw(0, 0);
                continue; /* Enter and Esc only close the menu */
            }
        }

        if (key != KEY_UP && key != KEY_DOWN && key != 0x10 && key != 0x0E) {
            hist_back = 0;
        }

        switch (key) {
        case '\n':
            redraw(1, plugin_enabled(PLUGIN_TRANSIENT));
            buf[len] = '\0';
            return len;

        case 0x03: /* Ctrl+C */
            final_suffix = C_GREY "^C" C_RESET;
            redraw(1, 0);
            return -1;

        case '\b':
            if (pos > 0) {
                delete_range(pos - 1, pos);
            }
            break;
        case KEY_DELETE:
        case 0x04: /* Ctrl+D */
            delete_range(pos, pos + 1);
            break;
        case KEY_CTRL_DELETE:
            kill_range(pos, word_right(pos));
            break;

        case KEY_LEFT:
        case 0x02: /* Ctrl+B */
            if (pos > 0) {
                pos--;
            }
            break;
        case KEY_RIGHT:
        case 0x06: /* Ctrl+F */
            if (pos == len) {
                accept_suggestion(1);
            } else {
                pos++;
            }
            break;
        case KEY_CTRL_LEFT:
            pos = word_left(pos);
            break;
        case KEY_CTRL_RIGHT:
            if (pos == len) {
                accept_suggestion(0);
            } else {
                pos = word_right(pos);
            }
            break;
        case KEY_HOME:
        case 0x01: /* Ctrl+A */
            pos = 0;
            break;
        case KEY_END:
        case 0x05: /* Ctrl+E */
            if (pos == len) {
                accept_suggestion(1);
            }
            pos = len;
            break;

        case 0x0B: kill_range(pos, len); break;            /* Ctrl+K */
        case 0x15: kill_range(0, pos); break;              /* Ctrl+U */
        case 0x17: kill_range(word_left(pos), pos); break; /* Ctrl+W */
        case 0x19: insert_text(yank_buf, (int)strlen(yank_buf)); break; /* Ctrl+Y */

        case KEY_PASTE: {
            /* The mouse's clipboard, as one line: a newline in it becomes a
             * space, rather than running what was pasted so far. */
            size_t      n;
            const char *clip = nysh_clipboard(&n);
            for (size_t i = 0; i < n; i++) {
                const char c = clip[i] == '\n' || clip[i] == '\t' ? ' ' : clip[i];
                if ((unsigned char)c >= 0x20) {
                    insert_text(&c, 1);
                }
            }
            break;
        }

        case KEY_UP:
        case 0x10: /* Ctrl+P */
            history_step(+1);
            break;
        case KEY_DOWN:
        case 0x0E: /* Ctrl+N */
            if (hist_back > 0) {
                history_step(-1);
            }
            break;

        case '\t':
            complete(+1);
            break;
        case KEY_SHIFT_TAB:
            complete(-1);
            break;

        case 0x12: /* Ctrl+R */
            searching   = 1;
            query_len   = 0;
            search_back = 0;
            memcpy(saved_line, buf, (size_t)len);
            saved_line[len] = '\0';
            break;

        case 0x0C: /* Ctrl+L: clear, and draw the prompt again at the top */
            emit("\x1b[H\x1b[2J");
            emit(prompt.top);
            cursor_row = 0;
            break;

        case 0x1B: /* Esc: drop the suggestion for now */
            break;

        default:
            if (key >= 0x20 && key < 0x7F) {
                const char c = (char)key;
                insert_text(&c, 1);
            }
            break;
        }
        redraw(0, 0);
    }
}
