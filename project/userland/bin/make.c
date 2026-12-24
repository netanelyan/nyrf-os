/* make: what needs building, built - nyrf's make.
 *
 *   make [-f file] [-C dir] [-n] [-s] [-k] [-B] [NAME=value...] [target...]
 *
 * A Makefile as POSIX and GNU make know it, the common part of it: rules
 * of targets and prerequisites with their recipes (a tab before each
 * line, or after a ;), variables set with =, :=, ?= and +=, $(NAME) and
 * ${NAME}, the automatic $@ $< $^ $? $* $+, substitution references
 * $(SRC:.c=.o), pattern rules (%.o: %.c), .PHONY, include, the
 * conditionals ifeq, ifneq, ifdef, ifndef, else and endif, and the
 * functions wildcard, patsubst, subst, strip, filter, filter-out, sort,
 * words, word, firstword, lastword, notdir, dir, basename, suffix,
 * addprefix, addsuffix, join, foreach, if, or, and, error and info. With
 * no Makefile at all, make prog builds prog from prog.c.
 *
 * A target is made if it is not there, or something it needs is newer
 * (stat()'s time, to the second), or was made in this run.
 *
 * A recipe line is a command, or a few joined by && or ;. nyrf's shell is
 * in the kernel, so a line is not given to a shell: it is split into
 * words - quotes kept together - and the program run with spawn(). The
 * commands a recipe most often needs and nyrf has only as shell builtins
 * are make's own: echo, rm, mkdir, rmdir, cp, mv, touch, cat, cd, true
 * and false; echo and cat take > and >> to write a file. */

#include <nyrf.h>

/* -- small things: text that grows, words -- */

typedef struct {
    char *p;
    int   n, cap;
} Str;

static void *must(void *p)
{
    if (p == NULL) {
        printf("make: out of memory\n");
        exit(2);
    }
    return p;
}

static char *copy(const char *s)
{
    const size_t n = strlen(s);
    char        *c = must(malloc(n + 1));
    memcpy(c, s, n + 1);
    return c;
}

static char *copyn(const char *s, int n)
{
    char *c = must(malloc((size_t)n + 1));
    memcpy(c, s, (size_t)n);
    c[n] = '\0';
    return c;
}

static void str_add(Str *s, const char *p, int n)
{
    if (s->n + n + 1 > s->cap) {
        int cap = s->cap ? s->cap * 2 : 128;
        while (cap < s->n + n + 1) {
            cap *= 2;
        }
        char *g = must(malloc((size_t)cap));
        if (s->n > 0) {
            memcpy(g, s->p, (size_t)s->n);
        }
        free(s->p);
        s->p = g, s->cap = cap;
    }
    memcpy(s->p + s->n, p, (size_t)n);
    s->n += n;
    s->p[s->n] = '\0';
}

static void str_cat(Str *s, const char *p)
{
    str_add(s, p, (int)strlen(p));
}

static char *str_take(Str *s)
{
    if (s->p == NULL) {
        return copy("");
    }
    char *p = s->p;
    s->p    = NULL;
    s->n = s->cap = 0;
    return p;
}

