/* Text commands: the right-hand side of a pipe - grep, head, tail, wc, nl,
 * sort, and the full-screen less and watch.
 *
 * Their input is another command's output exactly as it would have been
 * drawn, colours and all (see run_pipeline() in shell.c). Matching and
 * sorting look at the visible text only, and the colours are passed through,
 * so `help | grep sched` looks like help with the other lines gone. */

#include <kernel/nysh.h>
#include <kernel/timer.h>
#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/input.h>
#include <kernel/string.h>
#include <kernel/terminal.h>

#define KEY_ESC 0x1B

/* -- line helpers ----------------------------------------------------------------- */

int text_next_line(const char *data, size_t len, size_t *pos, const char **line)
{
    if (*pos >= len) {
        return -1;
    }
    const size_t start = *pos;
    size_t       end   = start;
    while (end < len && data[end] != '\n') {
        end++;
    }
    *line = data + start;
    *pos  = end < len ? end + 1 : len;
    return (int)(end - start);
}

/* The length of the escape sequence at s[i], or 0 if there is none. */
static int escape_len(const char *s, int i, int n)
{
    if (s[i] != 0x1B || i + 1 >= n) {
        return s[i] == 0x1B ? 1 : 0;
    }
    int j = i + 2;
    if (s[i + 1] == '[') {
        while (j < n && !((unsigned char)s[j] >= 0x40 && (unsigned char)s[j] <= 0x7E)) {
            j++;
        }
        return (j < n ? j + 1 : n) - i;
    }
    if (s[i + 1] == ']') {
        while (j < n && s[j] != 0x07 && !(s[j] == 0x1B && j + 1 < n && s[j + 1] == '\\')) {
            j++;
        }
        return (j < n ? (s[j] == 0x07 ? j + 1 : j + 2) : n) - i;
    }
    return 2;
}

int text_strip(const char *line, int n, char *out, int cap, uint16_t *map)
{
    int o = 0;
    for (int i = 0; i < n && o + 1 < cap;) {
        const int e = escape_len(line, i, n);
        if (e > 0) {
            i += e;
            continue;
        }
        if (line[i] == '\r') {
            i++;
            continue;
        }
        if (map != NULL) {
            map[o] = (uint16_t)i;
        }
        out[o++] = line[i++];
    }
    out[o] = '\0';
    return o;
}

