/* Code's languages: which one a file is, what its comments and brackets
 * are, and a tokenizer for each.
 *
 * A tokenizer reads one line and says what each part of it is - keyword,
 * string, comment - for the colours. What a line leaves open is carried
 * to the next in a 32-bit state: a block comment, a string over several
 * lines, Python's triple quotes, Lua's long brackets and their level, the
 * fenced block a Markdown file is in and the state of the language inside
 * it, the script inside an HTML page. The editor keeps each line's state
 * (buf.c), so drawing a line never reads the lines above it again.
 *
 * The state's low byte is the mode, the next its detail (a level, a quote,
 * an embedded language); the top half is an embedded language's own
 * state, for Markdown's code blocks and HTML's scripts and styles.
 *
 * These are lexers, not parsers: a name before ( is a function, one ending
 * in _t or with a capital in C is a type, ALL_CAPS is a constant - what
 * TextMate grammars guess too, and right nearly always. */

#include "code.h"

/* -- languages ----------------------------------------------------------------------------- */

static const char *const kw_c[] = {
    "auto", "break", "case", "char", "const", "continue", "default", "do", "double", "else", "enum", "extern",
    "float", "for", "goto", "if", "inline", "int", "long", "register", "restrict", "return", "short", "signed",
    "sizeof", "static", "struct", "switch", "typedef", "union", "unsigned", "void", "volatile", "while", "_Bool",
    "bool", "NULL", "true", "false", "#include", "#define", "#ifdef", "#ifndef", "#endif", "#pragma", NULL,
};
static const char *const kw_py[] = {
    "False", "None", "True", "and", "as", "assert", "async", "await", "break", "class", "continue", "def", "del",
    "elif", "else", "except", "finally", "for", "from", "global", "if", "import", "in", "is", "lambda",
    "nonlocal", "not", "or", "pass", "raise", "return", "try", "while", "with", "yield", "print", "len", "range",
    "enumerate", "isinstance", "self", "str", "int", "float", "list", "dict", "set", "tuple", "open", NULL,
};
static const char *const kw_js[] = {
    "async", "await", "break", "case", "catch", "class", "const", "continue", "debugger", "default", "delete",
    "do", "else", "export", "extends", "false", "finally", "for", "function", "if", "import", "in", "instanceof",
    "let", "new", "null", "return", "super", "switch", "this", "throw", "true", "try", "typeof", "undefined",
    "var", "void", "while", "yield", "console", "document", "window", "Math", "JSON", "Promise", NULL,
};
static const char *const kw_ts[] = {
    "abstract", "any", "as", "boolean", "declare", "enum", "implements", "interface", "keyof", "namespace",
    "never", "number", "private", "protected", "public", "readonly", "string", "type", "unknown", NULL,
};
static const char *const kw_lua[] = {
    "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if", "in", "local",
    "nil", "not", "or", "repeat", "return", "then", "true", "until", "while", "print", "pairs", "ipairs",
    "require", "table", "string", "math", "tostring", "tonumber", "type", "setmetatable", NULL,
};
static const char *const kw_sh[] = {
    "if", "then", "else", "elif", "fi", "for", "while", "until", "do", "done", "case", "esac", "in", "function",
    "return", "break", "continue", "export", "local", "alias", "source", "exit", "echo", "cd", "ls", NULL,
};
static const char *const kw_make[] = {
    "include", "ifeq", "ifneq", "ifdef", "ifndef", "else", "endif", "define", "endef", "export", "override",
    ".PHONY", "wildcard", "patsubst", "subst", "foreach", "shell", "notdir", "basename", "addprefix", NULL,
};
static const char *const kw_asm[] = {
    "mov", "push", "pop", "call", "ret", "jmp", "cmp", "test", "add", "sub", "xor", "and", "or", "lea", "inc",
    "dec", "je", "jne", "jz", "jnz", "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rsp", "rbp", "section",
    "global", "extern", "bits", "db", "dw", "dd", "dq", "resb", "times", NULL,
};
static const char *const kw_css[] = {
    "color", "background", "margin", "padding", "border", "display", "flex", "grid", "position", "width",
    "height", "font-size", "font-family", "font-weight", "none", "auto", "solid", "absolute", "relative", NULL,
};
static const char *const kw_html[] = {
    "html", "head", "body", "div", "span", "script", "style", "link", "meta", "title", "class", "href", "src",
    NULL,
};
static const char *const kw_none[] = { NULL };

const lang_t langs[LANG_COUNT] = {
    [LANG_PLAIN]    = { "Plain Text", "plaintext", NULL, NULL, NULL, "()[]{}\"\"", 0, 1, 0, kw_none },
    [LANG_C]        = { "C", "c", "//", "/*", "*/", "()[]{}\"\"''", 0, 0, 0, kw_c },
    [LANG_PYTHON]   = { "Python", "python", "#", "\"\"\"", "\"\"\"", "()[]{}\"\"''", 1, 1, 0, kw_py },
    [LANG_JS]       = { "JavaScript", "javascript", "//", "/*", "*/", "()[]{}\"\"''``", 0, 0, 0, kw_js },
    [LANG_TS]       = { "TypeScript", "typescript", "//", "/*", "*/", "()[]{}\"\"''``", 0, 0, 0, kw_ts },
    [LANG_JSON]     = { "JSON", "json", "//", "/*", "*/", "[]{}\"\"", 0, 0, 0, kw_none },
    [LANG_LUA]      = { "Lua", "lua", "--", "--[[", "]]", "()[]{}\"\"''", 0, 1, 0, kw_lua },
    [LANG_MARKDOWN] = { "Markdown", "markdown", NULL, "<!--", "-->", "()[]{}``", 0, 0, 0, kw_none },
    [LANG_HTML]     = { "HTML", "html", NULL, "<!--", "-->", "()[]{}\"\"''", 0, 1, 0, kw_html },
    [LANG_CSS]      = { "CSS", "css", NULL, "/*", "*/", "()[]{}\"\"''", 0, 0, 0, kw_css },
    [LANG_SHELL]    = { "Shell Script", "shellscript", "#", NULL, NULL, "()[]{}\"\"''", 0, 1, 0, kw_sh },
    [LANG_MAKE]     = { "Makefile", "makefile", "#", NULL, NULL, "()[]{}\"\"", 0, 1, 0, kw_make },
    [LANG_ASM]      = { "x86 Assembly", "asm", ";", NULL, NULL, "()[]\"\"''", 0, 1, 1, kw_asm },
};

int lang_by_id(const char *id)
{
    for (int i = 0; i < LANG_COUNT; i++) {
        if (strcmp(langs[i].id, id) == 0) {
            return i;
        }
    }
    static const struct {
        const char *alias;
        int         lang;
    } more[] = {
        { "h", LANG_C },        { "cpp", LANG_C },     { "c++", LANG_C },      { "py", LANG_PYTHON },
        { "js", LANG_JS },      { "jsx", LANG_JS },    { "ts", LANG_TS },      { "tsx", LANG_TS },
        { "sh", LANG_SHELL },   { "bash", LANG_SHELL }, { "nysh", LANG_SHELL }, { "shell", LANG_SHELL },
        { "make", LANG_MAKE },  { "md", LANG_MARKDOWN }, { "nasm", LANG_ASM },  { "x86", LANG_ASM },
        { "jsonc", LANG_JSON }, { "htm", LANG_HTML },   { "text", LANG_PLAIN }, { "txt", LANG_PLAIN },
    };
    for (size_t i = 0; i < sizeof(more) / sizeof(more[0]); i++) {
        if (strcmp(more[i].alias, id) == 0) {
            return more[i].lang;
        }
    }
    return -1;
}

int lang_for_path(const char *path, const char *first_line)
{
    const char *base = base_name(path);
    if (strcmp(base, "Makefile") == 0 || strcmp(base, "makefile") == 0 || strcmp(base, "GNUmakefile") == 0) {
        return LANG_MAKE;
    }
    if (strcmp(base, "nyshrc") == 0 || strcmp(base, ".nyshrc") == 0 || strcmp(base, ".bashrc") == 0 ||
        strcmp(base, ".profile") == 0) {
        return LANG_SHELL;
    }
    static const struct {
        const char *ext;
        int         lang;
    } exts[] = {
        { ".c", LANG_C },         { ".h", LANG_C },         { ".cc", LANG_C },       { ".cpp", LANG_C },
        { ".hpp", LANG_C },       { ".py", LANG_PYTHON },   { ".pyw", LANG_PYTHON }, { ".js", LANG_JS },
        { ".mjs", LANG_JS },      { ".cjs", LANG_JS },      { ".jsx", LANG_JS },     { ".ts", LANG_TS },
        { ".tsx", LANG_TS },      { ".json", LANG_JSON },   { ".jsonc", LANG_JSON }, { ".lua", LANG_LUA },
        { ".md", LANG_MARKDOWN }, { ".markdown", LANG_MARKDOWN }, { ".html", LANG_HTML }, { ".htm", LANG_HTML },
        { ".css", LANG_CSS },     { ".sh", LANG_SHELL },    { ".nysh", LANG_SHELL }, { ".bash", LANG_SHELL },
        { ".mk", LANG_MAKE },     { ".asm", LANG_ASM },     { ".s", LANG_ASM },      { ".S", LANG_ASM },
        { ".inc", LANG_ASM },     { ".nasm", LANG_ASM },
    };
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (ends_with(base, exts[i].ext)) {
            return exts[i].lang;
        }
    }
    if (first_line != NULL && first_line[0] == '#' && first_line[1] == '!') {
        if (strstr(first_line, "python") != NULL) {
            return LANG_PYTHON;
        }
        if (strstr(first_line, "lua") != NULL) {
            return LANG_LUA;
        }
        if (strstr(first_line, "node") != NULL || strstr(first_line, "js") != NULL) {
            return LANG_JS;
        }
        return LANG_SHELL;
    }
    return LANG_PLAIN;
}

