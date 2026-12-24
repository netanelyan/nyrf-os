/* IntelliSense, of Code's own: an index of C symbols, and what it gives -
 * completions, signatures, hovers, definitions, references, renaming -
 * with snippets, and words and keywords for every other language.
 *
 * The index is made by a parser of its own, forgiving rather than exact:
 * it reads C a declaration at a time and takes what it recognises -
 * functions with their prototypes and the comment above them, structs,
 * unions and enums and their members, typedefs, macros, globals, and in a
 * function's body its parameters and locals, each with the range of text
 * it is visible in - and passes over what it does not. Every C file of
 * the folder and every header in /usr/include are read, on a task, when
 * the folder opens; a document being edited is read again a moment after
 * typing stops, from its text as it is.
 *
 * A completion after . or -> works out the type of what is before it -
 * a local, a parameter, a global, then field by field, through typedefs -
 * and offers its struct's fields. Otherwise it offers the names visible at
 * the cursor: locals first, then this file's, then the headers' and the
 * rest of the folder's, ranked by how well they match what is typed, and
 * by what was chosen recently. Snippets come with tab stops: Tab goes to
 * the next, the same name in several places is typed in all at once. */

#include "code.h"

#include <kernel/sched.h>

enum {
    SK_NONE, SK_FUNCTION, SK_PROTO, SK_STRUCT, SK_UNION, SK_ENUM, SK_ENUMERATOR, SK_TYPEDEF, SK_MACRO, SK_GLOBAL,
    SK_FIELD, SK_LOCAL, SK_PARAM, SK_KEYWORD, SK_SNIPPET, SK_WORD, SK_FILE, SK_COUNT
};

typedef struct {
    char     name[48];
    uint8_t  kind;
    int16_t  parent;   /* the struct a field is in, the function a local is in; -1 */
    int      line, col;
    uint32_t off;
    uint32_t scope_a, scope_b; /* where a local or a parameter can be seen */
    uint32_t detail, doc, type; /* offsets into the file's strings; 0 none */
} sym_t;

typedef struct {
    char     path[VFS_PATH_MAX];
    sym_t   *syms;
    int      n;
    char    *str;
    size_t   nstr;
    uint32_t version;
    int      header; /* from /usr/include */
} ifile_t;

#define FILES_MAX 512
static ifile_t *index_files[FILES_MAX];
static int      nindex;

static const char *S_(const ifile_t *f, uint32_t at)
{
    return at != 0 && at < f->nstr ? f->str + at : "";
}

/* -- the parser, on a task -------------------------------------------------------------------- */

enum { CT_ID, CT_NUM, CT_STR, CT_CHAR, CT_PUNCT, CT_EOF };

typedef struct {
    uint8_t  kind;
    uint16_t len;
    uint32_t off;
    int      line;
} ctok_t;

typedef struct {
    const char *s;
    uint32_t    n;
    ctok_t     *t;
    int         nt, capt;
    /* comments, by the line they end on */
    uint32_t   *com_a, *com_b;
    int        *com_line;
    int         ncom, capcom;
    ifile_t    *f;
    int         capsyms;
    size_t      capstr;
    int         oom;
} parser_t;

static uint32_t add_str(parser_t *p, const char *s, size_t n)
{
    if (n == 0) {
        return 0;
    }
    if (p->f->nstr + n + 1 > p->capstr) {
        size_t cap = p->capstr ? p->capstr * 2 : 4096;
        while (cap < p->f->nstr + n + 1) {
            cap *= 2;
        }
        char *ns = kmalloc(cap);
        if (ns == NULL) {
            p->oom = 1;
            return 0;
        }
        memcpy(ns, p->f->str, p->f->nstr);
        kfree(p->f->str);
        p->f->str = ns;
        p->capstr = cap;
    }
    const uint32_t at = (uint32_t)p->f->nstr;
    memcpy(p->f->str + at, s, n);
    p->f->str[at + n] = '\0';
    p->f->nstr += n + 1;
    return at;
}

/* Text with its white space made single spaces, comments out: a prototype. */
static uint32_t add_flat(parser_t *p, uint32_t a, uint32_t b)
{
    char   buf[400];
    size_t o     = 0;
    int    space = 0;
    for (uint32_t i = a; i < b && o + 2 < sizeof(buf); i++) {
        char c = p->s[i];
        if (c == '/' && i + 1 < b && p->s[i + 1] == '*') {
            i += 2;
            while (i + 1 < b && !(p->s[i] == '*' && p->s[i + 1] == '/')) {
                i++;
            }
            i++;
            space = 1;
            continue;
        }
        if (c == '/' && i + 1 < b && p->s[i + 1] == '/') {
            while (i < b && p->s[i] != '\n') {
                i++;
            }
            space = 1;
            continue;
        }
        if (c == '\n' || c == '\t' || c == ' ' || c == '\r') {
            space = 1;
            continue;
        }
        if (space && o > 0 && buf[o - 1] != '(' && c != ')' && c != ',' && c != ';') {
            buf[o++] = ' ';
        }
        space    = 0;
        buf[o++] = c;
    }
    return add_str(p, buf, o);
}

static sym_t *add_sym(parser_t *p, const char *name, int nlen, int kind, const ctok_t *at)
{
    ifile_t *f = p->f;
    if (f->n == p->capsyms) {
        const int nc = p->capsyms ? p->capsyms * 2 : 128;
        sym_t    *s  = kmalloc((size_t)nc * sizeof(sym_t));
        if (s == NULL) {
            p->oom = 1;
            return NULL;
        }
        memcpy(s, f->syms, (size_t)f->n * sizeof(sym_t));
        kfree(f->syms);
        f->syms     = s;
        p->capsyms  = nc;
    }
    sym_t *s = &f->syms[f->n++];
    memset(s, 0, sizeof(*s));
    nlen = nlen < 47 ? nlen : 47;
    memcpy(s->name, name, (size_t)nlen);
    s->name[nlen] = '\0';
    s->kind       = (uint8_t)kind;
    s->parent     = -1;
    s->off        = at != NULL ? at->off : 0;
    s->line       = at != NULL ? at->line : 0;
    if (at != NULL) {
        uint32_t ls = at->off;
        while (ls > 0 && p->s[ls - 1] != '\n') {
            ls--;
        }
        s->col = (int)(at->off - ls);
    }
    return s;
}

static int push_tok(parser_t *p, int kind, uint32_t off, uint32_t len, int line)
{
    if (p->nt == p->capt) {
        const int nc = p->capt ? p->capt * 2 : 4096;
        ctok_t   *t  = kmalloc((size_t)nc * sizeof(ctok_t));
        if (t == NULL) {
            p->oom = 1;
            return 0;
        }
        memcpy(t, p->t, (size_t)p->nt * sizeof(ctok_t));
        kfree(p->t);
        p->t    = t;
        p->capt = nc;
    }
    p->t[p->nt++] = (ctok_t){ (uint8_t)kind, (uint16_t)(len > 65535 ? 65535 : len), off, line };
    return 1;
}

static void push_comment(parser_t *p, uint32_t a, uint32_t b, int line)
{
    if (p->ncom == p->capcom) {
        const int nc = p->capcom ? p->capcom * 2 : 256;
        uint32_t *na = kmalloc((size_t)nc * sizeof(uint32_t)), *nb = kmalloc((size_t)nc * sizeof(uint32_t));
        int      *nl = kmalloc((size_t)nc * sizeof(int));
        if (na == NULL || nb == NULL || nl == NULL) {
            kfree(na), kfree(nb), kfree(nl);
            return;
        }
        memcpy(na, p->com_a, (size_t)p->ncom * sizeof(uint32_t));
        memcpy(nb, p->com_b, (size_t)p->ncom * sizeof(uint32_t));
        memcpy(nl, p->com_line, (size_t)p->ncom * sizeof(int));
        kfree(p->com_a), kfree(p->com_b), kfree(p->com_line);
        p->com_a = na, p->com_b = nb, p->com_line = nl;
        p->capcom = nc;
    }
    p->com_a[p->ncom]    = a;
    p->com_b[p->ncom]    = b;
    p->com_line[p->ncom] = line;
    p->ncom++;
}

/* A preprocessor line: macros are symbols; the rest is passed over. */
static uint32_t pp_line(parser_t *p, uint32_t i, int *line)
{
    const uint32_t start = i;
    uint32_t       e     = i;
    while (e < p->n) {
        if (p->s[e] == '\n') {
            if (e > 0 && p->s[e - 1] == '\\') {
                (*line)++;
                e++;
                continue;
            }
            break;
        }
        e++;
    }
    uint32_t k = i + 1;
    while (k < e && (p->s[k] == ' ' || p->s[k] == '\t')) {
        k++;
    }
    if (e - k > 6 && memcmp(p->s + k, "define", 6) == 0) {
        k += 6;
        while (k < e && (p->s[k] == ' ' || p->s[k] == '\t')) {
            k++;
        }
        const uint32_t ns = k;
        while (k < e && is_word((unsigned char)p->s[k])) {
            k++;
        }
        if (k > ns) {
            ctok_t at = { CT_ID, (uint16_t)(k - ns), ns, *line };
            sym_t *sy = add_sym(p, p->s + ns, (int)(k - ns), SK_MACRO, &at);
            if (sy != NULL) {
                sy->detail = add_flat(p, start, e > start + 200 ? start + 200 : e);
            }
        }
    }
    return e;
}

static void lex(parser_t *p)
{
    int      line = 0;
    int      bol  = 1;
    uint32_t i    = 0;
    while (i < p->n && !p->oom) {
        const char c = p->s[i];
        if (c == '\n') {
            line++;
            bol = 1;
            i++;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f') {
            i++;
            continue;
        }
        if (c == '#' && bol) {
            i = pp_line(p, i, &line);
            continue;
        }
        bol = 0;
        if (c == '/' && i + 1 < p->n && p->s[i + 1] == '/') {
            const uint32_t a = i;
            while (i < p->n && p->s[i] != '\n') {
                i++;
            }
            push_comment(p, a, i, line);
            continue;
        }
        if (c == '/' && i + 1 < p->n && p->s[i + 1] == '*') {
            const uint32_t a = i;
            i += 2;
            while (i + 1 < p->n && !(p->s[i] == '*' && p->s[i + 1] == '/')) {
                line += p->s[i] == '\n';
                i++;
            }
            i = i + 2 <= p->n ? i + 2 : p->n;
            push_comment(p, a, i, line);
            continue;
        }
        if (c == '"' || c == '\'') {
            const uint32_t a = i++;
            while (i < p->n && p->s[i] != c && p->s[i] != '\n') {
                i += p->s[i] == '\\' ? 2 : 1;
            }
            i = i < p->n ? i + 1 : p->n;
            push_tok(p, c == '"' ? CT_STR : CT_CHAR, a, i - a, line);
            continue;
        }
        if (is_word((unsigned char)c)) {
            const uint32_t a = i;
            while (i < p->n && is_word((unsigned char)p->s[i])) {
                i++;
            }
            push_tok(p, c >= '0' && c <= '9' ? CT_NUM : CT_ID, a, i - a, line);
            continue;
        }
        if (c == '-' && i + 1 < p->n && p->s[i + 1] == '>') {
            push_tok(p, CT_PUNCT, i, 2, line);
            i += 2;
            continue;
        }
        if (c == '.' && i + 2 < p->n && p->s[i + 1] == '.' && p->s[i + 2] == '.') {
            push_tok(p, CT_PUNCT, i, 3, line);
            i += 3;
            continue;
        }
        push_tok(p, CT_PUNCT, i, 1, line);
        i++;
    }
    push_tok(p, CT_EOF, p->n, 0, line);
}

static int tk_is(const parser_t *p, int i, const char *s)
{
    const ctok_t *t = &p->t[i];
    const int     n = (int)strlen(s);
    return t->len == n && memcmp(p->s + t->off, s, (size_t)n) == 0;
}

static int tk_char(const parser_t *p, int i, char c)
{
    return p->t[i].kind == CT_PUNCT && p->t[i].len == 1 && p->s[p->t[i].off] == c;
}

/* The comment that ends just above line, or on it before the token: a doc. */
static uint32_t doc_for(parser_t *p, int line, uint32_t before)
{
    int k = -1;
    for (int i = p->ncom - 1; i >= 0; i--) {
        if (p->com_b[i] <= before && (p->com_line[i] == line - 1 || p->com_line[i] == line)) {
            k = i;
            break;
        }
        if (p->com_line[i] < line - 1) {
            break;
        }
    }
    if (k < 0) {
        return 0;
    }
    /* a run of // lines, gathered */
    int first = k;
    while (first > 0 && p->com_line[first - 1] == p->com_line[first] - 1 && p->s[p->com_a[first]] == '/' &&
           p->s[p->com_a[first] + 1] == '/') {
        first--;
    }
    char   buf[700];
    size_t o = 0;
    for (int i = first; i <= k; i++) {
        uint32_t a = p->com_a[i] + 2, b = p->com_b[i];
        if (p->s[p->com_a[i] + 1] == '*') {
            b = b >= a + 2 ? b - 2 : a;
        }
        /* each line: the leading * and spaces off */
        int at_line_start = 1;
        for (uint32_t q = a; q < b && o + 2 < sizeof(buf); q++) {
            char ch = p->s[q];
            if (at_line_start && (ch == ' ' || ch == '\t' || ch == '*' || (ch == '/' && p->s[p->com_a[i]] == '/'))) {
                continue;
            }
            at_line_start = 0;
            if (ch == '\n') {
                at_line_start = 1;
                ch            = ' ';
            }
            if (ch == ' ' && o > 0 && buf[o - 1] == ' ') {
                continue;
            }
            buf[o++] = ch;
        }
        if (o > 0 && buf[o - 1] != ' ') {
            buf[o++] = ' ';
        }
    }
    while (o > 0 && buf[o - 1] == ' ') {
        o--;
    }
    return add_str(p, buf, o);
}

static const char *const type_words[] = {
    "void", "char", "short", "int", "long", "float", "double", "signed", "unsigned", "_Bool", "bool", "const",
    "volatile", "static", "extern", "register", "inline", "struct", "union", "enum", "restrict", "auto",
    "size_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t", "int8_t", "int16_t", "int32_t", "int64_t",
    "intptr_t", "uintptr_t", "ptrdiff_t", "FILE", "va_list", NULL,
};

static int is_type_word(const parser_t *p, int i)
{
    if (p->t[i].kind != CT_ID) {
        return 0;
    }
    for (int k = 0; type_words[k] != NULL; k++) {
        if (tk_is(p, i, type_words[k])) {
            return 1;
        }
    }
    const char *w = p->s + p->t[i].off;
    const int   n = p->t[i].len;
    if (n > 2 && w[n - 2] == '_' && w[n - 1] == 't') {
        return 1;
    }
    /* a typedef this file already has */
    for (int k = 0; k < p->f->n; k++) {
        if (p->f->syms[k].kind == SK_TYPEDEF && (int)strlen(p->f->syms[k].name) == n &&
            memcmp(p->f->syms[k].name, w, (size_t)n) == 0) {
            return 1;
        }
    }
    return 0;
}

static int skip_group(const parser_t *p, int i, char open, char close)
{
    int depth = 0;
    for (; p->t[i].kind != CT_EOF; i++) {
        if (tk_char(p, i, open)) {
            depth++;
        } else if (tk_char(p, i, close)) {
            if (--depth == 0) {
                return i + 1;
            }
        }
    }
    return i;
}

