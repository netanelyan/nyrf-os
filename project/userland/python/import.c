/* import: modules from the C ones made at start-up, then from .py files
 * along sys.path - the script's own directory first, then /usr/lib/python,
 * where the modules written in Python live (collections, functools,
 * itertools, dataclasses ...).
 *
 * `import a.b.c` imports a, then a.b from a's __path__, then a.b.c, each
 * once: sys.modules holds what is imported, and a module is put there
 * before its code runs, so two modules can import each other. Relative
 * imports start from the importing module's package. */

#include "py.h"

V main_dir;

typedef struct {
    const char *name;
    V (*init)(void);
} LazyModule;

static const LazyModule lazy[] = {
    { "json", pyjson_init },
};

/* The text of a file, or NULL with OSError raised. */
V read_source(V path)
{
    int fd = plat_open(cstr(path), PLAT_READ);
    if (fd < 0) {
        extern V os_error(int e, V path);
        return os_error(fd == -1 ? 2 : -fd, path);
    }
    SB   b;
    char chunk[8192];
    long n;
    sb_init(&b);
    while ((n = plat_read(fd, chunk, sizeof(chunk))) > 0) {
        sb_add(&b, chunk, n);
    }
    plat_close(fd);
    return sb_str(&b);
}

static int is_file(const char *p)
{
    plat_stat_t st;
    return plat_stat(p, &st) == 0 && !st.isdir;
}

static V exec_module_file(V fullname, V path, V pkgpath)
{
    V src = read_source(path);
    if (src == NULL) {
        return NULL;
    }
    V code = compile_source(AS_STR(src)->s, AS_STR(src)->len, path, MODE_EXEC, src);
    if (code == NULL) {
        return NULL;
    }
    V m = module_new(fullname);
    V d = ((Module *)m)->dict;
    dict_set(d, s___file__, path);
    dict_set(d, s___builtins__, builtins_dict);
    if (pkgpath != NULL) {
        dict_set(d, s___path__, list_new(0));
        list_append(dict_get(d, s___path__), pkgpath);
        dict_set(d, s___package__, fullname);
    } else {
        Str        *fn  = AS_STR(fullname);
        const char *dot = strrchr(fn->s, '.');
        dict_set(d, s___package__, dot != NULL ? str_new(fn->s, dot - fn->s) : str_new("", 0));
    }
    dict_set(sys_modules, fullname, m);
    V r = eval_code((Code *)code, d, d);
    if (r == NULL) {
        dict_del(sys_modules, fullname);
        return NULL;
    }
    /* The module may have put something else in sys.modules for itself. */
    V again = dict_get(sys_modules, fullname);
    return again != NULL ? again : m;
}

/* The module `fullname` (whose last part is `part`), searched in `paths`. */
static V find_and_load(V fullname, V part, V paths)
{
    V m = dict_get(sys_modules, fullname);
    if (m != NULL) {
        return m;
    }
    for (unsigned i = 0; i < sizeof(lazy) / sizeof(lazy[0]); i++) {
        if (str_eq_c(fullname, lazy[i].name)) {
            m = lazy[i].init();
            if (m != NULL) {
                dict_set(sys_modules, fullname, m);
            }
            return m;
        }
    }
    if (paths != NULL && (IS_LIST(paths) || IS_TUPLE(paths))) {
        int64_t n  = IS_LIST(paths) ? AS_LIST(paths)->n : AS_TUPLE(paths)->n;
        V      *it = IS_LIST(paths) ? AS_LIST(paths)->items : AS_TUPLE(paths)->items;
        for (int64_t i = 0; i < n; i++) {
            if (!IS_STR(it[i])) {
                continue;
            }
            const char *dir = AS_STR(it[i])->s;
            V           base = AS_STR(it[i])->len == 0 ? str_cstr(".") : it[i];
            dir             = cstr(base);
            V file = str_fmt("%s/%s.py", dir, cstr(part));
            if (is_file(cstr(file))) {
                return exec_module_file(fullname, file, NULL);
            }
            V pkg  = str_fmt("%s/%s", dir, cstr(part));
            V init = str_fmt("%s/__init__.py", cstr(pkg));
            if (is_file(cstr(init))) {
                return exec_module_file(fullname, init, pkg);
            }
        }
    }
    V e = exc_new(Exc_ModuleNotFoundError, tuple_pack(1, str_fmt("No module named '%s'", cstr(fullname))));
    ((Exc *)e)->dict = dict_new();
    dict_set_str(((Exc *)e)->dict, "name", fullname);
    dict_set_str(((Exc *)e)->dict, "path", None);
    dict_set_str(((Exc *)e)->dict, "msg", AS_TUPLE(((Exc *)e)->args)->items[0]);
    return py_raise_v(e);
}