static inline char fold(char c, int icase)
{
    return icase && c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

int text_find(const char *s, int n, const char *pat, int from, int icase)
{
    const int m = (int)strlen(pat);
    if (m == 0) {
        return -1;
    }
    for (int i = from; i + m <= n; i++) {
        int k = 0;
        while (k < m && fold(s[i + k], icase) == fold(pat[k], icase)) {
            k++;
        }
        if (k == m) {
            return i;
        }
    }
    return -1;
}

/* Output is staged and written in pieces: one term_write per byte would be
 * a parser round trip per byte. */
typedef struct {
    char   buf[512];
    size_t len;
} stage_t;

static void stage_put(stage_t *s, const char *p, size_t n)
{
    while (n > 0) {
        if (s->len == sizeof(s->buf)) {
            term_write(s->buf, s->len);
            s->len = 0;
        }
        const size_t room = sizeof(s->buf) - s->len;
        const size_t take = n < room ? n : room;
        memcpy(s->buf + s->len, p, take);
        s->len += take;
        p += take;
        n -= take;
    }
}

static void stage_flush(stage_t *s)
{
    if (s->len > 0) {
        term_write(s->buf, s->len);
        s->len = 0;
    }
}

#define STRIP_MAX 1024
#define MATCH_MAX 32

void text_put_highlighted(const char *line, int n, const char *pat, int icase, int width)
{
    static char     plain[STRIP_MAX];
    static uint16_t map[STRIP_MAX];
    const int       pn = text_strip(line, n, plain, sizeof(plain), map);

    /* The matches, in visible-text positions. */
    int ms[MATCH_MAX], me[MATCH_MAX], nm = 0;
    if (pat != NULL && pat[0] != '\0') {
        const int m = (int)strlen(pat);
        for (int at = text_find(plain, pn, pat, 0, icase); at >= 0 && nm < MATCH_MAX;
             at = text_find(plain, pn, pat, at + m, icase)) {
            ms[nm]   = at;
            me[nm++] = at + m;
        }
    }

    /* The line again, escape sequences and all, with inverse video switched
     * on and off around each match - 7 and 27 leave the line's own colours
     * alone, so a match in green shows as a green block. */
    stage_t st;
    st.len   = 0;
    int vi   = 0; /* visible byte index, as in plain[] */
    int col  = 0;
    int mi   = 0;
    int in_m = 0;
    for (int i = 0; i < n;) {
        const int e = escape_len(line, i, n);
        if (e > 0) {
            stage_put(&st, line + i, (size_t)e);
            i += e;
            continue;
        }
        if (line[i] == '\r') {
            i++;
            continue;
        }
        if ((line[i] & 0xC0) != 0x80) {
            if (width > 0 && col == width) {
                break;
            }
            col++;
        }
        if (in_m && mi < nm && vi == me[mi]) {
            stage_put(&st, "\x1b[27m", 5);
            in_m = 0;
            mi++;
        }
        if (!in_m && mi < nm && vi == ms[mi]) {
            stage_put(&st, "\x1b[7m", 4);
            in_m = 1;
        }
        stage_put(&st, line + i, 1);
        i++;
        vi++;
    }
    stage_put(&st, C_RESET, sizeof(C_RESET) - 1);
    stage_flush(&st);
}

/* -- arguments -------------------------------------------------------------------- */

static int need_input(const char *name, const char *example)
{
    if (nysh_stdin.data != NULL) {
        return 0;
    }
    term_printf(C_RED "%s" C_RESET C_GREY ": reads the output of another command, as in " C_RESET C_BOLD
                "%s" C_RESET "\n", name, example);
    return 1;
}

static int parse_count(const char *s, int *out)
{
    int n = 0, any = 0;
    for (; *s >= '0' && *s <= '9'; s++) {
        n   = n * 10 + (*s - '0');
        any = 1;
    }
    if (!any || *s != '\0') {
        return 0;
    }
    *out = n;
    return 1;
}

/* head and tail: [n], -n, or -n n. */
static int line_count_arg(int argc, char **argv, int *n)
{
    *n = 10;
    if (argc == 2 && argv[1][0] == '-' && parse_count(argv[1] + 1, n)) {
        return 1;
    }
    if (argc == 2 && parse_count(argv[1], n)) {
        return 1;
    }
    if (argc == 3 && strcmp(argv[1], "-n") == 0 && parse_count(argv[2], n)) {
        return 1;
    }
    return argc == 1;
}

/* Is there an upper-case letter: smart case, as in ripgrep and fzf - a
 * pattern in lower case matches either case, one with capitals is exact. */
static int has_upper(const char *s)
{
    for (; *s != '\0'; s++) {
        if (*s >= 'A' && *s <= 'Z') {
            return 1;
        }
    }
    return 0;
}

/* -- grep ----------------------------------------------------------------------------- */

static int cmd_grep(int argc, char **argv)
{
    int         invert = 0, count = 0, number = 0, force_icase = 0;
    const char *pat    = NULL;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] != '\0' && pat == NULL) {
            for (const char *f = argv[i] + 1; *f != '\0'; f++) {
                if (*f == 'v') {
                    invert = 1;
                } else if (*f == 'c') {
                    count = 1;
                } else if (*f == 'n') {
                    number = 1;
                } else if (*f == 'i') {
                    force_icase = 1;
                } else {
                    term_printf(C_RED "grep: unknown option -%c" C_RESET "\n", *f);
                    return 2;
                }
            }
        } else if (pat == NULL) {
            pat = argv[i];
        } else {
            term_puts(C_RED "grep: one pattern only; quote it if it has spaces" C_RESET "\n");
            return 2;
        }
    }
    if (pat == NULL) {
        term_puts(C_RED "usage: grep [-vcni] pattern" C_RESET "\n");
        return 2;
    }
    if (need_input("grep", "help | grep sched")) {
        return 2;
    }

    const int icase = force_icase || !has_upper(pat);
    static char plain[STRIP_MAX];
    size_t      pos = 0;
    const char *line;
    int         n, lineno = 0, matched = 0;
    while ((n = text_next_line(nysh_stdin.data, nysh_stdin.len, &pos, &line)) >= 0) {
        lineno++;
        const int pn  = text_strip(line, n, plain, sizeof(plain), NULL);
        const int hit = text_find(plain, pn, pat, 0, icase) >= 0;
        if (hit == invert) {
            continue;
        }
        matched++;
        if (count) {
            continue;
        }
        if (number) {
            term_printf(C_GREEN "%4d" C_RESET C_GREY G_V C_RESET " ", lineno);
        }
        text_put_highlighted(line, n, invert ? NULL : pat, icase, 0);
        term_puts("\n");
    }
    if (count) {
        term_printf("%d\n", matched);
    }
    return matched > 0 ? 0 : 1;
}