static int is_space(int c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/* The words of s, a NULL after the last: their own copies. */
static char **words_of(const char *s, int *count)
{
    int    cap = 8, n = 0;
    char **w   = must(malloc(sizeof(char *) * (size_t)cap));
    while (*s) {
        while (is_space(*s)) {
            s++;
        }
        if (!*s) {
            break;
        }
        const char *e = s;
        while (*e && !is_space(*e)) {
            e++;
        }
        if (n + 1 >= cap) {
            cap *= 2;
            w = must(realloc(w, sizeof(char *) * (size_t)cap));
        }
        w[n++] = copyn(s, (int)(e - s));
        s      = e;
    }
    w[n] = NULL;
    if (count != NULL) {
        *count = n;
    }
    return w;
}

static void free_words(char **w)
{
    for (int i = 0; w[i] != NULL; i++) {
        free(w[i]);
    }
    free(w);
}

static char *trim(char *s)
{
    while (is_space(*s)) {
        s++;
    }
    char *e = s + strlen(s);
    while (e > s && is_space(e[-1])) {
        *--e = '\0';
    }
    return s;
}

/* -- variables -- */

typedef struct Var {
    struct Var *next;
    char       *name;
    char       *value;
    int         simple;   /* := : the value expanded already */
    int         from_cmd; /* NAME=value on the command line: the Makefile does not change it */
} Var;

static Var *vars;

static Var *find_var(const char *name)
{
    for (Var *v = vars; v != NULL; v = v->next) {
        if (strcmp(v->name, name) == 0) {
            return v;
        }
    }
    return NULL;
}

static void set_var(const char *name, const char *value, int simple, int from_cmd)
{
    Var *v = find_var(name);
    if (v != NULL && v->from_cmd && !from_cmd) {
        return;
    }
    if (v == NULL) {
        v       = must(calloc(1, sizeof(Var)));
        v->name = copy(name);
        v->next = vars;
        vars    = v;
    } else {
        free(v->value);
    }
    v->value    = copy(value);
    v->simple   = simple;
    v->from_cmd = from_cmd;
}

/* What a rule's recipe sees as $@ and the rest, while it is expanded. */
typedef struct {
    const char *target, *first, *all, *newer, *stem, *all_dup;
} Auto;

static Auto *autos;

static char *expand(const char *s);

static int  depth_guard;

static const char *make_file = "Makefile";
static int  make_line;

static void fail(const char *fmt, const char *a, const char *b)
{
    printf("%s:%d: *** ", make_file, make_line);
    printf(fmt, a, b);
    printf(".  Stop.\n");
    exit(2);
}

/* -- the functions -- */

static int wild_match(const char *pat, const char *s)
{
    if (*pat == '\0') {
        return *s == '\0';
    }
    if (*pat == '*') {
        for (;; s++) {
            if (wild_match(pat + 1, s)) {
                return 1;
            }
            if (!*s) {
                return 0;
            }
        }
    }
    if (*s == '\0') {
        return 0;
    }
    if (*pat == '?' || *pat == *s) {
        return wild_match(pat + 1, s + 1);
    }
    return 0;
}

static void sort_words(char **w, int n)
{
    for (int i = 1; i < n; i++) {
        for (int k = i; k > 0 && strcmp(w[k - 1], w[k]) > 0; k--) {
            char *t  = w[k];
            w[k]     = w[k - 1];
            w[k - 1] = t;
        }
    }
}

/* $(wildcard dir/x*.c), say: the files that match, in order. */
static void wildcard(Str *out, const char *pattern)
{
    const char *slash = strrchr(pattern, '/');
    char        dir[256];
    const char *pat = pattern;
    if (slash != NULL) {
        snprintf(dir, sizeof(dir), "%.*s", (int)(slash - pattern), pattern);
        if (dir[0] == '\0') {
            snprintf(dir, sizeof(dir), "/");
        }
        pat = slash + 1;
    } else {
        snprintf(dir, sizeof(dir), ".");
    }
    if (strchr(pat, '*') == NULL && strchr(pat, '?') == NULL) {
        stat_t st;
        if (stat(pattern, &st) == 0) {
            if (out->n > 0) {
                str_cat(out, " ");
            }
            str_cat(out, pattern);
        }
        return;
    }
    char   **found = must(malloc(sizeof(char *) * 16));
    int      n = 0, cap = 16;
    dirent_t e;
    for (uint64_t i = 0; readdir(dir, i, &e) > 0; i++) {
        if (e.name[0] == '.' && pat[0] != '.') {
            continue;
        }
        if (!wild_match(pat, e.name)) {
            continue;
        }
        if (n == cap) {
            cap *= 2;
            found = must(realloc(found, sizeof(char *) * (size_t)cap));
        }
        char full[512];
        if (slash != NULL) {
            snprintf(full, sizeof(full), "%.*s/%s", (int)(slash - pattern), pattern, e.name);
        } else {
            snprintf(full, sizeof(full), "%s", e.name);
        }
        found[n++] = copy(full);
    }
    sort_words(found, n);
    for (int i = 0; i < n; i++) {
        if (out->n > 0) {
            str_cat(out, " ");
        }
        str_cat(out, found[i]);
        free(found[i]);
    }
    free(found);
}

/* One word against a pattern with a % in it: the stem, or NULL. */
static char *pattern_stem(const char *pat, const char *word)
{
    const char *pc = strchr(pat, '%');
    if (pc == NULL) {
        return strcmp(pat, word) == 0 ? copy("") : NULL;
    }
    const int pre = (int)(pc - pat), post = (int)strlen(pc + 1), wl = (int)strlen(word);
    if (wl < pre + post || strncmp(word, pat, (size_t)pre) != 0 || strcmp(word + wl - post, pc + 1) != 0) {
        return NULL;
    }
    return copyn(word + pre, wl - pre - post);
}

static char *pattern_fill(const char *pat, const char *stem)
{
    const char *pc = strchr(pat, '%');
    Str         s  = { 0 };
    if (pc == NULL) {
        str_cat(&s, pat);
    } else {
        str_add(&s, pat, (int)(pc - pat));
        str_cat(&s, stem);
        str_cat(&s, pc + 1);
    }
    return str_take(&s);
}

static void patsubst(Str *out, const char *from, const char *to, const char *text)
{
    char **w = words_of(text, NULL);
    for (int i = 0; w[i] != NULL; i++) {
        char *stem = pattern_stem(from, w[i]);
        if (out->n > 0) {
            str_cat(out, " ");
        }
        if (stem != NULL) {
            char *r = pattern_fill(to, stem);
            str_cat(out, r);
            free(r);
            free(stem);
        } else {
            str_cat(out, w[i]);
        }
    }
    free_words(w);
}

/* The arguments of $(fn a,b,c): split at the commas outside parentheses. */
static int split_args(const char *s, char **args, int max)
{
    int         n = 0, depth = 0;
    const char *start = s;
    for (const char *p = s;; p++) {
        if (*p == '(' || *p == '{') {
            depth++;
        } else if (*p == ')' || *p == '}') {
            depth--;
        }
        if ((*p == ',' && depth == 0 && n < max - 1) || *p == '\0') {
            args[n++] = copyn(start, (int)(p - start));
            if (*p == '\0') {
                break;
            }
            start = p + 1;
        }
    }
    return n;
}

static int call_function(Str *out, const char *name, const char *rest)
{
    static const char *const fns[] = { "wildcard", "patsubst", "subst", "strip", "filter", "filter-out", "sort",
                                       "words", "word", "firstword", "lastword", "notdir", "dir", "basename",
                                       "suffix", "addprefix", "addsuffix", "join", "foreach", "if", "or", "and",
                                       "error", "info", "warning", "shell", "abspath", "realpath" };
    int found = 0;
    for (unsigned i = 0; i < sizeof(fns) / sizeof(fns[0]); i++) {
        found |= strcmp(name, fns[i]) == 0;
    }
    if (!found) {
        return 0;
    }
    char *args[3] = { NULL, NULL, NULL };
    const int lazy = strcmp(name, "foreach") == 0 || strcmp(name, "if") == 0 || strcmp(name, "or") == 0 ||
                     strcmp(name, "and") == 0;
    const int nargs = split_args(rest, args, strcmp(name, "wildcard") == 0 || strcmp(name, "strip") == 0 ? 1 : 3);
    char     *a[3]  = { NULL, NULL, NULL };
    for (int i = 0; i < nargs; i++) {
        a[i] = lazy && i > 0 ? copy(args[i]) : expand(args[i]);
    }
    for (int i = nargs; i < 3; i++) {
        a[i] = copy("");
    }
    if (strcmp(name, "wildcard") == 0) {
        char **w = words_of(a[0], NULL);
        for (int i = 0; w[i] != NULL; i++) {
            wildcard(out, w[i]);
        }
        free_words(w);
    } else if (strcmp(name, "patsubst") == 0) {
        patsubst(out, trim(a[0]), trim(a[1]), a[2]);
    } else if (strcmp(name, "subst") == 0) {
        const int fl = (int)strlen(a[0]);
        for (const char *p = a[2]; *p;) {
            if (fl > 0 && strncmp(p, a[0], (size_t)fl) == 0) {
                str_cat(out, a[1]);
                p += fl;
            } else {
                str_add(out, p++, 1);
            }
        }
    } else if (strcmp(name, "strip") == 0) {
        char **w = words_of(a[0], NULL);
        for (int i = 0; w[i] != NULL; i++) {
            if (i > 0) {
                str_cat(out, " ");
            }
            str_cat(out, w[i]);
        }
        free_words(w);
    } else if (strcmp(name, "filter") == 0 || strcmp(name, "filter-out") == 0) {
        const int keep_match = strcmp(name, "filter") == 0;
        char    **pats = words_of(a[0], NULL), **w = words_of(a[1], NULL);
        int       first = 1;
        for (int i = 0; w[i] != NULL; i++) {
            int match = 0;
            for (int k = 0; pats[k] != NULL && !match; k++) {
                char *stem = pattern_stem(pats[k], w[i]);
                match      = stem != NULL;
                free(stem);
            }
            if (match == keep_match) {
                if (!first) {
                    str_cat(out, " ");
                }
                str_cat(out, w[i]);
                first = 0;
            }
        }
        free_words(pats);
        free_words(w);
    } else if (strcmp(name, "sort") == 0) {
        int    n;
        char **w = words_of(a[0], &n);
        sort_words(w, n);
        for (int i = 0; i < n; i++) {
            if (i > 0 && strcmp(w[i], w[i - 1]) == 0) {
                continue;
            }
            if (out->n > 0) {
                str_cat(out, " ");
            }
            str_cat(out, w[i]);
        }
        free_words(w);
    } else if (strcmp(name, "words") == 0) {
        int    n;
        char **w = words_of(a[0], &n);
        char   num[16];
        snprintf(num, sizeof(num), "%d", n);
        str_cat(out, num);
        free_words(w);
    } else if (strcmp(name, "word") == 0) {
        int    n;
        char **w = words_of(a[1], &n);
        const int k = atoi(a[0]);
        if (k >= 1 && k <= n) {
            str_cat(out, w[k - 1]);
        }
        free_words(w);
    } else if (strcmp(name, "firstword") == 0 || strcmp(name, "lastword") == 0) {
        int    n;
        char **w = words_of(a[0], &n);
        if (n > 0) {
            str_cat(out, name[0] == 'f' ? w[0] : w[n - 1]);
        }
        free_words(w);
    } else if (strcmp(name, "notdir") == 0 || strcmp(name, "dir") == 0 || strcmp(name, "basename") == 0 ||
               strcmp(name, "suffix") == 0 || strcmp(name, "abspath") == 0 || strcmp(name, "realpath") == 0) {
        char **w = words_of(a[0], NULL);
        for (int i = 0; w[i] != NULL; i++) {
            if (i > 0) {
                str_cat(out, " ");
            }
            const char *slash = strrchr(w[i], '/');
            const char *base  = slash != NULL ? slash + 1 : w[i];
            const char *dot   = strrchr(base, '.');
            if (strcmp(name, "notdir") == 0) {
                str_cat(out, base);
            } else if (strcmp(name, "dir") == 0) {
                if (slash != NULL) {
                    str_add(out, w[i], (int)(slash - w[i]) + 1);
                } else {
                    str_cat(out, "./");
                }
            } else if (strcmp(name, "basename") == 0) {
                str_add(out, w[i], dot != NULL ? (int)(dot - w[i]) : (int)strlen(w[i]));
            } else if (strcmp(name, "suffix") == 0) {
                if (dot != NULL) {
                    str_cat(out, dot);
                }
            } else {
                if (w[i][0] != '/') {
                    char cwd[256];
                    getcwd(cwd, sizeof(cwd));
                    str_cat(out, cwd);
                    if (cwd[strlen(cwd) - 1] != '/') {
                        str_cat(out, "/");
                    }
                }
                str_cat(out, w[i]);
            }
        }
        free_words(w);
    } else if (strcmp(name, "addprefix") == 0 || strcmp(name, "addsuffix") == 0) {
        char **w = words_of(a[1], NULL);
        for (int i = 0; w[i] != NULL; i++) {
            if (i > 0) {
                str_cat(out, " ");
            }
            if (name[3] == 'p') {
                str_cat(out, a[0]);
                str_cat(out, w[i]);
            } else {
                str_cat(out, w[i]);
                str_cat(out, a[0]);
            }
        }
        free_words(w);
    } else if (strcmp(name, "join") == 0) {
        char **x = words_of(a[0], NULL), **y = words_of(a[1], NULL);
        for (int i = 0; x[i] != NULL || (y[i] != NULL); i++) {
            if (i > 0) {
                str_cat(out, " ");
            }
            if (x[i] != NULL) {
                str_cat(out, x[i]);
            }
            if (y[i] != NULL) {
                str_cat(out, y[i]);
            }
            if (x[i] == NULL || y[i] == NULL) {
                /* one list longer: the rest of it as it is */
                char **rest = x[i] == NULL ? y : x;
                for (int k = i + 1; rest[k] != NULL; k++) {
                    str_cat(out, " ");
                    str_cat(out, rest[k]);
                }
                break;
            }
        }
        free_words(x);
        free_words(y);
    } else if (strcmp(name, "foreach") == 0) {
        char  *var = trim(a[0]);
        char  *list = expand(a[1]);
        char **w    = words_of(list, NULL);
        Var   *old  = find_var(var);
        char  *keep = old != NULL ? copy(old->value) : NULL;
        for (int i = 0; w[i] != NULL; i++) {
            set_var(var, w[i], 1, 0);
            char *r = expand(a[2]);
            if (i > 0) {
                str_cat(out, " ");
            }
            str_cat(out, r);
            free(r);
        }
        set_var(var, keep != NULL ? keep : "", 1, 0);
        free(keep);
        free_words(w);
        free(list);
    } else if (strcmp(name, "if") == 0) {
        char *cond = trim(a[0]);
        char *r    = expand(cond[0] ? a[1] : a[2]);
        str_cat(out, r);
        free(r);
    } else if (strcmp(name, "or") == 0 || strcmp(name, "and") == 0) {
        const int is_or = name[0] == 'o';
        char     *last  = copy(trim(a[0]));
        int       ok    = last[0] != '\0';
        for (int i = 1; i < nargs && (is_or ? !ok : ok); i++) {
            free(last);
            char *r = expand(a[i]);
            last    = copy(trim(r));
            free(r);
            ok = last[0] != '\0';
        }
        if (ok) {
            str_cat(out, last);
        }
        free(last);
    } else if (strcmp(name, "error") == 0) {
        fail("%s%s", a[0], "");
    } else if (strcmp(name, "info") == 0 || strcmp(name, "warning") == 0) {
        if (name[0] == 'w') {
            printf("%s:%d: %s\n", make_file, make_line, a[0]);
        } else {
            printf("%s\n", a[0]);
        }
    } else if (strcmp(name, "shell") == 0) {
        printf("%s:%d: warning: $(shell) is not taken: nyrf's shell is in the kernel\n", make_file, make_line);
    }
    for (int i = 0; i < 3; i++) {
        free(args[i]);
        free(a[i]);
    }
    return 1;
}

/* $(NAME), ${NAME}, $N and the functions, everywhere in s. */
static char *expand(const char *s)
{
    if (++depth_guard > 64) {
        fail("a variable that refers to itself (%s)%s", s, "");
    }
    Str out = { 0 };
    for (const char *p = s; *p; p++) {
        if (*p != '$') {
            const char *e = p;
            while (*e && *e != '$') {
                e++;
            }
            str_add(&out, p, (int)(e - p));
            p = e - 1;
            continue;
        }
        p++;
        if (*p == '$') {
            str_cat(&out, "$");
            continue;
        }
        if (*p == '\0') {
            break;
        }
        char *name;
        if (*p == '(' || *p == '{') {
            const char close = *p == '(' ? ')' : '}';
            int        depth = 1;
            const char *start = p + 1;
            for (p++; *p && depth > 0; p++) {
                if (*p == '(' || *p == '{') {
                    depth++;
                } else if (*p == ')' || *p == '}') {
                    depth--;
                }
            }
            p--;
            if (*p != close) {
                fail("an unterminated variable reference%s%s", "", "");
            }
            name = copyn(start, (int)(p - start));
        } else {
            name = copyn(p, 1);
        }
        /* a function: its name, a space, its arguments */
        char *sp = name;
        while (*sp && *sp != ' ' && *sp != '\t' && *sp != ':') {
            sp++;
        }
        if (*sp == ' ' || *sp == '\t') {
            *sp = '\0';
            if (call_function(&out, name, sp + 1)) {
                free(name);
                continue;
            }
            *sp = ' ';
        }
        /* $(NAME:a=b): a substitution reference */
        char *colon = strchr(name, ':');
        char *from = NULL, *to = NULL;
        if (colon != NULL && strchr(colon, '=') != NULL) {
            *colon = '\0';
            from   = colon + 1;
            char *eq = strchr(from, '=');
            *eq    = '\0';
            to     = eq + 1;
        }
        char *vname = expand(name);
        char *value = NULL;
        if (autos != NULL && vname[1] == '\0' && strchr("@<^?*+", vname[0])) {
            const char *v = vname[0] == '@' ? autos->target : vname[0] == '<' ? autos->first : vname[0] == '^' ? autos->all
                          : vname[0] == '?' ? autos->newer : vname[0] == '*' ? autos->stem : autos->all_dup;
            value = copy(v != NULL ? v : "");
        } else if (autos != NULL && vname[1] != '\0' && strchr("@<^*", vname[0]) && (vname[1] == 'D' || vname[1] == 'F') &&
                   vname[2] == '\0') {
            /* $(@D) and $(@F): the folder and the file */
            const char *v     = vname[0] == '@' ? autos->target : vname[0] == '<' ? autos->first : vname[0] == '^' ? autos->all : autos->stem;
            v                 = v != NULL ? v : "";
            const char *slash = strrchr(v, '/');
            if (vname[1] == 'D') {
                value = slash != NULL ? copyn(v, (int)(slash - v)) : copy(".");
            } else {
                value = copy(slash != NULL ? slash + 1 : v);
            }
        } else {
            Var *v = find_var(vname);
            if (v != NULL) {
                value = v->simple ? copy(v->value) : expand(v->value);
            } else if (strcmp(vname, "MAKE") == 0) {
                value = copy("make");
            } else if (strcmp(vname, "CC") == 0) {
                value = copy("cc");
            } else if (strcmp(vname, "RM") == 0) {
                value = copy("rm -f");
            } else if (strcmp(vname, "CURDIR") == 0) {
                char cwd[256];
                getcwd(cwd, sizeof(cwd));
                value = copy(cwd);
            } else {
                value = copy("");
            }
        }
        if (from != NULL) {
            /* a=b is %a=%b, unless there is a % already */
            char *f2, *t2;
            if (strchr(from, '%') != NULL) {
                f2 = copy(from);
                t2 = copy(to);
            } else {
                Str a = { 0 }, b = { 0 };
                str_cat(&a, "%");
                str_cat(&a, from);
                str_cat(&b, "%");
                str_cat(&b, to);
                f2 = str_take(&a);
                t2 = str_take(&b);
            }
            Str r = { 0 };
            patsubst(&r, f2, t2, value);
            free(value);
            value = str_take(&r);
            free(f2);
            free(t2);
        }
        str_cat(&out, value);
        free(value);
        free(vname);
        free(name);
    }
    depth_guard--;
    return str_take(&out);
}

/* -- rules -- */

typedef struct Rule {
    struct Rule *next;
    char       **targets;
    char        *prereqs; /* as written: expanded when the rule is used */
    char       **recipe;
    int          nrecipe;
    int          pattern;
    const char  *file;
    int          line;
} Rule;

typedef struct Target {
    struct Target *next;
    char          *name;
    int            state; /* 0 not looked at, 1 being made, 2 made, 3 up to date, 4 failed */
    int            remade;
    int            phony;
} Target;

static Rule   *rules, *rules_tail;
static Target *targets;
static char   *default_goal;
static int     dry_run, silent, keep_going, always;

static Target *target(const char *name)
{
    for (Target *t = targets; t != NULL; t = t->next) {
        if (strcmp(t->name, name) == 0) {
            return t;
        }
    }
    Target *t = must(calloc(1, sizeof(Target)));
    t->name   = copy(name);
    t->next   = targets;
    targets   = t;
    return t;
}

static void add_rule(Rule *r)
{
    if (rules_tail != NULL) {
        rules_tail->next = r;
    } else {
        rules = r;
    }
    rules_tail = r;
}

/* -- reading a Makefile -- */

static void read_makefile(const char *path, int must_exist);

/* The line's logical text: continued lines joined, the comment taken off. */
static char *next_line(char **pp, int *lineno, int *is_recipe)
{
    char *p = *pp;
    if (*p == '\0') {
        return NULL;
    }
    *is_recipe = *p == '\t';
    Str s      = { 0 };
    for (;;) {
        char *e = p;
        while (*e && *e != '\n') {
            e++;
        }
        (*lineno)++;
        int n = (int)(e - p);
        if (n > 0 && p[n - 1] == '\r') {
            n--;
        }
        const int cont = n > 0 && p[n - 1] == '\\';
        if (cont) {
            n--;
        }
        str_add(&s, p, n);
        p = *e ? e + 1 : e;
        if (!cont) {
            break;
        }
        if (!*is_recipe) {
            str_cat(&s, " ");
            while (*p == ' ' || *p == '\t') {
                p++;
            }
        } else {
            str_cat(&s, "\\\n");
            if (*p == '\t') {
                p++;
            }
        }
    }
    *pp = p;
    char *line = str_take(&s);
    if (!*is_recipe) {
        /* a # outside a $( ) starts a comment */
        int depth = 0;
        for (char *c = line; *c; c++) {
            if (*c == '$' && (c[1] == '(' || c[1] == '{')) {
                depth++;
            } else if ((*c == ')' || *c == '}') && depth > 0) {
                depth--;
            } else if (*c == '#' && depth == 0 && (c == line || c[-1] != '\\')) {
                *c = '\0';
                break;
            }
        }
    }
    return line;
}

typedef struct {
    int active, taken, in_else;
} Cond;

static int cond_true(char *line, const char *kw)
{
    char *rest = trim(line + strlen(kw));
    if (strcmp(kw, "ifdef") == 0 || strcmp(kw, "ifndef") == 0) {
        char *n = expand(rest);
        Var  *v = find_var(trim(n));
        const int def = v != NULL && v->value[0] != '\0';
        free(n);
        return kw[2] == 'd' ? def : !def;
    }
    /* ifeq (a,b) or ifeq "a" "b" */
    char *a = NULL, *b = NULL;
    if (*rest == '(') {
        char *inner = rest + 1;
        char *close = inner + strlen(inner);
        while (close > inner && close[-1] != ')') {
            close--;
        }
        if (close > inner) {
            close[-1] = '\0';
        }
        char *args[3] = { NULL, NULL, NULL };
        split_args(inner, args, 2);
        a = expand(trim(args[0] != NULL ? args[0] : ""));
        b = expand(trim(args[1] != NULL ? args[1] : ""));
        free(args[0]);
        free(args[1]);
    } else {
        char *q1 = rest;
        const char quote = *q1;
        char *e1 = strchr(q1 + 1, quote);
        char *q2 = e1 != NULL ? trim(e1 + 1) : "";
        char *e2 = *q2 ? strchr(q2 + 1, *q2) : NULL;
        if (e1 == NULL || e2 == NULL) {
            fail("an ifeq this does not understand: %s%s", rest, "");
        }
        *e1 = '\0', *e2 = '\0';
        a   = expand(q1 + 1);
        b   = expand(q2 + 1);
    }
    const int eq = strcmp(trim(a), trim(b)) == 0;
    free(a);
    free(b);
    return kw[2] == 'e' ? eq : !eq;
}

static void parse_makefile(const char *path, char *text)
{
    const char *saved_file = make_file;
    const int   saved_line = make_line;
    make_file              = path;
    Rule       *current    = NULL;
    Cond        conds[32];
    int         nconds = 0, lineno = 0, is_recipe;
    char       *line;
    char       *p = text;
    while ((line = next_line(&p, &lineno, &is_recipe)) != NULL) {
        make_line    = lineno;
        int active   = 1;
        for (int i = 0; i < nconds; i++) {
            active &= conds[i].active;
        }
        char *t = trim(line);
        /* the conditionals, which count even where they are not active */
        if (!is_recipe) {
            const char *kws[] = { "ifeq", "ifneq", "ifdef", "ifndef" };
            int         kw    = -1;
            for (int i = 0; i < 4; i++) {
                const size_t l = strlen(kws[i]);
                if (strncmp(t, kws[i], l) == 0 && (t[l] == ' ' || t[l] == '\t' || t[l] == '(')) {
                    kw = i;
                }
            }
            if (kw >= 0) {
                if (nconds == 32) {
                    fail("conditionals nested too deep%s%s", "", "");
                }
                const int v = active ? cond_true(t, kws[kw]) : 0;
                conds[nconds].active  = v;
                conds[nconds].taken   = v;
                conds[nconds].in_else = 0;
                nconds++;
                free(line);
                continue;
            }
            if (strncmp(t, "else", 4) == 0 && (t[4] == '\0' || t[4] == ' ')) {
                if (nconds == 0) {
                    fail("else without if%s%s", "", "");
                }
                Cond *c  = &conds[nconds - 1];
                char *rest = trim(t + 4);
                int   parent = 1;
                for (int i = 0; i < nconds - 1; i++) {
                    parent &= conds[i].active;
                }
                if (*rest != '\0') {
                    /* else ifeq ... */
                    const char *kws[] = { "ifeq", "ifneq", "ifdef", "ifndef" };
                    int         kw    = -1;
                    for (int i = 0; i < 4; i++) {
                        if (strncmp(rest, kws[i], strlen(kws[i])) == 0) {
                            kw = i;
                        }
                    }
                    const int v = !c->taken && parent && kw >= 0 ? cond_true(rest, kws[kw]) : 0;
                    c->active   = v;
                    c->taken |= v;
                } else {
                    c->active  = !c->taken && parent;
                    c->in_else = 1;
                }
                free(line);
                continue;
            }
            if (strcmp(t, "endif") == 0) {
                if (nconds == 0) {
                    fail("endif without if%s%s", "", "");
                }
                nconds--;
                free(line);
                continue;
            }
        }
        if (!active) {
            free(line);
            continue;
        }
        if (is_recipe && current != NULL) {
            current->recipe = must(realloc(current->recipe, sizeof(char *) * (size_t)(current->nrecipe + 1)));
            current->recipe[current->nrecipe++] = copy(line + 1);
            free(line);
            continue;
        }
        if (*t == '\0') {
            free(line);
            continue;
        }
        if (is_recipe) {
            fail("a recipe before the first target%s%s", "", "");
        }
        current = NULL;
        if ((strncmp(t, "include ", 8) == 0 || strncmp(t, "-include ", 9) == 0 || strncmp(t, "sinclude ", 9) == 0)) {
            const int optional = t[0] != 'i';
            char     *names    = expand(t + (t[0] == 'i' ? 8 : 9));
            char    **w        = words_of(names, NULL);
            for (int i = 0; w[i] != NULL; i++) {
                read_makefile(w[i], !optional);
            }
            make_file = path;
            free_words(w);
            free(names);
            free(line);
            continue;
        }
        if (strncmp(t, "export", 6) == 0 || strncmp(t, "unexport", 8) == 0 || strncmp(t, "override ", 9) == 0 ||
            strncmp(t, "vpath", 5) == 0) {
            if (strncmp(t, "override ", 9) == 0) {
                t += 9;
            } else {
                free(line);
                continue; /* there is no environment to export to */
            }
        }
        /* an assignment? the first =, :=, ?= or += before any : that is not part of := */
        char *eq = NULL, *colon = NULL;
        int   depth = 0;
        for (char *c = t; *c; c++) {
            if (*c == '$' && (c[1] == '(' || c[1] == '{')) {
                depth++;
                c++;
                continue;
            }
            if ((*c == ')' || *c == '}') && depth > 0) {
                depth--;
                continue;
            }
            if (depth > 0) {
                continue;
            }
            if (*c == '=' && eq == NULL) {
                eq = c;
                break;
            }
            if (*c == ':' && c[1] != '=' && !(c[1] == ':' && c[2] == '=') && colon == NULL) {
                colon = c;
                break;
            }
        }
        if (eq != NULL) {
            char  kind = eq > t ? eq[-1] : 0;
            char *name_end = eq;
            if (kind == ':' || kind == '?' || kind == '+' || kind == '!') {
                name_end--;
                if (kind == ':' && name_end > t && name_end[-1] == ':') {
                    name_end--; /* ::= */
                }
            } else {
                kind = '=';
            }
            char *name  = copyn(t, (int)(name_end - t));
            char *value = trim(eq + 1);
            char *n     = trim(name);
            char *en    = expand(n);
            if (kind == ':') {
                char *v = expand(value);
                set_var(en, v, 1, 0);
                free(v);
            } else if (kind == '?') {
                if (find_var(en) == NULL) {
                    set_var(en, value, 0, 0);
                }
            } else if (kind == '+') {
                Var *v = find_var(en);
                if (v == NULL) {
                    set_var(en, value, 0, 0);
                } else if (!v->from_cmd) {
                    char *add = v->simple ? expand(value) : copy(value);
                    Str   s   = { 0 };
                    str_cat(&s, v->value);
                    if (s.n > 0 && add[0] != '\0') {
                        str_cat(&s, " ");
                    }
                    str_cat(&s, add);
                    char *joined = str_take(&s);
                    set_var(en, joined, v->simple, 0);
                    free(joined);
                    free(add);
                }
            } else {
                set_var(en, value, 0, 0);
            }
            free(en);
            free(name);
            free(line);
            continue;
        }
        if (colon == NULL) {
            fail("a line that is not a rule or an assignment: %s%s", t, "");
        }
        /* a rule: targets : prerequisites [; recipe] */
        *colon     = '\0';
        char *rest = colon + 1;
        if (*rest == ':') {
            rest++; /* double-colon rules are taken as single */
        }
        char *semi = NULL;
        depth      = 0;
        for (char *c = rest; *c; c++) {
            if (*c == '$' && (c[1] == '(' || c[1] == '{')) {
                depth++;
            } else if ((*c == ')' || *c == '}') && depth > 0) {
                depth--;
            } else if (*c == ';' && depth == 0) {
                semi = c;
                break;
            }
        }
        if (semi != NULL) {
            *semi = '\0';
        }
        char *tnames = expand(t);
        Rule *r      = must(calloc(1, sizeof(Rule)));
        r->targets   = words_of(tnames, NULL);
        free(tnames);
        /* order-only prerequisites (after |) are prerequisites here */
        for (char *c = rest; *c; c++) {
            if (*c == '|') {
                *c = ' ';
            }
        }
        r->prereqs = copy(rest);
        r->file    = path;
        r->line    = lineno;
        if (semi != NULL) {
            r->recipe    = must(malloc(sizeof(char *)));
            r->recipe[0] = copy(trim(semi + 1));
            r->nrecipe   = 1;
        }
        for (int i = 0; r->targets[i] != NULL; i++) {
            if (strchr(r->targets[i], '%') != NULL) {
                r->pattern = 1;
            }
        }
        if (r->targets[0] != NULL && strcmp(r->targets[0], ".PHONY") == 0) {
            char  *pr = expand(rest);
            char **w  = words_of(pr, NULL);
            for (int i = 0; w[i] != NULL; i++) {
                target(w[i])->phony = 1;
            }
            free_words(w);
            free(pr);
        } else if (default_goal == NULL && r->targets[0] != NULL && r->targets[0][0] != '.' && !r->pattern) {
            default_goal = copy(r->targets[0]);
        }
        add_rule(r);
        current = r;
        free(line);
    }
    if (nconds > 0) {
        fail("an if without its endif%s%s", "", "");
    }
    make_file = saved_file;
    make_line = saved_line;
}

static void read_makefile(const char *path, int must_exist)
{
    const int fd = open(path, O_READ);
    if (fd < 0) {
        if (must_exist) {
            printf("make: %s: no such file\n", path);
            exit(2);
        }
        return;
    }
    Str  s = { 0 };
    char buf[4096];
    long n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        str_add(&s, buf, (int)n);
    }
    close(fd);
    char *text = str_take(&s);
    parse_makefile(copy(path), text);
    free(text);
}

