/* c: C, a line at a time - nyrf's C shell.
 *
 *   c                    type C, see what it does
 *   c file.c...          the files' functions and types first, then the same
 *   c -e 'expression'    one entry, its value printed plainly: for pipes
 *
 * An entry is a statement, a declaration, a function, a type, an #include,
 * or an expression; one that is not finished - its braces or brackets
 * still open - goes on to the next line. An expression without a ; after
 * it has its value shown, with its type: (int) 42, (double) 0.1,
 * (char *) "text", a struct member by member.
 *
 * How it works. cc's passes are linked in (cc.c, with CC_LIBRARY), so an
 * entry is compiled in this process, in a few milliseconds. The session
 * is kept as text: the #includes, types and functions typed so far, and a
 * global for each variable an entry declared - int x = 42; becomes the
 * global int x, and the assignment x = 42, which runs once, in that
 * entry. Each entry is then a program of its own - the session, then the
 * entry as the body of a function - run as a child and waited for.
 *
 * What makes the variables last from one entry's program to the next is
 * the layout: cc links each program so that every global, every string
 * and the heap is at an address that does not move between entries
 * (link.c's persist), and the program writes its memory to a file when it
 * ends and the next reads it back when it starts (/usr/lib/nyrf/repl.c).
 * A pointer kept in a variable, to a string or to something malloc gave,
 * still points at it. What is outside memory does not last: an open FILE,
 * the code's addresses when a function is redefined.
 *
 * Commands: :help :vars :funcs :types :list :reset :load file.c
 * :save file.c :time :quit. The line can be edited - arrows, Home, End,
 * Ctrl+A/E/K/U/W - and the arrows up and down go through the history,
 * which is kept in ~/.c_history. */

#define CC_LIBRARY
#include "cc.c"

/* /bin's library has no streams - its printf writes at once - and not every key's name. */
#ifdef stdout
#define flush_out() fflush(stdout)
#else
#define flush_out() ((void)0)
#endif
#ifndef KEY_HOME
#define KEY_HOME   0x104
#define KEY_END    0x105
#define KEY_DELETE 0x106
#endif

#define REGION_BASE 0x20000000L
#define REGION_SIZE (4L << 20) /* the session's globals and strings: the heap starts after */
#define LINE_MAX_C  4096

/* -- the session -- */

typedef struct Item {
    struct Item *next;
    int          kind; /* REPL_DECL, REPL_TEXT, or 'D' a directive */
    char        *name;
    char        *text;
} Item;

typedef struct Ran {
    struct Ran *next;
    char       *text; /* a statement entry, as :save writes it into main */
} Ran;

static Item   *session;
static Ran    *ran, *ran_tail;
static Persist layout;
static char    state_path[64];
static char    prog_path[64];
static int     plain_mode, show_time, interactive;

static const char *prelude =
    "#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <math.h>\n#include <ctype.h>\n"
    "#include <stdbool.h>\n#include <stdint.h>\n#include <limits.h>\n#include <time.h>\n";

static char *heap_copy(const char *s)
{
    return hstrdup(s);
}

static void session_add(int kind, const char *name, const char *text)
{
    /* a name again replaces what it named */
    if (name != NULL) {
        for (Item **p = &session; *p != NULL;) {
            if ((*p)->name != NULL && strcmp((*p)->name, name) == 0 && ((*p)->kind == kind || kind == REPL_DECL)) {
                Item *dead = *p;
                *p         = dead->next;
                free(dead->name);
                free(dead->text);
                free(dead);
                continue;
            }
            p = &(*p)->next;
        }
    }
    Item *it = calloc(1, sizeof(Item));
    it->kind = kind;
    it->name = name != NULL ? heap_copy(name) : NULL;
    it->text = heap_copy(text);
    Item **tail = &session;
    while (*tail != NULL) {
        tail = &(*tail)->next;
    }
    *tail = it;
}