/* The absolute name of a relative import. */
static V resolve_name(V name, V globals, int level)
{
    if (globals == NULL) {
        return py_raise(Exc_ImportError, "attempted relative import with no known parent package");
    }
    V pkg = dict_get(globals, s___package__);
    if (pkg == NULL || pkg == None) {
        V modname = dict_get(globals, s___name__);
        if (modname == NULL || !IS_STR(modname)) {
            return py_raise(Exc_ImportError, "attempted relative import with no known parent package");
        }
        if (dict_get(globals, s___path__) != NULL) {
            pkg = modname;
        } else {
            const char *dot = strrchr(cstr(modname), '.');
            pkg             = dot != NULL ? str_new(cstr(modname), dot - cstr(modname)) : str_new("", 0);
        }
    }
    if (!IS_STR(pkg) || AS_STR(pkg)->len == 0) {
        return py_raise(Exc_ImportError, "attempted relative import with no known parent package");
    }
    Str    *p   = AS_STR(pkg);
    int64_t end = p->len;
    for (int k = 1; k < level; k++) {
        while (end > 0 && p->s[end - 1] != '.') {
            end--;
        }
        if (end == 0) {
            return py_raise(Exc_ImportError, "attempted relative import beyond top-level package");
        }
        end--;
    }
    V base = str_new(p->s, end);
    if (AS_STR(name)->len == 0) {
        return base;
    }
    return str_fmt("%s.%s", cstr(base), cstr(name));
}

V import_module(V name, V globals, V fromlist, int level)
{
    V full = level > 0 ? resolve_name(name, globals, level) : name;
    if (full == NULL) {
        return NULL;
    }
    if (AS_STR(full)->len == 0) {
        return py_raise(Exc_ValueError, "Empty module name");
    }
    V m = dict_get(sys_modules, full);
    V top = NULL;
    if (m == NULL) {
        /* Each part in turn. */
        Str    *s     = AS_STR(full);
        V       paths = dict_get(sys_dict, str_intern("path"));
        V       parent = NULL;
        int64_t start  = 0;
        for (int64_t i = 0; i <= s->len; i++) {
            if (i < s->len && s->s[i] != '.') {
                continue;
            }
            V prefix = str_intern_v(str_new(s->s, i));
            V part   = str_new(s->s + start, i - start);
            V cur    = dict_get(sys_modules, prefix);
            if (cur == NULL) {
                V search = parent == NULL ? paths : getattr_opt(parent, s___path__);
                if (parent != NULL && search == NULL) {
                    err_clear();
                    V e = exc_new(Exc_ModuleNotFoundError,
                                  tuple_pack(1, str_fmt("No module named '%s'; '%s' is not a package", cstr(prefix),
                                                        cstr(getattr_opt(parent, s___name__)))));
                    return py_raise_v(e);
                }
                cur = find_and_load(prefix, part, search);
                if (cur == NULL) {
                    return NULL;
                }
                if (parent != NULL) {
                    setattr_(parent, str_intern_v(part), cur);
                }
            }
            if (top == NULL) {
                top = cur;
            }
            parent = cur;
            start  = i + 1;
        }
        m = parent;
    } else {
        const char *dot = strchr(AS_STR(full)->s, '.');
        top             = dot != NULL ? dict_get(sys_modules, str_new(AS_STR(full)->s, dot - AS_STR(full)->s)) : m;
        if (top == NULL) {
            top = m;
        }
    }
    int has_from = fromlist != NULL && fromlist != None && truth(fromlist) > 0;
    if (!has_from) {
        return level > 0 ? m : top;
    }
    /* from package import submodule */
    V path = TYPE(m) == &ModuleType ? dict_get(((Module *)m)->dict, s___path__) : NULL;
    if (path != NULL) {
        V it = iter_(fromlist);
        for (;;) {
            V k = it != NULL ? next_(it) : NULL;
            if (k == NULL) {
                break;
            }
            if (!IS_STR(k) || str_eq_c(k, "*") || dict_get(((Module *)m)->dict, k) != NULL) {
                continue;
            }
            V sub = str_fmt("%s.%s", cstr(getattr_opt(m, s___name__)), cstr(k));
            V r   = find_and_load(str_intern_v(sub), k, path);
            if (r == NULL) {
                if (err_occurred(Exc_ModuleNotFoundError)) {
                    err_clear();
                    continue;
                }
                return NULL;
            }
            setattr_(m, str_intern_v(k), r);
        }
        err_clear();
    }
    return m;
}

void import_init(V argv0dir)
{
    V path = dict_get(sys_dict, str_intern("path"));
    main_dir = argv0dir;
    list_append(path, argv0dir != NULL ? argv0dir : str_new("", 0));
    const char *lib = plat_getenv("NYRF_PYLIB");
    list_append(path, str_cstr(lib != NULL ? lib : "/usr/lib/python"));
}