/* -- running a recipe's command -- */

static int file_time(const char *path, uint64_t *mtime)
{
    stat_t st;
    if (stat(path, &st) != 0) {
        return 0;
    }
    *mtime = st.mtime;
    return 1;
}

/* A line's words, quotes and backslashes as a shell has them. */
static int split_command(const char *line, char **argv, int max, char *store, int cap)
{
    int argc = 0, used = 0;
    const char *p = line;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n') {
            p++;
        }
        if (!*p || argc == max - 1) {
            break;
        }
        argv[argc++] = store + used;
        char quote   = 0;
        while (*p && (quote || (*p != ' ' && *p != '\t' && *p != '\n'))) {
            if (quote == 0 && (*p == '"' || *p == '\'')) {
                quote = *p++;
                continue;
            }
            if (quote != 0 && *p == quote) {
                quote = 0;
                p++;
                continue;
            }
            if (*p == '\\' && quote != '\'' && p[1]) {
                p++;
                if (*p == '\n') {
                    p++;
                    continue;
                }
            }
            if (used < cap - 2) {
                store[used++] = *p;
            }
            p++;
        }
        store[used++] = '\0';
    }
    argv[argc] = NULL;
    return argc;
}

static int write_out(const char *path, int append, const char *data, int n)
{
    const int fd = open(path, append ? O_APPEND : O_WRITE);
    if (fd < 0) {
        printf("make: %s cannot be written\n", path);
        return 1;
    }
    write(fd, data, (size_t)n);
    close(fd);
    return 0;
}