/* -- shared pieces --------------------------------------------------------------------------- */

typedef struct {
    tok_t *t;
    int    n, max;
    int    end;  /* the line's length */
    int    last; /* the kind of the last token that was not white space */
} out_t;

static void emit(out_t *o, int x, int n, int k)
{
    if (n <= 0 || o->max <= 0) {
        return;
    }
    if (o->n > 0) {
        tok_t *p = &o->t[o->n - 1];
        if (p->k == k && p->x + p->n == x && k != TK_BRACKET) {
            p->n = (uint16_t)(p->n + n);
            goto done;
        }
    }
    if (o->n < o->max) {
        o->t[o->n++] = (tok_t){ (uint16_t)x, (uint16_t)n, (uint8_t)k };
    } else {
        tok_t *p = &o->t[o->n - 1];
        p->n     = (uint16_t)(x + n - p->x);
    }
done:
    if (k != TK_TEXT) {
        o->last = k;
    }
}

static int is_id0(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
}

static int is_id(unsigned char c)
{
    return is_id0(c) || (c >= '0' && c <= '9');
}

static int is_digit(unsigned char c)
{
    return c >= '0' && c <= '9';
}

static int is_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static int in_list(const char *const *list, const char *s, int n)
{
    for (int i = 0; list[i] != NULL; i++) {
        if (strncmp(list[i], s, (size_t)n) == 0 && list[i][n] == '\0') {
            return 1;
        }
    }
    return 0;
}

static int in_list_ci(const char *const *list, const char *s, int n)
{
    for (int i = 0; list[i] != NULL; i++) {
        int k = 0;
        while (k < n && list[i][k] != '\0' && lower_c((unsigned char)list[i][k]) == lower_c((unsigned char)s[k])) {
            k++;
        }
        if (k == n && list[i][n] == '\0') {
            return 1;
        }
    }
    return 0;
}

static int all_caps(const char *s, int n)
{
    int letters = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] >= 'a' && s[i] <= 'z') {
            return 0;
        }
        letters += s[i] >= 'A' && s[i] <= 'Z';
    }
    return letters > 0 && n > 1;
}

/* After white space, the next character: for "is a name a call". */
static char next_nonspace(const char *s, int n, int i)
{
    while (i < n && is_space((unsigned char)s[i])) {
        i++;
    }
    return i < n ? s[i] : '\0';
}

static int number_end(const char *s, int n, int i)
{
    if (s[i] == '0' && i + 1 < n && (s[i + 1] == 'x' || s[i + 1] == 'X' || s[i + 1] == 'b' || s[i + 1] == 'B')) {
        i += 2;
    }
    while (i < n && (is_id((unsigned char)s[i]) || s[i] == '.' ||
                     ((s[i] == '+' || s[i] == '-') && (s[i - 1] == 'e' || s[i - 1] == 'E') &&
                      !(s[0] == '0' && (s[1] == 'x'))))) {
        i++;
    }
    return i;
}

/* A quoted string from i (at its opening quote): to its end, escapes coloured.
 * Returns where it ended; *open if the line ended first. */
static int string_run(out_t *o, const char *s, int n, int i, char q, int escapes, int *open)
{
    int start = i;
    i++;
    *open = 1;
    while (i < n) {
        if (escapes && s[i] == '\\') {
            emit(o, start, i - start, TK_STRING);
            const int e = i + 2 <= n ? i + 2 : n;
            emit(o, i, e - i, TK_ESCAPE);
            i = start = e;
            continue;
        }
        if (s[i] == q) {
            i++;
            *open = 0;
            break;
        }
        i++;
    }
    emit(o, start, i - start, TK_STRING);
    return i;
}

static void finish(out_t *o)
{
    if (o->n == 0) {
        if (o->end > 0 && o->max > 0) {
            o->t[o->n++] = (tok_t){ 0, (uint16_t)o->end, TK_TEXT };
        }
        return;
    }
    tok_t *p = &o->t[o->n - 1];
    if (p->x + p->n < o->end) {
        emit(o, p->x + p->n, o->end - (p->x + p->n), TK_TEXT);
    }
}

#define MODE(st)       ((st) & 0xFF)
#define AUX(st)        (((st) >> 8) & 0xFF)
#define EMB(st)        ((st) >> 16)
#define STATE(m, a, e) ((uint32_t)(m) | ((uint32_t)(a) << 8) | ((uint32_t)(e) << 16))

#define M_NORMAL    0
#define M_BLOCK     1 /* a block comment */
#define M_STRING    2 /* a string over lines: AUX is its quote */
#define M_TRIPLE    3 /* Python's triple quotes: AUX the quote */
#define M_LONGCOM   4 /* Lua's --[==[ : AUX the level */
#define M_LONGSTR   5 /* Lua's [==[ */
#define M_TEMPLATE  6 /* a JavaScript template */
#define M_FENCE     7 /* in a Markdown code block: AUX its language + 1, EMB its state */
#define M_TAG       8 /* HTML, inside a tag */
#define M_HCOMMENT  9 /* HTML, in a comment */
#define M_SCRIPT    10 /* HTML, in a script: EMB its state */
#define M_STYLE     11 /* HTML, in a style */
#define M_CSSBLOCK  12 /* CSS: in declarations, AUX the depth */

/* -- C, and the C-like ----------------------------------------------------------------------- */

static const char *const c_control[] = { "if", "else", "for", "while", "do", "switch", "case", "default", "break",
                                         "continue", "return", "goto", NULL };
static const char *const c_storage[] = { "int", "char", "void", "short", "long", "unsigned", "signed", "float",
                                         "double", "struct", "union", "enum", "typedef", "static", "extern",
                                         "const", "volatile", "register", "inline", "auto", "sizeof", "_Bool",
                                         "bool", "restrict", "_Static_assert", "__attribute__", "asm",
                                         "__asm__", "_Noreturn", "_Alignas", "_Alignof", "__volatile__", NULL };
static const char *const c_types[] = { "size_t", "ssize_t", "ptrdiff_t", "intptr_t", "uintptr_t", "FILE",
                                       "va_list", "wchar_t", "off_t", "time_t", NULL };
static const char *const c_consts[] = { "NULL", "true", "false", "EOF", "stdin", "stdout", "stderr", NULL };