/* A struct, union or enum body from its {: members, and the index past }. */
static int parse_body(parser_t *p, int i, int kind, int owner)
{
    const int body_end = skip_group(p, i, '{', '}') - 1;
    i++;
    if (kind == SK_ENUM) {
        while (i < body_end) {
            if (p->t[i].kind == CT_ID) {
                sym_t *s = add_sym(p, p->s + p->t[i].off, p->t[i].len, SK_ENUMERATOR, &p->t[i]);
                if (s != NULL) {
                    s->parent = (int16_t)owner;
                    s->doc    = doc_for(p, p->t[i].line, p->t[i].off);
                    /* the value, if one is given */
                    int e = i + 1;
                    while (e < body_end && !tk_char(p, e, ',')) {
                        e++;
                    }
                    s->detail = add_flat(p, p->t[i].off, p->t[e - 1].off + p->t[e - 1].len);
                }
            }
            while (i < body_end && !tk_char(p, i, ',')) {
                i++;
            }
            i++;
        }
        return body_end + 1;
    }
    /* fields: a declaration each, to its ; */
    while (i < body_end && !p->oom) {
        int start = i, e = i;
        int depth = 0;
        while (e < body_end && !(depth == 0 && tk_char(p, e, ';'))) {
            if (tk_char(p, e, '{')) {
                depth++;
            } else if (tk_char(p, e, '}')) {
                depth--;
            }
            e++;
        }
        /* a nested struct: its fields too, flattened under the owner */
        for (int k = start; k < e; k++) {
            if (tk_char(p, k, '{')) {
                parse_body(p, k, SK_STRUCT, owner);
                start = skip_group(p, k, '{', '}');
                break;
            }
        }
        /* the declarators: the name before , [ : ; or inside (*name) */
        int type_end = start;
        while (type_end < e && (is_type_word(p, type_end) || tk_char(p, type_end, '*') ||
                                (p->t[type_end].kind == CT_ID && type_end + 1 < e && p->t[type_end + 1].kind == CT_ID))) {
            type_end++;
        }
        for (int k = start; k < e; k++) {
            int name = -1;
            if (tk_char(p, k, '(') && k + 2 < e && tk_char(p, k + 1, '*') && p->t[k + 2].kind == CT_ID) {
                name = k + 2;
            } else if (p->t[k].kind == CT_ID && !is_type_word(p, k) &&
                       (k + 1 >= e || tk_char(p, k + 1, ',') || tk_char(p, k + 1, '[') || tk_char(p, k + 1, ':') ||
                        tk_char(p, k + 1, ';') || k + 1 == e)) {
                name = k;
            }
            if (name < 0) {
                continue;
            }
            sym_t *s = add_sym(p, p->s + p->t[name].off, p->t[name].len, SK_FIELD, &p->t[name]);
            if (s == NULL) {
                break;
            }
            s->parent = (int16_t)owner;
            s->doc    = doc_for(p, p->t[name].line, p->t[name].off);
            /* its type: the declaration's type, and its own stars */
            char   ty[160];
            size_t o = 0;
            for (int q = start; q < type_end && q < name && o + 40 < sizeof(ty); q++) {
                if (p->t[q].kind == CT_ID && o > 0 && ty[o - 1] != '*' && ty[o - 1] != ' ') {
                    ty[o++] = ' ';
                }
                const int l = p->t[q].len < 30 ? p->t[q].len : 30;
                memcpy(ty + o, p->s + p->t[q].off, (size_t)l);
                o += (size_t)l;
            }
            for (int q = name - 1; q >= type_end && tk_char(p, q, '*'); q--) {
                ty[o++] = '*';
            }
            if (name + 1 < e && tk_char(p, name + 1, '[')) {
                ty[o++] = '[';
                ty[o++] = ']';
            }
            s->type   = add_str(p, ty, o);
            s->detail = add_flat(p, p->t[start].off, p->t[e - 1].off + p->t[e - 1].len);
            if (tk_char(p, k, '(')) {
                k = skip_group(p, k, '(', ')') - 1;
            }
        }
        i = e + 1;
    }
    return body_end + 1;
}

/* Inside a function: parameters and locals, with where they are seen. */
static void parse_locals(parser_t *p, int open, int close, int fn)
{
    /* the blocks, to find each local's end */
    for (int i = open + 1; i < close && !p->oom; i++) {
        int stmt = tk_char(p, i - 1, '{') || tk_char(p, i - 1, ';') || tk_char(p, i - 1, '}') ||
                   (tk_char(p, i - 1, '(') && i >= 2 && tk_is(p, i - 2, "for"));
        if (!stmt || !is_type_word(p, i)) {
            continue;
        }
        if (tk_is(p, i, "struct") || tk_is(p, i, "union") || tk_is(p, i, "enum")) {
            if (i + 2 < close && p->t[i + 1].kind == CT_ID && tk_char(p, i + 2, '{')) {
                continue; /* a type defined in a body: rare, passed over */
            }
        }
        /* the type, then declarators to ; */
        int t_end = i;
        while (t_end < close && (is_type_word(p, t_end) || (tk_is(p, t_end - 1 >= 0 ? t_end - 1 : t_end, "struct") && p->t[t_end].kind == CT_ID) ||
                                 (t_end > i && (tk_is(p, t_end - 1, "enum") || tk_is(p, t_end - 1, "union")) && p->t[t_end].kind == CT_ID))) {
            t_end++;
        }
        int e = t_end;
        int depth = 0;
        while (e < close && !(depth == 0 && tk_char(p, e, ';')) && !(depth == 0 && tk_char(p, e, ')') && tk_is(p, i - 2 >= 0 ? i - 2 : i, "for"))) {
            if (tk_char(p, e, '(') || tk_char(p, e, '{') || tk_char(p, e, '[')) {
                depth++;
            } else if (tk_char(p, e, ')') || tk_char(p, e, '}') || tk_char(p, e, ']')) {
                depth--;
                if (depth < 0) {
                    break;
                }
            }
            e++;
        }
        /* where the enclosing block ends */
        int      d     = 0;
        uint32_t scope = p->t[close].off;
        for (int q = i; q < close; q++) {
            if (tk_char(p, q, '{')) {
                d++;
            } else if (tk_char(p, q, '}')) {
                if (d == 0) {
                    scope = p->t[q].off;
                    break;
                }
                d--;
            }
        }
        int expect = 1; /* a declarator's name is expected */
        depth      = 0;
        for (int k = t_end; k < e; k++) {
            if (tk_char(p, k, '(') || tk_char(p, k, '{') || tk_char(p, k, '[')) {
                depth++;
                continue;
            }
            if (tk_char(p, k, ')') || tk_char(p, k, '}') || tk_char(p, k, ']')) {
                depth--;
                continue;
            }
            if (depth > 0) {
                continue;
            }
            if (tk_char(p, k, ',')) {
                expect = 1;
                continue;
            }
            if (tk_char(p, k, '=')) {
                expect = 0;
                continue;
            }
            if (expect && p->t[k].kind == CT_ID) {
                sym_t *s = add_sym(p, p->s + p->t[k].off, p->t[k].len, SK_LOCAL, &p->t[k]);
                if (s == NULL) {
                    return;
                }
                s->parent  = (int16_t)fn;
                s->scope_a = p->t[k].off;
                s->scope_b = scope;
                char   ty[160];
                size_t o = 0;
                for (int q = i; q < t_end && o + 40 < sizeof(ty); q++) {
                    if (o > 0 && ty[o - 1] != ' ') {
                        ty[o++] = ' ';
                    }
                    const int l = p->t[q].len < 30 ? p->t[q].len : 30;
                    memcpy(ty + o, p->s + p->t[q].off, (size_t)l);
                    o += (size_t)l;
                }
                for (int q = k - 1; q >= t_end && tk_char(p, q, '*'); q--) {
                    ty[o++] = '*';
                }
                if (k + 1 < e && tk_char(p, k + 1, '[')) {
                    ty[o++] = '[';
                    ty[o++] = ']';
                }
                s->type   = add_str(p, ty, o);
                s->detail = s->type;
                expect    = 0;
            }
        }
        i = e;
    }
}

/* The parameters of a function's ( ... ): symbols, seen in its body. */
static void parse_params(parser_t *p, int open, int close, int fn, uint32_t body_a, uint32_t body_b)
{
    int seg = open + 1;
    for (int k = open + 1; k <= close; k++) {
        if (k < close && !tk_char(p, k, ',')) {
            if (tk_char(p, k, '(')) {
                k = skip_group(p, k, '(', ')') - 1;
            }
            continue;
        }
        /* [seg, k): one parameter; its name is the last identifier that is not a type word */
        int name = -1;
        for (int q = seg; q < k; q++) {
            if (p->t[q].kind == CT_ID && !is_type_word(p, q)) {
                name = q;
            }
            if (tk_char(p, q, '(') && q + 2 < k && tk_char(p, q + 1, '*') && p->t[q + 2].kind == CT_ID) {
                name = q + 2;
                break;
            }
        }
        if (name >= 0) {
            sym_t *s = add_sym(p, p->s + p->t[name].off, p->t[name].len, SK_PARAM, &p->t[name]);
            if (s == NULL) {
                return;
            }
            s->parent  = (int16_t)fn;
            s->scope_a = body_a;
            s->scope_b = body_b;
            char   ty[160];
            size_t o = 0;
            for (int q = seg; q < name && o + 40 < sizeof(ty); q++) {
                if (p->t[q].kind == CT_ID && o > 0 && ty[o - 1] != ' ' && ty[o - 1] != '*') {
                    ty[o++] = ' ';
                }
                const int l = p->t[q].len < 30 ? p->t[q].len : 30;
                memcpy(ty + o, p->s + p->t[q].off, (size_t)l);
                o += (size_t)l;
            }
            if (name + 1 < k && tk_char(p, name + 1, '[')) {
                ty[o++] = '*';
            }
            s->type   = add_str(p, ty, o);
            s->detail = s->type;
        }
        seg = k + 1;
    }
}

static void parse(parser_t *p)
{
    lex(p);
    int i = 0;
    while (p->t[i].kind != CT_EOF && !p->oom) {
        /* a declaration at file scope: from here to ; or a body */
        const int start = i;
        if (tk_char(p, i, ';') || tk_char(p, i, '}')) {
            i++;
            continue;
        }
        if (tk_is(p, i, "extern") && p->t[i + 1].kind == CT_STR) {
            /* extern "C" { */
            i += 2;
            continue;
        }
        const int typedef_ = tk_is(p, i, "typedef");
        int       e = i, depth = 0, fn_open = -1, fn_close = -1;
        int       typedef_done = 0;
        char      tagged[64] = ""; /* the struct a typedef names: "struct rect" */
        while (p->t[e].kind != CT_EOF) {
            if (tk_char(p, e, '(')) {
                if (depth == 0 && fn_open < 0 && e > start && p->t[e - 1].kind == CT_ID && !tk_is(p, e - 1, "__attribute__") &&
                    !typedef_) {
                    fn_open = e;
                }
                const int after = skip_group(p, e, '(', ')');
                if (e == fn_open) {
                    fn_close = after - 1;
                }
                e = after;
                continue;
            }
            if (tk_char(p, e, '{')) {
                if (fn_close >= 0 && depth == 0) {
                    break; /* a function's body */
                }
                /* a struct's body, or an initializer */
                const int kind = e > start && tk_is(p, e - 1, "enum") ? SK_ENUM
                                 : e > start + 1 && tk_is(p, e - 2, "enum") ? SK_ENUM
                                 : e > start && tk_is(p, e - 1, "union") ? SK_UNION
                                 : e > start + 1 && tk_is(p, e - 2, "union") ? SK_UNION
                                                                             : SK_STRUCT;
                const int named = e > start && p->t[e - 1].kind == CT_ID &&
                                  (tk_is(p, e - 2 >= 0 ? e - 2 : e, "struct") || tk_is(p, e - 2 >= 0 ? e - 2 : e, "union") ||
                                   tk_is(p, e - 2 >= 0 ? e - 2 : e, "enum"));
                const int is_type = (e > start && (tk_is(p, e - 1, "struct") || tk_is(p, e - 1, "union") ||
                                                   tk_is(p, e - 1, "enum"))) ||
                                    named;
                if (is_type) {
                    int owner = -1;
                    if (named) {
                        ksnprintf(tagged, sizeof(tagged), "%s %.*s", kind == SK_ENUM ? "enum" : kind == SK_UNION ? "union" : "struct",
                                  p->t[e - 1].len < 40 ? p->t[e - 1].len : 40, p->s + p->t[e - 1].off);
                        sym_t *s = add_sym(p, p->s + p->t[e - 1].off, p->t[e - 1].len, kind, &p->t[e - 1]);
                        if (s != NULL) {
                            s->doc    = doc_for(p, p->t[start].line, p->t[start].off);
                            const int body_end = skip_group(p, e, '{', '}');
                            s->detail = add_flat(p, p->t[start].off, p->t[body_end - 1].off + 1);
                            owner     = (int)(s - p->f->syms);
                        }
                    } else {
                        owner = -2; /* the typedef's, found at its end */
                    }
                    const int first_member = p->f->n;
                    e = parse_body(p, e, kind == SK_ENUM ? SK_ENUM : SK_STRUCT, owner >= 0 ? owner : -1);
                    if (owner == -2) {
                        /* anonymous: the typedef that names it owns the members */
                        int name = -1;
                        for (int q = e; p->t[q].kind != CT_EOF && !tk_char(p, q, ';'); q++) {
                            if (p->t[q].kind == CT_ID) {
                                name = q;
                            }
                        }
                        if (typedef_ && name >= 0) {
                            sym_t *s = add_sym(p, p->s + p->t[name].off, p->t[name].len, SK_TYPEDEF, &p->t[name]);
                            if (s != NULL) {
                                s->doc    = doc_for(p, p->t[start].line, p->t[start].off);
                                s->detail = add_flat(p, p->t[start].off, p->t[name].off + p->t[name].len);
                                s->type   = add_str(p, kind == SK_ENUM ? "enum" : "struct", kind == SK_ENUM ? 4 : 6);
                                const int me = (int)(s - p->f->syms);
                                for (int m = first_member; m < me; m++) {
                                    if (p->f->syms[m].parent == -1 && (p->f->syms[m].kind == SK_FIELD || p->f->syms[m].kind == SK_ENUMERATOR)) {
                                        p->f->syms[m].parent = (int16_t)me;
                                    }
                                }
                            }
                            typedef_done = 1;
                        }
                    }
                    continue;
                }
                e = skip_group(p, e, '{', '}');
                continue;
            }
            if (tk_char(p, e, ';')) {
                break;
            }
            e++;
        }
        if (p->t[e].kind == CT_EOF) {
            break;
        }
        const int is_body = tk_char(p, e, '{');
        if (fn_open >= 0 && fn_close >= 0) {
            const int name = fn_open - 1;
            sym_t    *s    = add_sym(p, p->s + p->t[name].off, p->t[name].len, is_body ? SK_FUNCTION : SK_PROTO, &p->t[name]);
            if (s != NULL) {
                s->doc    = doc_for(p, p->t[start].line, p->t[start].off);
                s->detail = add_flat(p, p->t[start].off, p->t[fn_close].off + 1);
                /* the return type */
                s->type = add_flat(p, p->t[start].off, p->t[name].off);
                const int fn = (int)(s - p->f->syms);
                if (is_body) {
                    const int close = skip_group(p, e, '{', '}') - 1;
                    parse_params(p, fn_open, fn_close, fn, p->t[e].off, p->t[close].off);
                    parse_locals(p, e, close, fn);
                    i = close + 1;
                    continue;
                }
            }
            i = e + 1;
            continue;
        }
        if (is_body) {
            i = skip_group(p, e, '{', '}');
            continue;
        }
        /* typedef, or globals: the declarators' names */
        int depth2 = 0, expect = 1;
        int type_end = start;
        while (type_end < e && (is_type_word(p, type_end) || tk_is(p, type_end, "typedef") || tk_char(p, type_end, '*') ||
                                (type_end > start && p->t[type_end].kind == CT_ID &&
                                 (tk_is(p, type_end - 1, "struct") || tk_is(p, type_end - 1, "union") || tk_is(p, type_end - 1, "enum"))))) {
            type_end++;
        }
        if (typedef_ && typedef_done) {
            i = e + 1;
            continue;
        }
        if (typedef_) {
            /* the last name, or the one in (*name) */
            int name = -1;
            for (int q = start; q < e; q++) {
                if (tk_char(p, q, '(') && q + 2 < e && tk_char(p, q + 1, '*') && p->t[q + 2].kind == CT_ID) {
                    name = q + 2;
                    break;
                }
                if (p->t[q].kind == CT_ID && !tk_is(p, q, "typedef")) {
                    name = q;
                }
            }
            if (name >= 0) {
                sym_t *s = add_sym(p, p->s + p->t[name].off, p->t[name].len, SK_TYPEDEF, &p->t[name]);
                if (s != NULL) {
                    s->doc    = doc_for(p, p->t[start].line, p->t[start].off);
                    s->detail = tagged[0] != '\0' ? add_flat(p, p->t[start].off, p->t[start].off + 7) : add_flat(p, p->t[start].off, p->t[e].off);
                    if (tagged[0] != '\0') {
                        /* typedef struct rect {...} rect_t: shown short */
                        char d2[160];
                        const int dn = ksnprintf(d2, sizeof(d2), "typedef %s %s", tagged, s->name);
                        s->detail    = add_str(p, d2, (size_t)dn);
                        s->type      = add_str(p, tagged, strlen(tagged));
                    } else {
                        s->type = add_flat(p, p->t[start + 1].off, p->t[name].off);
                    }
                }
            }
            i = e + 1;
            continue;
        }
        for (int k = type_end; k < e; k++) {
            if (tk_char(p, k, '(') || tk_char(p, k, '[') || tk_char(p, k, '{')) {
                depth2++;
                continue;
            }
            if (tk_char(p, k, ')') || tk_char(p, k, ']') || tk_char(p, k, '}')) {
                depth2--;
                continue;
            }
            if (depth2 > 0) {
                continue;
            }
            if (tk_char(p, k, ',')) {
                expect = 1;
                continue;
            }
            if (tk_char(p, k, '=')) {
                expect = 0;
                continue;
            }
            if (expect && p->t[k].kind == CT_ID && type_end > start) {
                sym_t *s = add_sym(p, p->s + p->t[k].off, p->t[k].len, SK_GLOBAL, &p->t[k]);
                if (s == NULL) {
                    break;
                }
                s->doc = doc_for(p, p->t[start].line, p->t[start].off);
                char   ty[160];
                size_t o = 0;
                for (int q = start; q < type_end && o + 40 < sizeof(ty); q++) {
                    if (o > 0 && ty[o - 1] != ' ') {
                        ty[o++] = ' ';
                    }
                    const int l = p->t[q].len < 30 ? p->t[q].len : 30;
                    memcpy(ty + o, p->s + p->t[q].off, (size_t)l);
                    o += (size_t)l;
                }
                for (int q = k - 1; q >= type_end && tk_char(p, q, '*'); q--) {
                    ty[o++] = '*';
                }
                if (k + 1 < e && tk_char(p, k + 1, '[')) {
                    ty[o++] = '[';
                    ty[o++] = ']';
                }
                s->type   = add_str(p, ty, o);
                s->detail = add_flat(p, p->t[start].off, p->t[e].off);
                expect    = 0;
            }
        }
        i = e + 1;
    }
}