/* -- head, tail, wc, nl ------------------------------------------------------------ */

static int cmd_head(int argc, char **argv)
{
    int want;
    if (!line_count_arg(argc, argv, &want)) {
        term_puts(C_RED "usage: head [n]" C_RESET "\n");
        return 2;
    }
    if (need_input("head", "history | head 5")) {
        return 2;
    }
    size_t      pos = 0;
    const char *line;
    int         n;
    for (int i = 0; i < want && (n = text_next_line(nysh_stdin.data, nysh_stdin.len, &pos, &line)) >= 0; i++) {
        term_write(line, (size_t)n);
        term_puts(C_RESET "\n");
    }
    return 0;
}

static int cmd_tail(int argc, char **argv)
{
    int want;
    if (!line_count_arg(argc, argv, &want)) {
        term_puts(C_RED "usage: tail [n]" C_RESET "\n");
        return 2;
    }
    if (need_input("tail", "help | tail 3")) {
        return 2;
    }
    size_t      pos = 0;
    const char *line;
    int         total = 0;
    while (text_next_line(nysh_stdin.data, nysh_stdin.len, &pos, &line) >= 0) {
        total++;
    }
    pos = 0;
    int n;
    for (int i = 0; (n = text_next_line(nysh_stdin.data, nysh_stdin.len, &pos, &line)) >= 0; i++) {
        if (i >= total - want) {
            term_write(line, (size_t)n);
            term_puts(C_RESET "\n");
        }
    }
    return 0;
}

static int cmd_wc(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (need_input("wc", "help | wc")) {
        return 2;
    }
    static char plain[STRIP_MAX];
    size_t      pos = 0;
    const char *line;
    int         n;
    uint64_t    lines = 0, words = 0, chars = 0;
    while ((n = text_next_line(nysh_stdin.data, nysh_stdin.len, &pos, &line)) >= 0) {
        lines++;
        const int pn = text_strip(line, n, plain, sizeof(plain), NULL);
        int       in_word = 0;
        for (int i = 0; i < pn; i++) {
            const int space = plain[i] == ' ' || plain[i] == '\t';
            words += !space && !in_word;
            in_word = !space;
            chars += (plain[i] & 0xC0) != 0x80;
        }
    }
    term_printf(C_BOLD "%lu" C_RESET C_GREY " lines  " C_RESET C_BOLD "%lu" C_RESET C_GREY " words  " C_RESET
                C_BOLD "%lu" C_RESET C_GREY " characters" C_RESET "\n", lines, words, chars);
    return 0;
}

static int cmd_nl(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (need_input("nl", "help | nl")) {
        return 2;
    }
    size_t      pos = 0;
    const char *line;
    int         n, i = 0;
    while ((n = text_next_line(nysh_stdin.data, nysh_stdin.len, &pos, &line)) >= 0) {
        term_printf(C_GREY "%5d " G_V C_RESET " ", ++i);
        term_write(line, (size_t)n);
        term_puts(C_RESET "\n");
    }
    return 0;
}

/* -- sort --------------------------------------------------------------------------- */

#define SORT_MAX 2048

static struct {
    uint32_t off, len;   /* the line, in nysh_stdin */
    uint32_t koff, klen; /* its visible text, in keys[] */
} sort_lines[SORT_MAX];
static uint16_t sort_order[SORT_MAX], sort_tmp[SORT_MAX];
static char     sort_keys[64 * 1024];
static int      sort_numeric, sort_reverse;

static int64_t leading_number(const char *s, uint32_t n)
{
    uint32_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) {
        i++;
    }
    int neg = 0;
    if (i < n && s[i] == '-') {
        neg = 1;
        i++;
    }
    int64_t v = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        v = v * 10 + (s[i++] - '0');
    }
    return neg ? -v : v;
}