static void session_free(void)
{
    while (session != NULL) {
        Item *n = session->next;
        free(session->name);
        free(session->text);
        free(session);
        session = n;
    }
    while (ran != NULL) {
        Ran *n = ran->next;
        free(ran->text);
        free(ran);
        ran = n;
    }
    ran_tail = NULL;
}

/* The program for an entry: the prelude, the session, then the entry as a function's body. */
static char *program_text(const char *entry, const char *extra_top, int *entry_off)
{
    Buf b = { 0 };
    buf_str(&b, prelude);
    for (Item *it = session; it != NULL; it = it->next) {
        buf_str(&b, it->text);
        buf_str(&b, "\n");
    }
    if (extra_top != NULL) {
        buf_str(&b, extra_top);
        buf_str(&b, "\n");
    }
    buf_str(&b, "void __repl_begin(long, long, long, const char *, int);\n"
                "void __repl_entry(void);\n"
                "int __repl_main(int argc, char **argv)\n{\n"
                "    __repl_begin(strtol(argv[1], 0, 0), strtol(argv[2], 0, 0), strtol(argv[3], 0, 0),\n"
                "                 argv[4][0] ? argv[4] : 0, argv[5][0] == '1');\n"
                "    __repl_entry();\n"
                "    exit(0);\n}\n"
                "void __repl_entry(void)\n{\n#line 1 \"input\"\n");
    *entry_off = b.n;
    buf_str(&b, entry);
    buf_str(&b, "\n}\n");
    buf_add(&b, "", 1);
    return b.p;
}

/* -- compiling an entry, with cc's passes, here -- */

static char *program_buf; /* the last one's text: the REPL_RANGE pointers point into it */

static int compile_entry(const char *entry, const char *extra_top, int *entry_off)
{
    cc_reset();
    repl_mode          = 1;
    repl_no_show_calls = plain_mode;
    entry_symbol       = "__repl_main";
    persist            = &layout;
    warnings           = W_DEFAULT | W_PARENTHESES;
    free(program_buf);
    program_buf = program_text(entry, extra_top, entry_off);
    Recover top;
    top_recover = &top;
    if (__builtin_setjmp(top.jb)) {
        top_recover = NULL;
        return 0;
    }
    compile_file(CC_ROOT "/usr/lib/nyrf/libc.c");
    compile_file(CC_ROOT "/usr/lib/nyrf/repl.c");
    memset(&macros, 0, sizeof(macros));
    pp_init();
    conds = NULL;
    tu++;
    memset(&file_scope, 0, sizeof(file_scope));
    scope = &file_scope;
    parse(preprocess(tokenize(new_file("input", program_buf))));
    if (nerrors > 0) {
        top_recover = NULL;
        return 0;
    }
    mark_all_live(1);
    Object *o = new_object("<entry>");
    cur_obj   = o;
    codegen_functions(1);
    emit_data(o);
    long code, data;
    const long size = nerrors == 0 ? link_program(&o, 1, prog_path, &code, &data) : 0;
    free_object(o);
    top_recover = NULL;
    return size > 0;
}

/* The program for the last entry, run: its exit status, as wait gives it. */
static int run_entry(int keep_state)
{
    char base[24], used[24], heap[24];
    snprintf(base, sizeof(base), "%ld", layout.base);
    snprintf(used, sizeof(used), "%ld", layout.used);
    snprintf(heap, sizeof(heap), "%ld", layout.base + layout.size);
    char *argv[] = { prog_path, base, used, heap, keep_state ? state_path : "", plain_mode ? "1" : "0", NULL };
    const int pid = spawn(prog_path, argv);
    if (pid < 0) {
        printf("c: the entry's program could not be started\n");
        return -1;
    }
    int status = 0;
    wait(pid, &status);
    return status;
}