static int copy_file(const char *from, const char *to)
{
    const int in = open(from, O_READ);
    if (in < 0) {
        printf("cp: %s: no such file\n", from);
        return 1;
    }
    const int out = open(to, O_WRITE);
    if (out < 0) {
        close(in);
        printf("cp: %s cannot be written\n", to);
        return 1;
    }
    char buf[4096];
    long n;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        write(out, buf, (size_t)n);
    }
    close(in);
    close(out);
    return 0;
}

static int remove_tree(const char *path)
{
    stat_t st;
    if (stat(path, &st) != 0) {
        return -1;
    }
    if (st.type == 2) {
        dirent_t e;
        /* the first entry each time: the list shrinks as they go */
        while (readdir(path, 0, &e) > 0) {
            char child[512];
            snprintf(child, sizeof(child), "%s/%s", path, e.name);
            if (remove_tree(child) != 0) {
                return -1;
            }
        }
    }
    return unlink(path);
}

static int is_dir(const char *path)
{
    stat_t st;
    return stat(path, &st) == 0 && st.type == 2;
}

/* make's own commands, for what nyrf's shell has as builtins: the status,
 * or -1 if name is not one of them. */
static int builtin(int argc, char **argv)
{
    const char *cmd = argv[0];
    /* > file and >> file, for echo and cat */
    const char *out = NULL;
    int         append = 0;
    for (int i = 1; i < argc; i++) {
        if ((strcmp(argv[i], ">") == 0 || strcmp(argv[i], ">>") == 0) && i + 1 < argc) {
            append = argv[i][1] == '>';
            out    = argv[i + 1];
            for (int k = i; k + 2 <= argc; k++) {
                argv[k] = argv[k + 2];
            }
            argc -= 2;
            break;
        }
        if (argv[i][0] == '>' && argv[i][1] != '\0') {
            append = argv[i][1] == '>';
            out    = argv[i] + (append ? 2 : 1);
            for (int k = i; k < argc; k++) {
                argv[k] = argv[k + 1];
            }
            argc--;
            break;
        }
    }
    if (strcmp(cmd, "echo") == 0) {
        Str s = { 0 };
        int i = 1, newline = 1;
        if (i < argc && strcmp(argv[i], "-n") == 0) {
            newline = 0, i++;
        }
        for (; i < argc; i++) {
            str_cat(&s, argv[i]);
            if (i + 1 < argc) {
                str_cat(&s, " ");
            }
        }
        if (newline) {
            str_cat(&s, "\n");
        }
        int r = 0;
        if (out != NULL) {
            r = write_out(out, append, s.p != NULL ? s.p : "", s.n);
        } else if (s.n > 0) {
            write(1, s.p, (size_t)s.n);
        }
        free(s.p);
        return r;
    }
    if (strcmp(cmd, "true") == 0 || strcmp(cmd, ":") == 0) {
        return 0;
    }
    if (strcmp(cmd, "false") == 0) {
        return 1;
    }
    if (strcmp(cmd, "cd") == 0) {
        const char *dir = argc > 1 ? argv[1] : "/home/root";
        if (chdir(dir) != 0) {
            printf("cd: %s: no such directory\n", dir);
            return 1;
        }
        return 0;
    }
    if (strcmp(cmd, "rm") == 0) {
        int force = 0, recursive = 0, status = 0;
        for (int i = 1; i < argc; i++) {
            if (argv[i][0] == '-' && argv[i][1] != '\0') {
                force |= strchr(argv[i], 'f') != NULL;
                recursive |= strchr(argv[i], 'r') != NULL || strchr(argv[i], 'R') != NULL;
                continue;
            }
            const int r = recursive ? remove_tree(argv[i]) : (is_dir(argv[i]) ? -21 : unlink(argv[i]));
            if (r != 0 && !force) {
                printf("rm: %s: %s\n", argv[i], r == -21 ? "a directory (rm -r)" : "no such file");
                status = 1;
            }
        }
        return status;
    }
    if (strcmp(cmd, "mkdir") == 0) {
        int parents = 0, status = 0;
        for (int i = 1; i < argc; i++) {
            if (strcmp(argv[i], "-p") == 0) {
                parents = 1;
                continue;
            }
            if (parents) {
                char path[512];
                snprintf(path, sizeof(path), "%s", argv[i]);
                for (char *c = path + 1; *c; c++) {
                    if (*c == '/') {
                        *c = '\0';
                        if (!is_dir(path)) {
                            mkdir(path);
                        }
                        *c = '/';
                    }
                }
                if (!is_dir(path) && mkdir(path) != 0) {
                    printf("mkdir: %s cannot be made\n", argv[i]);
                    status = 1;
                }
            } else if (mkdir(argv[i]) != 0) {
                printf("mkdir: %s cannot be made\n", argv[i]);
                status = 1;
            }
        }
        return status;
    }
    if (strcmp(cmd, "rmdir") == 0) {
        int status = 0;
        for (int i = 1; i < argc; i++) {
            if (unlink(argv[i]) != 0) {
                printf("rmdir: %s cannot be removed\n", argv[i]);
                status = 1;
            }
        }
        return status;
    }
    if (strcmp(cmd, "cp") == 0 || strcmp(cmd, "mv") == 0) {
        char *files[64];
        int   n = 0;
        for (int i = 1; i < argc && n < 64; i++) {
            if (argv[i][0] != '-') {
                files[n++] = argv[i];
            }
        }
        if (n < 2) {
            printf("%s: from... to\n", cmd);
            return 1;
        }
        const char *dest     = files[n - 1];
        const int   dest_dir = is_dir(dest);
        int         status   = 0;
        for (int i = 0; i < n - 1; i++) {
            char to[512];
            if (dest_dir) {
                const char *base = strrchr(files[i], '/');
                snprintf(to, sizeof(to), "%s/%s", dest, base != NULL ? base + 1 : files[i]);
            } else {
                snprintf(to, sizeof(to), "%s", dest);
            }
            if (cmd[0] == 'm') {
                if (rename(files[i], to) != 0) {
                    printf("mv: %s cannot be moved\n", files[i]);
                    status = 1;
                }
            } else {
                status |= copy_file(files[i], to);
            }
        }
        return status;
    }
    if (strcmp(cmd, "touch") == 0) {
        int status = 0;
        for (int i = 1; i < argc; i++) {
            /* made if it is not there; if it is, written again, which marks it modified */
            const int in = open(argv[i], O_READ);
            Str       s  = { 0 };
            if (in >= 0) {
                char buf[4096];
                long n;
                while ((n = read(in, buf, sizeof(buf))) > 0) {
                    str_add(&s, buf, (int)n);
                }
                close(in);
            }
            status |= write_out(argv[i], 0, s.p != NULL ? s.p : "", s.n);
            free(s.p);
        }
        return status;
    }
    if (strcmp(cmd, "cat") == 0) {
        Str s = { 0 };
        int status = 0;
        for (int i = 1; i < argc; i++) {
            const int in = open(argv[i], O_READ);
            if (in < 0) {
                printf("cat: %s: no such file\n", argv[i]);
                status = 1;
                continue;
            }
            char buf[4096];
            long n;
            while ((n = read(in, buf, sizeof(buf))) > 0) {
                str_add(&s, buf, (int)n);
            }
            close(in);
        }
        if (out != NULL) {
            status |= write_out(out, append, s.p != NULL ? s.p : "", s.n);
        } else if (s.n > 0) {
            write(1, s.p, (size_t)s.n);
        }
        free(s.p);
        return status;
    }
    return -1;
}

