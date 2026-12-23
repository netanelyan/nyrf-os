/* edit: a full-screen text editor, the shell's nano.
 *
 *   ^S save   ^Q quit   ^F find   ^G go to line   ^K cut line   ^U paste
 *   arrows, Home/End, PgUp/PgDn, Ctrl+arrows by word, Tab is four spaces
 *
 * The file is held as an array of lines, each its own heap buffer, so typing
 * in a long file moves one line's bytes, not the file's. Drawing is the whole
 * screen every key, through the terminal, which repaints only the cells that
 * changed. Highlighting is by extension: C and assembly, shell, Markdown. */

#include <kernel/nysh.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/input.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/vfs.h>

#define EDIT_LINES_MAX 20000
#define KEY_ESC        0x1B

typedef struct {
    char *text;
    int   len, cap;
} line_t;

static NYSH_STATE line_t *lines;
static NYSH_STATE int     nlines;
static NYSH_STATE int     cy, cx;       /* the cursor: line, byte in it */
static NYSH_STATE int     want_col;     /* the column up/down try to keep */
static NYSH_STATE int     top, left;    /* the first line and column on screen */
static NYSH_STATE int     modified;
static NYSH_STATE char    path[VFS_PATH_MAX];
static NYSH_STATE char    shown_name[VFS_PATH_MAX];
static NYSH_STATE char    message[128];
static NYSH_STATE int     message_bad;
static NYSH_STATE char    clip[4096];   /* cut lines, \n-joined */
static NYSH_STATE int     clip_len;
static NYSH_STATE char    query[64];
static NYSH_STATE int     lang;         /* LANG_* */

#define LANG_TEXT  0
#define LANG_C     1
#define LANG_SHELL 2
#define LANG_MD    3

static const char *const lang_name[] = { "text", "C", "shell", "Markdown" };

/* -- the buffer ----------------------------------------------------------------- */

static int line_reserve(line_t *l, int need)
{
    if (need <= l->cap) {
        return 1;
    }
    int cap = l->cap ? l->cap : 32;
    while (cap < need) {
        cap *= 2;
    }
    char *t = kmalloc((size_t)cap);
    if (t == NULL) {
        return 0;
    }
    if (l->text != NULL) {
        memcpy(t, l->text, (size_t)l->len);
        kfree(l->text);
    }
    l->text = t;
    l->cap  = cap;
    return 1;
}

static int insert_line(int at, const char *s, int n)
{
    if (nlines >= EDIT_LINES_MAX) {
        return 0;
    }
    memmove(&lines[at + 1], &lines[at], (size_t)(nlines - at) * sizeof(line_t));
    nlines++;
    lines[at] = (line_t){ 0 };
    if (n > 0 && line_reserve(&lines[at], n)) {
        memcpy(lines[at].text, s, (size_t)n);
        lines[at].len = n;
    }
    return 1;
}

static void delete_line(int at)
{
    kfree(lines[at].text);
    memmove(&lines[at], &lines[at + 1], (size_t)(nlines - at - 1) * sizeof(line_t));
    nlines--;
    if (nlines == 0) {
        insert_line(0, "", 0);
    }
}

static void free_buffer(void)
{
    for (int i = 0; i < nlines; i++) {
        kfree(lines[i].text);
    }
    kfree(lines);
    lines  = NULL;
    nlines = 0;
}

static int load(void)
{
    lines = kzalloc(sizeof(line_t) * EDIT_LINES_MAX);
    if (lines == NULL) {
        return 0;
    }
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, nysh_cwd_node(), &data, &len) == VFS_OK) {
        uint64_t s = 0;
        for (uint64_t i = 0; i <= len; i++) {
            if (i == len || data[i] == '\n') {
                if (i == len && s == len && nlines > 0) {
                    break; /* a final newline does not make another line */
                }
                insert_line(nlines, data + s, (int)(i - s));
                s = i + 1;
            }
        }
        kfree(data);
    }
    if (nlines == 0) {
        insert_line(0, "", 0);
    }
    return 1;
}