/* What the entry declared and defined, into the session; its statements into what :save writes. */
static void commit(const char *entry, int entry_off)
{
    /* repl_items is newest first: oldest first here */
    int n = 0;
    for (ReplItem *it = repl_items; it != NULL; it = it->next) {
        n++;
    }
    ReplItem **all = malloc(sizeof(ReplItem *) * (size_t)(n + 1));
    int        k   = n;
    for (ReplItem *it = repl_items; it != NULL; it = it->next) {
        all[--k] = it;
    }
    for (int i = 0; i < n; i++) {
        if (all[i]->kind == REPL_DECL || all[i]->kind == REPL_TEXT) {
            session_add(all[i]->kind, all[i]->name, all[i]->text);
        }
    }
    /* the statements left when the declarations and definitions are taken out */
    Buf        b    = { 0 };
    const char *text = program_buf + entry_off;
    const int   len  = (int)strlen(entry);
    int         at   = 0;
    for (int i = 0; i < n; i++) {
        if (all[i]->kind != REPL_RANGE) {
            continue;
        }
        const int s = (int)(all[i]->start - text), e = (int)(all[i]->end - text);
        if (s < at || s > len || e > len || e < s) {
            continue; /* not in the entry's own text */
        }
        buf_add(&b, text + at, s - at);
        buf_str(&b, all[i]->text);
        at = e;
    }
    buf_add(&b, text + at, len - at);
    buf_add(&b, "", 1);
    /* only what is left that is more than space */
    int blank = 1;
    for (const char *p = b.p; *p; p++) {
        blank &= *p == ' ' || *p == '\t' || *p == '\n' || *p == ';';
    }
    if (!blank) {
        Ran *r = calloc(1, sizeof(Ran));
        /* a shown expression has no ; of its own */
        int  e = (int)strlen(b.p);
        while (e > 0 && (b.p[e - 1] == ' ' || b.p[e - 1] == '\n' || b.p[e - 1] == '\t')) {
            e--;
        }
        r->text = e > 0 && b.p[e - 1] != ';' && b.p[e - 1] != '}' ? format("%.*s;", e, b.p) : format("%.*s", e, b.p);
        r->text = heap_copy(r->text);
        if (ran_tail != NULL) {
            ran_tail->next = r;
        } else {
            ran = r;
        }
        ran_tail = r;
    }
    buf_free(&b);
    free(all);
}

/* One entry, compiled and run; kept if it ran to its end. */
static int do_entry(const char *entry)
{
    const uint64_t t0 = uptime_ns();
    int            off;
    const char    *p = entry;
    while (*p == ' ' || *p == '\t' || *p == '\n') {
        p++;
    }
    if (*p == '#') {
        /* a directive: tried with an empty entry, kept if it compiles */
        if (!compile_entry("", entry, &off)) {
            return 1;
        }
        session_add('D', NULL, entry);
        return 0;
    }
    if (!compile_entry(entry, NULL, &off)) {
        return 1;
    }
    const uint64_t t1     = uptime_ns();
    const int      status = run_entry(!plain_mode);
    const uint64_t t2     = uptime_ns();
    if (show_time) {
        printf("\x1b[2m[compiled in %lu ms, ran in %lu ms]\x1b[0m\n", (unsigned long)((t1 - t0) / 1000000),
               (unsigned long)((t2 - t1) / 1000000));
    }
    if (status >= 128) {
        /* a fault ended it: what it left is not kept */
        printf("\x1b[31m(the entry did not finish: nothing it did is kept)\x1b[0m\n");
        return status;
    }
    commit(entry, off);
    layout.prev_used = layout.used;
    return status;
}

/* -- commands -- */

static void cmd_vars(void)
{
    Buf b = { 0 };
    int any = 0;
    for (Item *it = session; it != NULL; it = it->next) {
        if (it->kind == REPL_DECL) {
            buf_printf(&b, "printf(\"  %s = \"); __builtin_repl_show(%s);\n", it->name, it->name);
            any = 1;
        }
    }
    buf_add(&b, "", 1);
    if (!any) {
        printf("  no variables yet: int x = 42; makes one\n");
    } else {
        int off;
        if (compile_entry(b.p, NULL, &off)) {
            run_entry(1);
        }
    }
    buf_free(&b);
}