static void tok_c(const char *s, int n, uint32_t *state, out_t *o)
{
    int i = 0;
    if (MODE(*state) == M_BLOCK) {
        while (i < n && !(s[i] == '*' && i + 1 < n && s[i + 1] == '/')) {
            i++;
        }
        if (i >= n) {
            emit(o, 0, n, TK_COMMENT);
            return;
        }
        i += 2;
        emit(o, 0, i, TK_COMMENT);
        *state = 0;
    } else if (MODE(*state) == M_STRING) {
        int open;
        /* the string goes on from the line before */
        const int start = 0;
        int       k     = 0;
        while (k < n && s[k] != '"') {
            k += s[k] == '\\' ? 2 : 1;
        }
        open = k >= n;
        k    = k >= n ? n : k + 1;
        emit(o, start, k, TK_STRING);
        i      = k;
        *state = open && n > 0 && s[n - 1] == '\\' ? *state : 0;
        if (open) {
            return;
        }
    }
    int k = i;
    while (k < n && is_space((unsigned char)s[k])) {
        k++;
    }
    int pre = k < n && s[k] == '#' && i == 0; /* a directive */
    int include = 0;
    while (i < n) {
        const unsigned char c = (unsigned char)s[i];
        if (is_space(c)) {
            int j = i;
            while (j < n && is_space((unsigned char)s[j])) {
                j++;
            }
            emit(o, i, j - i, TK_TEXT);
            i = j;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            emit(o, i, n - i, TK_COMMENT);
            return;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            int j = i + 2;
            while (j < n && !(s[j] == '*' && j + 1 < n && s[j + 1] == '/')) {
                j++;
            }
            if (j >= n) {
                emit(o, i, n - i, TK_COMMENT);
                *state = M_BLOCK;
                return;
            }
            emit(o, i, j + 2 - i, TK_COMMENT);
            i = j + 2;
            continue;
        }
        if (pre && c == '#') {
            int j = i + 1;
            while (j < n && is_space((unsigned char)s[j])) {
                j++;
            }
            while (j < n && is_id((unsigned char)s[j])) {
                j++;
            }
            include = strncmp(s + i, "#include", 8) == 0 || strncmp(s + i, "# include", 9) == 0;
            const int define = strncmp(s + i, "#define", 7) == 0;
            emit(o, i, j - i, TK_PREPROC);
            i   = j;
            pre = 0;
            if (define) {
                while (i < n && is_space((unsigned char)s[i])) {
                    emit(o, i, 1, TK_TEXT);
                    i++;
                }
                int e = i;
                while (e < n && is_id((unsigned char)s[e])) {
                    e++;
                }
                emit(o, i, e - i, e < n && s[e] == '(' ? TK_FUNCTION : TK_CONSTANT);
                i = e;
            }
            continue;
        }
        if (include && c == '<') {
            int j = i;
            while (j < n && s[j] != '>') {
                j++;
            }
            j = j < n ? j + 1 : n;
            emit(o, i, j - i, TK_STRING);
            i = j;
            continue;
        }
        if (c == '"' || c == '\'') {
            int open;
            i = string_run(o, s, n, i, (char)c, 1, &open);
            if (open && c == '"' && n > 0 && s[n - 1] == '\\') {
                *state = STATE(M_STRING, '"', 0);
            }
            continue;
        }
        if (is_digit(c) || (c == '.' && i + 1 < n && is_digit((unsigned char)s[i + 1]))) {
            const int j = number_end(s, n, i);
            emit(o, i, j - i, TK_NUMBER);
            i = j;
            continue;
        }
        if (is_id0(c)) {
            int j = i;
            while (j < n && is_id((unsigned char)s[j])) {
                j++;
            }
            const int   len = j - i;
            const char *w   = s + i;
            int         k2  = TK_VARIABLE;
            if (in_list(c_control, w, len)) {
                k2 = TK_KEYWORD;
            } else if (in_list(c_storage, w, len)) {
                k2 = TK_STORAGE;
            } else if (in_list(c_consts, w, len)) {
                k2 = TK_CONSTANT;
            } else if (next_nonspace(s, n, j) == '(') {
                k2 = TK_FUNCTION;
            } else if (in_list(c_types, w, len) || (len > 2 && w[len - 2] == '_' && w[len - 1] == 't')) {
                k2 = TK_TYPE;
            } else if (all_caps(w, len)) {
                k2 = TK_CONSTANT;
            }
            emit(o, i, len, k2);
            i = j;
            continue;
        }
        if (c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}') {
            emit(o, i, 1, TK_BRACKET);
            i++;
            continue;
        }
        if (strchr("+-*/%=<>!&|^~?:", c) != NULL) {
            int j = i + 1;
            while (j < n && strchr("+-*/%=<>!&|^~?:", s[j]) != NULL && j - i < 3 &&
                   !(s[j] == '/' && j + 1 < n && (s[j + 1] == '/' || s[j + 1] == '*'))) {
                j++;
            }
            emit(o, i, j - i, TK_OPERATOR);
            i = j;
            continue;
        }
        emit(o, i, utf8_next(s, n, i) - i, TK_PUNCT);
        i = utf8_next(s, n, i);
    }
}

/* -- JavaScript and TypeScript --------------------------------------------------------------- */

static const char *const js_control[] = { "if", "else", "for", "while", "do", "switch", "case", "default",
                                          "break", "continue", "return", "throw", "try", "catch", "finally",
                                          "await", "yield", "import", "export", "from", "as", "of", NULL };
static const char *const js_storage[] = { "var", "let", "const", "function", "class", "extends", "new", "delete",
                                          "typeof", "instanceof", "in", "void", "this", "super", "async",
                                          "static", "get", "set", "interface", "type", "enum", "implements",
                                          "declare", "namespace", "readonly", "public", "private", "protected",
                                          "abstract", "keyof", "debugger", "with", NULL };
static const char *const js_consts[] = { "true", "false", "null", "undefined", "NaN", "Infinity", NULL };
static const char *const ts_types[] = { "string", "number", "boolean", "any", "unknown", "never", "object",
                                        "symbol", "bigint", NULL };

static void tok_js(const char *s, int n, uint32_t *state, out_t *o, int ts)
{
    int i = 0;
    if (MODE(*state) == M_BLOCK) {
        while (i < n && !(s[i] == '*' && i + 1 < n && s[i + 1] == '/')) {
            i++;
        }
        if (i >= n) {
            emit(o, 0, n, TK_COMMENT);
            return;
        }
        i += 2;
        emit(o, 0, i, TK_COMMENT);
        *state = 0;
    }
    int template = MODE(*state) == M_TEMPLATE;
    *state       = 0;
    while (i < n) {
        if (template) {
            int j = i;
            while (j < n && s[j] != '`') {
                if (s[j] == '\\') {
                    emit(o, i, j - i, TK_STRING);
                    emit(o, j, j + 2 <= n ? 2 : 1, TK_ESCAPE);
                    j += 2;
                    i = j;
                    continue;
                }
                if (s[j] == '$' && j + 1 < n && s[j + 1] == '{') {
                    emit(o, i, j - i, TK_STRING);
                    int e = j + 2, depth = 1;
                    while (e < n && depth > 0) {
                        depth += s[e] == '{' ? 1 : s[e] == '}' ? -1 : 0;
                        e++;
                    }
                    emit(o, j, 2, TK_PUNCT);
                    emit(o, j + 2, e - j - 3 > 0 ? e - j - 3 : 0, TK_VARIABLE);
                    if (depth == 0) {
                        emit(o, e - 1, 1, TK_PUNCT);
                    }
                    j = i = e;
                    continue;
                }
                j++;
            }
            if (j >= n) {
                emit(o, i, n - i, TK_STRING);
                *state = M_TEMPLATE;
                return;
            }
            emit(o, i, j + 1 - i, TK_STRING);
            i        = j + 1;
            template = 0;
            continue;
        }
        const unsigned char c = (unsigned char)s[i];
        if (is_space(c)) {
            emit(o, i, 1, TK_TEXT);
            i++;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            emit(o, i, n - i, TK_COMMENT);
            return;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            int j = i + 2;
            while (j < n && !(s[j] == '*' && j + 1 < n && s[j + 1] == '/')) {
                j++;
            }
            if (j >= n) {
                emit(o, i, n - i, TK_COMMENT);
                *state = M_BLOCK;
                return;
            }
            emit(o, i, j + 2 - i, TK_COMMENT);
            i = j + 2;
            continue;
        }
        if (c == '`') {
            template = 1;
            emit(o, i, 1, TK_STRING);
            i++;
            continue;
        }
        if (c == '"' || c == '\'') {
            int open;
            i = string_run(o, s, n, i, (char)c, 1, &open);
            continue;
        }
        if (c == '/' && (o->last == TK_OPERATOR || o->last == TK_KEYWORD || o->last == TK_TEXT ||
                         (o->last == TK_BRACKET && o->n > 0 && strchr("([{,", s[o->t[o->n - 1].x]) != NULL) ||
                         (o->last == TK_PUNCT && o->n > 0 && strchr(",;:", s[o->t[o->n - 1].x]) != NULL))) {
            /* A regular expression, where an operand is expected. */
            int j = i + 1, cls = 0;
            while (j < n && (s[j] != '/' || cls)) {
                if (s[j] == '\\') {
                    j++;
                } else if (s[j] == '[') {
                    cls = 1;
                } else if (s[j] == ']') {
                    cls = 0;
                }
                j++;
            }
            if (j < n) {
                j++;
                while (j < n && is_id((unsigned char)s[j])) {
                    j++;
                }
                emit(o, i, j - i, TK_REGEX);
                i = j;
                continue;
            }
        }
        if (is_digit(c) || (c == '.' && i + 1 < n && is_digit((unsigned char)s[i + 1]))) {
            const int j = number_end(s, n, i);
            emit(o, i, j - i, TK_NUMBER);
            i = j;
            continue;
        }
        if (is_id0(c) || c == '$') {
            int j = i;
            while (j < n && (is_id((unsigned char)s[j]) || s[j] == '$')) {
                j++;
            }
            const int   len = j - i;
            const char *w   = s + i;
            int         k   = TK_VARIABLE;
            const int   prop = i > 0 && s[i - 1] == '.';
            if (!prop && in_list(js_control, w, len)) {
                k = TK_KEYWORD;
            } else if (!prop && in_list(js_storage, w, len)) {
                k = TK_STORAGE;
            } else if (!prop && in_list(js_consts, w, len)) {
                k = TK_STORAGE;
            } else if (ts && !prop && in_list(ts_types, w, len)) {
                k = TK_TYPE;
            } else if (next_nonspace(s, n, j) == '(') {
                k = TK_FUNCTION;
            } else if (w[0] >= 'A' && w[0] <= 'Z' && !all_caps(w, len)) {
                k = TK_TYPE;
            } else if (all_caps(w, len)) {
                k = TK_CONSTANT;
            }
            emit(o, i, len, k);
            i = j;
            continue;
        }
        if (strchr("()[]{}", c) != NULL) {
            emit(o, i, 1, TK_BRACKET);
            i++;
            continue;
        }
        if (strchr("+-*/%=<>!&|^~?:", c) != NULL) {
            int j = i + 1;
            while (j < n && strchr("+-*%=<>!&|^~?", s[j]) != NULL && j - i < 4) {
                j++;
            }
            emit(o, i, j - i, TK_OPERATOR);
            i = j;
            continue;
        }
        emit(o, i, utf8_next(s, n, i) - i, TK_PUNCT);
        i = utf8_next(s, n, i);
    }
}