static int run_command(char *cmd)
{
    char  store[4096];
    char *argv[64];
    const int argc = split_command(cmd, argv, 64, store, sizeof(store));
    if (argc == 0) {
        return 0;
    }
    const int b = builtin(argc, argv);
    if (b >= 0) {
        return b;
    }
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], ">") == 0 || strcmp(argv[i], ">>") == 0 || strcmp(argv[i], "<") == 0 || strcmp(argv[i], "|") == 0) {
            printf("make: %s: redirection and pipes go only with make's own echo and cat - nyrf has no shell to run a line\n",
                   argv[0]);
            return 1;
        }
    }
    const int pid = spawn(argv[0], argv);
    if (pid < 0) {
        printf("make: %s: no such program\n", argv[0]);
        return 127;
    }
    int status = 0;
    wait(pid, &status);
    return status;
}

/* A recipe line: commands joined by &&, || and ;, run in turn; a cd lasts to its end. */
static int run_line(char *line)
{
    char cwd[256];
    getcwd(cwd, sizeof(cwd));
    int   status = 0;
    char *p      = line;
    int   want   = -1; /* after &&: run if the last was 0; after ||: if it was not */
    while (*p) {
        char *e = p;
        char  quote = 0;
        while (*e) {
            if (quote) {
                if (*e == quote) {
                    quote = 0;
                }
            } else if (*e == '"' || *e == '\'') {
                quote = *e;
            } else if ((e[0] == '&' && e[1] == '&') || (e[0] == '|' && e[1] == '|') || e[0] == ';') {
                break;
            }
            e++;
        }
        const char sep = *e;
        if (*e) {
            *e = '\0';
            e += sep == ';' ? 1 : 2;
        }
        if (want < 0 || (want == 1 && status == 0) || (want == 0 && status != 0)) {
            status = run_command(p);
        }
        want = sep == '&' ? 1 : sep == '|' ? 0 : -1;
        p    = e;
    }
    chdir(cwd);
    return status;
}