static int sort_cmp(int a, int b)
{
    const char *ka = sort_keys + sort_lines[a].koff, *kb = sort_keys + sort_lines[b].koff;
    const uint32_t la = sort_lines[a].klen, lb = sort_lines[b].klen;
    int r = 0;
    if (sort_numeric) {
        const int64_t va = leading_number(ka, la), vb = leading_number(kb, lb);
        r = va < vb ? -1 : va > vb;
    }
    if (r == 0) {
        const uint32_t m = la < lb ? la : lb;
        for (uint32_t i = 0; i < m && r == 0; i++) {
            r = (unsigned char)ka[i] - (unsigned char)kb[i];
        }
        if (r == 0) {
            r = la < lb ? -1 : la > lb;
        }
    }
    return sort_reverse ? -r : r;
}

/* A merge sort: stable, so -n keeps equal numbers in their text order. */
static void sort_range(int lo, int hi)
{
    if (hi - lo < 2) {
        return;
    }
    const int mid = (lo + hi) / 2;
    sort_range(lo, mid);
    sort_range(mid, hi);
    int i = lo, j = mid, k = lo;
    while (i < mid && j < hi) {
        sort_tmp[k++] = sort_cmp(sort_order[j], sort_order[i]) < 0 ? sort_order[j++] : sort_order[i++];
    }
    while (i < mid) {
        sort_tmp[k++] = sort_order[i++];
    }
    while (j < hi) {
        sort_tmp[k++] = sort_order[j++];
    }
    for (k = lo; k < hi; k++) {
        sort_order[k] = sort_tmp[k];
    }
}

static int cmd_sort(int argc, char **argv)
{
    sort_numeric = sort_reverse = 0;
    for (int i = 1; i < argc; i++) {
        for (const char *f = argv[i][0] == '-' ? argv[i] + 1 : ""; *f != '\0'; f++) {
            if (*f == 'n') {
                sort_numeric = 1;
            } else if (*f == 'r') {
                sort_reverse = 1;
            } else {
                term_puts(C_RED "usage: sort [-nr]" C_RESET "\n");
                return 2;
            }
        }
        if (argv[i][0] != '-') {
            term_puts(C_RED "usage: sort [-nr]" C_RESET "\n");
            return 2;
        }
    }
    if (need_input("sort", "ps | sort -nr")) {
        return 2;
    }

    size_t      pos = 0, ko = 0;
    const char *line;
    int         n, count = 0;
    while ((n = text_next_line(nysh_stdin.data, nysh_stdin.len, &pos, &line)) >= 0 && count < SORT_MAX) {
        const int k = text_strip(line, n, sort_keys + ko, (int)(sizeof(sort_keys) - ko), NULL);
        sort_lines[count].off  = (uint32_t)(line - nysh_stdin.data);
        sort_lines[count].len  = (uint32_t)n;
        sort_lines[count].koff = (uint32_t)ko;
        sort_lines[count].klen = (uint32_t)k;
        sort_order[count]      = (uint16_t)count;
        ko += (size_t)k + 1;
        count++;
    }
    sort_range(0, count);
    for (int i = 0; i < count; i++) {
        term_write(nysh_stdin.data + sort_lines[sort_order[i]].off, sort_lines[sort_order[i]].len);
        term_puts(C_RESET "\n");
    }
    return 0;
}

/* -- the pager ---------------------------------------------------------------------- */

#define PAGE_LINES_MAX 4096

static NYSH_STATE uint32_t page_start[PAGE_LINES_MAX];
static NYSH_STATE uint32_t page_len[PAGE_LINES_MAX];

/* Reads a line of text in the bottom row, for / in the pager. */
static int read_query(const char *lead, char *q, size_t cap)
{
    size_t n = 0;
    q[0]     = '\0';
    for (;;) {
        term_printf("\x1b[%d;1H\x1b[0m\x1b[K" C_BOLD C_YELLOW "%s" C_RESET "%s\x1b[?25h", term_rows(), lead, q);
        const uint16_t k = nysh_getkey(-1);
        if (k == '\n') {
            term_puts("\x1b[?25l");
            return n > 0;
        }
        if (k == KEY_ESC || k == 0x03) {
            term_puts("\x1b[?25l");
            return 0;
        }
        if (k == '\b') {
            if (n > 0) {
                q[--n] = '\0';
            }
        } else if (k >= 0x20 && k < 0x7F && n + 1 < cap) {
            q[n++] = (char)k;
            q[n]   = '\0';
        }
    }
}