static ifile_t *index_text(const char *path, const char *text, uint32_t len, uint32_t version)
{
    ifile_t *f = kzalloc(sizeof(ifile_t));
    if (f == NULL) {
        return NULL;
    }
    ksnprintf(f->path, sizeof(f->path), "%s", path);
    f->version = version;
    f->header  = starts_with(path, "/usr/include/");
    parser_t p = { 0 };
    p.s        = text;
    p.n        = len;
    p.f        = f;
    add_str(&p, " ", 1); /* offset 0 means none */
    parse(&p);
    kfree(p.t);
    kfree(p.com_a);
    kfree(p.com_b);
    kfree(p.com_line);
    return f;
}

static void ifile_free(ifile_t *f)
{
    if (f != NULL) {
        kfree(f->syms);
        kfree(f->str);
        kfree(f);
    }
}

/* -- the job: a folder's C, the headers, or one document ---------------------------------------- */

typedef struct {
    code_job_t job;
    char       root[VFS_PATH_MAX];
    char       path[VFS_PATH_MAX]; /* one document's, or "" for the folder */
    char      *text;
    uint32_t   len, version;
    ifile_t   *out[FILES_MAX];
    int        nout;
} ijob_t;

static void index_path(ijob_t *j, const char *path)
{
    if (j->nout >= FILES_MAX || j->job.cancel) {
        return;
    }
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        return;
    }
    if (len < (1u << 20)) {
        ifile_t *f = index_text(path, data, (uint32_t)len, 0);
        if (f != NULL) {
            j->out[j->nout++] = f;
        }
    }
    kfree(data);
    sched_yield();
}

static void index_dir(ijob_t *j, const char *dir, int depth)
{
    vfs_node_t *d;
    if (depth > 10 || j->job.cancel || vfs_lookup(dir, NULL, &d) != VFS_OK) {
        return;
    }
    vfs_dirent_t e;
    for (uint64_t i = 0; vfs_readdir(d, i, &e) > 0 && j->nout < FILES_MAX; i++) {
        if (e.name[0] == '.') {
            continue;
        }
        char path[VFS_PATH_MAX];
        ksnprintf(path, sizeof(path), "%s%s%s", dir, strcmp(dir, "/") == 0 ? "" : "/", e.name);
        if (e.type == VFS_DIR) {
            index_dir(j, path, depth + 1);
        } else if (ends_with(e.name, ".c") || ends_with(e.name, ".h")) {
            index_path(j, path);
        }
    }
}

static void ijob_run(code_job_t *jj)
{
    ijob_t *j = (ijob_t *)jj;
    if (j->text != NULL) {
        ifile_t *f = index_text(j->path, j->text, j->len, j->version);
        if (f != NULL) {
            j->out[j->nout++] = f;
        }
        return;
    }
    index_dir(j, "/usr/include", 0);
    if (j->root[0] != '\0' && strcmp(j->root, "/usr/include") != 0) {
        index_dir(j, j->root, 0);
    }
}

static void ijob_free(code_job_t *jj)
{
    ijob_t *j = (ijob_t *)jj;
    for (int i = 0; i < j->nout; i++) {
        ifile_free(j->out[i]);
    }
    kfree(j->text);
}

static void     outline_invalidate(void);
static ijob_t  *ijob;
static char     indexed_root[VFS_PATH_MAX];
static uint64_t doc_due;

static void take(ijob_t *j)
{
    for (int i = 0; i < j->nout; i++) {
        ifile_t *f = j->out[i];
        int      k = 0;
        while (k < nindex && strcmp(index_files[k]->path, f->path) != 0) {
            k++;
        }
        if (k < nindex) {
            /* the file's text as on disk does not replace a document's being edited */
            doc_t *d = doc_find(f->path);
            if (j->text == NULL && d != NULL && index_files[k]->version != 0) {
                ifile_free(f);
                j->out[i] = NULL;
                continue;
            }
            ifile_free(index_files[k]);
            index_files[k] = f;
        } else if (nindex < FILES_MAX) {
            index_files[nindex++] = f;
        } else {
            ifile_free(f);
        }
        j->out[i] = NULL;
    }
    j->nout = 0;
    outline_invalidate(); /* made again from the new symbols */
    /* The completion list points into the files just replaced: made again. */
    extern void intel_index_swapped(void);
    intel_index_swapped();
}

void intel_doc_changed(doc_t *d)
{
    if (d != NULL && d->lang == LANG_C) {
        doc_due = code_now() + 450;
    }
}

static ifile_t *file_of_doc(doc_t *d);

/* Until the document is read again, its symbols move with its text: a
 * local stays in scope while the line it is used on is being typed. */
void intel_doc_edited(doc_t *d, uint32_t off, uint32_t ndel, uint32_t nins)
{
    if (d->lang != LANG_C) {
        return;
    }
    ifile_t *f = file_of_doc(d);
    if (f == NULL) {
        return;
    }
    for (int i = 0; i < f->n; i++) {
        sym_t *s   = &f->syms[i];
        s->off     = pos_map(s->off, off, ndel, nins, 0);
        s->scope_a = pos_map(s->scope_a, off, ndel, nins, 0);
        s->scope_b = pos_map(s->scope_b, off, ndel, nins, 1);
        s->line    = buf_line_of(&d->b, s->off);
    }
}

static void tick_refs(void);

void intel_tick(void)
{
    tick_refs();
    if (ijob != NULL) {
        if (!ijob->job.done) {
            return;
        }
        take(ijob);
        job_release(&ijob->job);
        ijob = NULL;
        code_redraw();
    }
    /* The folder changed: everything again, in the background. */
    if (strcmp(indexed_root, C->folder) != 0) {
        ksnprintf(indexed_root, sizeof(indexed_root), "%s", C->folder);
        for (int i = 0; i < nindex; i++) {
            ifile_free(index_files[i]);
        }
        nindex = 0;
        ijob_t *j = kzalloc(sizeof(ijob_t));
        if (j == NULL) {
            return;
        }
        ksnprintf(j->root, sizeof(j->root), "%s", C->folder);
        j->job.run  = ijob_run;
        j->job.free = ijob_free;
        if (job_start(&j->job, "code-index", SCHED_PRIO_BACKGROUND + 4)) {
            ijob = j;
        } else {
            kfree(j);
        }
        return;
    }
    /* A document typed in: read again from its text. */
    if (doc_due != 0 && code_now() >= doc_due) {
        for (int i = 0; i < ndocs; i++) {
            doc_t *d = docs[i];
            if (d->lang != LANG_C || d->indexed_version == d->b.version + 1 || d->large) {
                continue;
            }
            ijob_t *j = kzalloc(sizeof(ijob_t));
            if (j == NULL) {
                return;
            }
            ksnprintf(j->path, sizeof(j->path), "%s", d->path[0] != '\0' ? d->path : d->name);
            j->text    = doc_text(d, &j->len);
            j->version = d->b.version + 1;
            if (j->text == NULL) {
                kfree(j);
                return;
            }
            j->job.run  = ijob_run;
            j->job.free = ijob_free;
            if (job_start(&j->job, "code-index", SCHED_PRIO_SHELL - 1)) {
                ijob               = j;
                d->indexed_version = d->b.version + 1;
            } else {
                ijob_free(&j->job);
                kfree(j);
            }
            return;
        }
        doc_due = 0;
    }
}

static ifile_t *file_of(const char *path)
{
    for (int i = 0; i < nindex; i++) {
        if (strcmp(index_files[i]->path, path) == 0) {
            return index_files[i];
        }
    }
    return NULL;
}

static ifile_t *file_of_doc(doc_t *d)
{
    return file_of(d->path[0] != '\0' ? d->path : d->name);
}

/* -- kinds ----------------------------------------------------------------------------------------- */

uint32_t kind_icon(int kind)
{
    switch (kind) {
    case SK_FUNCTION:
    case SK_PROTO: return IC_METHOD;
    case SK_STRUCT:
    case SK_UNION: return IC_STRUCT;
    case SK_ENUM: return IC_ENUM;
    case SK_ENUMERATOR: return IC_ENUM_MEMBER;
    case SK_TYPEDEF: return IC_CLASS;
    case SK_MACRO: return IC_CONSTANT;
    case SK_GLOBAL:
    case SK_LOCAL:
    case SK_PARAM: return IC_VARIABLE;
    case SK_FIELD: return IC_FIELD;
    case SK_KEYWORD: return IC_KEYWORD;
    case SK_SNIPPET: return IC_SNIPPET;
    case SK_WORD: return IC_TEXT;
    case SK_FILE: return IC_SYMFILE;
    default: return IC_MISC;
    }
}

/* A kind's tag takes the colour its names have in the text. */
uint32_t kind_color(int kind)
{
    switch (kind) {
    case SK_FUNCTION:
    case SK_PROTO: return T->tok[TK_KEYWORD];
    case SK_STRUCT:
    case SK_UNION:
    case SK_TYPEDEF:
    case SK_ENUM: return T->tok[TK_TYPE];
    case SK_ENUMERATOR:
    case SK_MACRO: return T->tok[TK_CONSTANT];
    case SK_FIELD:
    case SK_GLOBAL:
    case SK_LOCAL:
    case SK_PARAM: return T->tok[TK_STORAGE];
    case SK_KEYWORD: return T->tok[TK_PREPROC];
    default: return T->fg2;
    }
}

static const char *kind_name(int kind)
{
    static const char *const names[SK_COUNT] = {
        "", "function", "function", "struct", "union", "enum", "enumerator", "typedef", "macro", "variable",
        "field", "local", "parameter", "keyword", "snippet", "word", "file",
    };
    return kind > 0 && kind < SK_COUNT ? names[kind] : "";
}

/* -- the outline ----------------------------------------------------------------------------------- */

static int outline_line_scan(doc_t *d, void (*emit)(const char *, const char *, int, int, int, void *), void *ctx)
{
    int count = 0;
    for (int line = 0; line < d->b.nlines && line < 50000 && count < 2000; line++) {
        int         n;
        const char *s = buf_line(&d->b, line, &n);
        int         k = 0;
        while (k < n && (s[k] == ' ' || s[k] == '\t')) {
            k++;
        }
        const int depth = d->lang == LANG_PYTHON ? k / 4 : 0;
        char      name[80];
        name[0]     = '\0';
        int   kind  = SK_FUNCTION;
        const char *w = s + k;
        const int   wn = n - k;
#define WORD_AFTER(skip)                                                                                     \
    do {                                                                                                     \
        int q = (skip), m = 0;                                                                               \
        while (q < wn && (w[q] == ' ' || w[q] == '\t')) q++;                                                \
        while (q < wn && m < 70 && (is_word((unsigned char)w[q]) || w[q] == '.' || w[q] == ':')) name[m++] = w[q++]; \
        name[m] = '\0';                                                                                      \
    } while (0)
        switch (d->lang) {
        case LANG_PYTHON:
            if (wn > 4 && memcmp(w, "def ", 4) == 0) {
                WORD_AFTER(4);
            } else if (wn > 10 && memcmp(w, "async def ", 10) == 0) {
                WORD_AFTER(10);
            } else if (wn > 6 && memcmp(w, "class ", 6) == 0) {
                WORD_AFTER(6);
                kind = SK_STRUCT;
            }
            break;
        case LANG_JS:
        case LANG_TS:
            if (wn > 9 && memcmp(w, "function ", 9) == 0) {
                WORD_AFTER(9);
            } else if (wn > 16 && memcmp(w, "export function ", 16) == 0) {
                WORD_AFTER(16);
            } else if (wn > 6 && memcmp(w, "class ", 6) == 0) {
                WORD_AFTER(6);
                kind = SK_STRUCT;
            } else if ((wn > 6 && memcmp(w, "const ", 6) == 0) && (memchr(w, '>', (size_t)wn) != NULL || strstr(w, "function") != NULL)) {
                WORD_AFTER(6);
            }
            break;
        case LANG_LUA:
            if (wn > 9 && memcmp(w, "function ", 9) == 0) {
                WORD_AFTER(9);
            } else if (wn > 15 && memcmp(w, "local function ", 15) == 0) {
                WORD_AFTER(15);
            }
            break;
        case LANG_MARKDOWN:
            if (wn > 1 && w[0] == '#') {
                int level = 0;
                while (level < wn && w[level] == '#') {
                    level++;
                }
                ksnprintf(name, sizeof(name), "%.*s", wn - level - 1 > 70 ? 70 : wn - level - 1, w + level + 1);
                kind = SK_STRUCT;
                emit(name, "", SK_STRUCT, line, level - 1, ctx);
                count++;
                name[0] = '\0';
            }
            break;
        case LANG_MAKE:
            if (k == 0 && wn > 1 && w[0] != '\t' && w[0] != '#') {
                const char *colon = memchr(w, ':', (size_t)wn);
                if (colon != NULL && (colon + 1 >= w + wn || colon[1] != '=') && memchr(w, '=', (size_t)(colon - w)) == NULL) {
                    ksnprintf(name, sizeof(name), "%.*s", (int)(colon - w) > 70 ? 70 : (int)(colon - w), w);
                }
            }
            break;
        case LANG_SHELL:
            if (wn > 9 && memcmp(w, "function ", 9) == 0) {
                WORD_AFTER(9);
            } else {
                int q = 0;
                while (q < wn && is_word((unsigned char)w[q])) {
                    q++;
                }
                if (q > 0 && q + 1 < wn && w[q] == '(' && w[q + 1] == ')') {
                    ksnprintf(name, sizeof(name), "%.*s", q, w);
                }
            }
            break;
        case LANG_ASM:
            if (k == 0 && wn > 1) {
                int q = 0;
                while (q < wn && (is_word((unsigned char)w[q]) || w[q] == '.')) {
                    q++;
                }
                if (q > 0 && q < wn && w[q] == ':') {
                    ksnprintf(name, sizeof(name), "%.*s", q, w);
                }
            }
            break;
        case LANG_CSS:
            if (k == 0 && wn > 1 && memchr(w, '{', (size_t)wn) != NULL && w[0] != '}') {
                const char *b = memchr(w, '{', (size_t)wn);
                int         m = (int)(b - w);
                while (m > 0 && w[m - 1] == ' ') {
                    m--;
                }
                ksnprintf(name, sizeof(name), "%.*s", m > 70 ? 70 : m, w);
                kind = SK_FIELD;
            }
            break;
        default: break;
        }
#undef WORD_AFTER
        if (name[0] != '\0') {
            emit(name, "", kind, line, depth, ctx);
            count++;
        }
    }
    return count;
}

/* The outline is asked for every frame - by the sidebar and the
 * breadcrumbs - so it is made once for a document's text and kept. */
typedef struct {
    char name[48];
    char detail[64];
    int  kind, line, depth;
} oitem_t;

static struct {
    doc_t         *doc;
    const ifile_t *file;
    uint32_t       version;
    oitem_t       *items;
    int            n, cap;
} oc;

static void oc_add(const char *name, const char *detail, int kind, int line, int depth, void *ctx)
{
    (void)ctx;
    if (oc.n == oc.cap) {
        const int nc = oc.cap ? oc.cap * 2 : 128;
        oitem_t  *it = kmalloc((size_t)nc * sizeof(oitem_t));
        if (it == NULL) {
            return;
        }
        memcpy(it, oc.items, (size_t)oc.n * sizeof(oitem_t));
        kfree(oc.items);
        oc.items = it;
        oc.cap   = nc;
    }
    oitem_t *o = &oc.items[oc.n++];
    ksnprintf(o->name, sizeof(o->name), "%s", name);
    ksnprintf(o->detail, sizeof(o->detail), "%s", detail != NULL ? detail : "");
    o->kind  = kind;
    o->line  = line;
    o->depth = depth;
}