static void print_first_line(const char *s)
{
    const char *e = s;
    while (*e && *e != '\n' && *e != '{') {
        e++;
    }
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) {
        e--;
    }
    printf("  %.*s\n", (int)(e - s), s);
}

static void cmd_list(int what) /* 'f' functions, 't' types, 'a' all */
{
    int any = 0;
    for (Item *it = session; it != NULL; it = it->next) {
        if (what == 'a') {
            printf("%s\n", it->text);
            any = 1;
            continue;
        }
        if (it->kind != REPL_TEXT) {
            continue;
        }
        const int is_type = strncmp(it->text, "typedef", 7) == 0 || strncmp(it->text, "struct", 6) == 0 ||
                            strncmp(it->text, "union", 5) == 0 || strncmp(it->text, "enum", 4) == 0;
        if ((what == 't') == is_type) {
            print_first_line(it->text);
            any = 1;
        }
    }
    if (!any) {
        printf("  none yet\n");
    }
}

static int cmd_load(const char *path)
{
    long  len;
    char *text = read_file(path, &len);
    if (text == NULL) {
        printf("c: %s cannot be read\n", path);
        return 1;
    }
    /* tried first: the session and the file, with an empty entry */
    int off;
    if (!compile_entry("", text, &off)) {
        free(text);
        return 1;
    }
    session_add(REPL_TEXT, NULL, text);
    free(text);
    printf("\x1b[2m%s: loaded\x1b[0m\n", path);
    return 0;
}

static void cmd_save(const char *path)
{
    Buf b = { 0 };
    buf_str(&b, "/* written by c, nyrf's C shell: the session as a program */\n");
    buf_str(&b, prelude);
    for (Item *it = session; it != NULL; it = it->next) {
        buf_str(&b, it->text);
        buf_str(&b, "\n");
    }
    buf_str(&b, "\nint main(void)\n{\n");
    for (Ran *r = ran; r != NULL; r = r->next) {
        buf_str(&b, "    ");
        for (const char *p = r->text; *p; p++) {
            buf_add(&b, p, 1);
            if (*p == '\n' && p[1] != '\0') {
                buf_str(&b, "    ");
            }
        }
        buf_str(&b, "\n");
    }
    buf_str(&b, "    return 0;\n}\n");
    const int fd = open(path, O_WRITE);
    if (fd < 0 || write(fd, b.p, (size_t)b.n) != b.n) {
        printf("c: %s cannot be written\n", path);
    } else {
        printf("\x1b[2m%s: %d bytes, the session as a program (cc %s)\x1b[0m\n", path, b.n, path);
    }
    if (fd >= 0) {
        close(fd);
    }
    buf_free(&b);
}

static void reset_layout(void)
{
    for (int i = 0; i < layout.slots.cap; i++) {
        if (layout.slots.keys != NULL && layout.slots.keys[i] != NULL) {
            free(layout.slots.keys[i]);
            free(layout.slots.vals[i]);
        }
    }
    free(layout.slots.keys);
    free(layout.slots.vals);
    memset(&layout, 0, sizeof(layout));
    layout.slots.heap = 1;
    layout.base       = REGION_BASE;
    layout.size       = REGION_SIZE;
    unlink(state_path);
}

static void help(void)
{
    printf("c: C, a line at a time. Type a statement, a declaration, a function or an #include;\n"
           "an expression without a ; shows its value. Braces left open go on to the next line.\n\n"
           "  int x = 6 * 7;        a variable, kept for the next entries\n"
           "  x                     (int) 42\n"
           "  printf(\"%%d\\n\", x);   runs\n"
           "  int sq(int n) { return n * n; }\n"
           "  sq(x) + 1\n\n"
           "  :vars   the variables and their values      :funcs  the functions\n"
           "  :types  the types                           :list   the whole session\n"
           "  :load file.c   its functions and types      :save file.c  the session as a program\n"
           "  :reset  start again     :time  timings on or off     :quit  (or Ctrl+D)\n");
}