static int save(void)
{
    uint64_t total = 0;
    for (int i = 0; i < nlines; i++) {
        total += (uint64_t)lines[i].len + 1;
    }
    char *data = kmalloc((size_t)total + 1);
    if (data == NULL) {
        ksnprintf(message, sizeof(message), "out of memory - not saved");
        message_bad = 1;
        return 0;
    }
    uint64_t o = 0;
    for (int i = 0; i < nlines; i++) {
        memcpy(data + o, lines[i].text, (size_t)lines[i].len);
        o += (uint64_t)lines[i].len;
        data[o++] = '\n';
    }
    const int r = vfs_write_file(path, nysh_cwd_node(), data, o, 0);
    kfree(data);
    if (r != VFS_OK) {
        ksnprintf(message, sizeof(message), "not saved: %s", vfs_strerror(r));
        message_bad = 1;
        return 0;
    }
    modified = 0;
    ksnprintf(message, sizeof(message), G_CHECK " saved %d lines", nlines);
    message_bad = 0;
    return 1;
}

/* -- editing ------------------------------------------------------------------------ */

static void insert_bytes(const char *s, int n)
{
    line_t *l = &lines[cy];
    if (!line_reserve(l, l->len + n)) {
        return;
    }
    memmove(l->text + cx + n, l->text + cx, (size_t)(l->len - cx));
    memcpy(l->text + cx, s, (size_t)n);
    l->len += n;
    cx += n;
    modified = 1;
}

static void newline(void)
{
    line_t *l = &lines[cy];
    /* The new line starts with the old one's indentation. */
    int indent = 0;
    while (indent < l->len && indent < cx && (l->text[indent] == ' ' || l->text[indent] == '\t')) {
        indent++;
    }
    if (!insert_line(cy + 1, NULL, 0)) {
        return;
    }
    l              = &lines[cy];
    line_t *next   = &lines[cy + 1];
    const int rest = l->len - cx;
    if (line_reserve(next, indent + rest)) {
        memcpy(next->text, l->text, (size_t)indent);
        memcpy(next->text + indent, l->text + cx, (size_t)rest);
        next->len = indent + rest;
    }
    l->len = cx;
    cy++;
    cx       = indent;
    modified = 1;
}

/* The start of the character before byte i: UTF-8 continuation bytes are
 * stepped over together. */
static int prev_char(const line_t *l, int i)
{
    if (i <= 0) {
        return 0;
    }
    i--;
    while (i > 0 && ((unsigned char)l->text[i] & 0xC0) == 0x80) {
        i--;
    }
    return i;
}

static int next_char(const line_t *l, int i)
{
    if (i >= l->len) {
        return l->len;
    }
    i++;
    while (i < l->len && ((unsigned char)l->text[i] & 0xC0) == 0x80) {
        i++;
    }
    return i;
}

static void backspace(void)
{
    if (cx > 0) {
        line_t   *l = &lines[cy];
        const int p = prev_char(l, cx);
        memmove(l->text + p, l->text + cx, (size_t)(l->len - cx));
        l->len -= cx - p;
        cx       = p;
        modified = 1;
    } else if (cy > 0) {
        line_t *above = &lines[cy - 1];
        line_t *l     = &lines[cy];
        const int join = above->len;
        if (line_reserve(above, above->len + l->len)) {
            memcpy(above->text + above->len, l->text, (size_t)l->len);
            above->len += l->len;
            delete_line(cy);
            cy--;
            cx       = join;
            modified = 1;
        }
    }
}

static void delete_forward(void)
{
    line_t *l = &lines[cy];
    if (cx < l->len) {
        const int n = next_char(l, cx) - cx;
        memmove(l->text + cx, l->text + cx + n, (size_t)(l->len - cx - n));
        l->len -= n;
        modified = 1;
    } else if (cy + 1 < nlines) {
        cy++;
        cx = 0;
        backspace();
    }
}