/* -- Python -------------------------------------------------------------------------------------- */

static const char *const py_control[] = { "if", "elif", "else", "for", "while", "break", "continue", "return",
                                          "pass", "raise", "try", "except", "finally", "with", "as", "yield",
                                          "import", "from", "await", "assert", "del", "global", "nonlocal",
                                          "in", "is", "not", "and", "or", "match", NULL };
static const char *const py_storage[] = { "def", "class", "lambda", "async", "self", "cls", NULL };
static const char *const py_consts[] = { "True", "False", "None", "NotImplemented", "Ellipsis", NULL };
static const char *const py_builtins[] = { "print", "len", "range", "int", "str", "float", "list", "dict", "set",
                                           "tuple", "open", "enumerate", "zip", "map", "filter", "sorted",
                                           "isinstance", "super", "type", "bool", "abs", "min", "max", "sum",
                                           "input", "repr", "object", "Exception", "ValueError", NULL };

static void tok_py(const char *s, int n, uint32_t *state, out_t *o)
{
    int i = 0;
    if (MODE(*state) == M_TRIPLE) {
        const char q = (char)AUX(*state);
        int        j = 0;
        while (j + 2 < n + 0 && !(s[j] == q && s[j + 1] == q && s[j + 2] == q)) {
            j += s[j] == '\\' ? 2 : 1;
        }
        if (j + 2 >= n || !(s[j] == q && s[j + 1] == q && s[j + 2] == q)) {
            emit(o, 0, n, TK_STRING);
            return;
        }
        emit(o, 0, j + 3, TK_STRING);
        i      = j + 3;
        *state = 0;
    }
    int after_def = 0, after_class = 0;
    while (i < n) {
        const unsigned char c = (unsigned char)s[i];
        if (is_space(c)) {
            emit(o, i, 1, TK_TEXT);
            i++;
            continue;
        }
        if (c == '#') {
            emit(o, i, n - i, TK_COMMENT);
            return;
        }
        /* Strings, with their prefixes: r'', b"", f'''...'''. */
        int p = i;
        while (p < n && p - i < 2 && strchr("rRbBuUfF", s[p]) != NULL) {
            p++;
        }
        if (p < n && (s[p] == '"' || s[p] == '\'') && (p == i || is_id0(c))) {
            const char q   = s[p];
            const int  raw = memchr(s + i, 'r', (size_t)(p - i)) != NULL || memchr(s + i, 'R', (size_t)(p - i)) != NULL;
            if (p + 2 < n && s[p + 1] == q && s[p + 2] == q) {
                int j = p + 3;
                while (j + 2 < n && !(s[j] == q && s[j + 1] == q && s[j + 2] == q)) {
                    j += s[j] == '\\' && !raw ? 2 : 1;
                }
                if (j + 2 >= n || !(s[j] == q && s[j + 1] == q && s[j + 2] == q)) {
                    emit(o, i, n - i, TK_STRING);
                    *state = STATE(M_TRIPLE, q, 0);
                    return;
                }
                emit(o, i, j + 3 - i, TK_STRING);
                i = j + 3;
                continue;
            }
            emit(o, i, p - i, TK_STORAGE);
            int open;
            i = string_run(o, s, n, p, q, !raw, &open);
            continue;
        }
        if (is_digit(c) || (c == '.' && i + 1 < n && is_digit((unsigned char)s[i + 1]))) {
            const int j = number_end(s, n, i);
            emit(o, i, j - i, TK_NUMBER);
            i = j;
            continue;
        }
        if (c == '@' && i + 1 < n && is_id0((unsigned char)s[i + 1])) {
            int j = i + 1;
            while (j < n && (is_id((unsigned char)s[j]) || s[j] == '.')) {
                j++;
            }
            emit(o, i, j - i, TK_FUNCTION);
            i = j;
            continue;
        }
        if (is_id0(c)) {
            int j = i;
            while (j < n && is_id((unsigned char)s[j])) {
                j++;
            }
            const int   len  = j - i;
            const char *w    = s + i;
            const int   prop = i > 0 && s[i - 1] == '.';
            int         k    = TK_VARIABLE;
            if (after_def) {
                k = TK_FUNCTION;
            } else if (after_class) {
                k = TK_TYPE;
            } else if (!prop && in_list(py_control, w, len)) {
                k = TK_KEYWORD;
            } else if (!prop && in_list(py_storage, w, len)) {
                k = TK_STORAGE;
            } else if (!prop && in_list(py_consts, w, len)) {
                k = TK_STORAGE;
            } else if (next_nonspace(s, n, j) == '(') {
                k = !prop && in_list(py_builtins, w, len) && w[0] >= 'A' && w[0] <= 'Z' ? TK_TYPE : TK_FUNCTION;
            } else if (!prop && in_list(py_builtins, w, len)) {
                k = TK_TYPE;
            } else if (w[0] >= 'A' && w[0] <= 'Z' && !all_caps(w, len)) {
                k = TK_TYPE;
            } else if (all_caps(w, len)) {
                k = TK_CONSTANT;
            }
            after_def   = len == 3 && memcmp(w, "def", 3) == 0;
            after_class = len == 5 && memcmp(w, "class", 5) == 0;
            emit(o, i, len, k);
            i = j;
            continue;
        }
        after_def = after_class = 0;
        if (strchr("()[]{}", c) != NULL) {
            emit(o, i, 1, TK_BRACKET);
            i++;
            continue;
        }
        if (strchr("+-*/%=<>!&|^~:", c) != NULL) {
            emit(o, i, 1, c == ':' ? TK_PUNCT : TK_OPERATOR);
            i++;
            continue;
        }
        emit(o, i, utf8_next(s, n, i) - i, TK_PUNCT);
        i = utf8_next(s, n, i);
    }
}

/* -- Lua ------------------------------------------------------------------------------------------ */

static const char *const lua_control[] = { "if", "then", "else", "elseif", "end", "for", "while", "do", "repeat",
                                           "until", "break", "return", "goto", "in", "and", "or", "not", NULL };
static const char *const lua_storage[] = { "local", "function", "self", NULL };
static const char *const lua_consts[] = { "nil", "true", "false", NULL };
static const char *const lua_libs[] = { "string", "table", "math", "io", "os", "coroutine", "utf8", NULL };

/* [==[ at i: its level, or -1 if it is not one. */
static int long_open(const char *s, int n, int i)
{
    if (i >= n || s[i] != '[') {
        return -1;
    }
    int j = i + 1;
    while (j < n && s[j] == '=') {
        j++;
    }
    return j < n && s[j] == '[' ? j - i - 1 : -1;
}

/* Where ]==] of a level closes, from i, or -1. */
static int long_close(const char *s, int n, int i, int level)
{
    for (; i < n; i++) {
        if (s[i] != ']') {
            continue;
        }
        int j = i + 1, k = 0;
        while (j < n && s[j] == '=') {
            j++, k++;
        }
        if (k == level && j < n && s[j] == ']') {
            return j + 1;
        }
    }
    return -1;
}

static void tok_lua(const char *s, int n, uint32_t *state, out_t *o)
{
    int i = 0;
    if (MODE(*state) == M_LONGCOM || MODE(*state) == M_LONGSTR) {
        const int e = long_close(s, n, 0, (int)AUX(*state));
        const int k = MODE(*state) == M_LONGCOM ? TK_COMMENT : TK_STRING;
        if (e < 0) {
            emit(o, 0, n, k);
            return;
        }
        emit(o, 0, e, k);
        i      = e;
        *state = 0;
    }
    int after_function = 0;
    while (i < n) {
        const unsigned char c = (unsigned char)s[i];
        if (is_space(c)) {
            emit(o, i, 1, TK_TEXT);
            i++;
            continue;
        }
        if (c == '-' && i + 1 < n && s[i + 1] == '-') {
            const int level = long_open(s, n, i + 2);
            if (level >= 0) {
                const int e = long_close(s, n, i + 4 + level, level);
                if (e < 0) {
                    emit(o, i, n - i, TK_COMMENT);
                    *state = STATE(M_LONGCOM, level, 0);
                    return;
                }
                emit(o, i, e - i, TK_COMMENT);
                i = e;
                continue;
            }
            emit(o, i, n - i, TK_COMMENT);
            return;
        }
        const int level = long_open(s, n, i);
        if (level >= 0) {
            const int e = long_close(s, n, i + 2 + level, level);
            if (e < 0) {
                emit(o, i, n - i, TK_STRING);
                *state = STATE(M_LONGSTR, level, 0);
                return;
            }
            emit(o, i, e - i, TK_STRING);
            i = e;
            continue;
        }
        if (c == '"' || c == '\'') {
            int open;
            i = string_run(o, s, n, i, (char)c, 1, &open);
            continue;
        }
        if (is_digit(c)) {
            const int j = number_end(s, n, i);
            emit(o, i, j - i, TK_NUMBER);
            i = j;
            continue;
        }
        if (is_id0(c)) {
            int j = i;
            while (j < n && is_id((unsigned char)s[j])) {
                j++;
            }
            const int   len = j - i;
            const char *w   = s + i;
            int         k   = TK_VARIABLE;
            if (in_list(lua_control, w, len)) {
                k = TK_KEYWORD;
            } else if (in_list(lua_storage, w, len)) {
                k = TK_STORAGE;
            } else if (in_list(lua_consts, w, len)) {
                k = TK_STORAGE;
            } else if (after_function || next_nonspace(s, n, j) == '(' || next_nonspace(s, n, j) == '"' ||
                       next_nonspace(s, n, j) == '{') {
                k = TK_FUNCTION;
            } else if (in_list(lua_libs, w, len)) {
                k = TK_TYPE;
            }
            after_function = len == 8 && memcmp(w, "function", 8) == 0;
            emit(o, i, len, k);
            i = j;
            continue;
        }
        if (c != '.' && c != ':') {
            after_function = 0;
        }
        if (strchr("()[]{}", c) != NULL) {
            emit(o, i, 1, TK_BRACKET);
            i++;
            continue;
        }
        if (strchr("+-*/%^#=<>~", c) != NULL) {
            emit(o, i, 1, TK_OPERATOR);
            i++;
            continue;
        }
        emit(o, i, utf8_next(s, n, i) - i, TK_PUNCT);
        i = utf8_next(s, n, i);
    }
}

