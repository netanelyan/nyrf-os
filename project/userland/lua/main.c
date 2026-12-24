/* lua: the interpreter's command.
 *
 *   lua                    a prompt, when the terminal is fd 0; else the program on fd 0
 *   lua file.lua args...   the file, with args in `arg` and in ...
 *   lua -e 'code'          the code; -l name requires a module first
 *   lua -i file.lua        the file, then the prompt
 *   lua -                  the program on fd 0
 *
 * An error nothing caught is printed as the reference interpreter prints
 * it - "lua: file.lua:3: message" and a stack traceback - on fd 2, and
 * the status is 1; an editor can find the file and line in it.
 *
 * At the prompt a line is first tried as an expression (return <line>),
 * so 1 + 2 prints 3; a line that is not yet a whole statement - the
 * error ends at <eof> - is continued on the next with ">> ". Lines come
 * from plat_readline, which on nyrf edits them and keeps their history.
 *
 * Output is buffered here, once for print, io.write and io.stdout: on the
 * terminal it goes out at each newline, otherwise when the buffer fills,
 * and always before input is read, before a key is waited for, and at the
 * end. */

#include "lua.h"

int  lua_loadbuffer(lua_State *L, const char *src, size_t len, const char *name, const Value *env, LClosure **out);
int  lua_loadfile(lua_State *L, const char *path, const Value *env, LClosure **out);
long lua_readfile(const char *path, char **out);

/* -- output -- */

static char   obuf[8192];
static size_t on;
int           out_tty;

void out_flush(void)
{
    size_t done = 0;
    while (done < on) {
        const long w = plat_write(1, obuf + done, on - done);
        if (w <= 0) {
            break;
        }
        done += (size_t)w;
    }
    on = 0;
}

void out_write(int fd, const char *s, size_t n)
{
    if (fd != 1) {
        out_flush();
        plat_write(fd, s, n);
        return;
    }
    if (n > sizeof(obuf) / 2) {
        out_flush();
        plat_write(1, s, n);
        return;
    }
    if (on + n > sizeof(obuf)) {
        out_flush();
    }
    memcpy(obuf + on, s, n);
    on += n;
    if (out_tty) {
        for (size_t i = 0; i < n; i++) {
            if (s[i] == '\n') {
                out_flush();
                break;
            }
        }
    }
}

static void err_write(const char *s)
{
    out_flush();
    plat_write(2, s, strlen(s));
}

/* -- running -- */

/* The message handler of an uncaught error: the message, made a string, and the traceback. */
static int msghandler(lua_State *L)
{
    const Value *m = luaL_arg(L, 1);
    String      *s;
    if (m->tt == T_STR) {
        s = strv(m);
    } else {
        const Value tm = luaT_gettm(m, TM_TOSTRING);
        if (tm.tt != T_NIL) {
            s = luaV_tostring(L, *m);
        } else if (isnum(m)) {
            s = luaV_tostring(L, *m);
        } else {
            char t[100];
            snprintf(t, sizeof(t), "(error object is a %s value)", luaO_typename(m->tt));
            s = luaS_new(t);
        }
    }
    char  *out;
    size_t n;
    luaG_traceback(L, L, s->s, 1, &out, &n);
    lua_pushlstr(L, out, n);
    mem_free(out);
    return 1;
}

static int at_prompt; /* errors at the prompt are not prefixed with the program's name */

static void report(lua_State *L)
{
    const Value e = L->errval;
    String     *s = e.tt == T_STR ? strv(&e) : NULL;
    if (!at_prompt) {
        err_write("lua: ");
    }
    if (s != NULL) {
        out_flush();
        plat_write(2, s->s, s->len);
    } else {
        char t[100];
        snprintf(t, sizeof(t), "(error object is a %s value)", luaO_typename(e.tt));
        err_write(t);
    }
    err_write("\n");
}

/* The function at index fi, with the arguments after it, called with the
 * traceback handler: 0, or 1 after the error was reported. */
static int docall(lua_State *L, int fi, int nresults)
{
    const Value h = (Value){ { .f = msghandler }, T_CFN };
    if (luaD_pcall(L, fi, nresults, h) != 0) {
        L->errval = L->stack[fi];
        L->top    = fi;
        report(L);
        return 1;
    }
    return 0;
}