static int page_line_has(int i, const char *data, const char *pat, int icase)
{
    static char plain[STRIP_MAX];
    const int   pn = text_strip(data + page_start[i], (int)page_len[i], plain, sizeof(plain), NULL);
    return text_find(plain, pn, pat, 0, icase) >= 0;
}

void nysh_page(const char *title, const char *data, size_t len)
{
    int         count = 0;
    size_t      pos   = 0;
    const char *line;
    int         n;
    while (count < PAGE_LINES_MAX && (n = text_next_line(data, len, &pos, &line)) >= 0) {
        page_start[count] = (uint32_t)(line - data);
        page_len[count]   = (uint32_t)n;
        count++;
    }

    const int body = term_rows() - 1; /* the last row is the pager's bar */

    /* What fits needs no pager, as with less -F. */
    if (count <= body) {
        term_write(data, len);
        return;
    }

    char       query[64] = "";
    int        icase     = 1;
    int        top       = 0;
    const char *note     = NULL;
    term_puts("\x1b[?1049h\x1b[?25l");
    for (;;) {
        const int cols    = term_cols();
        const int max_top = count - body > 0 ? count - body : 0;
        top               = top < 0 ? 0 : top > max_top ? max_top : top;

        for (int r = 0; r < body; r++) {
            term_printf("\x1b[%d;1H", r + 1);
            if (top + r < count) {
                text_put_highlighted(data + page_start[top + r], (int)page_len[top + r], query, icase, cols);
            }
            term_puts("\x1b[0m\x1b[K");
        }

        /* The bar: what this is, where we are, and the keys. */
        char  bar[512];
        pl_t  p;
        const int last = top + body < count ? top + body : count;
        pl_init(&p, bar, sizeof(bar), PL_ARROW);
        pl_seg(&p, ANSI_MAGENTA, PL_AUTO, C_BOLD " " G_DIAMOND " %s " C_NOBOLD, title);
        pl_seg(&p, PL_SURFACE2, PL_FG, " lines %d-%d of %d ", top + 1, last, count);
        pl_seg(&p, PL_SURFACE, PL_FG, " %d%% ", max_top > 0 ? top * 100 / max_top : 100);
        if (query[0] != '\0') {
            pl_seg(&p, ANSI_YELLOW, PL_AUTO, " /%s ", query);
        }
        pl_end(&p);
        term_printf("\x1b[%d;1H\x1b[0m%s\x1b[K", term_rows(), bar);
        if (note != NULL) {
            term_printf("  " C_RED "%s" C_RESET, note);
        } else {
            static const char hint[] = G_UP G_DOWN " PgUp PgDn g G  / search  n N  q quit";
            const int         w      = ui_width(hint) + 1;
            if (ui_width(bar) + w + 2 <= cols) {
                term_printf("\x1b[%dG" C_GREY "%s" C_RESET, cols - w + 1, hint);
            }
        }
        note = NULL;

        const uint16_t k = nysh_getkey(-1);
        if (k == 'q' || k == 'Q' || k == KEY_ESC || k == 0x03) {
            break;
        }
        switch (k) {
        case KEY_DOWN: case 'j': case '\n':        top++; break;
        case KEY_UP:   case 'k':                   top--; break;
        case KEY_PGDN: case KEY_SHIFT_PGDN: case ' ': case 'f': top += body - 1; break;
        case KEY_PGUP: case KEY_SHIFT_PGUP: case 'b': top -= body - 1; break;
        case 'd':                                  top += body / 2; break;
        case 'u':                                  top -= body / 2; break;
        case KEY_HOME: case 'g':                   top = 0; break;
        case KEY_END:  case 'G':                   top = max_top; break;
        case '/':
            if (read_query("/", query, sizeof(query))) {
                icase = !has_upper(query);
            } else {
                break;
            }
            __attribute__((fallthrough)); /* and search from here */
        case 'n':
        case 'N': {
            if (query[0] == '\0') {
                break;
            }
            const int dir  = k == 'N' ? -1 : 1;
            int       from = k == '/' ? top : top + dir;
            int       i    = from;
            while (i >= 0 && i < count && !page_line_has(i, data, query, icase)) {
                i += dir;
            }
            if (i >= 0 && i < count) {
                top = i;
            } else {
                note = "not found";
            }
            break;
        }
        default:
            break;
        }
    }
    term_puts("\x1b[?25h\x1b[?1049l");
}

