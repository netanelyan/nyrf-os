/* python: nyrf's Python 3.
 *
 *   python                 the interactive prompt (>>> and ...), or the
 *                          program on fd 0 when that is a pipe or a file
 *   python file.py args    the file, with sys.argv = [file.py, args...]
 *   python -c 'code' args  the code
 *   python -m module args  the module, as __main__
 *
 * An exception nothing caught prints its traceback in CPython's form (file,
 * line, the line's text) and the status is 1; SystemExit gives its code.
 * At the prompt a line that starts a block - it ends with ':' or is a
 * decorator - is continued until an empty line, as in CPython; a line left
 * open (a bracket, a string) is continued until it closes. Lines come from
 * plat_readline, which on nyrf edits them and keeps their history.
 *
 * Here too is the collector's side of the interpreter: what its roots are
 * (every built-in type, the interned names, the modules, the running
 * frames and exceptions), how an object is traced (its type's trace slot)
 * and what happens when memory runs out (MemoryError at the next safe
 * point). */

#include "py.h"

extern void object_init(void);
extern void object_trace_static(Type *t);
extern void str_trace_interned(void);
extern void list_trace_static(void);
extern void exc_trace_static(void);
extern void modules_trace_static(void);
extern void repr_trace_stack(void);
extern void compile_init(void);
extern V    read_source(V path);
extern int  parse_incomplete;

int interactive;

/* -- the collector's hooks ----------------------------------------------------------------------- */

static Type **static_types;
static int    nstatic, capstatic;
static V      main_module;

void register_static_type(Type *t)
{
    if (nstatic == capstatic) {
        capstatic    = capstatic ? capstatic * 2 : 128;
        static_types = realloc(static_types, sizeof(Type *) * (size_t)capstatic);
    }
    static_types[nstatic++] = t;
}

static void roots(void)
{
    for (int i = 0; i < nstatic; i++) {
        gc_mark((V)static_types[i]);
        object_trace_static(static_types[i]);
    }
    str_trace_interned();
    list_trace_static();
    exc_trace_static();
    modules_trace_static();
    repr_trace_stack();
    gc_mark(builtins_dict);
    gc_mark(sys_modules);
    gc_mark(sys_dict);
    gc_mark((V)ts.frame);
    gc_mark(ts.exc);
    gc_mark(ts.handled);
    gc_mark(main_module);
    gc_mark(main_dir);
}

static void trace(void *o)
{
    Obj  *ob = o;
    Type *t  = ob->type;
    gc_mark((V)t);
    if (t->trace != NULL) {
        t->trace((V)ob);
    }
}

static void finalize(void *o)
{
    Obj  *ob = o;
    Type *t  = ob->type;
    if (t != NULL && t->finalize != NULL) {
        t->finalize((V)ob);
    }
}

static void oom(void)
{
    ts.pending_memory = 1;
}

static const gc_hooks_t hooks = { roots, trace, finalize, NULL, oom };

/* -- running ------------------------------------------------------------------------------------- */

static int exit_status(V e)
{
    if (isinstance_(e, Exc_SystemExit)) {
        Tuple *a    = AS_TUPLE(((Exc *)e)->args);
        V      code = a->n == 0 ? None : a->n == 1 ? a->items[0] : (V)a;
        if (code == None) {
            return 0;
        }
        int64_t c;
        if (IS_INTLIKE(code) && int_to_i64(index_(code), &c)) {
            return (int)(c & 0xFF);
        }
        V s = str_(code);
        stdout_flush();
        if (s != NULL) {
            plat_write(2, AS_STR(s)->s, (size_t)AS_STR(s)->len);
            plat_write(2, "\n", 1);
        }
        return 1;
    }
    print_exception(e);
    return 1;
}

/* Run code in __main__: 0, or the status to end with. */
static int run_code(V code)
{
    V d = ((Module *)main_module)->dict;
    V r = eval_code((Code *)code, d, d);
    if (r == NULL) {
        V e = err_fetch();
        return e != NULL ? exit_status(e) : 1;
    }
    return 0;
}