/* -- JSON ----------------------------------------------------------------------------------------- */

static void tok_json(const char *s, int n, uint32_t *state, out_t *o)
{
    int i = 0;
    if (MODE(*state) == M_BLOCK) {
        while (i < n && !(s[i] == '*' && i + 1 < n && s[i + 1] == '/')) {
            i++;
        }
        if (i >= n) {
            emit(o, 0, n, TK_COMMENT);
            return;
        }
        i += 2;
        emit(o, 0, i, TK_COMMENT);
        *state = 0;
    }
    while (i < n) {
        const unsigned char c = (unsigned char)s[i];
        if (is_space(c)) {
            emit(o, i, 1, TK_TEXT);
            i++;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            emit(o, i, n - i, TK_COMMENT);
            return;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            int j = i + 2;
            while (j < n && !(s[j] == '*' && j + 1 < n && s[j + 1] == '/')) {
                j++;
            }
            if (j >= n) {
                emit(o, i, n - i, TK_COMMENT);
                *state = M_BLOCK;
                return;
            }
            emit(o, i, j + 2 - i, TK_COMMENT);
            i = j + 2;
            continue;
        }
        if (c == '"') {
            int j = i + 1;
            while (j < n && s[j] != '"') {
                j += s[j] == '\\' ? 2 : 1;
            }
            j = j < n ? j + 1 : n;
            /* A key, when a colon follows. */
            if (next_nonspace(s, n, j) == ':') {
                emit(o, i, j - i, TK_PROPERTY);
                i = j;
            } else {
                int open;
                i = string_run(o, s, n, i, '"', 1, &open);
            }
            continue;
        }
        if (is_digit(c) || c == '-') {
            int j = i + 1;
            while (j < n && (is_digit((unsigned char)s[j]) || strchr(".eE+-", s[j]) != NULL)) {
                j++;
            }
            emit(o, i, j - i, TK_NUMBER);
            i = j;
            continue;
        }
        if (is_id0(c)) {
            int j = i;
            while (j < n && is_id((unsigned char)s[j])) {
                j++;
            }
            const int known = (j - i == 4 && (memcmp(s + i, "true", 4) == 0 || memcmp(s + i, "null", 4) == 0)) ||
                              (j - i == 5 && memcmp(s + i, "false", 5) == 0);
            emit(o, i, j - i, known ? TK_STORAGE : TK_INVALID);
            i = j;
            continue;
        }
        emit(o, i, 1, strchr("[]{}", c) != NULL ? TK_BRACKET : TK_PUNCT);
        i++;
    }
}

/* -- CSS -------------------------------------------------------------------------------------------- */

static void tok_css(const char *s, int n, uint32_t *state, out_t *o)
{
    int      i     = 0;
    int      depth = MODE(*state) == M_CSSBLOCK || (MODE(*state) == M_BLOCK) ? (int)AUX(*state) : 0;
    uint32_t decl  = EMB(*state); /* a bit per depth: declarations there, not selectors */
    if (MODE(*state) == M_BLOCK) {
        while (i < n && !(s[i] == '*' && i + 1 < n && s[i + 1] == '/')) {
            i++;
        }
        if (i >= n) {
            emit(o, 0, n, TK_COMMENT);
            return;
        }
        i += 2;
        emit(o, 0, i, TK_COMMENT);
    }
    int value = 0; /* after a property's colon */
    int at    = 0; /* the selector is an at-rule's */
    while (i < n) {
        const unsigned char c        = (unsigned char)s[i];
        const int           in_decl = depth > 0 && (decl >> (depth - 1)) & 1;
        if (is_space(c)) {
            emit(o, i, 1, TK_TEXT);
            i++;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            int j = i + 2;
            while (j < n && !(s[j] == '*' && j + 1 < n && s[j + 1] == '/')) {
                j++;
            }
            if (j >= n) {
                emit(o, i, n - i, TK_COMMENT);
                *state = STATE(M_BLOCK, depth, decl);
                return;
            }
            emit(o, i, j + 2 - i, TK_COMMENT);
            i = j + 2;
            continue;
        }
        if (c == '{') {
            emit(o, i, 1, TK_BRACKET);
            if (depth < 15) {
                depth++;
                decl = at ? decl & ~(1u << (depth - 1)) : decl | (1u << (depth - 1));
            }
            at = value = 0;
            i++;
            continue;
        }
        if (c == '}') {
            emit(o, i, 1, TK_BRACKET);
            depth = depth > 0 ? depth - 1 : 0;
            value = 0;
            i++;
            continue;
        }
        if (c == '"' || c == '\'') {
            int open;
            i = string_run(o, s, n, i, (char)c, 1, &open);
            continue;
        }
        if (c == '@') {
            int j = i + 1;
            while (j < n && (is_id((unsigned char)s[j]) || s[j] == '-')) {
                j++;
            }
            emit(o, i, j - i, TK_KEYWORD);
            at = !(j - i == 7 && memcmp(s + i, "@import", 7) == 0);
            i  = j;
            continue;
        }
        if (in_decl) {
            if (c == ':' && !value) {
                emit(o, i, 1, TK_PUNCT);
                value = 1;
                i++;
                continue;
            }
            if (c == ';') {
                emit(o, i, 1, TK_PUNCT);
                value = 0;
                i++;
                continue;
            }
            if (!value && (is_id0(c) || c == '-')) {
                int j = i;
                while (j < n && (is_id((unsigned char)s[j]) || s[j] == '-')) {
                    j++;
                }
                emit(o, i, j - i, TK_PROPERTY);
                i = j;
                continue;
            }
            if (value && (is_digit(c) || (c == '.' && i + 1 < n && is_digit((unsigned char)s[i + 1])) ||
                          (c == '-' && i + 1 < n && is_digit((unsigned char)s[i + 1])))) {
                int j = i + 1;
                while (j < n && (is_digit((unsigned char)s[j]) || s[j] == '.')) {
                    j++;
                }
                while (j < n && (is_id((unsigned char)s[j]) || s[j] == '%')) {
                    j++;
                }
                emit(o, i, j - i, TK_NUMBER);
                i = j;
                continue;
            }
            if (value && c == '#') {
                int j = i + 1;
                while (j < n && is_id((unsigned char)s[j])) {
                    j++;
                }
                emit(o, i, j - i, TK_NUMBER);
                i = j;
                continue;
            }
            if (value && (is_id0(c) || c == '-')) {
                int j = i;
                while (j < n && (is_id((unsigned char)s[j]) || s[j] == '-')) {
                    j++;
                }
                const int fn = j < n && s[j] == '(';
                emit(o, i, j - i, fn ? TK_FUNCTION : TK_STRING);
                i = j;
                continue;
            }
            if (c == '!') {
                int j = i + 1;
                while (j < n && is_id((unsigned char)s[j])) {
                    j++;
                }
                emit(o, i, j - i, TK_KEYWORD);
                i = j;
                continue;
            }
            emit(o, i, 1, strchr("()[]", c) != NULL ? TK_BRACKET : TK_PUNCT);
            i++;
            continue;
        }
        /* Selectors. */
        if (is_id0(c) || c == '.' || c == '#' || c == ':' || c == '-' || c == '*' || c == '&') {
            int j = i + 1;
            while (j < n && (is_id((unsigned char)s[j]) || s[j] == '-')) {
                j++;
            }
            emit(o, i, j - i, at ? TK_VARIABLE : TK_LABEL);
            i = j;
            continue;
        }
        emit(o, i, 1, strchr("()[]", c) != NULL ? TK_BRACKET : TK_PUNCT);
        i++;
    }
    *state = depth > 0 ? STATE(M_CSSBLOCK, depth, decl) : 0;
}

/* -- shell -------------------------------------------------------------------------------------------- */