static int cmd_less(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (need_input("less", "help | less")) {
        return 2;
    }
    nysh_page("less", nysh_stdin.data, nysh_stdin.len);
    return 0;
}

/* -- watch ---------------------------------------------------------------------------- */

static NYSH_STATE char watch_buf[64 * 1024];

static int cmd_watch(int argc, char **argv)
{
    int interval = 1000, first = 1;
    if (argc > 2 && strcmp(argv[1], "-n") == 0) {
        if (!parse_count(argv[2], &interval) || interval < 50) {
            term_puts(C_RED "watch: -n takes milliseconds, at least 50" C_RESET "\n");
            return 2;
        }
        first = 3;
    }
    if (first >= argc) {
        term_puts(C_RED "usage: watch [-n ms] command..." C_RESET "\n");
        return 2;
    }

    const command_t *c = nysh_command_find(argv[first]);
    if (c != NULL && (c->flags & CMD_FULLSCREEN)) {
        term_printf(C_RED "watch: " C_BOLD "%s" C_NOBOLD " is full-screen already" C_RESET "\n", argv[first]);
        return 1;
    }

    char   cmd[NYSH_LINE_MAX];
    size_t cl = 0;
    cmd[0]    = '\0';
    for (int i = first; i < argc && cl + 1 < sizeof(cmd); i++) {
        cl += (size_t)ksnprintf(cmd + cl, sizeof(cmd) - cl, "%s%s", i > first ? " " : "", argv[i]);
    }

    char every[24];
    ui_duration(every, sizeof(every), (uint64_t)interval * 1000000ULL);

    term_puts("\x1b[?1049h\x1b[?25l");
    int status = 0;
    for (uint64_t runs = 1;; runs++) {
        const uint64_t started = timer_ticks();
        const uint64_t t0      = rdtsc();
        term_capture_begin(watch_buf, sizeof(watch_buf));
        status = nysh_exec(cmd);
        int          truncated;
        const size_t len = term_capture_end(&truncated);
        char         took[24];
        ui_duration(took, sizeof(took), timer_cycles_to_ns(rdtsc() - t0));

        const int  cols = term_cols();
        rtc_time_t wall;
        timer_localtime(&wall);

        static char head[512]; /* static: watch never runs inside watch */
        pl_t        p;
        pl_init(&p, head, sizeof(head), PL_ARROW);
        pl_seg(&p, ANSI_CYAN, PL_AUTO, C_BOLD " " G_DIAMOND " watch " C_NOBOLD);
        pl_seg(&p, PL_SURFACE2, PL_FG, " every %s ", every);
        pl_seg(&p, PL_SURFACE, PL_FG, " %s ", cmd);
        pl_seg(&p, status == 0 ? ANSI_GREEN : ANSI_RED, PL_AUTO, status == 0 ? " " G_CHECK " %s " : " " G_CROSS
               " %s ", took);
        pl_end(&p);
        char right[64];
        ksnprintf(right, sizeof(right), C_GREY "#%lu  " C_RESET C_BOLD "%02u:%02u:%02u " C_RESET, runs, wall.hour,
                  wall.minute, wall.second);
        term_printf("\x1b[H\x1b[0m%s\x1b[K", head);
        if (ui_width(head) + ui_width(right) + 1 <= cols) {
            term_printf("\x1b[%dG%s", cols - ui_width(right) + 1, right);
        }
        term_puts("\x1b[2;1H\x1b[K");

        size_t      pos = 0;
        const char *line;
        int         n, r = 3;
        while (r < term_rows() && (n = text_next_line(watch_buf, len, &pos, &line)) >= 0) {
            term_printf("\x1b[%d;1H", r++);
            text_put_highlighted(line, n, NULL, 0, cols);
            term_puts("\x1b[K");
        }
        for (; r <= term_rows(); r++) {
            term_printf("\x1b[%d;1H\x1b[0m\x1b[K", r);
        }
        if (truncated) {
            term_printf("\x1b[%d;1H" C_YELLOW "(only the first %u KiB shown)" C_RESET, term_rows(),
                        (unsigned)(sizeof(watch_buf) / 1024));
        }

        /* Wait out the interval, measured from the start of this run. */
        const uint64_t deadline = started + timer_ms_to_ticks((uint64_t)interval);
        uint16_t       k        = 0;
        while (timer_ticks() < deadline) {
            k = nysh_getkey((int64_t)((deadline - timer_ticks()) * 1000 / TIMER_HZ) + 1);
            if (k != 0) {
                break;
            }
        }
        /* Ctrl+C may also have been taken by the command itself - watch
         * 'sleep 500' - which leaves it noted rather than as a key. */
        if (k == 'q' || k == 'Q' || k == KEY_ESC || k == 0x03 || nysh_interrupted()) {
            break;
        }
    }
    term_puts("\x1b[?25h\x1b[?1049l");
    return status;
}