static int run_source(const char *src, int64_t n, V filename, V src_obj)
{
    V code = compile_source(src, n, filename, MODE_EXEC, src_obj);
    if (code == NULL) {
        V e = err_fetch();
        print_exception(e);
        return 1;
    }
    return run_code(code);
}

static V make_main(V file)
{
    V m = module_new(str_intern("__main__"));
    V d = ((Module *)m)->dict;
    dict_set(d, s___builtins__, builtins_dict);
    dict_set(d, s___package__, None);
    if (file != NULL) {
        dict_set(d, s___file__, file);
    }
    dict_set(sys_modules, str_intern("__main__"), m);
    return m;
}

/* Does the text start a block, so that the prompt waits for an empty line? */
static int starts_block(const char *line)
{
    const char *p = line;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p == '@') {
        return 1;
    }
    /* The last character that is not a space or in a comment. */
    int  last = 0, q = 0;
    for (const char *s = p; *s != '\0'; s++) {
        if (q) {
            if (*s == '\\') {
                s++;
                if (*s == '\0') {
                    break;
                }
                continue;
            }
            if (*s == q) {
                q = 0;
            }
            last = *s;
            continue;
        }
        if (*s == '#') {
            break;
        }
        if (*s == '\'' || *s == '"') {
            q = *s;
        }
        if (*s != ' ' && *s != '\t') {
            last = *s;
        }
    }
    return last == ':';
}

static void repl(void)
{
    interactive = 1;
    char banner[160];
    int  n = snprintf(banner, sizeof(banner),
                      "Python 3.14.0 (nyrf) - nyrf's own Python\nType \"help\", \"copyright\", \"credits\" or "
                      "\"license\" for more information.\n");
    plat_write(1, banner, (size_t)n);
    SB  buf;
    int block = 0;
    sb_init(&buf);
    for (;;) {
        char line[4096];
        stdout_flush();
        int len = plat_readline(buf.n == 0 ? ">>> " : "... ", line, sizeof(line));
        if (len < 0) {
            if (buf.n > 0) {
                buf.n = 0;
                block = 0;
                plat_write(1, "\n", 1);
                continue;
            }
            plat_write(1, "\n", 1);
            break;
        }
        if (buf.n == 0) {
            int blank = 1;
            for (int i = 0; i < len; i++) {
                blank &= line[i] == ' ' || line[i] == '\t';
            }
            if (blank) {
                continue;
            }
            block = starts_block(line);
        }
        sb_add(&buf, line, len);
        sb_addc(&buf, '\n');
        if (block && len > 0) {
            continue;
        }
        V src  = str_new(buf.p, buf.n);
        V code = compile_source(buf.p, buf.n, str_intern("<stdin>"), MODE_SINGLE, src);
        if (code == NULL && parse_incomplete && len > 0) {
            err_clear();
            continue;
        }
        buf.n = 0;
        block = 0;
        if (code == NULL) {
            print_exception(err_fetch());
            continue;
        }
        V d = ((Module *)main_module)->dict;
        V r = eval_code((Code *)code, d, d);
        if (r == NULL) {
            V e = err_fetch();
            if (e != NULL && isinstance_(e, Exc_SystemExit)) {
                stdout_flush();
                plat_exit(exit_status(e));
            }
            if (e != NULL) {
                print_exception(e);
            }
        }
    }
    sb_free(&buf);
}

static V dir_of(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (slash == NULL) {
        return str_new("", 0);
    }
    if (slash == path) {
        return str_intern("/");
    }
    return str_new(path, slash - path);
}

static void usage(void)
{
    const char *u = "usage: python [-c cmd | -m mod | file | -] [arg] ...\n";
    plat_write(2, u, strlen(u));
}