/* -- reading an entry: a line editor, and when an entry is finished -- */

static char *history[512];
static int   nhistory;
static char  history_path[128];

static void history_add(const char *line)
{
    if (line[0] == '\0' || (nhistory > 0 && strcmp(history[nhistory - 1], line) == 0)) {
        return;
    }
    if (nhistory == 512) {
        free(history[0]);
        memmove(history, history + 1, sizeof(history[0]) * 511);
        nhistory--;
    }
    history[nhistory++] = heap_copy(line);
    if (history_path[0] != '\0') {
        const int fd = open(history_path, O_APPEND);
        if (fd >= 0) {
            /* one entry a line: its newlines as \n */
            for (const char *p = line; *p; p++) {
                if (*p == '\n') {
                    write(fd, "\\n", 2);
                } else if (*p == '\\') {
                    write(fd, "\\\\", 2);
                } else {
                    write(fd, p, 1);
                }
            }
            write(fd, "\n", 1);
            close(fd);
        }
    }
}

static void history_load(void)
{
    long  len;
    char *text = read_file(history_path, &len);
    if (text == NULL) {
        return;
    }
    char *line = text;
    for (char *p = text; *p; p++) {
        if (*p != '\n') {
            continue;
        }
        *p = '\0';
        /* \n and \\ back */
        char *w = line;
        for (char *r = line; *r; r++) {
            if (r[0] == '\\' && r[1] == 'n') {
                *w++ = '\n', r++;
            } else if (r[0] == '\\' && r[1] == '\\') {
                *w++ = '\\', r++;
            } else {
                *w++ = *r;
            }
        }
        *w = '\0';
        if (line[0] != '\0' && nhistory < 512) {
            history[nhistory++] = heap_copy(line);
        }
        line = p + 1;
    }
    free(text);
}

/* The depth of what is open at the end of text: braces, brackets,
 * parentheses, a comment - outside strings and characters. */
static int open_depth(const char *s)
{
    int depth = 0, in_comment = 0;
    for (const char *p = s; *p; p++) {
        if (in_comment) {
            if (p[0] == '*' && p[1] == '/') {
                in_comment = 0, p++;
            }
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            in_comment = 1, p++;
            continue;
        }
        if (p[0] == '/' && p[1] == '/') {
            while (*p && *p != '\n') {
                p++;
            }
            if (!*p) {
                break;
            }
            continue;
        }
        if (*p == '"' || *p == '\'') {
            const char q = *p++;
            while (*p && *p != q && *p != '\n') {
                if (*p == '\\' && p[1]) {
                    p++;
                }
                p++;
            }
            if (*p != q) {
                return 0; /* a string the line does not close: finished, for cc to say so */
            }
            continue;
        }
        if (*p == '{' || *p == '(' || *p == '[') {
            depth++;
        } else if (*p == '}' || *p == ')' || *p == ']') {
            depth--;
        }
    }
    return in_comment ? depth + 1 : depth;
}

static void redraw(const char *prompt, const char *buf, int len, int pos)
{
    printf("\r%s%.*s\x1b[K", prompt, len, buf);
    if (len > pos) {
        printf("\x1b[%dD", len - pos);
    }
    flush_out();
}