static int recipes_run; /* for "Nothing to be done": whether anything was */

static int run_recipe(Rule *r, Auto *a)
{
    recipes_run += r->nrecipe > 0;
    for (int i = 0; i < r->nrecipe; i++) {
        autos      = a;
        char *line = expand(r->recipe[i]);
        autos      = NULL;
        char *cmd  = line;
        int   quiet = silent, ignore = 0;
        for (;; cmd++) {
            if (*cmd == '@') {
                quiet = 1;
            } else if (*cmd == '-') {
                ignore = 1;
            } else if (*cmd == '+' || *cmd == ' ' || *cmd == '\t') {
            } else {
                break;
            }
        }
        if (!quiet || dry_run) {
            printf("%s\n", cmd);
        }
        int status = 0;
        if (!dry_run && *cmd) {
            status = run_line(cmd);
        }
        free(line);
        if (status != 0) {
            if (ignore) {
                printf("make: [%s] Error %d (ignored)\n", a->target, status);
                continue;
            }
            printf("make: *** [%s:%d: %s] Error %d\n", r->file, r->line, a->target, status);
            return status;
        }
    }
    return 0;
}

/* -- deciding what to make -- */

static int make(const char *name, const char *needed_by);

static Rule *explicit_rule(const char *name, int with_recipe)
{
    Rule *found = NULL;
    for (Rule *r = rules; r != NULL; r = r->next) {
        if (r->pattern) {
            continue;
        }
        for (int i = 0; r->targets[i] != NULL; i++) {
            if (strcmp(r->targets[i], name) == 0 && (!with_recipe || r->nrecipe > 0)) {
                found = r; /* the last with a recipe wins */
            }
        }
    }
    return found;
}