static int dochunk(lua_State *L, const char *src, size_t len, const char *name)
{
    LClosure *cl;
    if (lua_loadbuffer(L, src, len, name, NULL, &cl) != 0) {
        report(L);
        return 1;
    }
    const int fi = L->top;
    lua_push(L, vobj(T_LCL, cl));
    const int r = docall(L, fi, 0);
    L->top      = fi;
    return r;
}

static int dorequire(lua_State *L, const char *name)
{
    const int fi = L->top;
    lua_push(L, luaH_getstr(G.globals, luaS_new("require")));
    lua_pushstr(L, name);
    if (docall(L, fi, 1) != 0) {
        return 1;
    }
    const Value r = L->stack[fi];
    luaH_setstr(L, G.globals, luaS_new(name), &r);
    L->top = fi;
    return 0;
}

static int doscript(lua_State *L, const char *path, char **args, int nargs)
{
    LClosure *cl;
    int       r;
    if (strcmp(path, "-") == 0) {
        Buf  b = { 0 };
        char chunk[4096];
        long n;
        while ((n = plat_read(0, chunk, sizeof(chunk))) > 0) {
            buf_add(&b, chunk, (size_t)n);
        }
        r = lua_loadbuffer(L, b.p != NULL ? b.p : "", b.n, "=stdin", NULL, &cl);
        buf_free(&b);
    } else {
        r = lua_loadfile(L, path, NULL, &cl);
    }
    if (r != 0) {
        report(L);
        return 1;
    }
    const int fi = L->top;
    lua_push(L, vobj(T_LCL, cl));
    for (int i = 0; i < nargs; i++) {
        lua_pushstr(L, args[i]);
    }
    r      = docall(L, fi, 0);
    L->top = fi;
    return r;
}

/* -- the prompt -- */

static int incomplete(lua_State *L)
{
    if (L->errval.tt != T_STR) {
        return 0;
    }
    const String *s = strv(&L->errval);
    return s->len >= 5 && memcmp(s->s + s->len - 5, "<eof>", 5) == 0;
}

static void print_results(lua_State *L, int fi)
{
    const int n = L->top - fi;
    if (n <= 0) {
        return;
    }
    /* print(...) with the results as its arguments */
    luaD_checkstack(L, 1);
    for (int i = L->top; i > fi; i--) {
        L->stack[i] = L->stack[i - 1];
    }
    L->stack[fi] = luaH_getstr(G.globals, luaS_new("print"));
    L->top++;
    if (L->stack[fi].tt == T_NIL) {
        L->top = fi;
        return;
    }
    docall(L, fi, 0);
}

static void repl(lua_State *L)
{
    char line[4096];
    Buf  chunk = { 0 };
    at_prompt  = 1;
    for (;;) {
        const char *prompt = chunk.n == 0 ? "> " : ">> ";
        out_write(1, prompt, strlen(prompt));
        out_flush();
        const int n = plat_readline("", line, sizeof(line));
        if (n < 0) {
            if (chunk.n > 0) {
                buf_free(&chunk);
                continue;
            }
            out_write(1, "\n", 1);
            break;
        }
        if (chunk.n == 0) {
            const char *l = line;
            if (l[0] == '=') {
                l++;
            }
            /* an expression first */
            Buf e = { 0 };
            buf_addstr(&e, "return ");
            buf_addstr(&e, l);
            LClosure *cl;
            if (lua_loadbuffer(L, e.p, e.n, "=stdin", NULL, &cl) == 0) {
                buf_free(&e);
                const int fi = L->top;
                lua_push(L, vobj(T_LCL, cl));
                if (docall(L, fi, LUA_MULTRET) == 0) {
                    print_results(L, fi);
                }
                L->top = fi;
                out_flush();
                continue;
            }
            buf_free(&e);
        }
        if (chunk.n > 0) {
            buf_addc(&chunk, '\n');
        }
        buf_addstr(&chunk, line);
        LClosure *cl;
        if (lua_loadbuffer(L, chunk.p, chunk.n, "=stdin", NULL, &cl) != 0) {
            if (incomplete(L)) {
                continue;
            }
            report(L);
            buf_free(&chunk);
            continue;
        }
        buf_free(&chunk);
        const int fi = L->top;
        lua_push(L, vobj(T_LCL, cl));
        if (docall(L, fi, LUA_MULTRET) == 0) {
            print_results(L, fi);
        }
        L->top = fi;
        out_flush();
    }
}