/* A line from the keyboard, edited as it is typed: its length, or -1 at Ctrl+D. */
static int edit_line(const char *prompt, char *buf, int cap)
{
    int len = 0, pos = 0, hpos = nhistory;
    char saved[LINE_MAX_C];
    saved[0] = '\0';
    printf("%s", prompt);
    flush_out();
    for (;;) {
        const int k = getkey(1000000);
        if (k == 0) {
            continue;
        }
        if (k < 0) {
            return -1;
        }
        if (k == '\n' || k == '\r') {
            printf("\n");
            buf[len] = '\0';
            return len;
        }
        if (k == 4) { /* Ctrl+D: the end, on an empty line */
            if (len == 0) {
                printf("\n");
                return -1;
            }
            if (pos < len) {
                memmove(buf + pos, buf + pos + 1, (size_t)(len - pos - 1));
                len--;
            }
        } else if (k == 8 || k == 127) {
            if (pos > 0) {
                memmove(buf + pos - 1, buf + pos, (size_t)(len - pos));
                pos--, len--;
            }
        } else if (k == KEY_DELETE) {
            if (pos < len) {
                memmove(buf + pos, buf + pos + 1, (size_t)(len - pos - 1));
                len--;
            }
        } else if (k == KEY_LEFT) {
            pos -= pos > 0;
        } else if (k == KEY_RIGHT) {
            pos += pos < len;
        } else if (k == KEY_HOME || k == 1) {
            pos = 0;
        } else if (k == KEY_END || k == 5) {
            pos = len;
        } else if (k == 11) { /* Ctrl+K: to the end */
            len = pos;
        } else if (k == 21) { /* Ctrl+U: to the start */
            memmove(buf, buf + pos, (size_t)(len - pos));
            len -= pos, pos = 0;
        } else if (k == 23) { /* Ctrl+W: the word before */
            int s = pos;
            while (s > 0 && buf[s - 1] == ' ') {
                s--;
            }
            while (s > 0 && buf[s - 1] != ' ') {
                s--;
            }
            memmove(buf + s, buf + pos, (size_t)(len - pos));
            len -= pos - s, pos = s;
        } else if (k == 12) { /* Ctrl+L: a clean screen */
            printf("\x1b[2J\x1b[H");
        } else if (k == KEY_UP || k == KEY_DOWN) {
            if (k == KEY_UP && hpos > 0) {
                if (hpos == nhistory) {
                    memcpy(saved, buf, (size_t)len);
                    saved[len] = '\0';
                }
                hpos--;
            } else if (k == KEY_DOWN && hpos < nhistory) {
                hpos++;
            } else {
                continue;
            }
            const char *h = hpos == nhistory ? saved : history[hpos];
            /* an entry of several lines comes back as one */
            len = 0;
            for (const char *p = h; *p && len < cap - 1; p++) {
                buf[len++] = *p == '\n' ? ' ' : *p;
            }
            pos = len;
        } else if (k >= 32 && k < 0x100 && len < cap - 1) {
            memmove(buf + pos + 1, buf + pos, (size_t)(len - pos));
            buf[pos++] = (char)k;
            len++;
        } else if (k == '\t' && len < cap - 4) {
            for (int i = 0; i < 4; i++) {
                memmove(buf + pos + 1, buf + pos, (size_t)(len - pos));
                buf[pos++] = ' ';
                len++;
            }
        }
        redraw(prompt, buf, len, pos);
    }
}

static int get_line(const char *prompt, char *buf, int cap)
{
    if (interactive) {
        return edit_line(prompt, buf, cap);
    }
    /* from a pipe or a file: a line at a time, no prompt */
    int n = 0;
    for (;;) {
        char      c;
        const long r = read(0, &c, 1);
        if (r <= 0) {
            if (n == 0) {
                return -1;
            }
            break;
        }
        if (c == '\n') {
            break;
        }
        if (n < cap - 1) {
            buf[n++] = c;
        }
    }
    buf[n] = '\0';
    return n;
}

/* An entry: lines until its braces close. */
static char *read_entry(void)
{
    static char line[LINE_MAX_C];
    Buf         b = { 0 };
    const char *p1 = "\x1b[1;36mc\x1b[0m\x1b[2m>\x1b[0m ", *p2 = "\x1b[2m. \x1b[0m ";
    for (;;) {
        const int n = get_line(b.n == 0 ? p1 : p2, line, sizeof(line));
        if (n < 0) {
            if (b.n == 0) {
                return NULL;
            }
            break;
        }
        if (b.n > 0) {
            buf_add(&b, "\n", 1);
        }
        buf_add(&b, line, n);
        buf_add(&b, "", 1);
        b.n--;
        if (b.n > 0 && b.p[0] == ':') {
            break; /* a command is one line */
        }
        if (n > 0 && line[n - 1] == '\\') {
            b.p[--b.n] = '\0';
            continue;
        }
        if (open_depth(b.p) <= 0) {
            break;
        }
    }
    buf_add(&b, "", 1);
    return b.p;
}