/* All the prerequisites the explicit rules for name give, recipes or not. */
static void explicit_prereqs(const char *name, Str *out, Auto *a)
{
    for (Rule *r = rules; r != NULL; r = r->next) {
        if (r->pattern) {
            continue;
        }
        for (int i = 0; r->targets[i] != NULL; i++) {
            if (strcmp(r->targets[i], name) == 0) {
                autos   = a;
                char *p = expand(r->prereqs);
                autos   = NULL;
                if (out->n > 0 && p[0]) {
                    str_cat(out, " ");
                }
                str_cat(out, trim(p));
                free(p);
            }
        }
    }
}

static int can_make(const char *name);
static int chain_depth; /* how deep can_make has gone: a chain of implicit rules is short */

/* A pattern rule for name whose prerequisites exist or can be made. As in
 * GNU make, a rule that matches anything (%: ...) is not used to make
 * something only needed along the way, or it would try x.o, x.o.o, ... */
static Rule *pattern_rule(const char *name, char **stem_out)
{
    for (int builtin_pass = 0; builtin_pass < 2; builtin_pass++) {
        for (Rule *r = rules; r != NULL; r = r->next) {
            if (!r->pattern || (r->nrecipe == 0)) {
                continue;
            }
            if ((builtin_pass == 1) != (r->file != NULL && strcmp(r->file, "<built-in>") == 0)) {
                continue;
            }
            for (int i = 0; r->targets[i] != NULL; i++) {
                if (chain_depth > 0 && strcmp(r->targets[i], "%") == 0) {
                    continue;
                }
                char *stem = pattern_stem(r->targets[i], name);
                if (stem == NULL) {
                    continue;
                }
                /* each % prerequisite, filled in, must be there or be makeable */
                char  *pr = expand(r->prereqs);
                char **w  = words_of(pr, NULL);
                int    ok = 1;
                for (int k = 0; w[k] != NULL && ok; k++) {
                    char *need = pattern_fill(w[k], stem);
                    ok         = can_make(need);
                    free(need);
                }
                free_words(w);
                free(pr);
                if (ok) {
                    *stem_out = stem;
                    return r;
                }
                free(stem);
            }
        }
    }
    return NULL;
}

