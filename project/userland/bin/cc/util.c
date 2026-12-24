/* util.c: memory, buffers, files, and the messages.
 *
 * Memory comes from an arena: cc makes hundreds of thousands of small
 * things - tokens, nodes, types - and frees none of them until it is done,
 * so each is a pointer bumped through a megabyte at a time. The REPL
 * compiles again and again in one process, and lets the arena go between.
 *
 * A message is the place, file:line:col, what is wrong, and the line it is
 * on with a caret under the place - the shape an editor reads. An error
 * then goes back to the nearest recovery point the parser set (the
 * statement or the declaration it was in), which skips to where the next
 * one starts, so one run reports several; twenty is enough. */

#define ARENA_CHUNK (1 << 20)

typedef struct Chunk {
    struct Chunk *next;
    char         *p, *end;
} Chunk;

static Chunk *arena;

static void *xalloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (n > ARENA_CHUNK / 4) {
        /* A big one gets a chunk of its own, behind the current one. */
        Chunk *c = calloc(1, sizeof(Chunk) + n);
        if (c == NULL) {
            fatal("out of memory");
        }
        char *p = (char *)(c + 1);
        c->p = c->end = p + n;
        if (arena != NULL) {
            c->next     = arena->next;
            arena->next = c;
        } else {
            arena = c;
        }
        return p;
    }
    if (arena == NULL || (size_t)(arena->end - arena->p) < n) {
        Chunk *c = calloc(1, sizeof(Chunk) + ARENA_CHUNK);
        if (c == NULL) {
            fatal("out of memory");
        }
        c->p    = (char *)(c + 1);
        c->end  = c->p + ARENA_CHUNK;
        c->next = arena;
        arena   = c;
    }
    void *p = arena->p;
    arena->p += n;
    return p;
}

/* Everything xalloc gave, given back: for the REPL, between compiles. */
static void arena_free(void)
{
    while (arena != NULL) {
        Chunk *n = arena->next;
        free(arena);
        arena = n;
    }
}

static int align_to(int n, int a)
{
    return (n + a - 1) / a * a;
}

static char *xstrndup(const char *s, int n)
{
    char *p = xalloc((size_t)n + 1);
    memcpy(p, s, (size_t)n);
    p[n] = '\0';
    return p;
}

static char *xstrdup(const char *s)
{
    return xstrndup(s, (int)strlen(s));
}

/* A copy on the heap, outliving the arena: for objects, which the REPL keeps. */
static char *hstrdup(const char *s)
{
    const size_t n = strlen(s);
    char        *p = malloc(n + 1);
    if (p == NULL) {
        fatal("out of memory");
    }
    memcpy(p, s, n + 1);
    return p;
}