int main(int argc, char **argv)
{
    int base;
    gc_init(&hooks, &base);
    object_init();
    sys_modules = dict_new();
    str_init();
    num_init();
    list_init();
    dict_init();
    builtins_init();
    exc_init();
    vm_init();
    compile_init();
    modules_init();

    int         i      = 1;
    const char *cmd    = NULL, *modname = NULL, *file = NULL;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            cmd = argv[i + 1];
            i += 2;
            break;
        }
        if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
            modname = argv[i + 1];
            i += 2;
            break;
        }
        if (strcmp(argv[i], "-V") == 0 || strcmp(argv[i], "--version") == 0) {
            const char *v = "Python 3.14.0 (nyrf)\n";
            plat_write(1, v, strlen(v));
            return 0;
        }
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        }
        if (strcmp(argv[i], "-u") == 0 || strcmp(argv[i], "-B") == 0 || strcmp(argv[i], "-E") == 0 ||
            strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "-S") == 0) {
            i++;
            continue;
        }
        if (strcmp(argv[i], "--") == 0) {
            i++;
            break;
        }
        usage();
        return 2;
    }
    if (cmd == NULL && modname == NULL && i < argc) {
        file = argv[i++];
    }
    /* sys.argv */
    V sargv = dict_get_str(sys_dict, "argv");
    list_append(sargv, str_cstr(cmd != NULL ? "-c" : modname != NULL ? modname : file != NULL ? file : ""));
    for (; i < argc; i++) {
        list_append(sargv, str_cstr(argv[i]));
    }
    int status = 0;
    if (file != NULL && strcmp(file, "-") != 0) {
        import_init(dir_of(file));
        V path = str_cstr(file);
        main_module = make_main(path);
        V src = read_source(path);
        if (src == NULL) {
            V   e  = err_fetch();
            V   es = e != NULL ? str_(e) : NULL;
            err_clear();
            char msg[600];
            int  n = snprintf(msg, sizeof(msg), "python: can't open file '%s': %s\n", file, es != NULL ? cstr(es) : "?");
            plat_write(2, msg, (size_t)n);
            return 2;
        }
        status = run_source(AS_STR(src)->s, AS_STR(src)->len, path, src);
    } else if (cmd != NULL) {
        import_init(str_new("", 0));
        main_module = make_main(NULL);
        V src       = str_cstr(cmd);
        status      = run_source(AS_STR(src)->s, AS_STR(src)->len, str_intern("<string>"), src);
    } else if (modname != NULL) {
        import_init(str_new("", 0));
        V name = str_cstr(modname);
        /* Found as any module is, then run under the name __main__. */
        V paths = dict_get_str(sys_dict, "path");
        V found = NULL;
        for (int64_t k = 0; k < AS_LIST(paths)->n && found == NULL; k++) {
            V d = AS_LIST(paths)->items[k];
            V f = str_fmt("%s/%s.py", AS_STR(d)->len > 0 ? cstr(d) : ".", modname);
            plat_stat_t st;
            if (plat_stat(cstr(f), &st) == 0) {
                found = f;
            }
        }
        if (found == NULL) {
            char msg[300];
            int  n = snprintf(msg, sizeof(msg), "python: No module named %s\n", cstr(name));
            plat_write(2, msg, (size_t)n);
            return 1;
        }
        main_module = make_main(found);
        V src = read_source(found);
        status = src != NULL ? run_source(AS_STR(src)->s, AS_STR(src)->len, found, src) : 1;
    } else if (plat_isatty(0) && file == NULL) {
        import_init(str_new("", 0));
        main_module = make_main(NULL);
        repl();
    } else {
        import_init(str_new("", 0));
        main_module = make_main(NULL);
        SB   b;
        char chunk[4096];
        long n;
        sb_init(&b);
        while ((n = plat_read(0, chunk, sizeof(chunk))) > 0) {
            sb_add(&b, chunk, n);
        }
        V src  = sb_str(&b);
        status = run_source(AS_STR(src)->s, AS_STR(src)->len, str_intern("<stdin>"), src);
    }
    stdout_flush();
    return status;
}