static int is_word(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static void word_left(void)
{
    const line_t *l = &lines[cy];
    if (cx == 0) {
        if (cy > 0) {
            cy--;
            cx = lines[cy].len;
        }
        return;
    }
    while (cx > 0 && !is_word(l->text[cx - 1])) {
        cx--;
    }
    while (cx > 0 && is_word(l->text[cx - 1])) {
        cx--;
    }
}

static void word_right(void)
{
    const line_t *l = &lines[cy];
    if (cx >= l->len) {
        if (cy + 1 < nlines) {
            cy++;
            cx = 0;
        }
        return;
    }
    while (cx < l->len && is_word(l->text[cx])) {
        cx++;
    }
    while (cx < l->len && !is_word(l->text[cx])) {
        cx++;
    }
}

/* Display columns up to byte i: characters, not bytes; tabs to the next 4. */
static int column_of(const line_t *l, int i)
{
    int col = 0;
    for (int k = 0; k < i && k < l->len; k++) {
        const unsigned char c = (unsigned char)l->text[k];
        if (c == '\t') {
            col = (col / 4 + 1) * 4;
        } else if ((c & 0xC0) != 0x80) {
            col++;
        }
    }
    return col;
}

static int byte_at_column(const line_t *l, int col)
{
    int i = 0;
    while (i < l->len && column_of(l, next_char(l, i)) <= col) {
        i = next_char(l, i);
    }
    return i;
}

static void cut_line(void)
{
    /* Successive ^K gather lines, as in nano. */
    static int last_cut_line = -2;
    if (last_cut_line != cy) {
        clip_len = 0;
    }
    const line_t *l = &lines[cy];
    if (clip_len + l->len + 1 < (int)sizeof(clip)) {
        memcpy(clip + clip_len, l->text, (size_t)l->len);
        clip_len += l->len;
        clip[clip_len++] = '\n';
    }
    delete_line(cy);
    if (cy >= nlines) {
        cy = nlines - 1;
    }
    cx            = 0;
    modified      = 1;
    last_cut_line = cy;
}

static void paste_lines(void)
{
    int s = 0;
    for (int i = 0; i < clip_len; i++) {
        if (clip[i] == '\n') {
            insert_line(cy, clip + s, i - s);
            cy++;
            s = i + 1;
        }
    }
    cx       = 0;
    modified = 1;
}

static int find_next(int from_line, int from_col)
{
    const int qn = (int)strlen(query);
    if (qn == 0) {
        return 0;
    }
    for (int k = 0; k <= nlines; k++) {
        const int     y = (from_line + k) % nlines;
        const line_t *l = &lines[y];
        for (int x = k == 0 ? from_col : 0; x + qn <= l->len; x++) {
            if (memcmp(l->text + x, query, (size_t)qn) == 0) {
                cy = y;
                cx = x;
                return 1;
            }
        }
    }
    return 0;
}

/* -- highlighting --------------------------------------------------------------------- */

#define H_NORMAL  0
#define H_KEYWORD 1
#define H_TYPE    2
#define H_STRING  3
#define H_COMMENT 4
#define H_NUMBER  5
#define H_PREPROC 6
#define H_HEADING 7
#define H_CODE    8
#define H_VAR     9
#define H_MATCH   10

static const char *const h_color[] = {
    [H_NORMAL] = "\x1b[0m",       [H_KEYWORD] = "\x1b[0;35m",  [H_TYPE] = "\x1b[0;36m",
    [H_STRING] = "\x1b[0;32m",    [H_COMMENT] = "\x1b[0;3;90m", [H_NUMBER] = "\x1b[0;33m",
    [H_PREPROC] = "\x1b[0;94m",   [H_HEADING] = "\x1b[0;1;34m", [H_CODE] = "\x1b[0;33m",
    [H_VAR] = "\x1b[0;96m",       [H_MATCH] = "\x1b[0;7m",
};

static const char *const c_keywords[] = {
    "if", "else", "for", "while", "do", "return", "switch", "case", "default", "break", "continue",
    "goto", "sizeof", "typedef", "struct", "union", "enum", "static", "const", "volatile", "extern",
    "inline", "register", "_Static_assert", "NULL", NULL,
};
static const char *const c_types[] = {
    "void", "char", "short", "int", "long", "unsigned", "signed", "float", "double", "uint8_t",
    "uint16_t", "uint32_t", "uint64_t", "int8_t", "int16_t", "int32_t", "int64_t", "size_t", "bool", NULL,
};
static const char *const sh_keywords[] = {
    "if", "then", "else", "fi", "for", "do", "done", "while", "echo", "export", "alias", "cd", "source", NULL,
};

static int in_list(const char *const *list, const char *s, int n)
{
    for (int i = 0; list[i] != NULL; i++) {
        if ((int)strlen(list[i]) == n && memcmp(list[i], s, (size_t)n) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Styles for one line, byte by byte. Comments spanning lines (C's slash-star)
 * are carried in *state. */
static void highlight(const line_t *l, uint8_t *style, int *state)
{
    const char *t = l->text;
    const int   n = l->len;
    memset(style, H_NORMAL, (size_t)n);
    if (lang == LANG_MD) {
        if (n > 0 && t[0] == '#') {
            memset(style, H_HEADING, (size_t)n);
            return;
        }
        if (n >= 3 && memcmp(t, "```", 3) == 0) {
            *state = !*state;
            memset(style, H_CODE, (size_t)n);
            return;
        }
        if (*state) {
            memset(style, H_CODE, (size_t)n);
            return;
        }
        for (int i = 0; i < n; i++) {
            if (t[i] == '`') {
                int j = i + 1;
                while (j < n && t[j] != '`') {
                    j++;
                }
                for (int k = i; k <= j && k < n; k++) {
                    style[k] = H_CODE;
                }
                i = j;
            } else if (t[i] == '*' && i + 1 < n && t[i + 1] == '*') {
                int j = i + 2;
                while (j + 1 < n && !(t[j] == '*' && t[j + 1] == '*')) {
                    j++;
                }
                for (int k = i; k <= j + 1 && k < n; k++) {
                    style[k] = H_KEYWORD;
                }
                i = j + 1;
            } else if ((t[i] == '-' || t[i] == '*') && i == 0) {
                style[i] = H_NUMBER; /* a list bullet */
            }
        }
        return;
    }
    if (lang == LANG_TEXT) {
        return;
    }
    int i = 0;
    if (lang == LANG_C) {
        int k = 0;
        while (k < n && (t[k] == ' ' || t[k] == '\t')) {
            k++;
        }
        if (k < n && t[k] == '#' && !*state) {
            memset(style + k, H_PREPROC, (size_t)(n - k));
            return;
        }
    }
    while (i < n) {
        if (lang == LANG_C && *state) {
            /* Inside a slash-star comment, up to its end. */
            int j = i;
            while (j + 1 < n && !(t[j] == '*' && t[j + 1] == '/')) {
                j++;
            }
            const int end = j + 1 < n ? j + 2 : n;
            memset(style + i, H_COMMENT, (size_t)(end - i));
            if (j + 1 < n) {
                *state = 0;
            }
            i = end;
            continue;
        }
        const char c = t[i];
        if ((lang == LANG_C && c == '/' && i + 1 < n && t[i + 1] == '/') || (lang == LANG_SHELL && c == '#')) {
            memset(style + i, H_COMMENT, (size_t)(n - i));
            return;
        }
        if (lang == LANG_C && c == '/' && i + 1 < n && t[i + 1] == '*') {
            *state = 1;
            continue;
        }
        if (c == '"' || c == '\'') {
            int j = i + 1;
            while (j < n && t[j] != c) {
                j += t[j] == '\\' ? 2 : 1;
            }
            const int end = j < n ? j + 1 : n;
            memset(style + i, H_STRING, (size_t)(end - i));
            i = end;
            continue;
        }
        if (lang == LANG_SHELL && c == '$') {
            int j = i + 1;
            while (j < n && (is_word(t[j]) || t[j] == '?')) {
                j++;
            }
            memset(style + i, H_VAR, (size_t)(j - i));
            i = j;
            continue;
        }
        if (c >= '0' && c <= '9' && (i == 0 || !is_word(t[i - 1]))) {
            int j = i;
            while (j < n && (is_word(t[j]) || t[j] == '.')) {
                j++;
            }
            memset(style + i, H_NUMBER, (size_t)(j - i));
            i = j;
            continue;
        }
        if (is_word(c)) {
            int j = i;
            while (j < n && is_word(t[j])) {
                j++;
            }
            const int k = j - i;
            if (lang == LANG_C && in_list(c_keywords, t + i, k)) {
                memset(style + i, H_KEYWORD, (size_t)k);
            } else if (lang == LANG_C && in_list(c_types, t + i, k)) {
                memset(style + i, H_TYPE, (size_t)k);
            } else if (lang == LANG_SHELL && in_list(sh_keywords, t + i, k)) {
                memset(style + i, H_KEYWORD, (size_t)k);
            }
            i = j;
            continue;
        }
        i++;
    }
}

/* -- drawing ------------------------------------------------------------------------------- */

static char out[8192];
static int  out_len;

static void put(const char *s, int n)
{
    if (out_len + n >= (int)sizeof(out)) {
        term_write(out, (size_t)out_len);
        out_len = 0;
    }
    memcpy(out + out_len, s, (size_t)n);
    out_len += n;
}

static void puts_(const char *s)
{
    put(s, (int)strlen(s));
}

static void flush_out(void)
{
    term_write(out, (size_t)out_len);
    out_len = 0;
}

static void draw(void)
{
    const int rows   = term_rows();
    const int cols   = term_cols();
    const int body   = rows - 2; /* a title bar above, a status line below */
    const int gutter = nlines >= 1000 ? 6 : 5;
    const int width  = cols - gutter - 1;

    if (cy < top) {
        top = cy;
    }
    if (cy >= top + body) {
        top = cy - body + 1;
    }
    const int ccol = column_of(&lines[cy], cx);
    if (ccol < left) {
        left = ccol;
    }
    if (ccol >= left + width) {
        left = ccol - width + 1;
    }

    /* The title bar. */
    char bar[512];
    pl_t p;
    pl_init(&p, bar, sizeof(bar), PL_ARROW);
    pl_seg(&p, ANSI_MAGENTA, PL_AUTO, C_BOLD " " G_FILE_TEXT " edit " C_NOBOLD);
    pl_seg(&p, PL_SURFACE2, PL_FG, " %s ", shown_name);
    if (modified) {
        pl_seg(&p, ANSI_YELLOW, PL_AUTO, " " G_DOT " modified ");
    }
    pl_end(&p);
    char tmp[64];
    puts_("\x1b[H\x1b[0m");
    puts_(bar);
    puts_("\x1b[K");
    const int lw = ksnprintf(tmp, sizeof(tmp), "%s", lang_name[lang]);
    char pos[64];
    const int pw = ksnprintf(pos, sizeof(pos), "%s  " G_MIDDOT "  Ln %d, Col %d ", tmp, cy + 1, ccol + 1);
    (void)lw;
    char move[24];
    ksnprintf(move, sizeof(move), "\x1b[%dG", cols - pw + 3);
    puts_(move);
    puts_(C_GREY);
    puts_(pos);
    puts_(C_RESET);

    /* The text, with a gutter of line numbers. Highlighting state starts
     * from the top of the file, so a comment opened off-screen is right. */
    static uint8_t style[4096];
    int            state = 0;
    for (int y = 0; y < top && y < nlines; y++) {
        if (lines[y].len < (int)sizeof(style)) {
            highlight(&lines[y], style, &state);
        }
    }
    const int qn = (int)strlen(query);
    for (int r = 0; r < body; r++) {
        const int y = top + r;
        ksnprintf(move, sizeof(move), "\x1b[%d;1H", r + 2);
        puts_(move);
        if (y >= nlines) {
            puts_("\x1b[0m" C_GREY "  ~" C_RESET "\x1b[K");
            continue;
        }
        const line_t *l = &lines[y];
        ksnprintf(tmp, sizeof(tmp), "%s%*d " C_RESET, y == cy ? "\x1b[0;1;33m" : "\x1b[0;90m", gutter - 1, y + 1);
        puts_(tmp);
        const int hl = l->len < (int)sizeof(style);
        if (hl) {
            highlight(l, style, &state);
            /* Matches of the search, over the highlighting. */
            for (int x = 0; qn > 0 && x + qn <= l->len; x++) {
                if (memcmp(l->text + x, query, (size_t)qn) == 0) {
                    memset(style + x, H_MATCH, (size_t)qn);
                }
            }
        }
        int col = 0, last = -1;
        for (int i = 0; i < l->len && col < left + width; i++) {
            const unsigned char c = (unsigned char)l->text[i];
            const int s = hl ? style[i] : H_NORMAL;
            if (c == '\t') {
                const int to = (col / 4 + 1) * 4;
                for (; col < to; col++) {
                    if (col >= left && col < left + width) {
                        if (s != last) {
                            puts_(h_color[s]);
                            last = s;
                        }
                        put(" ", 1);
                    }
                }
                continue;
            }
            const int start = (c & 0xC0) != 0x80;
            if (start) {
                col++;
            }
            if (col - 1 >= left && col - 1 < left + width) {
                if (s != last) {
                    puts_(h_color[s]);
                    last = s;
                }
                put((const char *)&l->text[i], 1);
            }
        }
        puts_("\x1b[0m\x1b[K");
    }

    /* The status line: a message, or the keys. */
    ksnprintf(move, sizeof(move), "\x1b[%d;1H\x1b[0m\x1b[K", rows);
    puts_(move);
    if (message[0] != '\0') {
        puts_(message_bad ? C_RED : C_GREEN);
        puts_(" ");
        puts_(message);
        puts_(C_RESET);
    } else {
        static const char *const keys[] = { "^S", "save", "^Q", "quit", "^F", "find", "^G", "go to",
                                            "^K", "cut", "^U", "paste" };
        for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i += 2) {
            puts_(" " C_BOLD);
            puts_(keys[i]);
            puts_(C_RESET C_GREY " ");
            puts_(keys[i + 1]);
            puts_(" " C_RESET);
        }
    }

    /* The cursor where the text is. */
    ksnprintf(move, sizeof(move), "\x1b[%d;%dH\x1b[?25h", cy - top + 2, gutter + 1 + ccol - left);
    puts_(move);
    flush_out();
}

/* A line of input in the status line: for ^F and ^G. */
static int prompt_line(const char *label, char *buf, int cap)
{
    int n = (int)strlen(buf);
    for (;;) {
        char line[160];
        ksnprintf(line, sizeof(line), "\x1b[%d;1H\x1b[0m\x1b[K" C_BOLD C_YELLOW " %s " C_RESET "%s", term_rows(), label,
                  buf);
        term_puts(line);
        const uint16_t k = nysh_getkey(-1);
        if (k == '\n') {
            return 1;
        }
        if (k == KEY_ESC || k == 0x03 || k == 0x11) {
            return 0;
        }
        if (k == '\b' && n > 0) {
            buf[--n] = '\0';
        } else if (k >= 0x20 && k < 0x7F && n + 1 < cap) {
            buf[n++] = (char)k;
            buf[n]   = '\0';
        }
    }
}

/* -- the command ------------------------------------------------------------------------------ */

static int ends_with(const char *s, const char *tail)
{
    const size_t a = strlen(s), b = strlen(tail);
    return a >= b && strcmp(s + a - b, tail) == 0;
}

static void pick_language(void)
{
    const char *dot = NULL;
    for (const char *c = path; *c != '\0'; c++) {
        if (*c == '.') {
            dot = c;
        }
    }
    const char *ext = dot != NULL ? dot + 1 : "";
    lang = (strcmp(ext, "c") == 0 || strcmp(ext, "h") == 0 || strcmp(ext, "asm") == 0) ? LANG_C
           : (strcmp(ext, "sh") == 0 || strcmp(ext, "nysh") == 0 || ends_with(path, "nyshrc")) ? LANG_SHELL
           : (strcmp(ext, "md") == 0) ? LANG_MD
                                       : LANG_TEXT;
}

static int cmd_edit(int argc, char **argv)
{
    if (argc != 2) {
        term_puts(C_RED "usage: edit file" C_RESET "\n");
        return 2;
    }
    vfs_node_t *n;
    if (vfs_lookup(argv[1], nysh_cwd_node(), &n) == VFS_OK && n->type == VFS_DIR) {
        term_printf(C_RED "edit: %s: is a directory" C_RESET "\n", argv[1]);
        return 1;
    }
    ksnprintf(path, sizeof(path), "%s", argv[1]);
    char abs[VFS_PATH_MAX];
    vfs_absolute(argv[1], nysh_cwd(), abs, sizeof(abs));
    nysh_display_path(abs, shown_name, sizeof(shown_name));
    pick_language();
    if (!load()) {
        term_puts(C_RED "edit: out of memory" C_RESET "\n");
        return 1;
    }
    cy = cx = top = left = want_col = 0;
    modified    = 0;
    query[0]    = '\0';
    message[0]  = '\0';
    int confirm_quit = 0;

    term_puts("\x1b[?1049h\x1b[6 q");
    for (;;) {
        draw();
        const uint16_t k = nysh_getkey(-1);
        if (k != 0x11) {
            confirm_quit = 0;
        }
        message[0] = '\0';
        line_t *l  = &lines[cy];
        int vertical = 0;
        switch (k) {
        case 0x11: /* ^Q */
            if (modified && !confirm_quit) {
                ksnprintf(message, sizeof(message), "unsaved changes: ^Q again to quit without saving, ^S to save");
                message_bad  = 1;
                confirm_quit = 1;
                break;
            }
            goto done;
        case 0x13: save(); break;                                   /* ^S */
        case 0x0B: cut_line(); break;                               /* ^K */
        case 0x15: paste_lines(); break;                            /* ^U */
        case 0x06:                                                  /* ^F */
            if (prompt_line("find:", query, sizeof(query)) && !find_next(cy, cx + 1)) {
                ksnprintf(message, sizeof(message), "not found: %s", query);
                message_bad = 1;
            }
            break;
        case 0x07: {                                                /* ^G */
            char num[16] = "";
            if (prompt_line("go to line:", num, sizeof(num))) {
                int v = 0;
                for (const char *c = num; *c >= '0' && *c <= '9'; c++) {
                    v = v * 10 + (*c - '0');
                }
                cy = v < 1 ? 0 : v > nlines ? nlines - 1 : v - 1;
                cx = 0;
            }
            break;
        }
        case KEY_UP:    if (cy > 0) { cy--; } vertical = 1; break;
        case KEY_DOWN:  if (cy + 1 < nlines) { cy++; } vertical = 1; break;
        case KEY_PGUP:  cy = cy > term_rows() - 3 ? cy - (term_rows() - 3) : 0; vertical = 1; break;
        case KEY_PGDN:  cy = cy + term_rows() - 3 < nlines ? cy + term_rows() - 3 : nlines - 1; vertical = 1; break;
        case KEY_LEFT:
            if (cx > 0) {
                cx = prev_char(l, cx);
            } else if (cy > 0) {
                cy--;
                cx = lines[cy].len;
            }
            break;
        case KEY_RIGHT:
            if (cx < l->len) {
                cx = next_char(l, cx);
            } else if (cy + 1 < nlines) {
                cy++;
                cx = 0;
            }
            break;
        case KEY_HOME:       cx = 0; break;
        case KEY_END:        cx = l->len; break;
        case KEY_CTRL_LEFT:  word_left(); break;
        case KEY_CTRL_RIGHT: word_right(); break;
        case '\n':           newline(); break;
        case '\b':           backspace(); break;
        case KEY_DELETE:     delete_forward(); break;
        case '\t':           insert_bytes("    ", 4); break;
        case KEY_PASTE: {
            size_t      cn;
            const char *clipboard = nysh_clipboard(&cn);
            for (size_t i = 0; i < cn; i++) {
                if (clipboard[i] == '\n') {
                    newline();
                } else {
                    insert_bytes(&clipboard[i], 1);
                }
            }
            break;
        }
        default:
            if (k >= 0x20 && k < 0x7F) {
                const char c = (char)k;
                insert_bytes(&c, 1);
            }
            break;
        }
        if (vertical) {
            cx = byte_at_column(&lines[cy], want_col);
        } else {
            want_col = column_of(&lines[cy], cx);
        }
        if (cx > lines[cy].len) {
            cx = lines[cy].len;
        }
    }
done:
    term_puts("\x1b[?1049l");
    free_buffer();
    return 0;
}

static void complete_edit(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi == 1) {
        nysh_complete_path(nysh_completing_word(), out);
    }
}

const command_t cmds_edit[] = {
    { "edit", "file", "a text editor: ^S saves, ^Q quits", "files", cmd_edit, complete_edit, CMD_FULLSCREEN },
};
const int cmds_edit_count = 1;