static void complete_watch(int argi, char **argv, completion_t *out)
{
    if (argi == 1) {
        completion_add(out, "-n", "the interval, in milliseconds");
    }
    const int first = argv[1] != NULL && strcmp(argv[1], "-n") == 0 ? 3 : 1;
    if (argi == first) {
        complete_runnable(1, argv, out);
    }
}

/* -- the table ------------------------------------------------------------------------ */

/* -- files as well as pipes -------------------------------------------------------- */

/* The text commands read their input from a pipe, or from files named after
 * their own arguments. These say where the files start, and the wrapper
 * gives the command its arguments alone, with the files as its input. */
static int with_files(int (*fn)(int, char **), int argc, char **argv, int first, const char *who)
{
    if (first >= argc) {
        return fn(argc, argv);
    }
    if (nysh_input_files(argc, argv, first, who) != 0) {
        return 2;
    }
    const int st = fn(first, argv);
    nysh_input_release();
    return st;
}

/* After the options and the pattern. */
static int grep_files(int argc, char **argv)
{
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        i++;
    }
    return with_files(cmd_grep, argc, argv, i + 1, "grep");
}

/* After [n], -n or -n n. */
static int count_first_file(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "-n") == 0) {
        return 3;
    }
    if (argc > 1 && (argv[1][0] == '-' || (argv[1][0] >= '0' && argv[1][0] <= '9'))) {
        int numeric = 1;
        for (const char *c = argv[1] + (argv[1][0] == '-'); *c != '\0'; c++) {
            numeric &= *c >= '0' && *c <= '9';
        }
        return numeric ? 2 : 1;
    }
    return 1;
}

static int head_files(int argc, char **argv)
{
    return with_files(cmd_head, argc, argv, count_first_file(argc, argv), "head");
}

static int tail_files(int argc, char **argv)
{
    return with_files(cmd_tail, argc, argv, count_first_file(argc, argv), "tail");
}

static int wc_files(int argc, char **argv)   { return with_files(cmd_wc, argc, argv, 1, "wc"); }
static int nl_files(int argc, char **argv)   { return with_files(cmd_nl, argc, argv, 1, "nl"); }
static int less_files(int argc, char **argv) { return with_files(cmd_less, argc, argv, 1, "less"); }

static int sort_files(int argc, char **argv)
{
    int i = 1;
    while (i < argc && argv[i][0] == '-') {
        i++;
    }
    return with_files(cmd_sort, argc, argv, i, "sort");
}

/* -- the table ------------------------------------------------------------------------ */

const command_t cmds_text[] = {
    { "grep",  "[-vcni] pat [file...]", "lines that match, matches highlighted", "text", grep_files, NULL, 0 },
    { "head",  "[n] [file...]",         "the first n lines (10)",                "text", head_files, NULL, 0 },
    { "tail",  "[n] [file...]",         "the last n lines (10)",                 "text", tail_files, NULL, 0 },
    { "wc",    "[file...]",             "count lines, words and characters",     "text", wc_files, NULL, 0 },
    { "nl",    "[file...]",             "number the lines",                      "text", nl_files, NULL, 0 },
    { "sort",  "[-nr] [file...]",       "sort lines: -n by number, -r reversed", "text", sort_files, NULL, 0 },
    { "less",  "[file]",                "page through it, with / to search",     "text", less_files, NULL, CMD_FULLSCREEN },
    { "watch", "[-n ms] command...",    "rerun a command, full screen",          "text", cmd_watch, complete_watch,
      CMD_FULLSCREEN },
};
const int cmds_text_count = (int)(sizeof(cmds_text) / sizeof(cmds_text[0]));