static void outline_invalidate(void)
{
    oc.doc = NULL;
}

static void outline_build(doc_t *d)
{
    oc.n = 0;
    if (d->lang != LANG_C) {
        if (!d->large) {
            outline_line_scan(d, oc_add, NULL);
        }
        return;
    }
    ifile_t *f = file_of_doc(d);
    if (f == NULL) {
        return;
    }
    /* the top level, in the order of the file, each with its members */
    int *order = kmalloc((size_t)(f->n + 1) * sizeof(int));
    int *first = kmalloc((size_t)(f->n + 1) * sizeof(int)); /* a member list per owner */
    int *next  = kmalloc((size_t)(f->n + 1) * sizeof(int));
    if (order == NULL || first == NULL || next == NULL) {
        kfree(order), kfree(first), kfree(next);
        return;
    }
    int n = 0;
    for (int i = 0; i < f->n; i++) {
        first[i] = -1;
        next[i]  = -1;
    }
    for (int i = f->n - 1; i >= 0; i--) {
        const sym_t *s = &f->syms[i];
        if ((s->kind == SK_FIELD || s->kind == SK_ENUMERATOR) && s->parent >= 0 && s->parent < f->n) {
            next[i]            = first[s->parent];
            first[s->parent]   = i;
        }
    }
    for (int i = 0; i < f->n; i++) {
        const sym_t *s = &f->syms[i];
        if (s->kind == SK_LOCAL || s->kind == SK_PARAM || s->kind == SK_PROTO ||
            ((s->kind == SK_FIELD || s->kind == SK_ENUMERATOR) && s->parent >= 0)) {
            continue;
        }
        order[n++] = i;
    }
    /* nearly in order already: an insertion sort is quick */
    for (int i = 1; i < n; i++) {
        const int x = order[i];
        int       j = i - 1;
        while (j >= 0 && f->syms[order[j]].line > f->syms[x].line) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = x;
    }
    for (int k = 0; k < n; k++) {
        const int    i = order[k];
        const sym_t *s = &f->syms[i];
        char         detail[80] = "";
        if (s->kind == SK_FUNCTION) {
            /* the parameters, as VS Code's outline shows them */
            const char *dt = S_(f, s->detail);
            const char *op = strchr(dt, '(');
            ksnprintf(detail, sizeof(detail), "%s", op != NULL ? op : "");
        }
        oc_add(s->name, detail, s->kind, s->line, 0, NULL);
        for (int m = first[i]; m >= 0; m = next[m]) {
            oc_add(f->syms[m].name, S_(f, f->syms[m].type), f->syms[m].kind, f->syms[m].line, 1, NULL);
        }
    }
    kfree(order);
    kfree(first);
    kfree(next);
}

void intel_outline(doc_t *d, void (*emit)(const char *name, const char *detail, int kind, int line, int depth, void *ctx),
                   void *ctx)
{
    if (d == NULL || d->binary) {
        return;
    }
    const ifile_t *f = d->lang == LANG_C ? file_of_doc(d) : NULL;
    if (oc.doc != d || oc.file != f || oc.version != d->b.version) {
        outline_build(d);
        oc.doc     = d;
        oc.file    = f;
        oc.version = d->b.version;
    }
    for (int i = 0; i < oc.n; i++) {
        emit(oc.items[i].name, oc.items[i].detail, oc.items[i].kind, oc.items[i].line, oc.items[i].depth, ctx);
    }
}

/* -- looking names up --------------------------------------------------------------------------------- */

typedef struct {
    const ifile_t *f;
    const sym_t   *s;
} hit_sym_t;

/* The files a document sees: itself, the headers, the folder's. */
static int visible(doc_t *d, const ifile_t *f)
{
    (void)d;
    (void)f;
    return 1;
}

/* The best symbol of a name at a place: a local in scope, then this file's,
 * a definition before a declaration, then the rest. */
static hit_sym_t lookup(doc_t *d, const char *name, uint32_t at, int want_type)
{
    hit_sym_t best = { NULL, NULL };
    int       best_score = -1;
    ifile_t  *own = d != NULL ? file_of_doc(d) : NULL;
    for (int k = 0; k < nindex; k++) {
        const ifile_t *f = index_files[k];
        if (d != NULL && !visible(d, f)) {
            continue;
        }
        for (int i = 0; i < f->n; i++) {
            const sym_t *s = &f->syms[i];
            if (strcmp(s->name, name) != 0) {
                continue;
            }
            int score = 0;
            if (s->kind == SK_LOCAL || s->kind == SK_PARAM) {
                if (f != own || at < s->scope_a || at > s->scope_b) {
                    continue;
                }
                score = 1000 + (int)(s->scope_a / 64 % 100); /* the innermost: declared last */
            } else if (s->kind == SK_FIELD) {
                continue;
            } else {
                score = f == own ? 500 : 100;
                score += s->kind == SK_FUNCTION || s->kind == SK_STRUCT || s->kind == SK_TYPEDEF || s->kind == SK_GLOBAL ? 50 : 0;
                if (want_type && (s->kind == SK_STRUCT || s->kind == SK_UNION || s->kind == SK_TYPEDEF)) {
                    score += 300;
                }
            }
            if (score > best_score) {
                best_score = score;
                best.f     = f;
                best.s     = s;
            }
        }
    }
    return best;
}

/* A struct's members: the symbol that owns them, found from a type's text. */
static hit_sym_t struct_of_type(const char *type, int depth)
{
    hit_sym_t none = { NULL, NULL };
    if (depth > 6 || type == NULL) {
        return none;
    }
    /* the words of the type, qualifiers and stars off */
    char      word[48] = "";
    int       tagged   = 0;
    const char *p      = type;
    while (*p != '\0') {
        while (*p == ' ' || *p == '*' || *p == '[' || *p == ']' || *p == '(' || *p == ')') {
            p++;
        }
        const char *w = p;
        while (*p != '\0' && is_word((unsigned char)*p)) {
            p++;
        }
        const int n = (int)(p - w);
        if (n == 0) {
            if (*p != '\0') {
                p++;
            }
            continue;
        }
        if ((n == 6 && memcmp(w, "struct", 6) == 0) || (n == 5 && memcmp(w, "union", 5) == 0)) {
            tagged = 1;
            continue;
        }
        if ((n == 5 && memcmp(w, "const", 5) == 0) || (n == 8 && memcmp(w, "volatile", 8) == 0) ||
            (n == 6 && memcmp(w, "static", 6) == 0) || (n == 6 && memcmp(w, "extern", 6) == 0) ||
            (n == 8 && memcmp(w, "register", 8) == 0) || (n == 4 && memcmp(w, "enum", 4) == 0)) {
            continue;
        }
        ksnprintf(word, sizeof(word), "%.*s", n < 47 ? n : 47, w);
    }
    if (word[0] == '\0') {
        return none;
    }
    for (int k = 0; k < nindex; k++) {
        const ifile_t *f = index_files[k];
        for (int i = 0; i < f->n; i++) {
            const sym_t *s = &f->syms[i];
            if (strcmp(s->name, word) != 0) {
                continue;
            }
            if (tagged && (s->kind == SK_STRUCT || s->kind == SK_UNION)) {
                return (hit_sym_t){ f, s };
            }
            if (!tagged && s->kind == SK_TYPEDEF) {
                /* its own members (an anonymous struct), or the type it names */
                for (int m = 0; m < f->n; m++) {
                    if (f->syms[m].parent == i && f->syms[m].kind == SK_FIELD) {
                        return (hit_sym_t){ f, s };
                    }
                }
                return struct_of_type(S_(f, s->type), depth + 1);
            }
            if (!tagged && (s->kind == SK_STRUCT || s->kind == SK_UNION)) {
                return (hit_sym_t){ f, s };
            }
        }
    }
    return none;
}

static const char *field_type(hit_sym_t owner, const char *field)
{
    const int idx = (int)(owner.s - owner.f->syms);
    for (int i = 0; i < owner.f->n; i++) {
        const sym_t *s = &owner.f->syms[i];
        if (s->parent == idx && s->kind == SK_FIELD && strcmp(s->name, field) == 0) {
            return S_(owner.f, s->type);
        }
    }
    return NULL;
}

/* What is before a . or -> at off: its struct, worked out name by name. */
static hit_sym_t member_owner(view_t *v, uint32_t dot)
{
    hit_sym_t none = { NULL, NULL };
    buf_t    *b    = &v->doc->b;
    /* the chain back from the operator: names, . and ->, [..] and (..) */
    char      names[8][48];
    int       nn = 0;
    int64_t   p  = (int64_t)dot - 1;
    while (p >= 0 && nn < 8) {
        while (p >= 0 && (buf_at(b, (uint32_t)p) == ' ' || buf_at(b, (uint32_t)p) == '\t')) {
            p--;
        }
        char c = p >= 0 ? buf_at(b, (uint32_t)p) : 0;
        if (c == ']' || c == ')') {
            const char open = c == ']' ? '[' : '(';
            int        depth = 0;
            for (; p >= 0; p--) {
                const char q = buf_at(b, (uint32_t)p);
                if (q == c) {
                    depth++;
                } else if (q == open && --depth == 0) {
                    break;
                }
            }
            p--;
            continue;
        }
        const int64_t e = p + 1;
        while (p >= 0 && is_word((unsigned char)buf_at(b, (uint32_t)p))) {
            p--;
        }
        if (e - (p + 1) <= 0 || e - (p + 1) >= 48) {
            break;
        }
        buf_copy(b, (uint32_t)(p + 1), (uint32_t)(e - (p + 1)), names[nn]);
        names[nn][e - (p + 1)] = '\0';
        nn++;
        while (p >= 0 && (buf_at(b, (uint32_t)p) == ' ' || buf_at(b, (uint32_t)p) == '\t')) {
            p--;
        }
        if (p >= 0 && buf_at(b, (uint32_t)p) == '.') {
            p--;
            continue;
        }
        if (p >= 1 && buf_at(b, (uint32_t)p) == '>' && buf_at(b, (uint32_t)p - 1) == '-') {
            p -= 2;
            continue;
        }
        break;
    }
    if (nn == 0) {
        return none;
    }
    /* the first name's type, then each field's */
    hit_sym_t first = lookup(v->doc, names[nn - 1], dot, 0);
    if (first.s == NULL) {
        return none;
    }
    const char *type = first.s->kind == SK_FUNCTION || first.s->kind == SK_PROTO ? S_(first.f, first.s->type)
                                                                                  : S_(first.f, first.s->type);
    hit_sym_t owner = struct_of_type(type, 0);
    for (int i = nn - 2; i >= 0 && owner.s != NULL; i--) {
        owner = struct_of_type(field_type(owner, names[i]), 0);
    }
    return owner;
}

/* -- completion ---------------------------------------------------------------------------------------- */

typedef struct {
    char     label[48];
    uint8_t  kind;
    int      score;
    uint8_t  hl[48];
    int      nhl;
    const ifile_t *f; /* for its detail and doc; NULL for keywords and words */
    const sym_t   *s;
    const char    *snippet;
} cand_t;

#define CANDS_MAX 400

static struct {
    int      open, manual;
    view_t  *view;
    uint32_t start;   /* where the word being completed starts */
    cand_t  *c;
    int      n, sel, top;
    int      members;
    rect_t   r;
} pop;

static char recent_accept[16][48];
static int  nrecent_accept;

static const char *const c_keywords[] = {
    "auto", "break", "case", "char", "const", "continue", "default", "do", "double", "else", "enum", "extern", "float",
    "for", "goto", "if", "inline", "int", "long", "register", "restrict", "return", "short", "signed", "sizeof",
    "static", "struct", "switch", "typedef", "union", "unsigned", "void", "volatile", "while", "_Bool", NULL,
};

typedef struct {
    int         lang;
    const char *prefix, *label, *body;
} snippet_t;

static const snippet_t snippets[] = {
    { LANG_C, "for", "for loop", "for (int ${1:i} = 0; ${1:i} < ${2:n}; ${1:i}++) {\n\t$0\n}" },
    { LANG_C, "while", "while loop", "while (${1:condition}) {\n\t$0\n}" },
    { LANG_C, "do", "do while loop", "do {\n\t$0\n} while (${1:condition});" },
    { LANG_C, "if", "if statement", "if (${1:condition}) {\n\t$0\n}" },
    { LANG_C, "ifelse", "if else", "if (${1:condition}) {\n\t$2\n} else {\n\t$0\n}" },
    { LANG_C, "else", "else", "else {\n\t$0\n}" },
    { LANG_C, "switch", "switch statement", "switch (${1:expression}) {\ncase ${2:0}:\n\t$0\n\tbreak;\ndefault:\n\tbreak;\n}" },
    { LANG_C, "main", "main function", "int main(int argc, char **argv)\n{\n\t$0\n\treturn 0;\n}" },
    { LANG_C, "include", "#include <...>", "#include <${1:stdio.h}>$0" },
    { LANG_C, "incl", "#include \"...\"", "#include \"${1:header.h}\"$0" },
    { LANG_C, "struct", "struct", "struct ${1:name} {\n\t$0\n};" },
    { LANG_C, "typedef", "typedef struct", "typedef struct {\n\t$0\n} ${1:name_t};" },
    { LANG_C, "enum", "enum", "enum ${1:name} {\n\t$0\n};" },
    { LANG_C, "fn", "function", "${1:void} ${2:name}(${3:void})\n{\n\t$0\n}" },
    { LANG_C, "printf", "printf(...)", "printf(\"${1:%d}\\n\", ${2:value});$0" },
    { LANG_PYTHON, "def", "function", "def ${1:name}(${2:args}):\n\t${0:pass}" },
    { LANG_PYTHON, "class", "class", "class ${1:Name}:\n\tdef __init__(self${2:, args}):\n\t\t${0:pass}" },
    { LANG_PYTHON, "for", "for loop", "for ${1:item} in ${2:items}:\n\t${0:pass}" },
    { LANG_PYTHON, "if", "if statement", "if ${1:condition}:\n\t${0:pass}" },
    { LANG_PYTHON, "while", "while loop", "while ${1:condition}:\n\t${0:pass}" },
    { LANG_PYTHON, "main", "if __name__ == \"__main__\"", "if __name__ == \"__main__\":\n\t${0:main()}" },
    { LANG_JS, "function", "function", "function ${1:name}(${2:args}) {\n\t$0\n}" },
    { LANG_JS, "for", "for loop", "for (let ${1:i} = 0; ${1:i} < ${2:n}; ${1:i}++) {\n\t$0\n}" },
    { LANG_JS, "if", "if statement", "if (${1:condition}) {\n\t$0\n}" },
    { LANG_JS, "log", "console.log", "console.log(${1:value});$0" },
    { LANG_JS, "arrow", "arrow function", "const ${1:name} = (${2:args}) => {\n\t$0\n};" },
    { LANG_LUA, "function", "function", "function ${1:name}(${2:args})\n\t$0\nend" },
    { LANG_LUA, "for", "for loop", "for ${1:i} = 1, ${2:n} do\n\t$0\nend" },
    { LANG_LUA, "if", "if statement", "if ${1:condition} then\n\t$0\nend" },
    { LANG_LUA, "while", "while loop", "while ${1:condition} do\n\t$0\nend" },
    { LANG_SHELL, "if", "if statement", "if ${1:condition}; then\n\t$0\nfi" },
    { LANG_SHELL, "for", "for loop", "for ${1:x} in ${2:list}; do\n\t$0\ndone" },
};
#define NSNIPPETS ((int)(sizeof(snippets) / sizeof(snippets[0])))

void intel_close(void)
{
    pop.open = 0;
}

int intel_open(void)
{
    return pop.open;
}

static int add_cand(const char *label, int kind, int score, const uint8_t *hl, int nhl, const ifile_t *f, const sym_t *s,
                    const char *snippet)
{
    /* the same name once: the best of it */
    for (int i = 0; i < pop.n; i++) {
        if (strcmp(pop.c[i].label, label) == 0 && pop.c[i].kind != SK_SNIPPET && kind != SK_SNIPPET) {
            if (score > pop.c[i].score) {
                pop.c[i].score = score;
                pop.c[i].kind  = (uint8_t)kind;
                pop.c[i].f     = f;
                pop.c[i].s     = s;
            }
            return 1;
        }
    }
    if (pop.n >= CANDS_MAX) {
        return 0;
    }
    cand_t *c = &pop.c[pop.n++];
    ksnprintf(c->label, sizeof(c->label), "%s", label);
    c->kind    = (uint8_t)kind;
    c->score   = score;
    c->nhl     = nhl < 48 ? nhl : 48;
    memcpy(c->hl, hl, (size_t)c->nhl);
    c->f       = f;
    c->s       = s;
    c->snippet = snippet;
    return 1;
}