static char *vformat(const char *fmt, va_list ap)
{
    char    small[256];
    va_list ap2;
    va_copy(ap2, ap);
    const int n = vsnprintf(small, sizeof(small), fmt, ap);
    if (n < (int)sizeof(small)) {
        va_end(ap2);
        return xstrndup(small, n);
    }
    char *p = xalloc((size_t)n + 1);
    vsnprintf(p, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return p;
}

static char *format(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *s = vformat(fmt, ap);
    va_end(ap);
    return s;
}

static void buf_add(Buf *b, const void *p, int n)
{
    if (b->n + n > b->cap) {
        int cap = b->cap ? b->cap : 256;
        while (cap < b->n + n) {
            cap *= 2;
        }
        char *g = malloc((size_t)cap);
        if (g == NULL) {
            fatal("out of memory");
        }
        if (b->n > 0) {
            memcpy(g, b->p, (size_t)b->n);
        }
        free(b->p);
        b->p = g, b->cap = cap;
    }
    if (n > 0) {
        memcpy(b->p + b->n, p, (size_t)n);
    }
    b->n += n;
}

static void buf_str(Buf *b, const char *s)
{
    buf_add(b, s, (int)strlen(s));
}

static void buf_printf(Buf *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *s = vformat(fmt, ap);
    va_end(ap);
    buf_str(b, s);
}

static void buf_free(Buf *b)
{
    free(b->p);
    b->p = NULL, b->n = b->cap = 0;
}

static char *read_file(const char *path, long *len)
{
    const int fd = open(path, O_READ);
    if (fd < 0) {
        return NULL;
    }
    long  cap = 8192, n = 0, r;
    char *buf = malloc((size_t)cap + 2);
    while (buf != NULL && (r = read(fd, buf + n, (size_t)(cap - n))) > 0) {
        n += r;
        if (n == cap) {
            cap *= 2;
            char *b = malloc((size_t)cap + 2);
            if (b != NULL) {
                memcpy(b, buf, (size_t)n);
            }
            free(buf);
            buf = b;
        }
    }
    close(fd);
    if (buf == NULL) {
        fatal("out of memory");
    }
    /* Always a newline at the end, and a NUL after it: the lexer leans on both. */
    if (n == 0 || buf[n - 1] != '\n') {
        buf[n++] = '\n';
    }
    buf[n] = '\0';
    *len   = n;
    return buf;
}

static int file_exists(const char *path)
{
    stat_t st;
    return stat(path, &st) == 0 && st.type == 1;
}

/* -- messages -- */

typedef struct Recover {
    void *jb[5];
} Recover;

static Recover *recover;      /* where an error goes back to; NULL to stop */
static Token   *error_token;  /* the last error's place, for the skip after it */
static int      max_errors = 20;
static Buf     *diag_capture; /* the messages kept here instead of printed (the REPL's trial parses) */

/* Where the messages go: stderr, or the file -fdiagnostics-file names - for
 * a program such as an editor, which on nyrf has no pipe to read them from. */
static int diag_fd = 2;

static void diag_write(const char *s, int n)
{
    if (diag_capture != NULL) {
        buf_add(diag_capture, s, n);
        return;
    }
    write(diag_fd, s, (size_t)n);
}

/* Where t came from in what the program wrote: a macro's token is placed
 * where the macro was used. */
static Token *where(Token *t)
{
    while (t != NULL && t->origin != NULL) {
        t = t->origin;
    }
    return t;
}

static void diag(Token *t, const char *kind, const char *col, const char *fmt, va_list ap)
{
    Buf  b = { 0 };
    char *msg = vformat(fmt, ap);
    t         = where(t);
    if (t == NULL || t->file == NULL) {
        buf_printf(&b, "%scc:%s %s%s:%s %s\n", colour ? "\x1b[1m" : "", colour ? "\x1b[0m" : "", colour ? col : "", kind,
                   colour ? "\x1b[0m" : "", msg);
        diag_write(b.p, b.n);
        buf_free(&b);
        return;
    }
    buf_printf(&b, "%s%s:%d:%d:%s %s%s:%s %s\n", colour ? "\x1b[1m" : "", t->fname, t->line, t->col,
               colour ? "\x1b[0m" : "", colour ? col : "", kind, colour ? "\x1b[0m" : "", msg);
    /* The line it is on, and a caret under it; tabs kept, so they line up. */
    const char *s = t->loc;
    while (s > t->file->contents && s[-1] != '\n') {
        s--;
    }
    const char *e = t->loc;
    while (*e != '\n' && *e != '\0') {
        e++;
    }
    if (t->loc >= t->file->contents && e - s < 400) {
        buf_printf(&b, "%5d | %.*s\n      | ", t->line, (int)(e - s), s);
        for (const char *c = s; c < t->loc; c++) {
            buf_add(&b, *c == '\t' ? "\t" : " ", 1);
        }
        buf_str(&b, colour ? "\x1b[32m^" : "^");
        const int len = t->kind == TK_EOF ? 0 : (int)(t->loc + t->len <= e ? t->len : e - t->loc);
        for (int i = 1; i < len && i < 60; i++) {
            buf_add(&b, "~", 1);
        }
        buf_str(&b, colour ? "\x1b[0m\n" : "\n");
    }
    diag_write(b.p, b.n);
    buf_free(&b);
}


/* Past the last error: back to the outermost recovery point if there is
 * one (the REPL's, which must not end), or out. */
static Recover *top_recover;

static void give_up(void)
{
    if (top_recover != NULL) {
        __builtin_longjmp(top_recover->jb, 1);
    }
    exit(1);
}

static void fatal(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    diag(NULL, "error", "\x1b[1;31m", fmt, ap);
    va_end(ap);
    nerrors++;
    give_up();
}

static void error_tok(Token *t, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    diag(t, "error", "\x1b[1;31m", fmt, ap);
    va_end(ap);
    error_token = t;
    if (++nerrors >= max_errors) {
        if (diag_capture == NULL) {
            diag_write("cc: too many errors; stopping\n", 30);
        }
        give_up();
    }
    if (recover != NULL) {
        __builtin_longjmp(recover->jb, 1);
    }
    give_up();
}

/* An error that the place it was found in can carry on after: a
 * redefinition, a wrong type - no skipping needed. */
static void error_soft(Token *t, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    diag(t, "error", "\x1b[1;31m", fmt, ap);
    va_end(ap);
    if (++nerrors >= max_errors) {
        if (diag_capture == NULL) {
            diag_write("cc: too many errors; stopping\n", 30);
        }
        give_up();
    }
}

static void warn_tok(Token *t, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (werror) {
        diag(t, "error", "\x1b[1;31m", fmt, ap);
        nerrors++;
    } else {
        diag(t, "warning", "\x1b[1;35m", fmt, ap);
        nwarnings++;
    }
    va_end(ap);
}

static void note_tok(Token *t, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    diag(t, "note", "\x1b[1;36m", fmt, ap);
    va_end(ap);
}

/* A warning of a kind -W chose, and only then. */
#define WARN(kind, t, ...)                     \
    do {                                       \
        if (warnings & (kind)) {               \
            warn_tok(t, __VA_ARGS__);          \
        }                                      \
    } while (0)

/* -- small sets of names -- */

typedef struct {
    char **keys;
    void **vals;
    int    cap, used;
    int    heap; /* its tables from malloc, to outlive the arena: the keyword tables, the REPL's */
} Map;

static unsigned hash_str(const char *s, int n)
{
    unsigned h = 2166136261u;
    for (int i = 0; i < n; i++) {
        h = (h ^ (unsigned char)s[i]) * 16777619u;
    }
    return h;
}

static void map_put(Map *m, char *key, void *val);

static void map_grow(Map *m)
{
    Map n = { 0 };
    n.heap = m->heap;
    n.cap  = m->cap ? m->cap * 2 : 64;
    n.keys = n.heap ? calloc((size_t)n.cap, sizeof(char *)) : xalloc(sizeof(char *) * (size_t)n.cap);
    n.vals = n.heap ? calloc((size_t)n.cap, sizeof(void *)) : xalloc(sizeof(void *) * (size_t)n.cap);
    for (int i = 0; i < m->cap; i++) {
        if (m->keys[i] != NULL) {
            map_put(&n, m->keys[i], m->vals[i]);
        }
    }
    if (m->heap) {
        free(m->keys);
        free(m->vals);
    }
    *m = n;
}

static void map_put(Map *m, char *key, void *val)
{
    if (m->used * 2 >= m->cap) {
        map_grow(m);
    }
    const int n = (int)strlen(key);
    for (unsigned i = hash_str(key, n) & (unsigned)(m->cap - 1);; i = (i + 1) & (unsigned)(m->cap - 1)) {
        if (m->keys[i] == NULL) {
            m->keys[i] = key;
            m->vals[i] = val;
            m->used++;
            return;
        }
        if (strcmp(m->keys[i], key) == 0) {
            m->vals[i] = val;
            return;
        }
    }
}

static void *map_get2(Map *m, const char *key, int n)
{
    if (m->cap == 0) {
        return NULL;
    }
    for (unsigned i = hash_str(key, n) & (unsigned)(m->cap - 1);; i = (i + 1) & (unsigned)(m->cap - 1)) {
        if (m->keys[i] == NULL) {
            return NULL;
        }
        if ((int)strlen(m->keys[i]) == n && memcmp(m->keys[i], key, (size_t)n) == 0) {
            return m->vals[i];
        }
    }
}

static void *map_get(Map *m, const char *key)
{
    return map_get2(m, key, (int)strlen(key));
}