static const char *const sh_control[] = { "if", "then", "else", "elif", "fi", "for", "while", "until", "do",
                                          "done", "case", "esac", "in", "function", "return", "break",
                                          "continue", "select", NULL };
static const char *const sh_builtin[] = { "export", "local", "alias", "unalias", "source", "exit", "set",
                                          "unset", "readonly", "shift", "eval", "exec", "trap", "declare", NULL };

static int sh_variable(out_t *o, const char *s, int n, int i)
{
    int j = i + 1;
    if (j < n && s[j] == '{') {
        while (j < n && s[j] != '}') {
            j++;
        }
        j = j < n ? j + 1 : n;
    } else if (j < n && s[j] == '(') {
        emit(o, i, 2, TK_PUNCT);
        return i + 2;
    } else if (j < n && (strchr("?@#*$!0123456789", s[j]) != NULL)) {
        j++;
    } else {
        while (j < n && is_id((unsigned char)s[j])) {
            j++;
        }
    }
    emit(o, i, j - i, TK_VARIABLE);
    return j;
}

static void tok_shell(const char *s, int n, uint32_t *state, out_t *o)
{
    int i = 0;
    if (MODE(*state) == M_STRING) {
        const char q = (char)AUX(*state);
        int        j = 0, start = 0;
        while (j < n && s[j] != q) {
            if (q == '"' && s[j] == '$') {
                emit(o, start, j - start, TK_STRING);
                j     = sh_variable(o, s, n, j);
                start = j;
                continue;
            }
            j += s[j] == '\\' && q == '"' ? 2 : 1;
        }
        if (j >= n) {
            emit(o, start, n - start, TK_STRING);
            return;
        }
        emit(o, start, j + 1 - start, TK_STRING);
        i      = j + 1;
        *state = 0;
    }
    int command = 1; /* the next word is a command */
    while (i < n) {
        const unsigned char c = (unsigned char)s[i];
        if (is_space(c)) {
            emit(o, i, 1, TK_TEXT);
            i++;
            continue;
        }
        if (c == '#' && (i == 0 || is_space((unsigned char)s[i - 1]))) {
            emit(o, i, n - i, TK_COMMENT);
            return;
        }
        if (c == '"' || c == '\'') {
            int j = i + 1, start = i;
            while (j < n && s[j] != (char)c) {
                if (c == '"' && s[j] == '$') {
                    emit(o, start, j - start, TK_STRING);
                    j     = sh_variable(o, s, n, j);
                    start = j;
                    continue;
                }
                j += s[j] == '\\' && c == '"' ? 2 : 1;
            }
            if (j >= n) {
                emit(o, start, n - start, TK_STRING);
                *state = STATE(M_STRING, c, 0);
                return;
            }
            emit(o, start, j + 1 - start, TK_STRING);
            i       = j + 1;
            command = 0;
            continue;
        }
        if (c == '$') {
            i       = sh_variable(o, s, n, i);
            command = 0;
            continue;
        }
        if (c == ';' || c == '|' || c == '&') {
            int j = i + 1;
            while (j < n && (s[j] == '|' || s[j] == '&' || s[j] == ';')) {
                j++;
            }
            emit(o, i, j - i, TK_OPERATOR);
            i       = j;
            command = 1;
            continue;
        }
        if (c == '>' || c == '<' || c == '=') {
            emit(o, i, 1, TK_OPERATOR);
            i++;
            continue;
        }
        if (strchr("()[]{}", c) != NULL) {
            emit(o, i, 1, TK_BRACKET);
            command = c == '(' || c == '{';
            i++;
            continue;
        }
        int j = i;
        while (j < n && !is_space((unsigned char)s[j]) && strchr(";|&<>()[]{}\"'$=", s[j]) == NULL) {
            j++;
        }
        if (j == i) {
            j = i + 1;
        }
        const char *w   = s + i;
        const int   len = j - i;
        int         k   = TK_TEXT;
        if (in_list(sh_control, w, len)) {
            k       = TK_KEYWORD;
            command = 1;
        } else if (j < n && s[j] == '=' && command) {
            k = TK_VARIABLE; /* NAME=value */
        } else if (command && in_list(sh_builtin, w, len)) {
            k       = TK_STORAGE;
            command = 0;
        } else if (command) {
            k       = TK_FUNCTION;
            command = 0;
        } else if (is_digit((unsigned char)w[0])) {
            k = TK_NUMBER;
        } else if (w[0] == '-') {
            k = TK_CONSTANT;
        }
        emit(o, i, len, k);
        i = j;
    }
}

/* -- Makefiles ----------------------------------------------------------------------------------------- */

static const char *const make_directives[] = { "include", "-include", "sinclude", "ifeq", "ifneq", "ifdef",
                                               "ifndef", "else", "endif", "define", "endef", "export",
                                               "unexport", "override", "vpath", NULL };

static int make_variable(out_t *o, const char *s, int n, int i)
{
    if (i + 1 >= n) {
        emit(o, i, 1, TK_VARIABLE);
        return i + 1;
    }
    const char open = s[i + 1];
    if (open != '(' && open != '{') {
        emit(o, i, 2, TK_VARIABLE);
        return i + 2;
    }
    const char close = open == '(' ? ')' : '}';
    int        j = i + 2, depth = 1;
    int        name_end = j;
    while (name_end < n && is_id((unsigned char)s[name_end])) {
        name_end++;
    }
    const int fn = name_end < n && s[name_end] == ' ';
    emit(o, i, 2, TK_VARIABLE);
    emit(o, i + 2, name_end - i - 2, fn ? TK_FUNCTION : TK_VARIABLE);
    j = name_end;
    int start = j;
    while (j < n && depth > 0) {
        if (s[j] == '$') {
            emit(o, start, j - start, TK_TEXT);
            j     = make_variable(o, s, n, j);
            start = j;
            continue;
        }
        if (s[j] == open) {
            depth++;
        } else if (s[j] == close) {
            depth--;
            if (depth == 0) {
                break;
            }
        }
        j++;
    }
    emit(o, start, j - start, TK_TEXT);
    if (j < n) {
        emit(o, j, 1, TK_VARIABLE);
        j++;
    }
    return j;
}

static void tok_make(const char *s, int n, uint32_t *state, out_t *o)
{
    (void)state;
    if (n > 0 && s[0] == '\t') {
        /* A recipe: the shell's, with make's variables. */
        emit(o, 0, 1, TK_TEXT);
        int i = 1, start = 1;
        while (i < n) {
            if (s[i] == '$') {
                emit(o, start, i - start, TK_TEXT);
                i     = make_variable(o, s, n, i);
                start = i;
                continue;
            }
            if (s[i] == '#' && (i == 1 || is_space((unsigned char)s[i - 1]))) {
                emit(o, start, i - start, TK_TEXT);
                emit(o, i, n - i, TK_COMMENT);
                return;
            }
            i++;
        }
        emit(o, start, n - start, TK_TEXT);
        return;
    }
    int i = 0;
    while (i < n && is_space((unsigned char)s[i])) {
        emit(o, i, 1, TK_TEXT);
        i++;
    }
    if (i < n && s[i] == '#') {
        emit(o, i, n - i, TK_COMMENT);
        return;
    }
    /* A directive, an assignment or a rule: what the first word is followed by. */
    int j = i;
    while (j < n && (is_id((unsigned char)s[j]) || strchr(".-/%$()", s[j]) != NULL)) {
        j++;
    }
    if (in_list(make_directives, s + i, j - i)) {
        emit(o, i, j - i, TK_KEYWORD);
        i = j;
    } else {
        int k = j;
        while (k < n && is_space((unsigned char)s[k])) {
            k++;
        }
        const int assign = k < n && (s[k] == '=' || (k + 1 < n && s[k + 1] == '=' && strchr(":?+!", s[k]) != NULL));
        const int rule   = !assign && memchr(s + i, ':', (size_t)(n - i)) != NULL;
        if (assign) {
            emit(o, i, j - i, TK_VARIABLE);
            i = j;
        } else if (rule) {
            const char *colon = memchr(s + i, ':', (size_t)(n - i));
            const int   end   = (int)(colon - s);
            int         p     = i;
            while (p < end) {
                if (s[p] == '$') {
                    p = make_variable(o, s, end, p);
                    continue;
                }
                int q = p;
                while (q < end && s[q] != '$') {
                    q++;
                }
                emit(o, p, q - p, s[p] == '.' && p == i ? TK_KEYWORD : TK_FUNCTION);
                p = q;
            }
            emit(o, end, 1, TK_OPERATOR);
            i = end + 1;
        }
    }
    while (i < n) {
        if (s[i] == '$') {
            i = make_variable(o, s, n, i);
            continue;
        }
        if (s[i] == '#') {
            emit(o, i, n - i, TK_COMMENT);
            return;
        }
        if ((s[i] == '=' || (strchr(":?+!", s[i]) != NULL && i + 1 < n && s[i + 1] == '='))) {
            const int k = s[i] == '=' ? 1 : 2;
            emit(o, i, k, TK_OPERATOR);
            i += k;
            continue;
        }
        emit(o, i, 1, TK_TEXT);
        i++;
    }
}

/* -- assembly -------------------------------------------------------------------------------------------- */