static int recent_bonus(const char *name)
{
    for (int i = 0; i < nrecent_accept; i++) {
        if (strcmp(recent_accept[i], name) == 0) {
            return 300 - i * 15;
        }
    }
    return 0;
}

static void gather(view_t *v, const char *prefix, uint32_t at)
{
    pop.n      = 0;
    doc_t   *d = v->doc;
    uint8_t  hl[64];
    int      nhl;
    if (pop.members) {
        hit_sym_t owner = member_owner(v, pop.start > 0 && buf_at(&d->b, pop.start - 1) == '.' ? pop.start - 1 : pop.start - 2);
        if (owner.s != NULL) {
            const int idx = (int)(owner.s - owner.f->syms);
            for (int i = 0; i < owner.f->n; i++) {
                const sym_t *s = &owner.f->syms[i];
                if (s->parent == idx && s->kind == SK_FIELD) {
                    const int sc = fuzzy_score(prefix, s->name, hl, &nhl);
                    if (sc > 0) {
                        add_cand(s->name, SK_FIELD, sc + 1000 - i, hl, nhl, owner.f, s, NULL);
                    }
                }
            }
        }
        return;
    }
    if (d->lang == LANG_C) {
        ifile_t *own = file_of_doc(d);
        for (int k = 0; k < nindex; k++) {
            const ifile_t *f = index_files[k];
            for (int i = 0; i < f->n; i++) {
                const sym_t *s = &f->syms[i];
                if (s->kind == SK_FIELD) {
                    continue;
                }
                if ((s->kind == SK_LOCAL || s->kind == SK_PARAM) && (f != own || at < s->scope_a || at > s->scope_b)) {
                    continue;
                }
                const int sc = fuzzy_score(prefix, s->name, hl, &nhl);
                if (sc <= 0) {
                    continue;
                }
                int bonus = s->kind == SK_LOCAL || s->kind == SK_PARAM ? 400 : f == own ? 200 : f->header ? 50 : 100;
                if (strncmp(s->name, prefix, strlen(prefix)) == 0) {
                    bonus += 200; /* the case typed */
                }
                add_cand(s->name, s->kind, sc + bonus + recent_bonus(s->name), hl, nhl, f, s, NULL);
            }
        }
        for (int i = 0; c_keywords[i] != NULL; i++) {
            const int sc = fuzzy_score(prefix, c_keywords[i], hl, &nhl);
            if (sc > 0) {
                add_cand(c_keywords[i], SK_KEYWORD, sc + recent_bonus(c_keywords[i]), hl, nhl, NULL, NULL, NULL);
            }
        }
    } else {
        /* words of the document, and the language's keywords */
        const lang_t *L = &langs[d->lang];
        for (int i = 0; L->keywords[i] != NULL; i++) {
            const int sc = fuzzy_score(prefix, L->keywords[i], hl, &nhl);
            if (sc > 0) {
                add_cand(L->keywords[i], SK_KEYWORD, sc + recent_bonus(L->keywords[i]), hl, nhl, NULL, NULL, NULL);
            }
        }
        const uint32_t len   = d->b.len < (512u << 10) ? d->b.len : (512u << 10);
        char           word[48];
        for (uint32_t i = 0; i < len && pop.n < CANDS_MAX;) {
            if (!is_word((unsigned char)buf_at(&d->b, i)) || (i > 0 && is_word((unsigned char)buf_at(&d->b, i - 1)))) {
                i++;
                continue;
            }
            uint32_t e = i;
            while (e < len && is_word((unsigned char)buf_at(&d->b, e))) {
                e++;
            }
            if (e - i >= 3 && e - i < 48 && !(i <= at && at <= e) && !(buf_at(&d->b, i) >= '0' && buf_at(&d->b, i) <= '9')) {
                buf_copy(&d->b, i, e - i, word);
                word[e - i] = '\0';
                const int sc = fuzzy_score(prefix, word, hl, &nhl);
                if (sc > 0) {
                    add_cand(word, SK_WORD, sc + recent_bonus(word), hl, nhl, NULL, NULL, NULL);
                }
            }
            i = e;
        }
    }
    const int lang = d->lang == LANG_TS ? LANG_JS : d->lang;
    for (int i = 0; i < NSNIPPETS; i++) {
        if (snippets[i].lang != lang) {
            continue;
        }
        const int sc = fuzzy_score(prefix, snippets[i].prefix, hl, &nhl);
        if (sc > 0 && strlen(prefix) >= 1) {
            add_cand(snippets[i].prefix, SK_SNIPPET, sc - 5, hl, nhl, NULL, NULL, snippets[i].body);
            ksnprintf(pop.c[pop.n - 1].label, sizeof(pop.c[0].label), "%s", snippets[i].prefix);
        }
    }
}

static void sort_cands(void)
{
    for (int i = 1; i < pop.n; i++) {
        cand_t x = pop.c[i];
        int    j = i - 1;
        while (j >= 0 && (pop.c[j].score < x.score || (pop.c[j].score == x.score && strcmp(pop.c[j].label, x.label) > 0))) {
            pop.c[j + 1] = pop.c[j];
            j--;
        }
        pop.c[j + 1] = x;
    }
}

/* What is being completed: the word before the cursor, and after . or ->. */
static void refresh(view_t *v)
{
    buf_t         *b = &v->doc->b;
    const uint32_t h = v->sel[v->primary].h;
    uint32_t       s = h;
    while (s > 0 && is_word((unsigned char)buf_at(b, s - 1))) {
        s--;
    }
    char prefix[48];
    const uint32_t n = h - s < 47 ? h - s : 47;
    buf_copy(b, s, n, prefix);
    prefix[n]   = '\0';
    pop.start   = s;
    pop.members = (s > 0 && buf_at(b, s - 1) == '.') || (s > 1 && buf_at(b, s - 1) == '>' && buf_at(b, s - 2) == '-');
    if (pop.c == NULL) {
        pop.c = kmalloc(CANDS_MAX * sizeof(cand_t));
        if (pop.c == NULL) {
            pop.open = 0;
            return;
        }
    }
    gather(v, prefix, h);
    sort_cands();
    pop.sel = 0;
    pop.top = 0;
    if (pop.n == 0 || (n == 0 && !pop.members && !pop.manual)) {
        pop.open = 0;
        return;
    }
    /* the word typed in full, and nothing more to offer: no list */
    if (pop.n == 1 && strcmp(pop.c[0].label, prefix) == 0 && !pop.manual) {
        pop.open = 0;
    }
}

/* -- signature help ------------------------------------------------------------------------------------ */

static struct {
    int      open;
    view_t  *view;
    int      line;  /* the zone is after it */
    char     path[VFS_PATH_MAX];
    int      target_line;
    doc_t   *doc;   /* the target's, read for the peek */
    char     title[160];
} peek;


static struct {
    int      open;
    view_t  *view;
    char     name[48];
    uint32_t paren; /* where its ( is */
    int      active;
    char     sig[300];
    char     doc[600];
    int      pa, pb; /* the active parameter, in sig */
} sig;

/* The call the cursor is in: the name before its open (, and which argument. */
static int call_at(view_t *v, uint32_t h, uint32_t *paren, int *arg, char *name)
{
    buf_t  *b     = &v->doc->b;
    int     depth = 0, commas = 0;
    int64_t p     = (int64_t)h - 1;
    for (; p >= 0 && h - p < 3000; p--) {
        const char c = buf_at(b, (uint32_t)p);
        if (c == ')' || c == ']' || c == '}') {
            depth++;
        } else if (c == '(' || c == '[' || c == '{') {
            if (depth == 0) {
                if (c != '(') {
                    return 0;
                }
                break;
            }
            depth--;
        } else if (c == ',' && depth == 0) {
            commas++;
        } else if (c == ';' && depth == 0) {
            return 0;
        }
    }
    if (p < 0) {
        return 0;
    }
    *paren      = (uint32_t)p;
    int64_t e   = p;
    while (e > 0 && (buf_at(b, (uint32_t)e - 1) == ' ')) {
        e--;
    }
    int64_t s = e;
    while (s > 0 && is_word((unsigned char)buf_at(b, (uint32_t)s - 1))) {
        s--;
    }
    if (e - s <= 0 || e - s >= 48) {
        return 0;
    }
    buf_copy(b, (uint32_t)s, (uint32_t)(e - s), name);
    name[e - s] = '\0';
    *arg        = commas;
    return 1;
}

static void sig_update(view_t *v)
{
    const uint32_t h = v->sel[v->primary].h;
    uint32_t       paren;
    int            arg;
    char           name[48];
    if (!call_at(v, h, &paren, &arg, name)) {
        sig.open = 0;
        return;
    }
    if (sig.open && sig.paren == paren && strcmp(sig.name, name) == 0) {
        sig.active = arg;
    } else {
        hit_sym_t hs = lookup(v->doc, name, h, 0);
        if (hs.s == NULL || (hs.s->kind != SK_FUNCTION && hs.s->kind != SK_PROTO && hs.s->kind != SK_MACRO)) {
            sig.open = 0;
            return;
        }
        ksnprintf(sig.name, sizeof(sig.name), "%s", name);
        ksnprintf(sig.sig, sizeof(sig.sig), "%s", S_(hs.f, hs.s->detail));
        if (hs.s->kind == SK_MACRO && starts_with(sig.sig, "#define ")) {
            memmove(sig.sig, sig.sig + 8, strlen(sig.sig + 8) + 1);
            char *close = strchr(sig.sig, ')');
            if (close != NULL) {
                close[1] = '\0';
            }
        }
        ksnprintf(sig.doc, sizeof(sig.doc), "%s", S_(hs.f, hs.s->doc));
        sig.paren  = paren;
        sig.active = arg;
        sig.view   = v;
        sig.open   = 1;
    }
    /* the active parameter's span in the signature */
    sig.pa = sig.pb = -1;
    const char *op  = strchr(sig.sig, '(');
    if (op == NULL) {
        return;
    }
    int k = 0, depth = 0, start = (int)(op - sig.sig) + 1;
    for (int i = start; sig.sig[i] != '\0'; i++) {
        const char c = sig.sig[i];
        if (c == '(') {
            depth++;
        } else if (c == ')' && depth > 0) {
            depth--;
        } else if ((c == ',' && depth == 0) || (c == ')' && depth == 0)) {
            if (k == sig.active || (c == ')' && k < sig.active && strstr(sig.sig, "...") != NULL)) {
                sig.pa = start;
                sig.pb = i;
                while (sig.sig[sig.pa] == ' ') {
                    sig.pa++;
                }
                if (k == sig.active) {
                    break;
                }
            }
            k++;
            start = i + 1;
            if (c == ')') {
                break;
            }
        }
    }
}

/* -- hover ----------------------------------------------------------------------------------------------- */

static struct {
    int       open;
    view_t   *view;
    int       x, y;   /* the word's place */
    char      code[300];
    char      doc[700];
    char      where[120];
    const diag_t *diag;
    char      diag_msg[200];
    int       diag_sev;
    uint32_t  diag_at;
    int       lang;
} hov;

void intel_hover_clear(void)
{
    if (hov.open) {
        hov.open = 0;
        code_redraw();
    }
}

void intel_hover(view_t *v, uint32_t off, int x, int y)
{
    (void)x, (void)y;
    memset(&hov, 0, sizeof(hov));
    hov.view = v;
    hov.lang = v->doc->lang;
    uint32_t a, b;
    view_word_at(v, off, &a, &b);
    int wx, wy;
    view_cursor_xy(v, a != b ? a : off, &wx, &wy);
    hov.x = wx;
    hov.y = wy;
    const diag_t *dg = diag_at(v->doc, off);
    if (dg != NULL) {
        ksnprintf(hov.diag_msg, sizeof(hov.diag_msg), "%s", dg->msg);
        hov.diag_sev = dg->sev;
        hov.diag_at  = dg->a;
        hov.open     = 1;
    }
    if (a != b && b - a < 48 && v->doc->lang == LANG_C) {
        char name[48];
        buf_copy(&v->doc->b, a, b - a, name);
        name[b - a] = '\0';
        hit_sym_t hs = lookup(v->doc, name, a, 0);
        /* a member: through its owner */
        if (hs.s == NULL || (a > 0 && (buf_at(&v->doc->b, a - 1) == '.' || buf_at(&v->doc->b, a - 1) == '>'))) {
            if (a > 0 && (buf_at(&v->doc->b, a - 1) == '.' || (a > 1 && buf_at(&v->doc->b, a - 1) == '>' && buf_at(&v->doc->b, a - 2) == '-'))) {
                hit_sym_t owner = member_owner(v, buf_at(&v->doc->b, a - 1) == '.' ? a - 1 : a - 2);
                if (owner.s != NULL) {
                    const int idx = (int)(owner.s - owner.f->syms);
                    for (int i = 0; i < owner.f->n; i++) {
                        if (owner.f->syms[i].parent == idx && strcmp(owner.f->syms[i].name, name) == 0) {
                            hs.f = owner.f;
                            hs.s = &owner.f->syms[i];
                        }
                    }
                }
            }
        }
        if (hs.s != NULL) {
            const sym_t *s = hs.s;
            if (s->kind == SK_LOCAL || s->kind == SK_PARAM || s->kind == SK_FIELD || s->kind == SK_GLOBAL) {
                const char *ty = S_(hs.f, s->type);
                ksnprintf(hov.code, sizeof(hov.code), "%s%s%s%s", s->kind == SK_PARAM ? "(parameter) " : s->kind == SK_LOCAL ? "(local) " : s->kind == SK_FIELD ? "(field) " : "",
                          ty, ty[0] != '\0' && ty[strlen(ty) - 1] != '*' ? " " : "", s->name);
            } else {
                ksnprintf(hov.code, sizeof(hov.code), "%s", S_(hs.f, s->detail)[0] != '\0' ? S_(hs.f, s->detail) : s->name);
            }
            ksnprintf(hov.doc, sizeof(hov.doc), "%s", S_(hs.f, s->doc));
            char rel[VFS_PATH_MAX];
            code_display_path(hs.f->path, rel, sizeof(rel));
            ksnprintf(hov.where, sizeof(hov.where), "%s %s:%d", kind_name(s->kind), rel, s->line + 1);
            hov.open = 1;
        }
    }
    if (hov.open) {
        code_redraw();
    }
}

void intel_show_problem(view_t *v, const diag_t *g)
{
    memset(&hov, 0, sizeof(hov));
    hov.view = v;
    ksnprintf(hov.diag_msg, sizeof(hov.diag_msg), "%s", g->msg);
    hov.diag_sev = g->sev;
    hov.diag_at  = g->a;
    view_cursor_xy(v, g->a, &hov.x, &hov.y);
    hov.open = 1;
    code_redraw();
}

/* -- snippets ------------------------------------------------------------------------------------------- */

#define STOPS_MAX 24

static struct {
    int      active;
    doc_t   *doc;
    view_t  *view;
    uint32_t a[STOPS_MAX], b[STOPS_MAX];
    int      num[STOPS_MAX];
    int      n, cur; /* cur: the stop number being filled */
    int      maxnum;
} snip;

void snippet_edited(doc_t *d, uint32_t off, uint32_t ndel, uint32_t nins)
{
    if (!snip.active || snip.doc != d) {
        return;
    }
    for (int i = 0; i < snip.n; i++) {
        /* a stop being typed in grows: its end sticks after what is typed */
        snip.a[i] = pos_map(snip.a[i], off, ndel, nins, 0);
        snip.b[i] = pos_map(snip.b[i], off, ndel, nins, 1);
    }
}

static void snippet_select(int num)
{
    sel_t sels[STOPS_MAX];
    int   k = 0;
    for (int i = 0; i < snip.n; i++) {
        if (snip.num[i] == num) {
            sels[k++] = (sel_t){ snip.a[i], snip.b[i], -1 };
        }
    }
    if (k > 0) {
        view_set_sel(snip.view, sels, k);
    }
    snip.cur = num;
    if (num == 0) {
        snip.active = 0;
    }
}