/* -- main -- */

static void set_script_dir(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (slash == NULL) {
        G.script_dir = NULL;
        return;
    }
    const size_t n = slash == path ? 1 : (size_t)(slash - path);
    static char  dir[512];
    if (n >= sizeof(dir)) {
        return;
    }
    memcpy(dir, path, n);
    dir[n]       = '\0';
    G.script_dir = dir;
}

static void usage(void)
{
    err_write("usage: lua [-e code] [-l name] [-i] [-v] [script [args]]\n");
}

int main(int argc, char **argv)
{
    int stack_top;
    out_tty = plat_isatty(1);
    /* the script, found before the libraries are opened, for package.path */
    int script = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] != '-' || strcmp(argv[i], "-") == 0) {
            script = i;
            break;
        }
        if (strcmp(argv[i], "--") == 0) {
            script = i + 1 < argc ? i + 1 : 0;
            break;
        }
        if ((strcmp(argv[i], "-e") == 0 || strcmp(argv[i], "-l") == 0) && i + 1 < argc) {
            i++;
        }
    }
    if (script > 0 && strcmp(argv[script], "-") != 0) {
        set_script_dir(argv[script]);
    }
    luaE_init(&stack_top);
    lua_State *L = G.mainthread;
    luaopen_base(L);
    luaopen_string(L);
    luaopen_table(L);
    luaopen_math(L);
    luaopen_io(L);
    luaopen_os(L);
    luaopen_utf8(L);
    luaopen_nyrf(L);

    /* arg: the script at 0, its arguments after, the interpreter and options before */
    Table *arg = luaH_new(argc, 2);
    const int at = script > 0 ? script : argc;
    for (int i = 0; i < argc; i++) {
        const Value s = vobj(T_STR, luaS_new(argv[i]));
        luaH_setint(L, arg, i - at, &s);
    }
    const Value av = vobj(T_TABLE, arg);
    luaH_setstr(L, G.globals, luaS_new("arg"), &av);

    int status = 0, interactive = 0, ran = 0, version = 0;
    for (int i = 1; i < argc && (script == 0 || i < script); i++) {
        const char *a = argv[i];
        if (strcmp(a, "--") == 0) {
            break;
        } else if (strcmp(a, "-e") == 0) {
            if (i + 1 >= argc) {
                usage();
                return 1;
            }
            ran = 1;
            if (dochunk(L, argv[i + 1], strlen(argv[i + 1]), "=(command line)") != 0) {
                out_flush();
                return 1;
            }
            i++;
        } else if (strcmp(a, "-l") == 0) {
            if (i + 1 >= argc) {
                usage();
                return 1;
            }
            if (dorequire(L, argv[i + 1]) != 0) {
                out_flush();
                return 1;
            }
            i++;
        } else if (strcmp(a, "-i") == 0) {
            interactive = 1;
        } else if (strcmp(a, "-v") == 0) {
            version = 1;
        } else if (strcmp(a, "-") != 0) {
            err_write("lua: unrecognized option '");
            err_write(a);
            err_write("'\n");
            usage();
            return 1;
        }
    }
    if (version) {
        out_write(1, "Lua 5.4 (nyrf's own)\n", 21);
    }
    if (script > 0) {
        status = doscript(L, argv[script], argv + script + 1, argc - script - 1);
        ran    = 1;
    }
    if (interactive || (!ran && !version)) {
        if (plat_isatty(0) || interactive) {
            if (!ran) {
                out_write(1, "Lua 5.4 on nyrf - our own interpreter. Ctrl+D leaves.\n", 54);
                out_flush();
            }
            repl(L);
        } else {
            status = doscript(L, "-", NULL, 0);
        }
    }
    out_flush();
    return status;
}