static int handle(char *entry)
{
    char *p = entry;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p == '\0') {
        return 0;
    }
    if (*p != ':') {
        return do_entry(entry);
    }
    char *arg = p + 1;
    while (*arg && *arg != ' ') {
        arg++;
    }
    const int cl = (int)(arg - p - 1);
    while (*arg == ' ') {
        arg++;
    }
    char *end = arg + strlen(arg);
    while (end > arg && (end[-1] == ' ' || end[-1] == '\n')) {
        *--end = '\0';
    }
#define IS(s) (cl == (int)strlen(s) && strncmp(p + 1, s, (size_t)cl) == 0)
    if (IS("q") || IS("quit") || IS("exit")) {
        return -1000;
    }
    if (IS("h") || IS("help") || IS("?")) {
        help();
    } else if (IS("vars") || IS("v")) {
        cmd_vars();
    } else if (IS("funcs") || IS("f")) {
        cmd_list('f');
    } else if (IS("types") || IS("t")) {
        cmd_list('t');
    } else if (IS("list") || IS("l")) {
        cmd_list('a');
    } else if (IS("reset")) {
        session_free();
        reset_layout();
        printf("\x1b[2m(a new session)\x1b[0m\n");
    } else if (IS("load")) {
        return *arg ? cmd_load(arg) : (printf("c: :load file.c\n"), 1);
    } else if (IS("save")) {
        if (*arg) {
            cmd_save(arg);
        } else {
            printf("c: :save file.c\n");
        }
    } else if (IS("time")) {
        show_time = !show_time;
        printf("\x1b[2m(timings %s)\x1b[0m\n", show_time ? "on" : "off");
    } else {
        printf("c: no command :%.*s (:help)\n", cl, p + 1);
        return 1;
    }
#undef IS
    return 0;
}

int main(int argc, char **argv)
{
    types_init();
    pp_init();
    add_include_dir(CC_ROOT "/usr/include");
    colour = isatty(2);
    snprintf(state_path, sizeof(state_path), "/tmp/.c-state-%d", getpid());
    snprintf(prog_path, sizeof(prog_path), "/tmp/.c-entry-%d", getpid());
    reset_layout();
    const char *expr = NULL;
    int         i    = 1;
    for (; i < argc; i++) {
        if (strcmp(argv[i], "-e") == 0 && i + 1 < argc) {
            expr = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("usage: c [file.c...]    or    c -e 'expression'\n");
            return 0;
        } else {
            break;
        }
    }
    for (; i < argc; i++) {
        if (cmd_load(argv[i]) != 0 && expr != NULL) {
            return 1;
        }
    }
    if (expr != NULL) {
        plain_mode = 1;
        const int status = do_entry(expr);
        unlink(prog_path);
        return status;
    }
    interactive = isatty(0) && isatty(1);
    if (interactive) {
        snprintf(history_path, sizeof(history_path), "/home/root/.c_history");
        history_load();
        printf("\x1b[1mc\x1b[0m \x1b[2m- C, a line at a time. :help for more, Ctrl+D to leave.\x1b[0m\n");
    }
    int last = 0;
    for (;;) {
        char *entry = read_entry();
        if (entry == NULL) {
            break;
        }
        if (interactive) {
            history_add(entry);
        }
        last = handle(entry);
        free(entry);
        if (last == -1000) {
            last = 0;
            break;
        }
    }
    unlink(prog_path);
    unlink(state_path);
    return interactive ? 0 : last;
}