static void snippet_insert(view_t *v, const char *body, uint32_t from, uint32_t to)
{
    /* the body with its tab stops taken out, \n and \t made the file's */
    char        out[1024];
    int         o = 0;
    const int   line = buf_line_of(&v->doc->b, from);
    int         ln;
    const char *ls  = buf_line(&v->doc->b, line, &ln);
    int         ind = 0;
    while (ind < ln && (ls[ind] == ' ' || ls[ind] == '\t')) {
        ind++;
    }
    char indent[64];
    memcpy(indent, ls, (size_t)(ind < 63 ? ind : 63));
    const int iu = v->doc->spaces ? v->doc->tab_size : 1;
    snip.n       = 0;
    snip.maxnum  = 0;
    for (const char *p = body; *p != '\0' && o < 1000;) {
        if (*p == '\n') {
            out[o++] = '\n';
            memcpy(out + o, indent, (size_t)ind);
            o += ind;
            p++;
            continue;
        }
        if (*p == '\t') {
            for (int k = 0; k < iu; k++) {
                out[o++] = v->doc->spaces ? ' ' : '\t';
            }
            p++;
            continue;
        }
        if (*p == '\\' && p[1] != '\0') {
            out[o++] = p[1];
            p += 2;
            continue;
        }
        if (*p == '$' && (p[1] == '{' || (p[1] >= '0' && p[1] <= '9'))) {
            int num = 0;
            const char *q = p + 1 + (p[1] == '{');
            while (*q >= '0' && *q <= '9') {
                num = num * 10 + (*q++ - '0');
            }
            const int start = o;
            if (p[1] == '{') {
                if (*q == ':') {
                    q++;
                    while (*q != '\0' && *q != '}') {
                        out[o++] = *q++;
                    }
                }
                if (*q == '}') {
                    q++;
                }
            }
            if (snip.n < STOPS_MAX) {
                snip.a[snip.n]   = from + (uint32_t)start;
                snip.b[snip.n]   = from + (uint32_t)o;
                snip.num[snip.n] = num;
                snip.n++;
            }
            snip.maxnum = num > snip.maxnum ? num : snip.maxnum;
            p = q;
            continue;
        }
        out[o++] = *p++;
    }
    doc_begin(v->doc, EK_OTHER, v);
    doc_replace(v->doc, from, to - from, out, (uint32_t)o);
    doc_end(v->doc, v);
    /* the stops were placed as if the text were there already: it is now */
    snip.active = 1;
    snip.doc    = v->doc;
    snip.view   = v;
    int has_zero = 0;
    for (int i = 0; i < snip.n; i++) {
        has_zero |= snip.num[i] == 0;
    }
    if (!has_zero && snip.n < STOPS_MAX) {
        snip.a[snip.n] = snip.b[snip.n] = from + (uint32_t)o;
        snip.num[snip.n++] = 0;
    }
    snippet_select(snip.maxnum > 0 ? 1 : 0);
}

int snippet_key(view_t *v, const gui_event_t *e)
{
    if (!snip.active || snip.view != v || pop.open) {
        return 0;
    }
    if (e->key == 0x1B) {
        snip.active = 0;
        return 0; /* the editor still sees Escape */
    }
    if (e->key == '\t' && !(e->mods & (MOD_CTRL | MOD_ALT))) {
        int next = 0;
        for (int i = 0; i < snip.n; i++) {
            if (snip.num[i] > snip.cur && (next == 0 || snip.num[i] < next)) {
                next = snip.num[i];
            }
        }
        snippet_select(next);
        return 1;
    }
    if (e->key == KEY_SHIFT_TAB) {
        int prev = -1;
        for (int i = 0; i < snip.n; i++) {
            if (snip.num[i] > 0 && snip.num[i] < snip.cur && snip.num[i] > prev) {
                prev = snip.num[i];
            }
        }
        if (prev > 0) {
            snippet_select(prev);
        }
        return 1;
    }
    return 0;
}

/* -- accepting and keys ----------------------------------------------------------------------------------- */

static void accept(view_t *v, int i)
{
    if (i < 0 || i >= pop.n) {
        return;
    }
    const cand_t   *c = &pop.c[i];
    const uint32_t  h = v->sel[v->primary].h;
    uint32_t        e = h;
    /* the rest of the word after the cursor goes too */
    while (e < v->doc->b.len && is_word((unsigned char)buf_at(&v->doc->b, e))) {
        e++;
    }
    /* remembered, to come first next time */
    int k = 0;
    while (k < nrecent_accept && strcmp(recent_accept[k], c->label) != 0) {
        k++;
    }
    if (k == nrecent_accept) {
        k = nrecent_accept < 16 ? nrecent_accept++ : 15;
    }
    memmove(&recent_accept[1], &recent_accept[0], (size_t)k * sizeof(recent_accept[0]));
    ksnprintf(recent_accept[0], sizeof(recent_accept[0]), "%s", c->label);
    pop.open = 0;
    if (c->snippet != NULL) {
        snippet_insert(v, c->snippet, pop.start, e);
        return;
    }
    char text[64];
    int  n = ksnprintf(text, sizeof(text), "%s", c->label);
    int callable = c->kind == SK_FUNCTION || c->kind == SK_PROTO;
    if (c->kind == SK_MACRO && c->s != NULL) {
        /* #define NAME( - a macro that takes arguments */
        char head[64];
        ksnprintf(head, sizeof(head), "#define %s(", c->label);
        callable = starts_with(S_(c->f, c->s->detail), head);
    }
    const int paren_next = e < v->doc->b.len && buf_at(&v->doc->b, e) == '(';
    int       cursor     = n;
    if (callable && !paren_next) {
        text[n++] = '(';
        text[n++] = ')';
        cursor    = n - 1;
        /* a function of no arguments: past its () */
        if (c->s != NULL && (strstr(S_(c->f, c->s->detail), "(void)") != NULL || strstr(S_(c->f, c->s->detail), "()") != NULL)) {
            cursor = n;
        }
    }
    doc_begin(v->doc, EK_OTHER, v);
    doc_replace(v->doc, pop.start, e - pop.start, text, (uint32_t)n);
    doc_end(v->doc, v);
    view_select(v, pop.start + (uint32_t)cursor, pop.start + (uint32_t)cursor);
    if (callable && cursor == n - 1) {
        sig_update(v);
    }
}

static void peek_close_(void);
#define peek_close peek_close_

int intel_key(view_t *v, const gui_event_t *e)
{
    if (peek.open && e->key == 0x1B) {
        peek_close();
        return 1;
    }
    if (sig.open && e->key == 0x1B) {
        sig.open = 0;
        if (!pop.open) {
            return 1;
        }
    }
    if (hov.open && e->key == 0x1B) {
        hov.open = 0;
        return 1;
    }
    if (!pop.open || pop.view != v) {
        return 0;
    }
    const int vis = 12;
    switch (e->key) {
    case 0x1B: pop.open = 0; return 1;
    case KEY_DOWN: pop.sel = (pop.sel + 1) % pop.n; break;
    case KEY_UP: pop.sel = (pop.sel + pop.n - 1) % pop.n; break;
    case KEY_PGDN: pop.sel = pop.sel + vis < pop.n ? pop.sel + vis : pop.n - 1; break;
    case KEY_PGUP: pop.sel = pop.sel > vis ? pop.sel - vis : 0; break;
    case '\n':
        if (e->mods & (MOD_CTRL | MOD_SHIFT)) {
            return 0;
        }
        accept(v, pop.sel);
        return 1;
    case '\t':
        if (e->mods & MOD_CTRL) {
            return 0;
        }
        accept(v, pop.sel);
        return 1;
    default: return 0;
    }
    if (pop.sel < pop.top) {
        pop.top = pop.sel;
    } else if (pop.sel >= pop.top + vis) {
        pop.top = pop.sel - vis + 1;
    }
    return 1;
}

/* After a key: the list again, opened or closed; signatures after ( and ,. */
int intel_typed(view_t *v, const char *s)
{
    hov.open = 0;
    const char c = s[0];
    if (v->doc->binary || v->doc->large) {
        return 0;
    }
    if (pop.open && pop.view == v) {
        if (c != '\0' && !is_word((unsigned char)c) && c != '\b') {
            pop.open = 0;
        } else {
            refresh(v);
        }
    } else if (c != '\0' && v->nsel == 1) {
        const uint32_t h = v->sel[0].h;
        const int member = c == '.' || (c == '>' && h > 1 && buf_at(&v->doc->b, h - 2) == '-');
        if ((is_word((unsigned char)c) && !(c >= '0' && c <= '9')) || (member && v->doc->lang == LANG_C)) {
            /* not in a comment or a string */
            const int line = buf_line_of(&v->doc->b, h);
            int       n;
            const char *ls = buf_line(&v->doc->b, line, &n);
            uint32_t    st = doc_lstate(v->doc, line).lex;
            static tok_t toks[TOKS_MAX];
            const int   nt  = lang_tokenize(v->doc->lang, ls, n > 4000 ? 4000 : n, &st, toks, TOKS_MAX);
            const int   col = (int)(h - buf_line_start(&v->doc->b, line)) - 1;
            int         quiet = 0;
            for (int k = 0; k < nt; k++) {
                if (col >= toks[k].x && col < toks[k].x + toks[k].n) {
                    quiet = toks[k].k == TK_COMMENT || toks[k].k == TK_STRING || toks[k].k == TK_PREPROC;
                }
            }
            if (!quiet) {
                pop.view   = v;
                pop.manual = 0;
                pop.open   = 1;
                refresh(v);
            }
        }
    }
    if (v->doc->lang == LANG_C) {
        if (c == '(' || c == ',' || sig.open) {
            sig_update(v);
        }
        if (c == ')' && sig.open) {
            sig_update(v);
        }
    }
    return 1;
}

void intel_index_swapped(void)
{
    if (pop.open && pop.view != NULL) {
        const int sel = pop.sel, top = pop.top;
        refresh(pop.view);
        pop.sel = sel < pop.n ? sel : 0;
        pop.top = top <= pop.sel ? top : pop.sel;
    } else {
        pop.n = 0;
    }
}

void intel_trigger(view_t *v, int manual)
{
    if (manual == 2) {
        sig.open = 0;
        sig_update(v);
        if (!sig.open) {
            code_toast(SEV_INFO, "No signature here");
        }
        return;
    }
    pop.view   = v;
    pop.manual = 1;
    pop.open   = 1;
    refresh(v);
    if (!pop.open) {
        code_toast(SEV_INFO, "No suggestions");
    }
}

/* -- definitions, references, renaming ------------------------------------------------------------------ */


static void peek_close_(void)
{
    if (peek.open && peek.view != NULL) {
        view_clear_zones(peek.view, ZONE_PEEK);
    }
    if (peek.doc != NULL && doc_find(peek.doc->path) == peek.doc && peek.doc->refs == 0) {
        peek.doc->refs = 1;
        doc_release(peek.doc);
    }
    peek.doc  = NULL;
    peek.open = 0;
}

int intel_definition(view_t *v, uint32_t off, int want_peek)
{
    if (v == NULL || v->kind != VIEW_TEXT) {
        return 0;
    }
    doc_t *d = v->doc;
    /* #include "x.h": the header */
    const int   line = buf_line_of(&d->b, off);
    int         n;
    const char *ls = buf_line(&d->b, line, &n);
    if (n > 9 && strncmp(ls, "#include", 8) == 0) {
        const char *q = memchr(ls, '"', (size_t)n);
        const char *a = memchr(ls, '<', (size_t)n);
        char        name[VFS_PATH_MAX], path[VFS_PATH_MAX];
        if (q != NULL) {
            const char *qe = memchr(q + 1, '"', (size_t)(n - (q + 1 - ls)));
            ksnprintf(name, sizeof(name), "%.*s", qe != NULL ? (int)(qe - q - 1) : 0, q + 1);
            char dir[VFS_PATH_MAX];
            path_dir(d->path, dir, sizeof(dir));
            ksnprintf(path, sizeof(path), "%s/%s", dir, name);
        } else if (a != NULL) {
            const char *ae = memchr(a, '>', (size_t)(n - (a - ls)));
            ksnprintf(name, sizeof(name), "%.*s", ae != NULL ? (int)(ae - a - 1) : 0, a + 1);
            ksnprintf(path, sizeof(path), "/usr/include/%s", name);
        } else {
            path[0] = '\0';
        }
        vfs_node_t *node;
        if (path[0] != '\0' && vfs_lookup(path, NULL, &node) == VFS_OK) {
            code_open_file(path, 0, 0, 0);
            return 1;
        }
    }
    uint32_t a, b;
    view_word_at(v, off, &a, &b);
    if (a == b || b - a >= 48) {
        return 0;
    }
    char name[48];
    buf_copy(&d->b, a, b - a, name);
    name[b - a] = '\0';
    hit_sym_t hs = { NULL, NULL };
    if (a > 0 && (buf_at(&d->b, a - 1) == '.' || (a > 1 && buf_at(&d->b, a - 1) == '>' && buf_at(&d->b, a - 2) == '-'))) {
        hit_sym_t owner = member_owner(v, buf_at(&d->b, a - 1) == '.' ? a - 1 : a - 2);
        if (owner.s != NULL) {
            const int idx = (int)(owner.s - owner.f->syms);
            for (int i = 0; i < owner.f->n; i++) {
                if (owner.f->syms[i].parent == idx && strcmp(owner.f->syms[i].name, name) == 0) {
                    hs = (hit_sym_t){ owner.f, &owner.f->syms[i] };
                }
            }
        }
    }
    if (hs.s == NULL) {
        hs = lookup(d, name, a, 0);
    }
    /* a prototype: its definition instead, if there is one */
    if (hs.s != NULL && hs.s->kind == SK_PROTO) {
        for (int k = 0; k < nindex; k++) {
            for (int i = 0; i < index_files[k]->n; i++) {
                if (index_files[k]->syms[i].kind == SK_FUNCTION && strcmp(index_files[k]->syms[i].name, name) == 0) {
                    hs = (hit_sym_t){ index_files[k], &index_files[k]->syms[i] };
                }
            }
        }
    }
    if (hs.s == NULL) {
        code_toast(SEV_INFO, "No definition found for '%s'", name);
        return 0;
    }
    if (want_peek) {
        peek_close();
        char why[160];
        doc_t *td = doc_find(hs.f->path);
        if (td == NULL) {
            td = doc_open(hs.f->path, why, sizeof(why));
            if (td == NULL) {
                code_toast(SEV_ERROR, "%s", why);
                return 0;
            }
        }
        peek.doc         = td;
        peek.view        = v;
        peek.line        = line + 1;
        peek.target_line = hs.s->line;
        ksnprintf(peek.path, sizeof(peek.path), "%s", hs.f->path);
        char rel[VFS_PATH_MAX];
        code_display_path(hs.f->path, rel, sizeof(rel));
        ksnprintf(peek.title, sizeof(peek.title), "%s - %s, line %d", base_name(hs.f->path), rel, hs.s->line + 1);
        view_add_zone(v, line + 1, 12, ZONE_PEEK, NULL);
        peek.open = 1;
        return 1;
    }
    code_open_file(hs.f->path, hs.s->line, hs.s->col, 0);
    return 1;
}

/* Every whole-word use of a name in code - not comments or strings - in the
 * folder's C files and the open documents: on a task. */
typedef struct {
    char path[VFS_PATH_MAX];
    int  line, col, len;
    char text[120];
    int  text_at;
} loc_t;

typedef struct {
    code_job_t job;
    char       name[48];
    char       root[VFS_PATH_MAX];
    char     **paths;   /* open documents' paths, and their texts */
    char     **texts;
    uint32_t  *lens;
    int        nopen;
    loc_t     *locs;
    int        n, cap;
    int        lang;
} refjob_t;

static refjob_t *refjob;
static refjob_t *rename_job;     /* found, waiting for the rename dialog's answer */
static int       rename_pending; /* the references are for a rename */
static char      rename_to[48];

static void ref_scan(refjob_t *j, const char *path, const char *text, uint32_t len)
{
    const int nn   = (int)strlen(j->name);
    int       line = 0;
    uint32_t  st   = 0;
    tok_t    *toks = kmalloc(TOKS_MAX * sizeof(tok_t));
    if (toks == NULL) {
        return;
    }
    for (uint32_t ls = 0; ls <= len && j->n < 5000;) {
        uint32_t le = ls;
        while (le < len && text[le] != '\n') {
            le++;
        }
        const int n  = (int)(le - ls);
        const int nt = lang_tokenize(j->lang, text + ls, n > 20000 ? 20000 : n, &st, toks, TOKS_MAX);
        for (int k = 0; k < nt; k++) {
            const tok_t *t = &toks[k];
            if (t->n != nn || memcmp(text + ls + t->x, j->name, (size_t)nn) != 0) {
                continue;
            }
            if (t->k == TK_COMMENT || t->k == TK_STRING || t->k == TK_KEYWORD || t->k == TK_STORAGE) {
                continue;
            }
            if (j->n == j->cap) {
                const int nc = j->cap ? j->cap * 2 : 64;
                loc_t    *l  = kmalloc((size_t)nc * sizeof(loc_t));
                if (l == NULL) {
                    kfree(toks);
                    return;
                }
                memcpy(l, j->locs, (size_t)j->n * sizeof(loc_t));
                kfree(j->locs);
                j->locs = l;
                j->cap  = nc;
            }
            loc_t *l = &j->locs[j->n++];
            ksnprintf(l->path, sizeof(l->path), "%s", path);
            l->line = line;
            l->col  = t->x;
            l->len  = nn;
            int start = t->x > 30 ? t->x - 30 : 0;
            while (start < t->x && (text[ls + (uint32_t)start] == ' ' || text[ls + (uint32_t)start] == '\t')) {
                start++;
            }
            int o = 0;
            for (int q = start; q < n && o < (int)sizeof(l->text) - 1; q++) {
                l->text[o++] = text[ls + (uint32_t)q] == '\t' ? ' ' : text[ls + (uint32_t)q];
            }
            l->text[o] = '\0';
            l->text_at = t->x - start;
        }
        line++;
        if (le >= len) {
            break;
        }
        ls = le + 1;
    }
    kfree(toks);
}