static int is_register(const char *w, int n)
{
    static const char *const regs[] = {
        "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rsp", "rbp", "eax", "ebx", "ecx", "edx", "esi", "edi", "esp",
        "ebp", "ax", "bx", "cx", "dx", "si", "di", "sp", "bp", "al", "bl", "cl", "dl", "ah", "bh", "ch", "dh",
        "sil", "dil", "spl", "bpl", "rip", "eip", "cs", "ds", "es", "fs", "gs", "ss", "cr0", "cr2", "cr3", "cr4",
        "cr8", "dr0", "dr1", "dr2", "dr3", "dr6", "dr7", NULL,
    };
    if (in_list_ci(regs, w, n)) {
        return 1;
    }
    char l[8];
    if (n >= (int)sizeof(l)) {
        return 0;
    }
    for (int i = 0; i < n; i++) {
        l[i] = (char)lower_c((unsigned char)w[i]);
    }
    l[n] = '\0';
    /* r8 - r15 and their halves; xmm, ymm, st, mm. */
    if (l[0] == 'r' && is_digit((unsigned char)l[1])) {
        int k = 1, v = 0;
        while (k < n && is_digit((unsigned char)l[k])) {
            v = v * 10 + (l[k++] - '0');
        }
        return v >= 8 && v <= 15 && (k == n || (k + 1 == n && strchr("dwb", l[k]) != NULL));
    }
    if ((starts_with(l, "xmm") || starts_with(l, "ymm") || starts_with(l, "zmm")) && n > 3) {
        return is_digit((unsigned char)l[3]);
    }
    return (starts_with(l, "st") || starts_with(l, "mm")) && n == 3 && is_digit((unsigned char)l[2]);
}

static void tok_asm(const char *s, int n, uint32_t *state, out_t *o)
{
    (void)state;
    int i = 0, first = 1;
    while (i < n) {
        const unsigned char c = (unsigned char)s[i];
        if (is_space(c)) {
            emit(o, i, 1, TK_TEXT);
            i++;
            continue;
        }
        if (c == ';' || (c == '#' && first) || (c == '/' && i + 1 < n && s[i + 1] == '/')) {
            emit(o, i, n - i, TK_COMMENT);
            return;
        }
        if (c == '"' || c == '\'' || c == '`') {
            int open;
            i = string_run(o, s, n, i, (char)c, c == '`', &open);
            continue;
        }
        if (c == '%' && i + 1 < n && is_id0((unsigned char)s[i + 1])) {
            int j = i + 1;
            while (j < n && is_id((unsigned char)s[j])) {
                j++;
            }
            emit(o, i, j - i, TK_PREPROC);
            i     = j;
            first = 0;
            continue;
        }
        if (is_digit(c) || (c == '$' && i + 1 < n && is_digit((unsigned char)s[i + 1]))) {
            int j = i + 1;
            while (j < n && is_id((unsigned char)s[j])) {
                j++;
            }
            emit(o, i, j - i, TK_NUMBER);
            i = j;
            continue;
        }
        if (is_id0(c) || c == '.' || c == '@') {
            int j = i + 1;
            while (j < n && (is_id((unsigned char)s[j]) || s[j] == '.' || s[j] == '@')) {
                j++;
            }
            const char *w   = s + i;
            const int   len = j - i;
            int         k   = TK_TEXT;
            static const char *const directives[] = {
                "section", "segment", "global", "extern", "bits", "org", "align", "db", "dw", "dd", "dq", "dt",
                "resb", "resw", "resd", "resq", "times", "equ", "default", "cpu", "use16", "use32", "use64",
                "struc", "endstruc", "istruc", "iend", "at", NULL,
            };
            static const char *const sizes[] = { "byte", "word", "dword", "qword", "tword", "oword", "yword",
                                                 "ptr", "near", "far", "short", "rel", NULL };
            if (j < n && s[j] == ':') {
                k = TK_FUNCTION; /* a label */
                j++;
            } else if (w[0] == '.' && first) {
                k = TK_KEYWORD;
            } else if (in_list_ci(directives, w, len)) {
                k = TK_KEYWORD;
            } else if (in_list_ci(sizes, w, len)) {
                k = TK_TYPE;
            } else if (is_register(w, len)) {
                k = TK_STORAGE;
            } else if (first) {
                k = TK_KEYWORD; /* the instruction */
            } else if (w[0] == '.') {
                k = TK_FUNCTION;
            } else {
                k = TK_VARIABLE;
            }
            if (k != TK_FUNCTION || j > n || s[j - 1] != ':') {
                first = 0;
            }
            emit(o, i, j - i, k);
            i = j;
            continue;
        }
        if (strchr("()[]{}", c) != NULL) {
            emit(o, i, 1, TK_BRACKET);
            i++;
            continue;
        }
        emit(o, i, 1, strchr("+-*/%<>&|^~=", c) != NULL ? TK_OPERATOR : TK_PUNCT);
        i++;
    }
}

/* -- HTML --------------------------------------------------------------------------------------------------- */

static void tok_any(int lang, const char *s, int n, uint32_t *state, out_t *o);

/* Into a tag: its name, attributes, values, to its > - which may not be on
 * this line. Returns where it ended; sets *script or *style for what the
 * tag opens. */
static int html_tag(out_t *o, const char *s, int n, int i, uint32_t *state, int *opens)
{
    while (i < n) {
        const unsigned char c = (unsigned char)s[i];
        if (is_space(c)) {
            emit(o, i, 1, TK_TEXT);
            i++;
            continue;
        }
        if (c == '>' || (c == '/' && i + 1 < n && s[i + 1] == '>')) {
            const int k = c == '>' ? 1 : 2;
            emit(o, i, k, TK_PUNCT);
            *state = 0;
            return i + k;
        }
        if (c == '"' || c == '\'') {
            int open;
            i = string_run(o, s, n, i, (char)c, 0, &open);
            continue;
        }
        if (c == '=') {
            emit(o, i, 1, TK_PUNCT);
            i++;
            continue;
        }
        int j = i;
        while (j < n && !is_space((unsigned char)s[j]) && strchr("=>\"'/", s[j]) == NULL) {
            j++;
        }
        if (j == i) {
            j = i + 1;
        }
        emit(o, i, j - i, TK_ATTR);
        i = j;
    }
    *state = STATE(M_TAG, *opens, 0);
    return n;
}

static int find_ci(const char *s, int n, int from, const char *what)
{
    const int k = (int)strlen(what);
    for (int i = from; i + k <= n; i++) {
        int j = 0;
        while (j < k && lower_c((unsigned char)s[i + j]) == what[j]) {
            j++;
        }
        if (j == k) {
            return i;
        }
    }
    return -1;
}

static void tok_html(const char *s, int n, uint32_t *state, out_t *o)
{
    int i = 0;
    for (;;) {
        const int mode = MODE(*state);
        if (mode == M_HCOMMENT) {
            const int e = find_ci(s, n, i, "-->");
            if (e < 0) {
                emit(o, i, n - i, TK_COMMENT);
                return;
            }
            emit(o, i, e + 3 - i, TK_COMMENT);
            i      = e + 3;
            *state = 0;
            continue;
        }
        if (mode == M_TAG) {
            int opens = (int)AUX(*state);
            i         = html_tag(o, s, n, i, state, &opens);
            if (MODE(*state) == M_TAG) {
                return;
            }
            if (opens == 1 || opens == 2) {
                *state = STATE(opens == 1 ? M_SCRIPT : M_STYLE, 0, 0);
            }
            continue;
        }
        if (mode == M_SCRIPT || mode == M_STYLE) {
            const int e   = find_ci(s, n, i, mode == M_SCRIPT ? "</script" : "</style");
            const int end = e < 0 ? n : e;
            uint32_t  sub = EMB(*state);
            out_t     part = { o->t + o->n, 0, o->max - o->n, end - i, 0 };
            tok_any(mode == M_SCRIPT ? LANG_JS : LANG_CSS, s + i, end - i, &sub, &part);
            for (int k = 0; k < part.n; k++) {
                part.t[k].x = (uint16_t)(part.t[k].x + i);
            }
            o->n += part.n;
            if (e < 0) {
                *state = STATE(mode, 0, sub & 0xFFFF);
                return;
            }
            i      = e;
            *state = 0;
            continue;
        }
        break;
    }
    while (i < n) {
        const unsigned char c = (unsigned char)s[i];
        if (c == '<' && i + 3 < n && s[i + 1] == '!' && s[i + 2] == '-' && s[i + 3] == '-') {
            const int e = find_ci(s, n, i + 4, "-->");
            if (e < 0) {
                emit(o, i, n - i, TK_COMMENT);
                *state = M_HCOMMENT;
                return;
            }
            emit(o, i, e + 3 - i, TK_COMMENT);
            i = e + 3;
            continue;
        }
        if (c == '<' && i + 1 < n && (is_id0((unsigned char)s[i + 1]) || s[i + 1] == '/' || s[i + 1] == '!')) {
            int j = i + 1;
            if (s[j] == '/' || s[j] == '!') {
                j++;
            }
            emit(o, i, j - i, TK_PUNCT);
            int e = j;
            while (e < n && (is_id((unsigned char)s[e]) || s[e] == '-' || s[e] == ':')) {
                e++;
            }
            emit(o, j, e - j, TK_TAG);
            int opens = 0;
            if (s[i + 1] != '/') {
                if (e - j == 6 && find_ci(s, e, j, "script") == j) {
                    opens = 1;
                } else if (e - j == 5 && find_ci(s, e, j, "style") == j) {
                    opens = 2;
                }
            }
            i = html_tag(o, s, n, e, state, &opens);
            if (MODE(*state) == M_TAG) {
                return;
            }
            if (opens) {
                *state = STATE(opens == 1 ? M_SCRIPT : M_STYLE, 0, 0);
                /* the rest of the line is the script's */
                const int e2  = find_ci(s, n, i, opens == 1 ? "</script" : "</style");
                const int end = e2 < 0 ? n : e2;
                uint32_t  sub = 0;
                out_t     part = { o->t + o->n, 0, o->max - o->n, end - i, 0 };
                tok_any(opens == 1 ? LANG_JS : LANG_CSS, s + i, end - i, &sub, &part);
                for (int k = 0; k < part.n; k++) {
                    part.t[k].x = (uint16_t)(part.t[k].x + i);
                }
                o->n += part.n;
                if (e2 < 0) {
                    *state = STATE(opens == 1 ? M_SCRIPT : M_STYLE, 0, sub & 0xFFFF);
                    return;
                }
                *state = 0;
                i      = e2;
            }
            continue;
        }
        if (c == '&') {
            int j = i + 1;
            while (j < n && j - i < 10 && (is_id((unsigned char)s[j]) || s[j] == '#')) {
                j++;
            }
            if (j < n && s[j] == ';') {
                emit(o, i, j + 1 - i, TK_ESCAPE);
                i = j + 1;
                continue;
            }
        }
        emit(o, i, utf8_next(s, n, i) - i, TK_TEXT);
        i = utf8_next(s, n, i);
    }
}