static int can_make(const char *name)
{
    uint64_t t;
    if (file_time(name, &t) || explicit_rule(name, 0) != NULL) {
        return 1;
    }
    if (chain_depth >= 4) {
        return 0;
    }
    chain_depth++;
    char *stem;
    Rule *r = pattern_rule(name, &stem);
    chain_depth--;
    if (r != NULL) {
        free(stem);
        return 1;
    }
    return 0;
}

static int make(const char *name, const char *needed_by)
{
    Target *t = target(name);
    if (t->state == 1) {
        printf("make: a circle: %s needs itself, dropped\n", name);
        return 0;
    }
    if (t->state >= 2) {
        return t->state == 4 ? 1 : 0;
    }
    t->state  = 1;
    Rule *r   = explicit_rule(name, 1);
    char *stem = NULL;
    if (r == NULL) {
        r = pattern_rule(name, &stem);
    }
    Auto a;
    memset(&a, 0, sizeof(a));
    a.target = name;
    a.stem   = stem != NULL ? stem : "";
    /* the prerequisites: the explicit rules', and the pattern rule's filled in */
    Str all = { 0 };
    explicit_prereqs(name, &all, &a);
    if (r != NULL && r->pattern) {
        char  *pr = expand(r->prereqs);
        char **w  = words_of(pr, NULL);
        Str    pp = { 0 };
        for (int k = 0; w[k] != NULL; k++) {
            char *need = pattern_fill(w[k], stem);
            if (pp.n > 0) {
                str_cat(&pp, " ");
            }
            str_cat(&pp, need);
            free(need);
        }
        /* the pattern rule's go first: $< is the first of them */
        if (all.n > 0 && pp.n > 0) {
            str_cat(&pp, " ");
        }
        str_cat(&pp, all.p != NULL ? all.p : "");
        free(all.p);
        all = pp;
        free_words(w);
        free(pr);
    }
    char   *all_s = str_take(&all);
    char  **deps  = words_of(all_s, NULL);
    uint64_t mine = 0;
    const int exists = file_time(name, &mine) && !t->phony;
    int       failed = 0, out_of_date = !exists || always || t->phony;
    Str       newer = { 0 }, uniq = { 0 };
    for (int i = 0; deps[i] != NULL; i++) {
        if (make(deps[i], name) != 0) {
            failed = 1;
            if (!keep_going) {
                break;
            }
            continue;
        }
        Target  *d = target(deps[i]);
        uint64_t dt;
        const int is_newer = d->remade || (file_time(deps[i], &dt) && dt > mine) || !exists;
        if (is_newer) {
            out_of_date = 1;
            if (newer.n > 0) {
                str_cat(&newer, " ");
            }
            str_cat(&newer, deps[i]);
        }
        int dup = 0;
        for (int k = 0; k < i; k++) {
            dup |= strcmp(deps[k], deps[i]) == 0;
        }
        if (!dup) {
            if (uniq.n > 0) {
                str_cat(&uniq, " ");
            }
            str_cat(&uniq, deps[i]);
        }
    }
    int status = 0;
    if (failed) {
        status = 1;
        if (needed_by == NULL || !keep_going) {
            printf("make: *** %s was not made, as what it needs was not\n", name);
        }
    } else if (r == NULL) {
        if (!exists && !t->phony && deps[0] == NULL) {
            if (needed_by != NULL) {
                printf("make: *** No rule to make target '%s', needed by '%s'.  Stop.\n", name, needed_by);
            } else {
                printf("make: *** No rule to make target '%s'.  Stop.\n", name);
            }
            status = 2;
        }
    } else if (out_of_date) {
        a.first   = deps[0] != NULL ? deps[0] : "";
        a.all     = uniq.p != NULL ? uniq.p : "";
        a.all_dup = all_s;
        a.newer   = newer.p != NULL ? newer.p : "";
        status    = run_recipe(r, &a);
        t->remade = 1;
    }
    t->state = status != 0 ? 4 : t->remade ? 2 : 3;
    free(newer.p);
    free(uniq.p);
    free_words(deps);
    free(all_s);
    free(stem);
    return status;
}

/* The rules every make has: a program from its .c, an object from its .c. */
static void builtin_rules(void)
{
    const char *text = "%.o: %.c\n\t$(CC) $(CFLAGS) $(CPPFLAGS) -c -o $@ $<\n"
                       "%: %.c\n\t$(CC) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)\n"
                       "%: %.o\n\t$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)\n";
    char *copy_text = copy(text);
    char *goal      = default_goal;
    parse_makefile("<built-in>", copy_text);
    default_goal = goal;
    free(copy_text);
}

int main(int argc, char **argv)
{
    const char *file = NULL;
    char       *goals[64];
    int         ngoals = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-f") == 0 && i + 1 < argc) {
            file = argv[++i];
        } else if (strcmp(a, "-C") == 0 && i + 1 < argc) {
            if (chdir(argv[++i]) != 0) {
                printf("make: %s: no such directory\n", argv[i]);
                return 2;
            }
            if (!silent) {
                printf("make: Entering directory '%s'\n", argv[i]);
            }
        } else if (strcmp(a, "-n") == 0 || strcmp(a, "--dry-run") == 0) {
            dry_run = 1;
        } else if (strcmp(a, "-s") == 0 || strcmp(a, "--silent") == 0) {
            silent = 1;
        } else if (strcmp(a, "-k") == 0) {
            keep_going = 1;
        } else if (strcmp(a, "-B") == 0) {
            always = 1;
        } else if (a[0] == '-' && (a[1] == 'j' || a[1] == 'r' || a[1] == 'R' || a[1] == 'w')) {
            /* -j: one at a time is all there is */
        } else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            printf("usage: make [-f file] [-C dir] [-n] [-s] [-k] [-B] [NAME=value...] [target...]\n");
            return 0;
        } else if (a[0] == '-') {
            printf("make: %s: an option this does not have\n", a);
            return 2;
        } else if (strchr(a, '=') != NULL) {
            const char *eq = strchr(a, '=');
            char       *n  = copyn(a, (int)(eq - a));
            set_var(n, eq + 1, 1, 1);
            free(n);
        } else if (ngoals < 64) {
            goals[ngoals++] = (char *)a;
        }
    }
    if (file != NULL) {
        read_makefile(file, 1);
    } else {
        stat_t st;
        if (stat("Makefile", &st) == 0) {
            read_makefile("Makefile", 1);
        } else if (stat("makefile", &st) == 0) {
            read_makefile("makefile", 1);
        } else if (ngoals == 0) {
            printf("make: *** No targets specified and no makefile found.  Stop.\n");
            return 2;
        }
    }
    builtin_rules();
    if (ngoals == 0) {
        if (default_goal == NULL) {
            printf("make: *** No targets.  Stop.\n");
            return 2;
        }
        goals[ngoals++] = default_goal;
    }
    int status = 0;
    for (int i = 0; i < ngoals; i++) {
        Target   *t      = target(goals[i]);
        const int before = recipes_run;
        const int st     = make(goals[i], NULL);
        if (st != 0) {
            status = 2;
            if (!keep_going) {
                break;
            }
            continue;
        }
        if (recipes_run == before && !dry_run) {
            Rule *r = explicit_rule(goals[i], 1);
            if (r == NULL || t->phony) {
                printf("make: Nothing to be done for '%s'.\n", goals[i]);
            } else {
                printf("make: '%s' is up to date.\n", goals[i]);
            }
        }
    }
    return status;
}