static void ref_dir(refjob_t *j, const char *dir, int depth)
{
    vfs_node_t *d;
    if (depth > 10 || j->job.cancel || vfs_lookup(dir, NULL, &d) != VFS_OK) {
        return;
    }
    vfs_dirent_t e;
    for (uint64_t i = 0; vfs_readdir(d, i, &e) > 0; i++) {
        if (e.name[0] == '.') {
            continue;
        }
        char path[VFS_PATH_MAX];
        ksnprintf(path, sizeof(path), "%s%s%s", dir, strcmp(dir, "/") == 0 ? "" : "/", e.name);
        if (e.type == VFS_DIR) {
            ref_dir(j, path, depth + 1);
            continue;
        }
        if (lang_for_path(path, NULL) != j->lang && !(j->lang == LANG_C && ends_with(path, ".h"))) {
            continue;
        }
        int open = -1;
        for (int k = 0; k < j->nopen; k++) {
            if (strcmp(j->paths[k], path) == 0) {
                open = k;
            }
        }
        if (open >= 0) {
            continue; /* scanned from its text */
        }
        char    *data;
        uint64_t len;
        if (vfs_read_file(path, NULL, &data, &len) == VFS_OK) {
            if (len < (2u << 20)) {
                ref_scan(j, path, data, (uint32_t)len);
            }
            kfree(data);
        }
        sched_yield();
    }
}

static void ref_run(code_job_t *jj)
{
    refjob_t *j = (refjob_t *)jj;
    for (int k = 0; k < j->nopen; k++) {
        ref_scan(j, j->paths[k], j->texts[k], j->lens[k]);
    }
    ref_dir(j, j->root, 0);
}

static void ref_free(code_job_t *jj)
{
    refjob_t *j = (refjob_t *)jj;
    for (int k = 0; k < j->nopen; k++) {
        kfree(j->paths[k]);
        kfree(j->texts[k]);
    }
    kfree(j->paths);
    kfree(j->texts);
    kfree(j->lens);
    kfree(j->locs);
}

static void references_of(view_t *v, const char *name)
{
    if (refjob != NULL) {
        job_release(&refjob->job);
        refjob = NULL;
    }
    refjob_t *j = kzalloc(sizeof(refjob_t));
    if (j == NULL) {
        return;
    }
    ksnprintf(j->name, sizeof(j->name), "%s", name);
    ksnprintf(j->root, sizeof(j->root), "%s", C->folder);
    j->lang  = v->doc->lang;
    j->paths = kzalloc((size_t)(ndocs + 1) * sizeof(char *));
    j->texts = kzalloc((size_t)(ndocs + 1) * sizeof(char *));
    j->lens  = kzalloc((size_t)(ndocs + 1) * sizeof(uint32_t));
    for (int i = 0; j->paths != NULL && j->texts != NULL && j->lens != NULL && i < ndocs; i++) {
        doc_t *d = docs[i];
        if (d->lang != j->lang && !(j->lang == LANG_C && d->lang == LANG_C)) {
            continue;
        }
        const char *p = d->path[0] != '\0' ? d->path : d->name;
        const size_t pl = strlen(p) + 1;
        j->paths[j->nopen] = kmalloc(pl);
        j->texts[j->nopen] = doc_text(d, &j->lens[j->nopen]);
        if (j->paths[j->nopen] == NULL || j->texts[j->nopen] == NULL) {
            kfree(j->paths[j->nopen]);
            kfree(j->texts[j->nopen]);
            continue;
        }
        memcpy(j->paths[j->nopen], p, pl);
        j->nopen++;
    }
    j->job.run  = ref_run;
    j->job.free = ref_free;
    if (!job_start(&j->job, "code-refs", SCHED_PRIO_SHELL - 1)) {
        ref_free(&j->job);
        kfree(j);
        return;
    }
    refjob = j;
}

static int word_under(view_t *v, char *name)
{
    uint32_t a, b;
    view_word_at(v, v->sel[v->primary].h, &a, &b);
    if (a == b || b - a >= 48) {
        return 0;
    }
    buf_copy(&v->doc->b, a, b - a, name);
    name[b - a] = '\0';
    return !(name[0] >= '0' && name[0] <= '9');
}

void intel_references(view_t *v)
{
    char name[48];
    if (v == NULL || !word_under(v, name)) {
        code_toast(SEV_INFO, "Put the cursor on a name to find its references");
        return;
    }
    rename_pending = 0;
    char title[96];
    ksnprintf(title, sizeof(title), "References to '%s'", name);
    panel_refs_set(title, NULL, 0);
    references_of(v, name);
}

/* F2: a box over the name; Enter finds every use, shows how many, and renames. */
static struct {
    int     open;
    view_t *view;
    field_t f;
    char    from[48];
    int     x, y;
} ren;

void intel_rename(view_t *v)
{
    if (v == NULL || !word_under(v, ren.from)) {
        code_toast(SEV_INFO, "Put the cursor on a name to rename it");
        return;
    }
    if (ren.f.s == NULL) {
        field_init(&ren.f, 46);
    }
    field_set(&ren.f, ren.from);
    ren.f.anchor = 0;
    ren.f.mono   = 1;
    ren.view     = v;
    uint32_t a, b;
    view_word_at(v, v->sel[v->primary].h, &a, &b);
    view_cursor_xy(v, a, &ren.x, &ren.y);
    ren.open = 1;
    code_focus(F_RENAME);
}

static void rename_apply(int button, int ctx)
{
    (void)ctx;
    refjob_t *j = rename_job;
    rename_job  = NULL;
    if (j == NULL) {
        return;
    }
    if (button != 0) {
        job_release(&j->job);
        return;
    }
    int files = 0, total = 0;
    const int fl = (int)strlen(j->name), tl = (int)strlen(rename_to);
    for (int i = 0; i < j->n;) {
        const char *path = j->locs[i].path;
        int         k    = i;
        while (k < j->n && strcmp(j->locs[k].path, path) == 0) {
            k++;
        }
        doc_t *d = doc_find(path);
        if (d == NULL) {
            for (int q = 0; q < ndocs; q++) {
                if (docs[q]->path[0] == '\0' && strcmp(docs[q]->name, path) == 0) {
                    d = docs[q];
                }
            }
        }
        if (d != NULL) {
            doc_begin(d, EK_OTHER, NULL);
            for (int q = k - 1; q >= i; q--) {
                const uint32_t at = buf_line_start(&d->b, j->locs[q].line) + (uint32_t)j->locs[q].col;
                char           here[48];
                buf_copy(&d->b, at, (uint32_t)fl, here);
                if (memcmp(here, j->name, (size_t)fl) == 0) {
                    doc_replace(d, at, (uint32_t)fl, rename_to, (uint32_t)tl);
                    total++;
                }
            }
            doc_end(d, NULL);
        } else {
            char    *data;
            uint64_t len;
            if (vfs_read_file(path, NULL, &data, &len) == VFS_OK) {
                char *out = kmalloc(len + (uint64_t)(k - i) * (uint64_t)(tl > fl ? tl - fl : 0) + 1);
                if (out != NULL) {
                    /* line starts, then each place replaced in order */
                    uint64_t o = 0, p = 0;
                    int      line = 0, q = i;
                    uint64_t ls = 0;
                    while (p < len) {
                        if (q < k && line == j->locs[q].line && p == ls + (uint64_t)j->locs[q].col) {
                            memcpy(out + o, rename_to, (size_t)tl);
                            o += (uint64_t)tl;
                            p += (uint64_t)fl;
                            q++;
                            total++;
                            continue;
                        }
                        if (data[p] == '\n') {
                            line++;
                            ls = p + 1;
                        }
                        out[o++] = data[p++];
                    }
                    vfs_write_file(path, NULL, out, o, 0);
                    kfree(out);
                }
                kfree(data);
            }
        }
        files++;
        i = k;
    }
    code_toast(SEV_INFO, "Renamed '%s' to '%s': %d place%s in %d file%s", j->name, rename_to, total, total == 1 ? "" : "s",
               files, files == 1 ? "" : "s");
    job_release(&j->job);
    intel_doc_changed(code_doc());
}

int intel_rename_key(const gui_event_t *e)
{
    if (!ren.open) {
        code_focus(F_EDITOR);
        return 0;
    }
    if (e->key == 0x1B) {
        ren.open = 0;
        code_focus(F_EDITOR);
        return 1;
    }
    if (e->key == '\n') {
        ren.open = 0;
        code_focus(F_EDITOR);
        if (ren.f.n == 0 || strcmp(ren.f.s, ren.from) == 0) {
            return 1;
        }
        for (int i = 0; i < ren.f.n; i++) {
            if (!is_word((unsigned char)ren.f.s[i])) {
                code_toast(SEV_ERROR, "'%s' is not a name", ren.f.s);
                return 1;
            }
        }
        ksnprintf(rename_to, sizeof(rename_to), "%s", ren.f.s);
        rename_pending = 1;
        references_of(ren.view, ren.from);
        return 1;
    }
    field_key(&ren.f, e);
    return 1;
}

/* -- the workspace's symbols, for Ctrl+T ---------------------------------------------------------------- */

void intel_workspace_symbols(qitem_t **items, int *n)
{
    int total = 0;
    for (int k = 0; k < nindex; k++) {
        total += index_files[k]->n;
    }
    *items = kzalloc((size_t)(total + 1) * sizeof(qitem_t));
    *n     = 0;
    if (*items == NULL) {
        return;
    }
    for (int k = 0; k < nindex; k++) {
        const ifile_t *f = index_files[k];
        for (int i = 0; i < f->n; i++) {
            const sym_t *s = &f->syms[i];
            if (s->kind == SK_LOCAL || s->kind == SK_PARAM || s->kind == SK_FIELD || s->kind == SK_PROTO) {
                continue;
            }
            qitem_t *it = &(*items)[(*n)++];
            ksnprintf(it->label, sizeof(it->label), "%s", s->name);
            char rel[VFS_PATH_MAX];
            code_display_path(f->path, rel, sizeof(rel));
            ksnprintf(it->detail, sizeof(it->detail), "%s:%d", rel, s->line + 1);
            it->icon = kind_icon(s->kind);
            it->a    = s->line;
            it->b    = k;
        }
    }
}

const char *intel_symbol_path(int index)
{
    return index >= 0 && index < nindex ? index_files[index]->path : NULL;
}

/* -- drawing -------------------------------------------------------------------------------------------- */

/* C, coloured, in the code font: for prototypes in boxes. */
static int draw_code_line(canvas_t *c, int x, int y, const char *s, int max_w, int hl_a, int hl_b)
{
    const int n = (int)strlen(s);
    uint32_t  st = 0;
    static tok_t toks[TOKS_MAX];
    const int nt = lang_tokenize(LANG_C, s, n, &st, toks, TOKS_MAX);
    int       col = 0;
    const int32_t cell = M.cell26 * (M.size - 1) / M.size;
    const int max_cols = (int)(((int64_t)max_w << 6) / (cell > 0 ? cell : 1));
    for (int k = 0; k < nt && col < max_cols; k++) {
        const tok_t *t = &toks[k];
        uint32_t     color = T->tok[t->k == TK_BRACKET ? TK_PUNCT : t->k];
        const int    in_hl = hl_a >= 0 && t->x >= hl_a && t->x < hl_b;
        if (in_hl) {
            color = T->dark ? 0xffffff : 0x000000;
        }
        const int cells = text_draw_cells(c, code_face, M.size - 1, ((int32_t)x << 6) + col * (M.cell26 * (M.size - 1) / M.size), y, GFX_RGB(color),
                                          s + t->x, t->n > max_cols - col ? max_cols - col : t->n, M.cell26 * (M.size - 1) / M.size);
        if (in_hl) {
            const int x0 = x + (int)(((int64_t)col * M.cell26 * (M.size - 1) / M.size) >> 6);
            const int x1 = x + (int)(((int64_t)(col + cells) * M.cell26 * (M.size - 1) / M.size) >> 6);
            gfx_fill(c, x0, y + 3, x1 - x0, 1, GFX_RGB(T->accent));
        }
        col += cells;
    }
    return col;
}

/* Words wrapped to a width, in Inter: a doc comment. Returns the height. */
static int draw_wrapped(canvas_t *c, int x, int y, int w, const char *s, uint32_t color, int max_lines, int measure)
{
    int         lines = 0;
    const char *p     = s;
    char        line[300];
    while (*p != '\0' && lines < max_lines) {
        int fit = text_fit(face_regular, UI_SIZE, p, w);
        if (fit <= 0) {
            break;
        }
        if (p[fit] != '\0') {
            int k = fit;
            while (k > 0 && p[k] != ' ') {
                k--;
            }
            fit = k > 0 ? k : fit;
        }
        if (!measure) {
            ksnprintf(line, sizeof(line), "%.*s", fit < 299 ? fit : 299, p);
            text_draw(c, face_regular, UI_SIZE, x, y + 14 + lines * 18, GFX_RGB(color), line);
        }
        p += fit;
        while (*p == ' ') {
            p++;
        }
        lines++;
    }
    return lines * 18;
}

static void draw_box(canvas_t *c, rect_t r)
{
    code_widget_box(c, r);
}