/* -- Markdown ------------------------------------------------------------------------------------------------- */

static void md_inline(out_t *o, const char *s, int n, int i, int base)
{
    while (i < n) {
        const char c = s[i];
        if (c == '`') {
            int j = i + 1;
            while (j < n && s[j] != '`') {
                j++;
            }
            if (j < n) {
                emit(o, i, j + 1 - i, TK_CODE);
                i = j + 1;
                continue;
            }
        }
        if ((c == '*' || c == '_') && i + 1 < n && s[i + 1] == c) {
            int j = i + 2;
            while (j + 1 < n && !(s[j] == c && s[j + 1] == c)) {
                j++;
            }
            if (j + 1 < n && j > i + 2) {
                emit(o, i, j + 2 - i, TK_STRONG);
                i = j + 2;
                continue;
            }
        }
        if ((c == '*' || c == '_') && i + 1 < n && s[i + 1] != ' ' && (c == '*' || i == 0 || !is_id((unsigned char)s[i - 1]))) {
            int j = i + 1;
            while (j < n && s[j] != c) {
                j++;
            }
            if (j < n && j > i + 1) {
                emit(o, i, j + 1 - i, TK_EMPH);
                i = j + 1;
                continue;
            }
        }
        if (c == '[') {
            int j = i + 1;
            while (j < n && s[j] != ']') {
                j++;
            }
            if (j + 1 < n && s[j + 1] == '(') {
                int e = j + 2;
                while (e < n && s[e] != ')') {
                    e++;
                }
                emit(o, i, 1, TK_PUNCT);
                emit(o, i + 1, j - i - 1, TK_LINK);
                emit(o, j, 2, TK_PUNCT);
                emit(o, j + 2, e - j - 2, TK_STRING);
                if (e < n) {
                    emit(o, e, 1, TK_PUNCT);
                    e++;
                }
                i = e;
                continue;
            }
        }
        if (c == '<' && i + 4 < n && (starts_with(s + i, "<http") || starts_with(s + i, "<!--"))) {
            int j = i;
            while (j < n && s[j] != '>') {
                j++;
            }
            emit(o, i, (j < n ? j + 1 : n) - i, s[i + 1] == '!' ? TK_COMMENT : TK_LINK);
            i = j < n ? j + 1 : n;
            continue;
        }
        emit(o, i, utf8_next(s, n, i) - i, base);
        i = utf8_next(s, n, i);
    }
}

static void tok_md(const char *s, int n, uint32_t *state, out_t *o)
{
    int k = 0;
    while (k < n && k < 4 && s[k] == ' ') {
        k++;
    }
    const int fence = k + 2 < n && ((s[k] == '`' && s[k + 1] == '`' && s[k + 2] == '`') ||
                                    (s[k] == '~' && s[k + 1] == '~' && s[k + 2] == '~'));
    if (MODE(*state) == M_FENCE) {
        if (fence) {
            emit(o, 0, n, TK_PUNCT);
            *state = 0;
            return;
        }
        const int lang = (int)AUX(*state) - 1;
        if (lang <= 0 || lang >= LANG_COUNT) {
            emit(o, 0, n, TK_CODE);
            return;
        }
        uint32_t sub = EMB(*state);
        tok_any(lang, s, n, &sub, o);
        *state = STATE(M_FENCE, lang + 1, sub & 0xFFFF);
        return;
    }
    if (fence) {
        int j = k + 3;
        while (j < n && (s[j] == '`' || s[j] == '~')) {
            j++;
        }
        emit(o, 0, j, TK_PUNCT);
        int e = j;
        while (e < n && !is_space((unsigned char)s[e]) && s[e] != '{') {
            e++;
        }
        char id[24];
        const int len = e - j < (int)sizeof(id) - 1 ? e - j : (int)sizeof(id) - 1;
        for (int q = 0; q < len; q++) {
            id[q] = (char)lower_c((unsigned char)s[j + q]);
        }
        id[len] = '\0';
        emit(o, j, n - j, TK_STRING);
        const int lang = len > 0 ? lang_by_id(id) : -1;
        *state = STATE(M_FENCE, lang > 0 ? lang + 1 : 0, 0);
        return;
    }
    if (k < n && s[k] == '#') {
        int j = k;
        while (j < n && s[j] == '#') {
            j++;
        }
        if (j == n || s[j] == ' ') {
            emit(o, 0, n, TK_HEADING);
            return;
        }
    }
    if (k < n && s[k] == '>') {
        emit(o, 0, k + 1, TK_PUNCT);
        md_inline(o, s, n, k + 1, TK_COMMENT);
        return;
    }
    /* A rule: three or more of - * _ alone. */
    int marks = 0, other = 0;
    for (int j = k; j < n; j++) {
        if (s[j] == '-' || s[j] == '*' || s[j] == '_') {
            marks++;
        } else if (s[j] != ' ') {
            other++;
        }
    }
    if (marks >= 3 && other == 0) {
        emit(o, 0, n, TK_PUNCT);
        return;
    }
    emit(o, 0, k, TK_TEXT);
    int i = k;
    if (k + 1 < n && (s[k] == '-' || s[k] == '*' || s[k] == '+') && s[k + 1] == ' ') {
        emit(o, k, 1, TK_STORAGE);
        i = k + 1;
    } else {
        int j = k;
        while (j < n && is_digit((unsigned char)s[j])) {
            j++;
        }
        if (j > k && j + 1 < n && (s[j] == '.' || s[j] == ')') && s[j + 1] == ' ') {
            emit(o, k, j + 1 - k, TK_STORAGE);
            i = j + 1;
        }
    }
    md_inline(o, s, n, i, TK_TEXT);
}

/* -- plain ---------------------------------------------------------------------------------------------------- */

static void tok_plain(const char *s, int n, out_t *o)
{
    emit(o, 0, n, TK_TEXT);
    (void)s;
}

static void tok_any(int lang, const char *s, int n, uint32_t *state, out_t *o)
{
    switch (lang) {
    case LANG_C: tok_c(s, n, state, o); break;
    case LANG_JS: tok_js(s, n, state, o, 0); break;
    case LANG_TS: tok_js(s, n, state, o, 1); break;
    case LANG_PYTHON: tok_py(s, n, state, o); break;
    case LANG_LUA: tok_lua(s, n, state, o); break;
    case LANG_JSON: tok_json(s, n, state, o); break;
    case LANG_CSS: tok_css(s, n, state, o); break;
    case LANG_SHELL: tok_shell(s, n, state, o); break;
    case LANG_MAKE: tok_make(s, n, state, o); break;
    case LANG_ASM: tok_asm(s, n, state, o); break;
    case LANG_HTML: tok_html(s, n, state, o); break;
    case LANG_MARKDOWN: tok_md(s, n, state, o); break;
    default: tok_plain(s, n, o); break;
    }
    finish(o);
}

int lang_tokenize(int lang, const char *s, int n, uint32_t *state, tok_t *t, int max)
{
    out_t o = { t, 0, max, n, TK_TEXT };
    if (n <= 0) {
        /* An empty line ends what a line cannot carry on over a blank. */
        if (lang == LANG_C && MODE(*state) == M_STRING) {
            *state = 0;
        }
        return 0;
    }
    tok_any(lang, s, n, state, &o);
    return o.n;
}