static void draw_popup(view_t *v, canvas_t *c)
{
    int cx, cy;
    if (!view_cursor_xy(v, pop.start, &cx, &cy)) {
        pop.open = 0;
        return;
    }
    const int rows = pop.n < 12 ? pop.n : 12;
    const int w    = 420, h = rows * 22 + 4;
    int       x    = cx - 26, y = cy + M.line_h + 2;
    if (y + h > v->area.y + v->area.h && cy - h - 2 > v->area.y) {
        y = cy - h - 2;
    }
    x = x + w > v->area.x + v->area.w ? v->area.x + v->area.w - w - 4 : x;
    x = x < v->area.x ? v->area.x : x;
    pop.r = rect_make(x, y, w, h);
    draw_box(c, pop.r);
    hit_add(pop.r, H_SUGGEST_ROW, -1, 0, CURSOR_ARROW);
    const uint32_t hlc = T->accent;
    for (int k = 0; k < rows; k++) {
        const int     i  = pop.top + k;
        const cand_t *cd = &pop.c[i];
        const rect_t  rr = rect_make(x + 2, y + 2 + k * 22, w - 4, 22);
        const int     on = i == pop.sel;
        if (on) {
            gfx_fill(c, rr.x, rr.y, rr.w, rr.h, GFX_RGB(T->select));
            gfx_fill(c, rr.x, rr.y, 2, rr.h, GFX_RGB(T->accent));
        } else if (hit_hover(H_SUGGEST_ROW, i, 0)) {
            gfx_fill(c, rr.x, rr.y, rr.w, rr.h, GFX_RGB(T->hover));
        }
        icon(c, kind_icon(cd->kind), rr.x + 12, rr.y + 11, 16, GFX_RGB(kind_color(cd->kind)));
        /* the label, its matched letters bold */
        int        px = rr.x + 26;
        const int  n  = (int)strlen(cd->label);
        for (int q = 0; q < n; q++) {
            int on_hl = 0;
            for (int m = 0; m < cd->nhl; m++) {
                on_hl |= cd->hl[m] == q;
            }
            const char ch[2] = { cd->label[q], 0 };
            px += text_draw(c, on_hl ? face_bold : face_regular, UI_SIZE, px, ui_baseline(rr.y, rr.h),
                            GFX_RGB(on_hl ? hlc : (on ? T->select_fg : T->fg)), ch);
        }
        /* the detail, at the right of the selected one */
        char detail[96] = "";
        if (cd->kind == SK_SNIPPET) {
            for (int s = 0; s < NSNIPPETS; s++) {
                if (snippets[s].body == cd->snippet) {
                    ksnprintf(detail, sizeof(detail), "%s", snippets[s].label);
                }
            }
        } else if (cd->s != NULL && (cd->kind == SK_LOCAL || cd->kind == SK_PARAM || cd->kind == SK_FIELD || cd->kind == SK_GLOBAL)) {
            ksnprintf(detail, sizeof(detail), "%s", S_(cd->f, cd->s->type));
        } else if (cd->s != NULL && (cd->kind == SK_FUNCTION || cd->kind == SK_PROTO)) {
            ksnprintf(detail, sizeof(detail), "%s", S_(cd->f, cd->s->type));
        } else {
            ksnprintf(detail, sizeof(detail), "%s", kind_name(cd->kind));
        }
        if (on || cd->kind == SK_SNIPPET) {
            text_draw_right(c, face_regular, 12, rr.x + rr.w - 8, ui_baseline(rr.y, rr.h), GFX_RGB(on ? T->select_fg : T->fg2), detail);
        }
        hit_add(rr, H_SUGGEST_ROW, i, 0, CURSOR_ARROW);
    }
    if (pop.n > 12) {
        ui_scrollbar(c, rect_make(x + w - 7, y + 2, 4, h - 4), pop.n, 12, pop.top);
    }
    /* The details of the selected one, to the side: its prototype and its doc. */
    const cand_t *sc = &pop.c[pop.sel];
    if (sc->s == NULL && sc->kind != SK_SNIPPET) {
        return;
    }
    char code[300];
    const char *doc = "";
    if (sc->kind == SK_SNIPPET) {
        ksnprintf(code, sizeof(code), "%s", sc->snippet);
        /* the body as it will be: stops shown as their placeholders */
        char flat[300];
        int  o = 0;
        for (const char *p = sc->snippet; *p != '\0' && o < 290; p++) {
            if (*p == '$' && p[1] == '{') {
                p += 2;
                while (*p >= '0' && *p <= '9') {
                    p++;
                }
                if (*p == ':') {
                    p++;
                }
                while (*p != '\0' && *p != '}') {
                    flat[o++] = *p++;
                }
                continue;
            }
            if (*p == '$' && p[1] >= '0' && p[1] <= '9') {
                p++;
                continue;
            }
            flat[o++] = *p == '\t' ? ' ' : *p;
        }
        flat[o] = '\0';
        ksnprintf(code, sizeof(code), "%s", flat);
    } else {
        ksnprintf(code, sizeof(code), "%s", S_(sc->f, sc->s->detail)[0] != '\0' ? S_(sc->f, sc->s->detail) : sc->s->name);
        doc = S_(sc->f, sc->s->doc);
    }
    const int dw = 340;
    int       dx = x + w + 4;
    if (dx + dw > v->area.x + v->area.w) {
        dx = x - dw - 4;
        if (dx < v->area.x) {
            return;
        }
    }
    /* height: the code's lines, then the doc's */
    int code_lines = 1;
    for (const char *p = code; *p != '\0'; p++) {
        code_lines += *p == '\n';
    }
    code_lines = code_lines > 8 ? 8 : code_lines;
    const int doc_h = doc[0] != '\0' ? draw_wrapped(c, 0, 0, dw - 20, doc, 0, 8, 1) + 10 : 0;
    const int dh    = 12 + code_lines * M.line_h + doc_h + 6;
    const rect_t dr = rect_make(dx, y, dw, dh);
    draw_box(c, dr);
    canvas_t dc = *c;
    dc.clip     = rect_intersect(c->clip, rect_make(c->ox + dr.x + 1, c->oy + dr.y + 1, dr.w - 2, dr.h - 2));
    const char *p = code;
    for (int l = 0; l < code_lines; l++) {
        const char *e = strchr(p, '\n');
        char        line[300];
        ksnprintf(line, sizeof(line), "%.*s", e != NULL ? (int)(e - p) : (int)strlen(p), p);
        draw_code_line(&dc, dr.x + 10, dr.y + 8 + l * M.line_h + M.ascent, line, dw - 20, -1, -1);
        if (e == NULL) {
            break;
        }
        p = e + 1;
    }
    if (doc[0] != '\0') {
        gfx_fill(&dc, dr.x + 1, dr.y + 10 + code_lines * M.line_h, dr.w - 2, 1, GFX_RGB(T->widget_border));
        draw_wrapped(&dc, dr.x + 10, dr.y + 14 + code_lines * M.line_h, dw - 20, doc, T->fg, 8, 0);
    }
}

static void draw_signature(view_t *v, canvas_t *c)
{
    int cx, cy;
    if (!view_cursor_xy(v, sig.paren, &cx, &cy)) {
        return;
    }
    const int    sig_w = (int)(((int64_t)(int)strlen(sig.sig) * M.cell26 * (M.size - 1) / M.size) >> 6) + 20;
    const int    w     = sig_w < 560 ? (sig_w < 220 ? 220 : sig_w) : 560;
    const int    doc_h = sig.doc[0] != '\0' ? draw_wrapped(c, 0, 0, w - 20, sig.doc, 0, 4, 1) + 8 : 0;
    const int    h     = 10 + M.line_h + doc_h + 4;
    int          x     = cx - 20, y = cy - h - 4;
    if (y < v->area.y) {
        y = cy + M.line_h + 4;
    }
    x = x + w > v->area.x + v->area.w ? v->area.x + v->area.w - w - 4 : x;
    const rect_t r = rect_make(x, y, w, h);
    draw_box(c, r);
    canvas_t dc = *c;
    dc.clip     = rect_intersect(c->clip, rect_make(c->ox + r.x + 1, c->oy + r.y + 1, r.w - 2, r.h - 2));
    draw_code_line(&dc, r.x + 10, r.y + 6 + M.ascent, sig.sig, w - 20, sig.pa, sig.pb);
    if (doc_h > 0) {
        draw_wrapped(&dc, r.x + 10, r.y + 8 + M.line_h, w - 20, sig.doc, T->fg2, 4, 0);
    }
}

static void draw_hover(view_t *v, canvas_t *c)
{
    const int w = 480;
    int       h = 10;
    const int code_h = hov.code[0] != '\0' ? M.line_h + 6 : 0;
    const int doc_h  = hov.doc[0] != '\0' ? draw_wrapped(c, 0, 0, w - 20, hov.doc, 0, 10, 1) + 8 : 0;
    const int diag_h = hov.diag_msg[0] != '\0' ? draw_wrapped(c, 0, 0, w - 50, hov.diag_msg, 0, 4, 1) + 36 : 0;
    const int where_h = hov.where[0] != '\0' ? 22 : 0;
    h += code_h + doc_h + diag_h + where_h;
    int x = hov.x - 10, y = hov.y - h - 4;
    if (y < v->area.y) {
        y = hov.y + M.line_h + 4;
    }
    x = x + w > v->area.x + v->area.w ? v->area.x + v->area.w - w - 4 : x;
    x = x < v->area.x ? v->area.x : x;
    const rect_t r = rect_make(x, y, w, h);
    draw_box(c, r);
    hit_add(r, H_PEEK, -5, 0, CURSOR_ARROW);
    canvas_t dc = *c;
    dc.clip     = rect_intersect(c->clip, rect_make(c->ox + r.x + 1, c->oy + r.y + 1, r.w - 2, r.h - 2));
    int yy      = r.y + 6;
    if (diag_h > 0) {
        const uint32_t col = hov.diag_sev == SEV_ERROR ? T->error : hov.diag_sev == SEV_WARNING ? T->warning : T->info;
        if (hov.diag_sev == SEV_ERROR) {
            gfx_diamond(&dc, r.x + 18, yy + 10, 5, GFX_RGB(col));
        } else {
            gfx_diamond_stroke(&dc, r.x + 18, yy + 10, 5, GFX_RGB(col));
            gfx_diamond_stroke(&dc, r.x + 18, yy + 10, 4, GFX_RGB(col));
        }
        const int dh = draw_wrapped(&dc, r.x + 32, yy, w - 50, hov.diag_msg, T->fg, 4, 0);
        text_draw(&dc, face_regular, 12, r.x + 32 + 0, yy + dh + 14, GFX_RGB(T->fg2), "cc");
        /* Fix with Claude */
        const char  *label = "Fix with Claude";
        const int    lw    = code_text_w(label) + 30;
        const rect_t b     = rect_make(r.x + w - lw - 10, yy + dh + 2, lw, 22);
        /* Claude's: facet-2, outlined, its spark */
        const int fhv = hit_hover(H_PEEK, -6, 0);
        gfx_chamfer(&dc, b.x, b.y, b.w, b.h, FACET_CHIP, CORNERS_ALL, fhv ? gfx_rgba(UI_FACET2, 50) : GFX_RGB(T->widget));
        gfx_chamfer_stroke(&dc, b.x, b.y, b.w, b.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(UI_FACET2));
        icon(&dc, IC_SPARKLE, b.x + 13, b.y + 11, 14, GFX_RGB(UI_FACET2));
        text_draw(&dc, face_regular, 12, b.x + 24, b.y + 15, GFX_RGB(T->fg), label);
        hit_add(b, H_PEEK, -6, 0, CURSOR_ARROW);
        yy += diag_h;
        if (code_h + doc_h > 0) {
            gfx_fill(&dc, r.x + 1, yy - 6, r.w - 2, 1, GFX_RGB(T->widget_border));
        }
    }
    if (code_h > 0) {
        draw_code_line(&dc, r.x + 10, yy + M.ascent, hov.code, w - 20, -1, -1);
        yy += code_h;
    }
    if (doc_h > 0) {
        gfx_fill(&dc, r.x + 1, yy - 3, r.w - 2, 1, GFX_RGB(T->widget_border));
        draw_wrapped(&dc, r.x + 10, yy + 2, w - 20, hov.doc, T->fg, 10, 0);
        yy += doc_h;
    }
    if (where_h > 0) {
        text_draw(&dc, face_regular, 12, r.x + 10, yy + 14, GFX_RGB(T->fg2), hov.where);
    }
}

static void draw_rename(view_t *v, canvas_t *c)
{
    (void)v;
    const rect_t r = rect_make(ren.x - 4, ren.y + M.line_h + 2, 260, 56);
    draw_box(c, r);
    field_draw(&ren.f, c, rect_make(r.x + 8, r.y + 6, r.w - 16, 24), 1);
    text_draw(c, face_regular, 11, r.x + 10, r.y + 46, GFX_RGB(T->fg2), "Enter to rename, Shift+F12 to see where first");
}

void intel_draw(view_t *v, canvas_t *c)
{
    if (sig.open && sig.view == v) {
        draw_signature(v, c);
    }
    if (hov.open && hov.view == v && !pop.open) {
        draw_hover(v, c);
    }
    if (pop.open && pop.view == v && pop.n > 0) {
        draw_popup(v, c);
    }
    if (ren.open && ren.view == v) {
        draw_rename(v, c);
    }
}

void intel_mouse(const gui_event_t *e, int id, int a)
{
    if (e->type != GUI_MOUSE_DOWN) {
        return;
    }
    view_t *v = code_view();
    if (id == H_SUGGEST_ROW && a >= 0 && v != NULL) {
        pop.sel = a;
        accept(v, a);
        return;
    }
    if (id == H_PEEK && a == -6 && v != NULL) {
        const diag_t *g = diag_at(v->doc, hov.diag_at);
        hov.open        = 0;
        if (g != NULL) {
            ai_fix_diag(v, g);
        }
        return;
    }
    if (id == H_PEEK && a == -7) {
        peek_close();
        return;
    }
    if (id == H_PEEK && a == -8) {
        const char *p = peek.path;
        const int   l = peek.target_line;
        char        path[VFS_PATH_MAX];
        ksnprintf(path, sizeof(path), "%s", p);
        peek_close();
        code_open_file(path, l, 0, 0);
    }
}

/* The peek zone: a few lines of the definition, coloured, with its name. */
void intel_peek_draw_zone(view_t *v, canvas_t *c, zone_t *z, rect_t r)
{
    (void)z;
    if (!peek.open || peek.doc == NULL) {
        return;
    }
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->input_bg));
    gfx_fill(c, r.x, r.y, r.w, 2, GFX_RGB(T->accent));
    gfx_fill(c, r.x, r.y + r.h - 1, r.w, 1, GFX_RGB(T->border));
    const int head = M.line_h + 4;
    gfx_fill(c, r.x, r.y + 2, r.w, head, GFX_RGB(T->bar));
    text_draw(c, face_bold, UI_SIZE, r.x + 14, r.y + 2 + ui_baseline(0, head), GFX_RGB(T->fg), peek.title);
    const rect_t open_b = rect_make(r.x + r.w - 140, r.y + 4, 100, head - 4);
    text_draw(c, face_regular, 12, open_b.x + 8, open_b.y + 14, GFX_RGB(hit_hover(H_PEEK, -8, 0) ? T->fg : T->accent), "Open the file");
    hit_add(open_b, H_PEEK, -8, 0, CURSOR_ARROW);
    const rect_t x_b = rect_make(r.x + r.w - 34, r.y + 4, 22, 22);
    icon(c, IC_CLOSE, x_b.x + 11, x_b.y + 11, 16, GFX_RGB(T->fg));
    hit_add(x_b, H_PEEK, -7, 0, CURSOR_ARROW);
    doc_t     *d    = peek.doc;
    const int  rows = (r.h - head - 6) / M.line_h;
    const int  from = peek.target_line - 2 > 0 ? peek.target_line - 2 : 0;
    static tok_t toks[TOKS_MAX];
    for (int k = 0; k < rows && from + k < d->b.nlines; k++) {
        const int   line = from + k;
        int         n;
        const char *s  = buf_line(&d->b, line, &n);
        uint32_t    st = doc_lstate(d, line).lex;
        const int   nt = lang_tokenize(d->lang, s, n > 2000 ? 2000 : n, &st, toks, TOKS_MAX);
        const int   y  = r.y + head + 4 + k * M.line_h;
        if (line == peek.target_line) {
            gfx_fill(c, r.x, y, r.w, M.line_h, gfx_rgba(T->accent, 40));
        }
        char num[12];
        const int nn = ksnprintf(num, sizeof(num), "%d", line + 1);
        text_draw_cells(c, code_face, M.size, ((int32_t)(r.x + 50) << 6) - nn * M.cell26, y + M.ascent, GFX_RGB(T->line_num), num, nn, M.cell26);
        int col = 0;
        for (int t = 0; t < nt; t++) {
            int a = toks[t].x;
            const int b = toks[t].x + toks[t].n;
            while (a < b) {
                if (s[a] == '\t') {
                    col = (col / d->tab_size + 1) * d->tab_size;
                    a++;
                    continue;
                }
                int e = a;
                while (e < b && s[e] != '\t') {
                    e++;
                }
                col += text_draw_cells(c, code_face, M.size, ((int32_t)(r.x + 66) << 6) + col * M.cell26, y + M.ascent,
                                       GFX_RGB(T->tok[toks[t].k == TK_BRACKET ? TK_PUNCT : toks[t].k]), s + a, e - a, M.cell26);
                a = e;
            }
        }
    }
    (void)v;
}

/* References found: to the panel, or to the rename they were for. Returns
 * 1 if the job is kept, for the dialog's answer. */
static int refs_ready(refjob_t *j)
{
    if (rename_pending) {
        rename_pending = 0;
        int files = 0;
        for (int i = 0; i < j->n; i++) {
            if (i == 0 || strcmp(j->locs[i].path, j->locs[i - 1].path) != 0) {
                files++;
            }
        }
        if (j->n == 0) {
            code_toast(SEV_INFO, "'%s' is not used anywhere to rename", j->name);
            return 0;
        }
        char q[200], t[200];
        ksnprintf(q, sizeof(q), "Rename '%s' to '%s'?", j->name, rename_to);
        ksnprintf(t, sizeof(t), "%d place%s in %d file%s; open files change as edits that undo.", j->n, j->n == 1 ? "" : "s",
                  files, files == 1 ? "" : "s");
        if (rename_job != NULL) {
            job_release(&rename_job->job);
        }
        rename_job = j;
        code_dialog(q, t, "Rename", "Cancel", NULL, rename_apply, 0);
        return 1;
    }
    loc_t *copy = kmalloc((size_t)(j->n + 1) * sizeof(loc_t));
    if (copy != NULL) {
        memcpy(copy, j->locs, (size_t)j->n * sizeof(loc_t));
        char title[96];
        ksnprintf(title, sizeof(title), "%d reference%s to '%s'", j->n, j->n == 1 ? "" : "s", j->name);
        panel_refs_set(title, copy, j->n);
    }
    return 0;
}

static void tick_refs(void)
{
    if (refjob != NULL && refjob->job.done) {
        refjob_t *j = refjob;
        refjob      = NULL;
        if (!refs_ready(j)) {
            job_release(&j->job);
        }
        code_redraw();
    }
}

/* -- a peek zone needs drawing by the view: it calls the AI's zone drawer, which hands peeks here -- */
