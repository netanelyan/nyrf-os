/* The modules written in C - sys, os and os.path, time, math, random,
 * string, gc and nyrf - and file objects, sys.stdout among them.
 *
 * A file opened for reading is read whole when it is opened (nyrf's files
 * live in memory, and the programs read them through), then handed out by
 * lines or characters from there. Writing is buffered and goes out when
 * the buffer fills, on flush and on close. stdout is the same object kind
 * on fd 1: on the terminal it goes out at each newline, otherwise in 8 KiB
 * pieces, and always before input is read or the program sleeps, waits for
 * a key, or ends.
 *
 * The nyrf module is the system's terminal: nyrf.getkey(timeout_ms) for
 * keys as they come (the arrows as nyrf.KEY_UP and friends), and
 * nyrf.termsize(); with those and the terminal's escapes a program draws a
 * game. */

#include "../lang/dmath.h"
#include "py.h"

extern int int_max_str_digits;

V sys_dict, sys_modules;
V sys_stdout, sys_stdin, sys_stderr;

/* -- file objects --------------------------------------------------------------------------------- */

typedef struct {
    Obj     hdr;
    int     fd;
    int     readable, writable, binary, closed, std, tty, append;
    V       name, mode;
    char   *rbuf; /* a file read whole: its bytes */
    int64_t rlen, rpos;
    char   *wbuf;
    int64_t wlen, wcap;
    int64_t wpos; /* bytes written before the buffer, for tell() */
} File;

static void file_finalize(V v)
{
    File *f = (File *)v;
    if (!f->closed && !f->std && f->fd >= 0) {
        if (f->wlen > 0) {
            plat_write(f->fd, f->wbuf, (size_t)f->wlen);
        }
        plat_close(f->fd);
    }
    mem_free(f->rbuf);
    mem_free(f->wbuf);
}

static void file_trace(V v)
{
    gc_mark(((File *)v)->name);
    gc_mark(((File *)v)->mode);
}

static int file_flush_(File *f)
{
    int64_t done = 0;
    while (done < f->wlen) {
        long w = plat_write(f->fd, f->wbuf + done, (size_t)(f->wlen - done));
        if (w <= 0) {
            break;
        }
        done += w;
    }
    f->wpos += f->wlen;
    f->wlen = 0;
    return 0;
}

static void file_put(File *f, const char *s, int64_t n)
{
    if (f->wlen + n > f->wcap) {
        if (f->wlen > 0) {
            file_flush_(f);
        }
        if (n > 8192) {
            int64_t done = 0;
            while (done < n) {
                long w = plat_write(f->fd, s + done, (size_t)(n - done));
                if (w <= 0) {
                    break;
                }
                done += w;
            }
            f->wpos += n;
            return;
        }
        if (f->wcap == 0) {
            f->wcap = 8192;
            f->wbuf = mem_alloc((size_t)f->wcap);
        }
    }
    plat_copy(f->wbuf + f->wlen, s, (size_t)n);
    f->wlen += n;
    if (f->tty && plat_memchr(s, '\n', (size_t)n) != NULL) {
        file_flush_(f);
    }
}

V stdout_write(const char *s, int64_t n)
{
    File *f = (File *)sys_stdout;
    if (f == NULL) {
        plat_write(1, s, (size_t)n);
        return None;
    }
    file_put(f, s, n);
    return None;
}

void stdout_flush(void)
{
    if (sys_stdout != NULL) {
        file_flush_((File *)sys_stdout);
    }
    if (sys_stderr != NULL) {
        file_flush_((File *)sys_stderr);
    }
}

int file_is_stdout(V f)
{
    return f == sys_stdout && sys_stdout != NULL && !((File *)sys_stdout)->closed;
}

V file_write_v(V f, V s)
{
    if (TYPE(f) == &FileType) {
        File *x = (File *)f;
        if (x->closed) {
            return py_raise(Exc_ValueError, "I/O operation on closed file.");
        }
        if (!x->writable) {
            return py_raise(Exc_OSError, "not writable");
        }
        file_put(x, AS_STR(s)->s, AS_STR(s)->len);
        return None;
    }
    V w = getattr_(f, s_write);
    return w != NULL ? call1(w, s) : NULL;
}

static const char *strerror_(int e)
{
    switch (e) {
    case 1: return "Operation not permitted";
    case 2: return "No such file or directory";
    case 5: return "Input/output error";
    case 9: return "Bad file descriptor";
    case 12: return "Cannot allocate memory";
    case 13: return "Permission denied";
    case 16: return "Device or resource busy";
    case 17: return "File exists";
    case 18: return "Invalid cross-device link";
    case 20: return "Not a directory";
    case 21: return "Is a directory";
    case 22: return "Invalid argument";
    case 24: return "Too many open files";
    case 27: return "File too large";
    case 28: return "No space left on device";
    case 30: return "Read-only file system";
    case 36: return "File name too long";
    case 39: return "Directory not empty";
    default: return "Error";
    }
}

/* OSError (or the subclass for e) for path, as CPython raises it. */
V os_error(int e, V path)
{
    if (e < 0) {
        e = -e;
    }
    Type *t = e == 2 ? Exc_FileNotFoundError : e == 17 ? Exc_FileExistsError : e == 21 ? Exc_IsADirectoryError
              : e == 20 ? Exc_NotADirectoryError : e == 13 || e == 1 ? Exc_PermissionError : Exc_OSError;
    V args[3] = { MKSMALL(e), str_cstr(strerror_(e)), path != NULL ? path : None };
    V ex      = call((V)t, path != NULL ? 3 : 2, args, NULL);
    return ex != NULL ? py_raise_v(ex) : NULL;
}

static V new_file(int fd, V name, V mode, int r, int w, int bin)
{
    File *f     = gc_new(sizeof(File));
    f->hdr.type = &FileType;
    f->fd       = fd;
    f->name     = name;
    f->mode     = mode;
    f->readable = r;
    f->writable = w;
    f->binary   = bin;
    return (V)f;
}

V file_open(V path, const char *mode)
{
    int r = 0, w = 0, a = 0, bin = 0, plus = 0, x = 0;
    for (const char *m = mode; *m != '\0'; m++) {
        switch (*m) {
        case 'r': r = 1; break;
        case 'w': w = 1; break;
        case 'a': a = 1; break;
        case 'x': x = 1; break;
        case 'b': bin = 1; break;
        case 't': break;
        case '+': plus = 1; break;
        default: return py_raise(Exc_ValueError, "invalid mode: '%s'", mode);
        }
    }
    if (r + w + a + x != 1) {
        return py_raise(Exc_ValueError, "must have exactly one of create/read/write/append mode");
    }
    const char *p = cstr(path);
    plat_stat_t st;
    int         exists = plat_stat(p, &st) == 0;
    if (x && exists) {
        return os_error(17, path);
    }
    if (exists && st.isdir) {
        return os_error(21, path);
    }
    int fd;
    if (r) {
        fd = plat_open(p, PLAT_READ);
    } else if (a) {
        fd = plat_open(p, PLAT_APPEND);
    } else {
        fd = plat_open(p, PLAT_WRITE);
    }
    if (fd < 0) {
        return os_error(fd == -1 ? (r ? 2 : 13) : -fd, path);
    }
    File *f   = (File *)new_file(fd, path, str_cstr(mode), r || plus, w || a || x || plus, bin);
    f->append = a;
    if (r || (plus && (a || w))) {
        /* Read whole, now. */
        SB   b;
        char chunk[8192];
        long n;
        sb_init(&b);
        if (r) {
            while ((n = plat_read(fd, chunk, sizeof(chunk))) > 0) {
                sb_add(&b, chunk, n);
            }
        }
        f->rbuf = b.p;
        f->rlen = b.n;
        if (plus && r) {
            /* r+: writing goes from the start; reading saw it all. */
            plat_seek(fd, 0, 0);
        }
    }
    return (V)f;
}

static File *self_file(V v)
{
    File *f = (File *)v;
    if (f->closed) {
        py_raise(Exc_ValueError, "I/O operation on closed file.");
        return NULL;
    }
    return f;
}

/* stdin: lines read as they are needed. */
static int stdin_fill(File *f)
{
    if (f->rpos < f->rlen) {
        return 1;
    }
    stdout_flush();
    char line[4096];
    int  n = plat_readline(NULL, line, sizeof(line) - 1);
    if (n < 0) {
        return 0;
    }
    line[n++] = '\n';
    mem_free(f->rbuf);
    f->rbuf = mem_alloc((size_t)n);
    plat_copy(f->rbuf, line, (size_t)n);
    f->rlen = n;
    f->rpos = 0;
    return 1;
}

V file_readline_stdin(V prompt)
{
    stdout_flush();
    char line[4096];
    int  n = plat_readline(prompt != NULL ? cstr(prompt) : NULL, line, sizeof(line));
    if (n < 0) {
        return py_raise(Exc_EOFError, "EOF when reading a line");
    }
    return str_new(line, n);
}

static V make_text(File *f, const char *s, int64_t n)
{
    return f->binary ? bytes_new((const uint8_t *)s, n) : str_new(s, n);
}

static V f_readline(int argc, V *argv, V kw)
{
    (void)kw;
    File *f = self_file(argv[0]);
    if (f == NULL) {
        return NULL;
    }
    if (!f->readable) {
        return py_raise(Exc_OSError, "not readable");
    }
    int64_t limit = -1;
    if (argc > 1 && argv[1] != None && index_i64(argv[1], &limit) < 0) {
        return NULL;
    }
    if (f->std && !stdin_fill(f)) {
        return make_text(f, "", 0);
    }
    int64_t s = f->rpos, e = s;
    while (e < f->rlen && f->rbuf[e] != '\n') {
        e++;
    }
    if (e < f->rlen) {
        e++;
    }
    if (limit >= 0 && e - s > limit) {
        e = s + limit;
    }
    f->rpos = e;
    return make_text(f, f->rbuf + s, e - s);
}

static V f_read(int argc, V *argv, V kw)
{
    (void)kw;
    File *f = self_file(argv[0]);
    if (f == NULL) {
        return NULL;
    }
    if (!f->readable) {
        return py_raise(Exc_OSError, "not readable");
    }
    int64_t n = -1;
    if (argc > 1 && argv[1] != None && index_i64(argv[1], &n) < 0) {
        return NULL;
    }
    if (f->std) {
        SB b;
        sb_init(&b);
        while ((n < 0 || b.n < n) && stdin_fill(f)) {
            int64_t take = f->rlen - f->rpos;
            if (n >= 0 && take > n - b.n) {
                take = n - b.n;
            }
            sb_add(&b, f->rbuf + f->rpos, take);
            f->rpos += take;
        }
        V r = make_text(f, b.p != NULL ? b.p : "", b.n);
        sb_free(&b);
        return r;
    }
    int64_t s = f->rpos, e = f->rlen;
    if (n >= 0) {
        if (f->binary) {
            e = s + n < f->rlen ? s + n : f->rlen;
        } else {
            /* n characters, not bytes */
            e = s;
            for (int64_t k = 0; k < n && e < f->rlen; k++) {
                e++;
                while (e < f->rlen && ((uint8_t)f->rbuf[e] & 0xC0) == 0x80) {
                    e++;
                }
            }
        }
    }
    f->rpos = e;
    return make_text(f, f->rbuf + s, e - s);
}

static V f_readlines(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    V l = list_new(0);
    for (;;) {
        V line = f_readline(1, argv, NULL);
        if (line == NULL) {
            return NULL;
        }
        int64_t n = IS_STR(line) ? AS_STR(line)->len : ((Bytes *)line)->len;
        if (n == 0) {
            return l;
        }
        list_append(l, line);
    }
}

static V f_write(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("write", argc, 2, 2)) {
        return NULL;
    }
    File *f = self_file(argv[0]);
    if (f == NULL) {
        return NULL;
    }
    if (!f->writable) {
        return py_raise(Exc_OSError, "not writable");
    }
    V s = argv[1];
    if (f->binary) {
        if (TYPE(s) == &BytesType) {
            file_put(f, (const char *)((Bytes *)s)->s, ((Bytes *)s)->len);
            return MKSMALL(((Bytes *)s)->len);
        }
        if (TYPE(s) == &ByteArrayType) {
            file_put(f, (const char *)((ByteArray *)s)->s, ((ByteArray *)s)->len);
            return MKSMALL(((ByteArray *)s)->len);
        }
        return py_raise(Exc_TypeError, "a bytes-like object is required, not '%s'", type_name(s));
    }
    if (!IS_STR(s)) {
        return py_raise(Exc_TypeError, "write() argument must be str, not %s", type_name(s));
    }
    file_put(f, AS_STR(s)->s, AS_STR(s)->len);
    return MKSMALL(AS_STR(s)->nchars);
}

static V f_writelines(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("writelines", argc, 2, 2)) {
        return NULL;
    }
    V it = iter_(argv[1]);
    if (it == NULL) {
        return NULL;
    }
    for (;;) {
        V x = next_(it);
        if (x == NULL) {
            return ts.exc != NULL ? NULL : None;
        }
        V a[2] = { argv[0], x };
        if (f_write(2, a, NULL) == NULL) {
            return NULL;
        }
    }
}

static V f_flush(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    File *f = self_file(argv[0]);
    if (f == NULL) {
        return NULL;
    }
    file_flush_(f);
    return None;
}

static V f_close(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    File *f = (File *)argv[0];
    if (f->closed) {
        return None;
    }
    file_flush_(f);
    if (!f->std) {
        plat_close(f->fd);
    }
    f->closed = 1;
    return None;
}

static V f_enter(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    return self_file(argv[0]) != NULL ? argv[0] : NULL;
}

static V f_exit(int argc, V *argv, V kw)
{
    (void)kw;
    f_close(argc, argv, NULL);
    return False_;
}

static V f_iter(V v)
{
    return self_file(v) != NULL ? v : NULL;
}

static V f_next(V v)
{
    V a[1] = { v };
    V line = f_readline(1, a, NULL);
    if (line == NULL) {
        return NULL;
    }
    int64_t n = IS_STR(line) ? AS_STR(line)->len : ((Bytes *)line)->len;
    return n == 0 ? NULL : line;
}

static V f_seek(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("seek", argc, 2, 3)) {
        return NULL;
    }
    File *f = self_file(argv[0]);
    if (f == NULL) {
        return NULL;
    }
    int64_t off, wh = 0;
    if (index_i64(argv[1], &off) < 0 || (argc > 2 && index_i64(argv[2], &wh) < 0)) {
        return NULL;
    }
    if (f->readable && f->rbuf != NULL) {
        int64_t p = wh == 0 ? off : wh == 1 ? f->rpos + off : f->rlen + off;
        f->rpos   = p < 0 ? 0 : p > f->rlen ? f->rlen : p;
        return int_from_i64(f->rpos);
    }
    file_flush_(f);
    long r = plat_seek(f->fd, (long)off, (int)wh);
    if (r < 0) {
        return os_error((int)r, f->name);
    }
    f->wpos = r;
    return int_from_i64(r);
}

static V f_tell(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    File *f = self_file(argv[0]);
    if (f == NULL) {
        return NULL;
    }
    if (f->readable && f->rbuf != NULL && !f->writable) {
        return int_from_i64(f->rpos);
    }
    return int_from_i64(f->wpos + f->wlen);
}

static V f_fileno(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    return MKSMALL(((File *)argv[0])->fd);
}

static V f_isatty(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    return BOOL(plat_isatty(((File *)argv[0])->fd));
}

static V f_readable(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    return BOOL(((File *)argv[0])->readable);
}

static V f_writable(int argc, V *argv, V kw)
{
    (void)argc, (void)kw;
    return BOOL(((File *)argv[0])->writable);
}

static V f_get_closed(V v) { return BOOL(((File *)v)->closed); }
static V f_get_name(V v) { return ((File *)v)->name; }
static V f_get_mode(V v) { return ((File *)v)->mode; }
static V f_get_encoding(V v) { (void)v; return str_intern("utf-8"); }

static V file_repr(V v)
{
    File *f  = (File *)v;
    V     nr = repr_(f->name);
    return str_fmt("<_io.%s name=%s mode='%s' encoding='utf-8'>", f->binary ? "BufferedReader" : "TextIOWrapper",
                   nr != NULL ? cstr(nr) : "?", cstr(f->mode));
}

Type FileType = {
    .name = "_io.TextIOWrapper", .iter = f_iter, .next = f_next, .repr = file_repr, .trace = file_trace,
    .finalize = file_finalize, .size = sizeof(File),
};

static V b_open(int argc, V *argv, V kw)
{
    V path = argc > 0 ? argv[0] : kwarg(kw, "file");
    V mode = argc > 1 ? argv[1] : kwarg(kw, "mode");
    if (path == NULL) {
        return py_raise(Exc_TypeError, "open() missing required argument 'file' (pos 1)");
    }
    if (!IS_STR(path)) {
        V fs = getattr_opt(path, s___fspath__);
        if (fs != NULL) {
            path = call0(fs);
        }
        if (path == NULL || !IS_STR(path)) {
            return ts.exc ? NULL : py_raise(Exc_TypeError, "expected str, bytes or os.PathLike object, not %s",
                                            type_name(argv[0]));
        }
    }
    if (mode != NULL && !IS_STR(mode)) {
        return py_raise(Exc_TypeError, "open() argument 'mode' must be str, not %s", type_name(mode));
    }
    return file_open(path, mode != NULL ? cstr(mode) : "r");
}

/* -- sys ----------------------------------------------------------------------------------------- */

static V s_exit(int argc, V *argv, V kw)
{
    (void)kw;
    return py_raise_v(exc_new(Exc_SystemExit, argc > 0 ? tuple_pack(1, argv[0]) : tuple_new(0)));
}

static V s_getrecursionlimit(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return MKSMALL(ts.limit);
}

static V s_setrecursionlimit(int argc, V *argv, V kw)
{
    (void)kw;
    int64_t n;
    if (!check_args("setrecursionlimit", argc, 1, 1) || index_i64(argv[0], &n) < 0) {
        return NULL;
    }
    if (n < 1) {
        return py_raise(Exc_ValueError, "recursion limit must be greater or equal than 1");
    }
    ts.limit = n > 10000000 ? 10000000 : (int)n;
    return None;
}

static V s_exc_info(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    V e = ts.handled;
    if (e == NULL) {
        return tuple_pack(3, None, None, None);
    }
    return tuple_pack(3, (V)TYPE(e), e, ((Exc *)e)->tb != NULL ? ((Exc *)e)->tb : None);
}

static V s_exception(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return ts.handled != NULL ? ts.handled : None;
}

static V s_getsizeof(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("getsizeof", argc, 1, 2)) {
        return NULL;
    }
    V v = argv[0];
    if (IS_SMALL(v)) {
        return MKSMALL(28);
    }
    Type   *t = TYPE(v);
    int64_t n = (int64_t)t->size;
    if (t == &StrType) {
        n = 49 + AS_STR(v)->len;
    } else if (t == &ListType) {
        n = 56 + 8 * AS_LIST(v)->cap;
    } else if (t == &TupleType) {
        n = 40 + 8 * AS_TUPLE(v)->n;
    } else if (t == &DictType) {
        n = 64 + 24 * AS_DICT(v)->cap;
    }
    return MKSMALL(n);
}

static V s_intern(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("intern", argc, 1, 1) || !IS_STR(argv[0])) {
        return ts.exc ? NULL : py_raise(Exc_TypeError, "intern() argument must be str");
    }
    return str_intern_v(argv[0]);
}

static V s_set_int_max(int argc, V *argv, V kw)
{
    (void)kw;
    int64_t n;
    if (!check_args("set_int_max_str_digits", argc, 1, 1) || index_i64(argv[0], &n) < 0) {
        return NULL;
    }
    if (n != 0 && n < 640) {
        return py_raise(Exc_ValueError, "maxdigits must be >= 640 or 0 for unlimited");
    }
    int_max_str_digits = (int)n;
    return None;
}

static V s_get_int_max(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return MKSMALL(int_max_str_digits);
}

static V make_module(const char *name)
{
    V m = module_new(str_intern(name));
    dict_set(sys_modules, str_intern(name), m);
    return m;
}

static void mod_fn(V m, const char *name, cfunc_t fn)
{
    dict_set(((Module *)m)->dict, str_intern(name), cfunc_new(name, fn, NULL, 0));
}

static void mod_set(V m, const char *name, V v)
{
    dict_set(((Module *)m)->dict, str_intern(name), v);
}

/* -- os and os.path -------------------------------------------------------------------------------- */

static V path_arg(V v, const char *fn)
{
    if (IS_STR(v)) {
        return v;
    }
    if (TYPE(v) == &BytesType) {
        return str_new((const char *)((Bytes *)v)->s, ((Bytes *)v)->len);
    }
    V fs = getattr_opt(v, s___fspath__);
    if (fs != NULL) {
        return call0(fs);
    }
    return py_raise(Exc_TypeError, "%s: path should be string, bytes or os.PathLike, not %s", fn, type_name(v));
}

static V o_getcwd(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    char buf[1024];
    if (plat_getcwd(buf, sizeof(buf)) < 0) {
        return os_error(2, NULL);
    }
    return str_cstr(buf);
}

static V o_chdir(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("chdir", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "chdir");
    if (p == NULL) {
        return NULL;
    }
    int r = plat_chdir(cstr(p));
    return r < 0 ? os_error(r, p) : None;
}

static V o_listdir(int argc, V *argv, V kw)
{
    (void)kw;
    V p = argc > 0 ? path_arg(argv[0], "listdir") : str_intern(".");
    if (p == NULL) {
        return NULL;
    }
    V l = list_new(0);
    for (int i = 0;; i++) {
        char name[256];
        int  r = plat_listdir(cstr(p), i, name, sizeof(name), NULL);
        if (r < 0) {
            plat_stat_t st;
            return os_error(plat_stat(cstr(p), &st) == 0 ? 20 : 2, p);
        }
        if (r == 0) {
            break;
        }
        list_append(l, str_cstr(name));
    }
    return l;
}

static V o_mkdir(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("mkdir", argc, 1, 2)) {
        return NULL;
    }
    V p = path_arg(argv[0], "mkdir");
    if (p == NULL) {
        return NULL;
    }
    plat_stat_t st;
    if (plat_stat(cstr(p), &st) == 0) {
        return os_error(17, p);
    }
    int r = plat_mkdir(cstr(p));
    return r < 0 ? os_error(r == -1 ? 2 : r, p) : None;
}

static V o_makedirs(int argc, V *argv, V kw)
{
    if (argc < 1) {
        return py_raise(Exc_TypeError, "makedirs() missing required argument 'name'");
    }
    V  p     = path_arg(argv[0], "makedirs");
    V  eo    = kwarg(kw, "exist_ok");
    int ok   = (eo != NULL && truth(eo) > 0) || (argc > 2 && truth(argv[2]) > 0);
    if (p == NULL) {
        return NULL;
    }
    const char *s = cstr(p);
    int64_t     n = AS_STR(p)->len;
    char        buf[1024];
    if (n >= (int64_t)sizeof(buf)) {
        return os_error(36, p);
    }
    plat_stat_t st;
    if (plat_stat(s, &st) == 0) {
        if (ok && st.isdir) {
            return None;
        }
        return os_error(17, p);
    }
    for (int64_t i = 1; i <= n; i++) {
        if (i == n || s[i] == '/') {
            memcpy(buf, s, (size_t)i);
            buf[i] = '\0';
            if (plat_stat(buf, &st) != 0) {
                int r = plat_mkdir(buf);
                if (r < 0) {
                    return os_error(r == -1 ? 2 : r, str_cstr(buf));
                }
            }
        }
    }
    return None;
}

static V o_remove(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("remove", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "remove");
    if (p == NULL) {
        return NULL;
    }
    plat_stat_t st;
    if (plat_stat(cstr(p), &st) != 0) {
        return os_error(2, p);
    }
    if (st.isdir) {
        return os_error(21, p);
    }
    int r = plat_remove(cstr(p));
    return r < 0 ? os_error(r == -1 ? 13 : r, p) : None;
}

static V o_rmdir(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("rmdir", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "rmdir");
    if (p == NULL) {
        return NULL;
    }
    plat_stat_t st;
    if (plat_stat(cstr(p), &st) != 0) {
        return os_error(2, p);
    }
    if (!st.isdir) {
        return os_error(20, p);
    }
    int r = plat_remove(cstr(p));
    return r < 0 ? os_error(r == -1 ? 39 : r, p) : None;
}

static V o_rename(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("rename", argc, 2, 2)) {
        return NULL;
    }
    V a = path_arg(argv[0], "rename"), b = path_arg(argv[1], "rename");
    if (a == NULL || b == NULL) {
        return NULL;
    }
    int r = plat_rename(cstr(a), cstr(b));
    return r < 0 ? os_error(r == -1 ? 2 : r, a) : None;
}

/* os.stat's answer: a tuple with names, as os.stat_result. */
static Type *StatResultType;

static V o_stat(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("stat", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "stat");
    if (p == NULL) {
        return NULL;
    }
    plat_stat_t st;
    int         r = plat_stat(cstr(p), &st);
    if (r < 0) {
        return os_error(r == -1 ? 2 : r, p);
    }
    V res    = new_instance(StatResultType);
    V d      = dict_new();
    ((Instance *)res)->dict = d;
    int mode = st.isdir ? 0040755 : 0100644;
    dict_set_str(d, "st_mode", MKSMALL(mode));
    dict_set_str(d, "st_size", int_from_u64(st.size));
    dict_set_str(d, "st_mtime", float_new((double)st.mtime));
    dict_set_str(d, "st_atime", float_new((double)st.mtime));
    dict_set_str(d, "st_ctime", float_new((double)st.mtime));
    dict_set_str(d, "st_nlink", MKSMALL(1));
    dict_set_str(d, "st_uid", MKSMALL(0));
    dict_set_str(d, "st_gid", MKSMALL(0));
    dict_set_str(d, "st_ino", MKSMALL(0));
    dict_set_str(d, "st_dev", MKSMALL(0));
    return res;
}

/* os.walk: every directory under top, top first, as (path, dirnames,
 * filenames) - made whole before it is returned. */
static int walk_into(V out, V top)
{
    if (!stack_ok()) {
        return -1;
    }
    V dirs = list_new(0), files = list_new(0);
    for (int i = 0;; i++) {
        char name[256];
        int  isdir = 0;
        int  r     = plat_listdir(cstr(top), i, name, sizeof(name), &isdir);
        if (r <= 0) {
            break;
        }
        list_append(isdir ? dirs : files, str_cstr(name));
    }
    list_append(out, tuple_pack(3, top, dirs, files));
    for (int64_t i = 0; i < AS_LIST(dirs)->n; i++) {
        V   d    = AS_LIST(dirs)->items[i];
        int tail = AS_STR(top)->len > 0 && AS_STR(top)->s[AS_STR(top)->len - 1] == '/';
        V   sub  = str_fmt("%s%s%s", cstr(top), tail ? "" : "/", cstr(d));
        if (walk_into(out, sub) < 0) {
            return -1;
        }
    }
    return 0;
}

static V o_walk(int argc, V *argv, V kw)
{
    V top = argc > 0 ? argv[0] : kwarg(kw, "top");
    if (top == NULL) {
        return py_raise(Exc_TypeError, "walk() missing required argument 'top'");
    }
    top = path_arg(top, "walk");
    if (top == NULL) {
        return NULL;
    }
    V out = list_new(0);
    plat_stat_t st;
    if (plat_stat(cstr(top), &st) == 0 && st.isdir && walk_into(out, top) < 0) {
        return NULL;
    }
    return iter_(out);
}

static V o_getenv(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("getenv", argc, 1, 2)) {
        return NULL;
    }
    V env = dict_get_str(sys_dict, "_environ");
    V v   = env != NULL ? dict_get(env, argv[0]) : NULL;
    if (v != NULL) {
        return v;
    }
    return argc > 1 ? argv[1] : None;
}

static V o_getpid(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
#ifdef PLAT_NYRF
    return MKSMALL(getpid());
#else
    return MKSMALL(1);
#endif
}

static V o_urandom(int argc, V *argv, V kw)
{
    (void)kw;
    int64_t n;
    if (!check_args("urandom", argc, 1, 1) || index_i64(argv[0], &n) < 0) {
        return NULL;
    }
    uint8_t *b = mem_alloc((size_t)n + 1);
    uint64_t s = plat_clock_ns() ^ 0x9E3779B97F4A7C15ull;
    for (int64_t i = 0; i < n; i++) {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        b[i] = (uint8_t)s;
    }
    V r = bytes_new(b, n);
    mem_free(b);
    return r;
}

static V p_join(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc < 1) {
        return py_raise(Exc_TypeError, "join() missing required argument 'a'");
    }
    SB b;
    sb_init(&b);
    for (int i = 0; i < argc; i++) {
        V s = path_arg(argv[i], "join");
        if (s == NULL) {
            sb_free(&b);
            return NULL;
        }
        Str *x = AS_STR(s);
        if (x->len > 0 && x->s[0] == '/') {
            b.n = 0;
        } else if (b.n > 0 && b.p[b.n - 1] != '/') {
            sb_addc(&b, '/');
        }
        sb_add(&b, x->s, x->len);
    }
    return sb_str(&b);
}

static V p_exists(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("exists", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "exists");
    if (p == NULL) {
        err_clear();
        return False_;
    }
    plat_stat_t st;
    return BOOL(plat_stat(cstr(p), &st) == 0);
}

static V p_isdir(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("isdir", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "isdir");
    if (p == NULL) {
        err_clear();
        return False_;
    }
    plat_stat_t st;
    return BOOL(plat_stat(cstr(p), &st) == 0 && st.isdir);
}

static V p_isfile(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("isfile", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "isfile");
    if (p == NULL) {
        err_clear();
        return False_;
    }
    plat_stat_t st;
    return BOOL(plat_stat(cstr(p), &st) == 0 && !st.isdir);
}

static V p_getsize(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("getsize", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "getsize");
    if (p == NULL) {
        return NULL;
    }
    plat_stat_t st;
    int         r = plat_stat(cstr(p), &st);
    return r < 0 ? os_error(2, p) : int_from_u64(st.size);
}

static V p_getmtime(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("getmtime", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "getmtime");
    if (p == NULL) {
        return NULL;
    }
    plat_stat_t st;
    int         r = plat_stat(cstr(p), &st);
    return r < 0 ? os_error(2, p) : float_new((double)st.mtime);
}

static V p_split(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("split", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "split");
    if (p == NULL) {
        return NULL;
    }
    Str        *s     = AS_STR(p);
    const char *slash = NULL;
    for (int64_t i = 0; i < s->len; i++) {
        if (s->s[i] == '/') {
            slash = s->s + i;
        }
    }
    if (slash == NULL) {
        return tuple_pack(2, str_new("", 0), p);
    }
    int64_t hl = slash - s->s + 1;
    int64_t h2 = hl;
    while (h2 > 1 && s->s[h2 - 1] == '/') {
        h2--;
    }
    return tuple_pack(2, str_new(s->s, h2), str_new(slash + 1, s->len - hl));
}

static V p_basename(int argc, V *argv, V kw)
{
    V t = p_split(argc, argv, kw);
    return t != NULL ? AS_TUPLE(t)->items[1] : NULL;
}

static V p_dirname(int argc, V *argv, V kw)
{
    V t = p_split(argc, argv, kw);
    return t != NULL ? AS_TUPLE(t)->items[0] : NULL;
}

static V p_splitext(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("splitext", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "splitext");
    if (p == NULL) {
        return NULL;
    }
    Str    *s    = AS_STR(p);
    int64_t base = 0;
    for (int64_t i = 0; i < s->len; i++) {
        if (s->s[i] == '/') {
            base = i + 1;
        }
    }
    int64_t dot = -1;
    for (int64_t i = s->len - 1; i > base; i--) {
        if (s->s[i] == '.') {
            dot = i;
            break;
        }
    }
    /* A name of only dots, or one that starts with its only dot, has no extension. */
    if (dot > base) {
        int all_dots = 1;
        for (int64_t i = base; i < dot; i++) {
            all_dots &= s->s[i] == '.';
        }
        if (all_dots) {
            dot = -1;
        }
    }
    if (dot < 0) {
        return tuple_pack(2, p, str_new("", 0));
    }
    return tuple_pack(2, str_new(s->s, dot), str_new(s->s + dot, s->len - dot));
}

static V normpath(const char *s, int64_t n)
{
    /* Components, without "." and with ".." taking the one before. */
    int   abs  = n > 0 && s[0] == '/';
    char *buf  = mem_alloc((size_t)n + 2);
    int64_t parts[512], plen[512];
    int   np   = 0;
    for (int64_t i = 0; i < n;) {
        while (i < n && s[i] == '/') {
            i++;
        }
        int64_t st = i;
        while (i < n && s[i] != '/') {
            i++;
        }
        int64_t len = i - st;
        if (len == 0 || (len == 1 && s[st] == '.')) {
            continue;
        }
        if (len == 2 && s[st] == '.' && s[st + 1] == '.') {
            if (np > 0 && !(plen[np - 1] == 2 && s[parts[np - 1]] == '.' && s[parts[np - 1] + 1] == '.')) {
                np--;
                continue;
            }
            if (abs) {
                continue;
            }
        }
        if (np < 512) {
            parts[np] = st;
            plen[np]  = len;
            np++;
        }
    }
    SB b;
    sb_init(&b);
    if (abs) {
        sb_addc(&b, '/');
    }
    for (int i = 0; i < np; i++) {
        if (i > 0) {
            sb_addc(&b, '/');
        }
        sb_add(&b, s + parts[i], plen[i]);
    }
    if (b.n == 0) {
        sb_addc(&b, '.');
    }
    mem_free(buf);
    return sb_str(&b);
}

static V p_normpath(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("normpath", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "normpath");
    return p != NULL ? normpath(AS_STR(p)->s, AS_STR(p)->len) : NULL;
}

static V p_abspath(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("abspath", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "abspath");
    if (p == NULL) {
        return NULL;
    }
    if (AS_STR(p)->len > 0 && AS_STR(p)->s[0] == '/') {
        return normpath(AS_STR(p)->s, AS_STR(p)->len);
    }
    char buf[1024];
    if (plat_getcwd(buf, sizeof(buf)) < 0) {
        buf[0] = '/', buf[1] = '\0';
    }
    V full = str_fmt("%s/%s", buf, cstr(p));
    return normpath(AS_STR(full)->s, AS_STR(full)->len);
}

static V p_isabs(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("isabs", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "isabs");
    return p != NULL ? BOOL(AS_STR(p)->len > 0 && AS_STR(p)->s[0] == '/') : NULL;
}

static V p_expanduser(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("expanduser", argc, 1, 1)) {
        return NULL;
    }
    V p = path_arg(argv[0], "expanduser");
    if (p == NULL) {
        return NULL;
    }
    Str *s = AS_STR(p);
    if (s->len > 0 && s->s[0] == '~' && (s->len == 1 || s->s[1] == '/')) {
        const char *home = plat_getenv("HOME");
        return str_fmt("%s%s", home != NULL ? home : "/home/root", s->s + 1);
    }
    return p;
}

/* -- time -------------------------------------------------------------------------------------------- */

static V t_time(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return float_new(plat_time());
}

static V t_time_ns(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return int_from_i64((int64_t)(plat_time() * 1e9));
}

static V t_perf(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return float_new((double)plat_clock_ns() / 1e9);
}

static V t_perf_ns(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return int_from_u64(plat_clock_ns());
}

static V t_sleep(int argc, V *argv, V kw)
{
    (void)kw;
    double s;
    if (!check_args("sleep", argc, 1, 1)) {
        return NULL;
    }
    if (!num_to_double(argv[0], &s)) {
        return py_raise(Exc_TypeError, "'%s' object cannot be interpreted as an integer or float", type_name(argv[0]));
    }
    if (s < 0) {
        return py_raise(Exc_ValueError, "sleep length must be non-negative");
    }
    stdout_flush();
    plat_sleep_ms((uint64_t)(s * 1000.0 + 0.5));
    return None;
}

static Type *StructTimeType;

/* Days since 1970-01-01 to year, month, day: the civil calendar's algorithm. */
static void civil(int64_t z, int64_t *y, int *m, int *d)
{
    z += 719468;
    const int64_t  era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t  yy  = (int64_t)yoe + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp  = (5 * doy + 2) / 153;
    *d                 = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m                 = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y                 = yy + (*m <= 2);
}

static int64_t days_from_civil(int64_t y, int m, int d)
{
    y -= m <= 2;
    const int64_t  era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (unsigned)(m + (m > 2 ? -3 : 9)) + 2) / 5 + (unsigned)d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static V struct_time(double t)
{
    int64_t secs = (int64_t)floor(t);
    int64_t days = secs >= 0 ? secs / 86400 : -((-secs + 86399) / 86400);
    int64_t rem  = secs - days * 86400;
    int64_t y;
    int     mo, d;
    civil(days, &y, &mo, &d);
    int wday = (int)((days % 7 + 7 + 3) % 7); /* 1970-01-01 was a Thursday: Monday is 0 */
    int yday = (int)(days - days_from_civil(y, 1, 1)) + 1;
    V   tup  = tuple_pack(9, int_from_i64(y), MKSMALL(mo), MKSMALL(d), MKSMALL(rem / 3600), MKSMALL(rem % 3600 / 60),
                          MKSMALL(rem % 60), MKSMALL(wday), MKSMALL(yday), MKSMALL(0));
    V   st   = new_instance(StructTimeType);
    ((Instance *)st)->base = tup;
    V   dd   = dict_new();
    ((Instance *)st)->dict = dd;
    static const char *names[] = { "tm_year", "tm_mon", "tm_mday", "tm_hour", "tm_min", "tm_sec", "tm_wday", "tm_yday",
                                   "tm_isdst" };
    for (int i = 0; i < 9; i++) {
        dict_set_str(dd, names[i], AS_TUPLE(tup)->items[i]);
    }
    return st;
}

static V t_gmtime(int argc, V *argv, V kw)
{
    (void)kw;
    double t = plat_time();
    if (argc > 0 && argv[0] != None && !num_to_double(argv[0], &t)) {
        return py_raise(Exc_TypeError, "an integer or float is required");
    }
    return struct_time(t);
}

static V tuple_of_time(V v)
{
    if (isinstance_(v, &TupleType)) {
        return unwrap_value(v, &TupleType);
    }
    return py_raise(Exc_TypeError, "Tuple or struct_time argument required");
}

static V t_strftime(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("strftime", argc, 1, 2) || !IS_STR(argv[0])) {
        return ts.exc ? NULL : py_raise(Exc_TypeError, "strftime() argument 1 must be str");
    }
    V tm = argc > 1 ? tuple_of_time(argv[1]) : tuple_of_time(struct_time(plat_time()));
    if (tm == NULL) {
        return NULL;
    }
    int64_t f[9];
    for (int i = 0; i < 9; i++) {
        if (index_i64(AS_TUPLE(tm)->items[i], &f[i]) < 0) {
            return NULL;
        }
    }
    static const char *days[]   = { "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday" };
    static const char *months[] = { "January", "February", "March",     "April",   "May",      "June",
                                    "July",    "August",   "September", "October", "November", "December" };
    SB          b;
    Str        *s = AS_STR(argv[0]);
    sb_init(&b);
    for (int64_t i = 0; i < s->len; i++) {
        if (s->s[i] != '%' || i + 1 >= s->len) {
            sb_addc(&b, s->s[i]);
            continue;
        }
        char c = s->s[++i];
        int  mo = (int)(f[1] >= 1 && f[1] <= 12 ? f[1] - 1 : 0), wd = (int)(f[6] >= 0 && f[6] <= 6 ? f[6] : 0);
        switch (c) {
        case 'Y': sb_fmt(&b, "%lld", (long long)f[0]); break;
        case 'y': sb_fmt(&b, "%02lld", (long long)(f[0] % 100)); break;
        case 'm': sb_fmt(&b, "%02lld", (long long)f[1]); break;
        case 'd': sb_fmt(&b, "%02lld", (long long)f[2]); break;
        case 'H': sb_fmt(&b, "%02lld", (long long)f[3]); break;
        case 'I': sb_fmt(&b, "%02lld", (long long)(f[3] % 12 == 0 ? 12 : f[3] % 12)); break;
        case 'M': sb_fmt(&b, "%02lld", (long long)f[4]); break;
        case 'S': sb_fmt(&b, "%02lld", (long long)f[5]); break;
        case 'p': sb_adds(&b, f[3] < 12 ? "AM" : "PM"); break;
        case 'j': sb_fmt(&b, "%03lld", (long long)f[7]); break;
        case 'A': sb_adds(&b, days[wd]); break;
        case 'a': sb_add(&b, days[wd], 3); break;
        case 'B': sb_adds(&b, months[mo]); break;
        case 'b': sb_add(&b, months[mo], 3); break;
        case 'w': sb_fmt(&b, "%lld", (long long)((f[6] + 1) % 7)); break;
        case 'Z': sb_adds(&b, "UTC"); break;
        case 'z': sb_adds(&b, "+0000"); break;
        case 'c':
            sb_fmt(&b, "%.3s %.3s %2lld %02lld:%02lld:%02lld %lld", days[wd], months[mo], (long long)f[2],
                   (long long)f[3], (long long)f[4], (long long)f[5], (long long)f[0]);
            break;
        case 'x': sb_fmt(&b, "%02lld/%02lld/%02lld", (long long)f[1], (long long)f[2], (long long)(f[0] % 100)); break;
        case 'X': sb_fmt(&b, "%02lld:%02lld:%02lld", (long long)f[3], (long long)f[4], (long long)f[5]); break;
        case '%': sb_addc(&b, '%'); break;
        default:
            sb_addc(&b, '%');
            sb_addc(&b, c);
            break;
        }
    }
    return sb_str(&b);
}

static V t_mktime(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("mktime", argc, 1, 1)) {
        return NULL;
    }
    V tm = tuple_of_time(argv[0]);
    if (tm == NULL) {
        return NULL;
    }
    int64_t f[6];
    for (int i = 0; i < 6; i++) {
        if (index_i64(AS_TUPLE(tm)->items[i], &f[i]) < 0) {
            return NULL;
        }
    }
    int64_t days = days_from_civil(f[0], (int)f[1], (int)f[2]);
    return float_new((double)(days * 86400 + f[3] * 3600 + f[4] * 60 + f[5]));
}

static V t_ctime(int argc, V *argv, V kw)
{
    V st  = t_gmtime(argc, argv, kw);
    if (st == NULL) {
        return NULL;
    }
    V a[2] = { str_intern("%c"), st };
    return t_strftime(2, a, NULL);
}

/* -- math -------------------------------------------------------------------------------------------- */

static int num_arg(V v, double *d, const char *fn)
{
    if (num_to_double(v, d)) {
        return 1;
    }
    if (ts.exc != NULL) {
        return 0;
    }
    V f = type_lookup(TYPE(v), s___float__);
    if (f != NULL) {
        V r = call_method(v, "__float__", 0, NULL);
        if (r != NULL && num_to_double(r, d)) {
            return 1;
        }
        return 0;
    }
    (void)fn;
    py_raise(Exc_TypeError, "must be real number, not %s", type_name(v));
    return 0;
}

static V math_result(double r, double x)
{
    if (r != r && x == x) {
        return py_raise(Exc_ValueError, "math domain error");
    }
    if ((r > 1.7976931348623157e308 || r < -1.7976931348623157e308) && x < 1.7976931348623157e308 &&
        x > -1.7976931348623157e308) {
        return py_raise(Exc_OverflowError, "math range error");
    }
    return float_new(r);
}

#define MATH1(name, expr, check)                                                \
    static V m_##name(int argc, V *argv, V kw)                                  \
    {                                                                           \
        (void)kw;                                                               \
        double x;                                                               \
        if (!check_args(#name, argc, 1, 1) || !num_arg(argv[0], &x, #name)) {   \
            return NULL;                                                        \
        }                                                                       \
        check;                                                                  \
        return math_result(expr, x);                                            \
    }

MATH1(sin, dm_sin(x), (void)0)
MATH1(cos, dm_cos(x), (void)0)
MATH1(tan, dm_tan(x), (void)0)
MATH1(asin, dm_asin(x), if (x < -1 || x > 1) return py_raise(Exc_ValueError, "expected a number in range from -1 up to 1, got %s", cstr(float_repr(float_new(x)))))
MATH1(acos, dm_acos(x), if (x < -1 || x > 1) return py_raise(Exc_ValueError, "expected a number in range from -1 up to 1, got %s", cstr(float_repr(float_new(x)))))
MATH1(atan, dm_atan(x), (void)0)
MATH1(sinh, sinh(x), (void)0)
MATH1(cosh, (dm_exp(x) + dm_exp(-x)) / 2, (void)0)
MATH1(tanh, tanh(x), (void)0)
MATH1(exp, dm_exp(x), (void)0)
MATH1(fabs, fabs(x), (void)0)
MATH1(log2, dm_log2(x), if (x <= 0) return py_raise(Exc_ValueError, "expected a positive input"))
MATH1(log10, dm_log10(x), if (x <= 0) return py_raise(Exc_ValueError, "expected a positive input"))
MATH1(degrees, x * 180.0 / M_PI, (void)0)
MATH1(radians, x * M_PI / 180.0, (void)0)
MATH1(expm1, fabs(x) < 1e-5 ? x + x * x / 2 + x * x * x / 6 : dm_exp(x) - 1.0, (void)0)
MATH1(log1p, fabs(x) < 1e-5 ? x - x * x / 2 + x * x * x / 3 : dm_log(1.0 + x), if (x <= -1) return py_raise(Exc_ValueError, "expected argument value > -1, got %s", cstr(float_repr(float_new(x)))))
MATH1(cbrt, x < 0 ? -dm_pow(-x, 1.0 / 3.0) : dm_pow(x, 1.0 / 3.0), (void)0)

static V m_sqrt(int argc, V *argv, V kw)
{
    (void)kw;
    double x;
    if (!check_args("sqrt", argc, 1, 1) || !num_arg(argv[0], &x, "sqrt")) {
        return NULL;
    }
    if (x < 0) {
        V r = float_repr(float_new(x));
        return py_raise(Exc_ValueError, "expected a nonnegative input, got %s", cstr(r));
    }
    return float_new(sqrt(x));
}

static V m_log(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("log", argc, 1, 2)) {
        return NULL;
    }
    double x, b = 0;
    /* A big int's log, from its bits, as it may not fit a double. */
    if (IS_INTLIKE(argv[0]) && !IS_SMALL(argv[0]) && TYPE(argv[0]) == &IntType && int_sign(argv[0]) > 0) {
        V      bl = int_bit_length(argv[0]);
        int64_t n = SMALL(bl);
        if (n > 1000) {
            V      top = int_binop(argv[0], int_from_i64(n - 60), OP_RSHIFT);
            x          = log(int_to_double(top)) + (double)(n - 60) * M_LN2;
            if (argc > 1) {
                if (!num_arg(argv[1], &b, "log")) {
                    return NULL;
                }
                return float_new(x / dm_log(b));
            }
            return float_new(x);
        }
    }
    if (!num_arg(argv[0], &x, "log")) {
        return NULL;
    }
    if (x <= 0) {
        return py_raise(Exc_ValueError, "expected a positive input");
    }
    if (argc > 1) {
        if (!num_arg(argv[1], &b, "log")) {
            return NULL;
        }
        if (b <= 0 || b == 1) {
            return py_raise(b == 1 ? Exc_ZeroDivisionError : Exc_ValueError, b == 1 ? "division by zero" : "math domain error");
        }
        return float_new(dm_log(x) / dm_log(b));
    }
    return float_new(dm_log(x));
}

static V m_pow(int argc, V *argv, V kw)
{
    (void)kw;
    double x, y;
    if (!check_args("pow", argc, 2, 2) || !num_arg(argv[0], &x, "pow") || !num_arg(argv[1], &y, "pow")) {
        return NULL;
    }
    if (x == 0 && y < 0) {
        return py_raise(Exc_ValueError, "math domain error");
    }
    if (x < 0 && y != floor(y)) {
        return py_raise(Exc_ValueError, "math domain error");
    }
    return math_result(dm_pow(x, y), x);
}

static V m_atan2(int argc, V *argv, V kw)
{
    (void)kw;
    double y, x;
    if (!check_args("atan2", argc, 2, 2) || !num_arg(argv[0], &y, "atan2") || !num_arg(argv[1], &x, "atan2")) {
        return NULL;
    }
    return float_new(dm_atan2(y, x));
}

static V m_hypot(int argc, V *argv, V kw)
{
    (void)kw;
    double s = 0, scale = 0;
    double v[64];
    int    n = argc < 64 ? argc : 64;
    for (int i = 0; i < n; i++) {
        if (!num_arg(argv[i], &v[i], "hypot")) {
            return NULL;
        }
        v[i] = fabs(v[i]);
        if (v[i] > scale) {
            scale = v[i];
        }
    }
    if (scale == 0) {
        return float_new(0.0);
    }
    for (int i = 0; i < n; i++) {
        s += (v[i] / scale) * (v[i] / scale);
    }
    return float_new(scale * sqrt(s));
}

static V int_of(V v, const char *fn)
{
    if (TYPE(v) == &FloatType) {
        return py_raise(Exc_TypeError, "'float' object cannot be interpreted as an integer");
    }
    (void)fn;
    return index_(v);
}

static V m_floor(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("floor", argc, 1, 1)) {
        return NULL;
    }
    if (IS_INTLIKE(argv[0])) {
        return index_(argv[0]);
    }
    if (TYPE(argv[0]) != &FloatType && type_lookup(TYPE(argv[0]), s___floor__) != NULL) {
        return call_method(argv[0], "__floor__", 0, NULL);
    }
    double x;
    if (!num_arg(argv[0], &x, "floor")) {
        return NULL;
    }
    return int_from_double(floor(x));
}

static V m_ceil(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("ceil", argc, 1, 1)) {
        return NULL;
    }
    if (IS_INTLIKE(argv[0])) {
        return index_(argv[0]);
    }
    if (TYPE(argv[0]) != &FloatType && type_lookup(TYPE(argv[0]), s___ceil__) != NULL) {
        return call_method(argv[0], "__ceil__", 0, NULL);
    }
    double x;
    if (!num_arg(argv[0], &x, "ceil")) {
        return NULL;
    }
    return int_from_double(ceil(x));
}

static V m_trunc(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("trunc", argc, 1, 1)) {
        return NULL;
    }
    if (IS_INTLIKE(argv[0])) {
        return index_(argv[0]);
    }
    if (TYPE(argv[0]) != &FloatType && type_lookup(TYPE(argv[0]), s___trunc__) != NULL) {
        return call_method(argv[0], "__trunc__", 0, NULL);
    }
    double x;
    if (!num_arg(argv[0], &x, "trunc")) {
        return NULL;
    }
    return int_from_double(trunc(x));
}

static V m_factorial(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("factorial", argc, 1, 1)) {
        return NULL;
    }
    V n = int_of(argv[0], "factorial");
    if (n == NULL) {
        return NULL;
    }
    int64_t k;
    if (!int_to_i64(n, &k)) {
        return py_raise(Exc_OverflowError, "factorial() argument should not exceed %ld", (long)INT64_MAX);
    }
    if (k < 0) {
        return py_raise(Exc_ValueError, "factorial() not defined for negative values");
    }
    /* Products of halves, so the big multiplications are few and balanced. */
    V r = MKSMALL(1);
    for (int64_t i = 2; i <= k; i++) {
        r = int_binop(r, MKSMALL(i), OP_MUL);
        if (r == NULL) {
            return NULL;
        }
    }
    return r;
}

static V gcd2(V a, V b)
{
    if (int_sign(a) < 0) {
        a = int_neg(a);
    }
    if (int_sign(b) < 0) {
        b = int_neg(b);
    }
    while (int_sign(b) != 0) {
        V t = int_binop(a, b, OP_MOD);
        a   = b;
        b   = t;
    }
    return a;
}

static V m_gcd(int argc, V *argv, V kw)
{
    (void)kw;
    V g = MKSMALL(0);
    for (int i = 0; i < argc; i++) {
        V x = int_of(argv[i], "gcd");
        if (x == NULL) {
            return NULL;
        }
        g = gcd2(g, x);
    }
    return g;
}

static V m_lcm(int argc, V *argv, V kw)
{
    (void)kw;
    V l = MKSMALL(1);
    for (int i = 0; i < argc; i++) {
        V x = int_of(argv[i], "lcm");
        if (x == NULL) {
            return NULL;
        }
        if (int_sign(x) == 0) {
            return MKSMALL(0);
        }
        V g = gcd2(l, x);
        l   = int_binop(int_binop(l, g, OP_FLOORDIV), x, OP_MUL);
        if (int_sign(l) < 0) {
            l = int_neg(l);
        }
    }
    return l;
}

static V m_isqrt(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("isqrt", argc, 1, 1)) {
        return NULL;
    }
    V n = int_of(argv[0], "isqrt");
    if (n == NULL) {
        return NULL;
    }
    if (int_sign(n) < 0) {
        return py_raise(Exc_ValueError, "isqrt() argument must be nonnegative");
    }
    if (int_sign(n) == 0) {
        return MKSMALL(0);
    }
    /* Newton's method on ints, from a start above the root. */
    int64_t bits = SMALL(int_bit_length(n));
    V       x    = int_binop(MKSMALL(1), int_from_i64((bits + 1) / 2 + 1), OP_LSHIFT);
    for (;;) {
        V y = int_binop(int_binop(x, int_binop(n, x, OP_FLOORDIV), OP_ADD), MKSMALL(1), OP_RSHIFT);
        if (int_cmp(y, x) >= 0) {
            return x;
        }
        x = y;
    }
}

static V m_comb(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("comb", argc, 2, 2)) {
        return NULL;
    }
    V n = int_of(argv[0], "comb"), k = int_of(argv[1], "comb");
    if (n == NULL || k == NULL) {
        return NULL;
    }
    if (int_sign(n) < 0 || int_sign(k) < 0) {
        return py_raise(Exc_ValueError, "%s must be a non-negative integer", int_sign(n) < 0 ? "n" : "k");
    }
    if (int_cmp(k, n) > 0) {
        return MKSMALL(0);
    }
    V nk = int_binop(n, k, OP_SUB);
    if (int_cmp(nk, k) < 0) {
        k = nk;
    }
    int64_t kk;
    if (!int_to_i64(k, &kk)) {
        return py_raise(Exc_OverflowError, "k too large");
    }
    V r = MKSMALL(1);
    for (int64_t i = 0; i < kk; i++) {
        r = int_binop(int_binop(r, int_binop(n, int_from_i64(i), OP_SUB), OP_MUL), int_from_i64(i + 1), OP_FLOORDIV);
    }
    return r;
}

static V m_perm(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("perm", argc, 1, 2)) {
        return NULL;
    }
    V n = int_of(argv[0], "perm");
    V k = argc > 1 && argv[1] != None ? int_of(argv[1], "perm") : n;
    if (n == NULL || k == NULL) {
        return NULL;
    }
    if (int_sign(n) < 0 || int_sign(k) < 0) {
        return py_raise(Exc_ValueError, "%s must be a non-negative integer", int_sign(n) < 0 ? "n" : "k");
    }
    if (int_cmp(k, n) > 0) {
        return MKSMALL(0);
    }
    int64_t kk;
    if (!int_to_i64(k, &kk)) {
        return py_raise(Exc_OverflowError, "k too large");
    }
    V r = MKSMALL(1);
    for (int64_t i = 0; i < kk; i++) {
        r = int_binop(r, int_binop(n, int_from_i64(i), OP_SUB), OP_MUL);
    }
    return r;
}

static V m_isfinite(int argc, V *argv, V kw)
{
    (void)kw;
    double x;
    if (!check_args("isfinite", argc, 1, 1) || !num_arg(argv[0], &x, "isfinite")) {
        return NULL;
    }
    return BOOL(x == x && x < 1.7976931348623157e308 * 2 && x > -1.7976931348623157e308 * 2 &&
                x - x == 0);
}

static V m_isinf(int argc, V *argv, V kw)
{
    (void)kw;
    double x;
    if (!check_args("isinf", argc, 1, 1) || !num_arg(argv[0], &x, "isinf")) {
        return NULL;
    }
    return BOOL(x == x && x - x != 0);
}

static V m_isnan(int argc, V *argv, V kw)
{
    (void)kw;
    double x;
    if (!check_args("isnan", argc, 1, 1) || !num_arg(argv[0], &x, "isnan")) {
        return NULL;
    }
    return BOOL(x != x);
}

static V m_isclose(int argc, V *argv, V kw)
{
    double a, b, rt = 1e-9, at = 0;
    if (argc != 2 || !num_arg(argv[0], &a, "isclose") || !num_arg(argv[1], &b, "isclose")) {
        return ts.exc ? NULL : py_raise(Exc_TypeError, "isclose() takes exactly 2 positional arguments");
    }
    V r = kwarg(kw, "rel_tol"), t = kwarg(kw, "abs_tol");
    if ((r != NULL && !num_arg(r, &rt, "isclose")) || (t != NULL && !num_arg(t, &at, "isclose"))) {
        return NULL;
    }
    if (a == b) {
        return True_;
    }
    if (a - a != 0 || b - b != 0) {
        return False_;
    }
    double d = fabs(a - b);
    return BOOL(d <= fabs(rt * b) || d <= fabs(rt * a) || d <= at);
}

static V m_copysign(int argc, V *argv, V kw)
{
    (void)kw;
    double x, y;
    if (!check_args("copysign", argc, 2, 2) || !num_arg(argv[0], &x, "copysign") || !num_arg(argv[1], &y, "copysign")) {
        return NULL;
    }
    uint64_t a, b;
    memcpy(&a, &x, 8);
    memcpy(&b, &y, 8);
    a = (a & ~(1ull << 63)) | (b & (1ull << 63));
    memcpy(&x, &a, 8);
    return float_new(x);
}

static V m_fmod(int argc, V *argv, V kw)
{
    (void)kw;
    double x, y;
    if (!check_args("fmod", argc, 2, 2) || !num_arg(argv[0], &x, "fmod") || !num_arg(argv[1], &y, "fmod")) {
        return NULL;
    }
    if (y == 0) {
        return py_raise(Exc_ValueError, "math domain error");
    }
    return float_new(fmod(x, y));
}

static V m_modf(int argc, V *argv, V kw)
{
    (void)kw;
    double x;
    if (!check_args("modf", argc, 1, 1) || !num_arg(argv[0], &x, "modf")) {
        return NULL;
    }
    double i = trunc(x);
    return tuple_pack(2, float_new(x - i), float_new(i));
}

static V m_frexp(int argc, V *argv, V kw)
{
    (void)kw;
    double x;
    if (!check_args("frexp", argc, 1, 1) || !num_arg(argv[0], &x, "frexp")) {
        return NULL;
    }
    if (x == 0 || x != x || x - x != 0) {
        return tuple_pack(2, float_new(x), MKSMALL(0));
    }
    int    e = 0;
    double m = fabs(x);
    while (m >= 1) {
        m /= 2, e++;
    }
    while (m < 0.5) {
        m *= 2, e--;
    }
    return tuple_pack(2, float_new(x < 0 ? -m : m), MKSMALL(e));
}

static V m_ldexp(int argc, V *argv, V kw)
{
    (void)kw;
    double  x;
    int64_t e;
    if (!check_args("ldexp", argc, 2, 2) || !num_arg(argv[0], &x, "ldexp") || index_i64(argv[1], &e) < 0) {
        return NULL;
    }
    return math_result(dtoa_ldexp(x, (int)(e > 100000 ? 100000 : e < -100000 ? -100000 : e)), x);
}

static V m_fsum(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("fsum", argc, 1, 1)) {
        return NULL;
    }
    V it = iter_(argv[0]);
    if (it == NULL) {
        return NULL;
    }
    /* Shewchuk's exact partial sums, as CPython's fsum. */
    double p[64];
    int    np = 0;
    for (;;) {
        V v = next_(it);
        if (v == NULL) {
            break;
        }
        double x;
        if (!num_arg(v, &x, "fsum")) {
            return NULL;
        }
        int i = 0;
        for (int j = 0; j < np; j++) {
            double y = p[j];
            if (fabs(x) < fabs(y)) {
                double t = x;
                x        = y;
                y        = t;
            }
            double hi = x + y, lo = y - (hi - x);
            if (lo != 0) {
                p[i++] = lo;
            }
            x = hi;
        }
        np = i;
        if (np < 64) {
            p[np++] = x;
        }
    }
    if (ts.exc != NULL) {
        return NULL;
    }
    /* The partials summed from the top, with the half-way case rounded as
     * the exact sum says. */
    double hi = 0, lo = 0;
    int    n  = np;
    if (n > 0) {
        hi = p[--n];
        while (n > 0) {
            double x  = hi, y = p[--n];
            hi        = x + y;
            double yr = hi - x;
            lo        = y - yr;
            if (lo != 0) {
                break;
            }
        }
        if (n > 0 && ((lo < 0 && p[n - 1] < 0) || (lo > 0 && p[n - 1] > 0))) {
            double y  = lo * 2;
            double x  = hi + y;
            double yr = x - hi;
            if (y == yr) {
                hi = x;
            }
        }
    }
    return float_new(hi);
}

static V m_prod(int argc, V *argv, V kw)
{
    if (argc != 1) {
        return py_raise(Exc_TypeError, "prod() takes exactly 1 positional argument");
    }
    V st  = kwarg(kw, "start");
    V acc = st != NULL ? st : MKSMALL(1);
    V it  = iter_(argv[0]);
    if (it == NULL) {
        return NULL;
    }
    for (;;) {
        V v = next_(it);
        if (v == NULL) {
            return ts.exc != NULL ? NULL : acc;
        }
        acc = binop(acc, v, OP_MUL);
        if (acc == NULL) {
            return NULL;
        }
    }
}

static V m_dist(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("dist", argc, 2, 2)) {
        return NULL;
    }
    V a = list_from_iter(argv[0]), b = list_from_iter(argv[1]);
    if (a == NULL || b == NULL) {
        return NULL;
    }
    if (AS_LIST(a)->n != AS_LIST(b)->n) {
        return py_raise(Exc_ValueError, "both points must have the same number of dimensions");
    }
    double s = 0;
    for (int64_t i = 0; i < AS_LIST(a)->n; i++) {
        double x, y;
        if (!num_arg(AS_LIST(a)->items[i], &x, "dist") || !num_arg(AS_LIST(b)->items[i], &y, "dist")) {
            return NULL;
        }
        s += (x - y) * (x - y);
    }
    return float_new(sqrt(s));
}

/* erf by its series near zero and its continued fraction past that; gamma by Lanczos. */
static double erf_(double x)
{
    double ax = fabs(x);
    if (ax < 2.5) {
        double sum = 0, term = x, x2 = x * x;
        for (int n = 0; n < 60; n++) {
            sum += term / (2 * n + 1);
            term *= -x2 / (n + 1);
        }
        return 2 / sqrt(M_PI) * sum;
    }
    /* erfc by continued fraction */
    double f = 0;
    for (int n = 60; n >= 1; n--) {
        f = n / 2.0 / (ax + f);
    }
    double erfc = exp(-ax * ax) / sqrt(M_PI) / (ax + f);
    return x > 0 ? 1 - erfc : erfc - 1;
}

MATH1(erf, erf_(x), (void)0)
MATH1(erfc, 1.0 - erf_(x), (void)0)

static double lgamma_pos(double x)
{
    static const double g = 7, c[] = { 0.99999999999980993,  676.5203681218851,     -1259.1392167224028,
                                       771.32342877765313,   -176.61502916214059,   12.507343278686905,
                                       -0.13857109526572012, 9.9843695780195716e-6, 1.5056327351493116e-7 };
    x -= 1;
    double a = c[0];
    double t = x + g + 0.5;
    for (int i = 1; i < 9; i++) {
        a += c[i] / (x + i);
    }
    return 0.5 * log(2 * M_PI) + (x + 0.5) * log(t) - t + log(a);
}

static V m_gamma(int argc, V *argv, V kw)
{
    (void)kw;
    double x;
    if (!check_args("gamma", argc, 1, 1) || !num_arg(argv[0], &x, "gamma")) {
        return NULL;
    }
    if (x == floor(x) && x <= 0) {
        return py_raise(Exc_ValueError, "math domain error");
    }
    if (x == floor(x) && x <= 25) {
        double r = 1;
        for (int i = 2; i < (int)x; i++) {
            r *= i;
        }
        return float_new(r);
    }
    if (x < 0.5) {
        return math_result(M_PI / (sin(M_PI * x) * exp(lgamma_pos(1 - x))), x);
    }
    return math_result(exp(lgamma_pos(x)), x);
}

static V m_lgamma(int argc, V *argv, V kw)
{
    (void)kw;
    double x;
    if (!check_args("lgamma", argc, 1, 1) || !num_arg(argv[0], &x, "lgamma")) {
        return NULL;
    }
    if (x == floor(x) && x <= 0) {
        return py_raise(Exc_ValueError, "math domain error");
    }
    if (x < 0.5) {
        return float_new(log(M_PI / fabs(sin(M_PI * x))) - lgamma_pos(1 - x));
    }
    return float_new(lgamma_pos(x));
}

/* -- random: xoshiro256**, seeded by splitmix64 -------------------------------------------------- */

static uint64_t rng[4];

static uint64_t splitmix(uint64_t *x)
{
    uint64_t z = (*x += 0x9E3779B97F4A7C15ull);
    z          = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z          = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static void rng_seed(uint64_t s)
{
    for (int i = 0; i < 4; i++) {
        rng[i] = splitmix(&s);
    }
}

static uint64_t rotl(uint64_t x, int k)
{
    return (x << k) | (x >> (64 - k));
}

static uint64_t rng_next(void)
{
    const uint64_t r = rotl(rng[1] * 5, 7) * 9;
    const uint64_t t = rng[1] << 17;
    rng[2] ^= rng[0];
    rng[3] ^= rng[1];
    rng[1] ^= rng[2];
    rng[0] ^= rng[3];
    rng[2] ^= t;
    rng[3] = rotl(rng[3], 45);
    return r;
}

static double rng_double(void)
{
    return (double)(rng_next() >> 11) * (1.0 / 9007199254740992.0);
}

/* A uniform int in [0, n) for n > 0, of any size. */
static V rng_below(V n)
{
    int64_t k;
    if (int_to_i64(n, &k) && k > 0) {
        uint64_t un = (uint64_t)k, lim = UINT64_MAX - UINT64_MAX % un, x;
        do {
            x = rng_next();
        } while (x >= lim);
        return int_from_u64(x % un);
    }
    int64_t bits = SMALL(int_bit_length(n));
    for (;;) {
        V r = MKSMALL(0);
        for (int64_t b = 0; b < bits; b += 32) {
            r = int_binop(int_binop(r, MKSMALL(32), OP_LSHIFT), int_from_u64(rng_next() >> 32), OP_OR);
        }
        r = int_binop(r, int_binop(int_binop(MKSMALL(1), int_from_i64(bits), OP_LSHIFT), MKSMALL(1), OP_SUB), OP_AND);
        if (int_cmp(r, n) < 0) {
            return r;
        }
    }
}

static V r_seed(int argc, V *argv, V kw)
{
    (void)kw;
    if (argc == 0 || argv[0] == None) {
        rng_seed(plat_clock_ns() ^ (uint64_t)(plat_time() * 1e6));
        return None;
    }
    int64_t h = IS_INTLIKE(argv[0]) ? 0 : hash_(argv[0]);
    if (IS_INTLIKE(argv[0])) {
        V v = index_(argv[0]);
        if (!int_to_i64(v, &h)) {
            h = hash_(v);
        }
    }
    if (h == -1 && ts.exc != NULL) {
        return NULL;
    }
    rng_seed((uint64_t)h);
    return None;
}

static V r_random(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return float_new(rng_double());
}

static V r_uniform(int argc, V *argv, V kw)
{
    (void)kw;
    double a, b;
    if (!check_args("uniform", argc, 2, 2) || !num_arg(argv[0], &a, "uniform") || !num_arg(argv[1], &b, "uniform")) {
        return NULL;
    }
    return float_new(a + (b - a) * rng_double());
}

static V r_randrange(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("randrange", argc, 1, 3)) {
        return NULL;
    }
    V start = argc > 1 ? index_(argv[0]) : MKSMALL(0);
    V stop  = argc > 1 ? index_(argv[1]) : index_(argv[0]);
    V step  = argc > 2 ? index_(argv[2]) : MKSMALL(1);
    if (start == NULL || stop == NULL || step == NULL) {
        return NULL;
    }
    if (int_sign(step) == 0) {
        return py_raise(Exc_ValueError, "zero step for randrange()");
    }
    V width = int_binop(stop, start, OP_SUB);
    V n     = int_binop(int_binop(width, int_binop(step, int_sign(step) > 0 ? MKSMALL(-1) : MKSMALL(1), OP_ADD), OP_ADD),
                        step, OP_FLOORDIV);
    if (int_sign(n) <= 0) {
        return py_raise(Exc_ValueError, "empty range in randrange(%s, %s)", cstr(int_to_str(start, 10)),
                        cstr(int_to_str(stop, 10)));
    }
    return int_binop(start, int_binop(step, rng_below(n), OP_MUL), OP_ADD);
}

static V r_randint(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("randint", argc, 2, 2)) {
        return NULL;
    }
    V a = index_(argv[0]), b = index_(argv[1]);
    if (a == NULL || b == NULL) {
        return NULL;
    }
    V n = int_binop(int_binop(b, a, OP_SUB), MKSMALL(1), OP_ADD);
    if (int_sign(n) <= 0) {
        return py_raise(Exc_ValueError, "empty range in randrange(%s, %s)", cstr(int_to_str(a, 10)),
                        cstr(int_to_str(int_binop(b, MKSMALL(1), OP_ADD), 10)));
    }
    return int_binop(a, rng_below(n), OP_ADD);
}

static V r_choice(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("choice", argc, 1, 1)) {
        return NULL;
    }
    int64_t n = len_(argv[0]);
    if (n < 0) {
        return NULL;
    }
    if (n == 0) {
        return py_raise(Exc_IndexError, "Cannot choose from an empty sequence");
    }
    return getitem(argv[0], rng_below(int_from_i64(n)));
}

static V r_shuffle(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("shuffle", argc, 1, 1)) {
        return NULL;
    }
    if (!IS_LIST(argv[0])) {
        int64_t n = len_(argv[0]);
        if (n < 0) {
            return NULL;
        }
        for (int64_t i = n - 1; i > 0; i--) {
            V j  = rng_below(int_from_i64(i + 1));
            V a  = getitem(argv[0], int_from_i64(i)), b = getitem(argv[0], j);
            if (a == NULL || b == NULL || setitem(argv[0], int_from_i64(i), b) < 0 || setitem(argv[0], j, a) < 0) {
                return NULL;
            }
        }
        return None;
    }
    List *l = AS_LIST(argv[0]);
    for (int64_t i = l->n - 1; i > 0; i--) {
        int64_t j   = SMALL(rng_below(int_from_i64(i + 1)));
        V       t   = l->items[i];
        l->items[i] = l->items[j];
        l->items[j] = t;
    }
    return None;
}

static V r_sample(int argc, V *argv, V kw)
{
    V       pop = argc > 0 ? argv[0] : NULL, kv = argc > 1 ? argv[1] : kwarg(kw, "k");
    int64_t k;
    if (pop == NULL || kv == NULL || index_i64(kv, &k) < 0) {
        return ts.exc ? NULL : py_raise(Exc_TypeError, "sample() missing required argument");
    }
    V l = list_from_iter(IS_DICT(pop) || TYPE(pop) == &SetType ? pop : pop);
    if (l == NULL) {
        return NULL;
    }
    List *li = AS_LIST(l);
    if (k < 0 || k > li->n) {
        return py_raise(Exc_ValueError, "Sample larger than population or is negative");
    }
    for (int64_t i = 0; i < k; i++) {
        int64_t j    = i + SMALL(rng_below(int_from_i64(li->n - i)));
        V       t    = li->items[i];
        li->items[i] = li->items[j];
        li->items[j] = t;
    }
    li->n = k;
    return l;
}

static V r_choices(int argc, V *argv, V kw)
{
    V       pop = argc > 0 ? argv[0] : NULL;
    V       wv  = argc > 1 ? argv[1] : kwarg(kw, "weights");
    V       kv  = kwarg(kw, "k");
    int64_t k   = 1;
    if (pop == NULL || (kv != NULL && index_i64(kv, &k) < 0)) {
        return ts.exc ? NULL : py_raise(Exc_TypeError, "choices() missing required argument 'population'");
    }
    V l = list_from_iter(pop);
    if (l == NULL) {
        return NULL;
    }
    int64_t n = AS_LIST(l)->n;
    if (n == 0) {
        return py_raise(Exc_IndexError, "Cannot choose from an empty population");
    }
    V cum = NULL;
    double total = 0;
    if (wv != NULL && wv != None) {
        V w = list_from_iter(wv);
        if (w == NULL) {
            return NULL;
        }
        if (AS_LIST(w)->n != n) {
            return py_raise(Exc_ValueError, "The number of weights does not match the population");
        }
        cum = list_new(n);
        for (int64_t i = 0; i < n; i++) {
            double x;
            if (!num_arg(AS_LIST(w)->items[i], &x, "choices")) {
                return NULL;
            }
            total += x;
            AS_LIST(cum)->items[i] = float_new(total);
        }
    }
    V out = list_new(k);
    for (int64_t i = 0; i < k; i++) {
        if (cum == NULL) {
            AS_LIST(out)->items[i] = AS_LIST(l)->items[SMALL(rng_below(int_from_i64(n)))];
        } else {
            double  r  = rng_double() * total;
            int64_t lo = 0, hi = n - 1;
            while (lo < hi) {
                int64_t mid = (lo + hi) / 2;
                if (AS_FLOAT(AS_LIST(cum)->items[mid]) > r) {
                    hi = mid;
                } else {
                    lo = mid + 1;
                }
            }
            AS_LIST(out)->items[i] = AS_LIST(l)->items[lo];
        }
    }
    return out;
}

static V r_gauss(int argc, V *argv, V kw)
{
    (void)kw;
    double mu = 0, sigma = 1;
    if ((argc > 0 && !num_arg(argv[0], &mu, "gauss")) || (argc > 1 && !num_arg(argv[1], &sigma, "gauss"))) {
        return NULL;
    }
    double u1 = rng_double(), u2 = rng_double();
    if (u1 < 1e-300) {
        u1 = 1e-300;
    }
    return float_new(mu + sigma * sqrt(-2 * log(u1)) * cos(2 * M_PI * u2));
}

static V r_getrandbits(int argc, V *argv, V kw)
{
    (void)kw;
    int64_t k;
    if (!check_args("getrandbits", argc, 1, 1) || index_i64(argv[0], &k) < 0) {
        return NULL;
    }
    if (k < 0) {
        return py_raise(Exc_ValueError, "number of bits must be non-negative");
    }
    if (k == 0) {
        return MKSMALL(0);
    }
    return rng_below(int_binop(MKSMALL(1), int_from_i64(k), OP_LSHIFT));
}

/* -- nyrf: the terminal ------------------------------------------------------------------------------ */

static V n_getkey(int argc, V *argv, V kw)
{
    (void)kw;
    int64_t t = -1;
    if (argc > 0 && argv[0] != None && index_i64(argv[0], &t) < 0) {
        return NULL;
    }
    stdout_flush();
    if (t < 0) {
        for (;;) {
            int k = plat_getkey(1000);
            if (k != 0) {
                return MKSMALL(k);
            }
        }
    }
    int k = plat_getkey((int)t);
    return k == 0 ? None : MKSMALL(k);
}

static V n_termsize(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    int c, r;
    plat_termsize(&c, &r);
    return tuple_pack(2, MKSMALL(c), MKSMALL(r));
}

static V n_sleep(int argc, V *argv, V kw)
{
    (void)kw;
    int64_t ms;
    if (!check_args("sleep", argc, 1, 1) || index_i64(argv[0], &ms) < 0) {
        return NULL;
    }
    stdout_flush();
    plat_sleep_ms((uint64_t)(ms < 0 ? 0 : ms));
    return None;
}

static V n_clock(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return int_from_u64(plat_clock_ns() / 1000000);
}

/* -- gc -- */

static V g_collect(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    gc_collect();
    return MKSMALL(0);
}

static V g_noop(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return None;
}

static V g_isenabled(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    return True_;
}

static V g_stats(int argc, V *argv, V kw)
{
    (void)argc, (void)argv, (void)kw;
    V d = dict_new();
    dict_set_str(d, "collections", int_from_u64(gc_collections()));
    dict_set_str(d, "heap_bytes", int_from_u64(gc_heap_bytes()));
    return d;
}

/* -- setting up ----------------------------------------------------------------------------------- */

static V string_capwords(int argc, V *argv, V kw)
{
    (void)kw;
    if (!check_args("capwords", argc, 1, 2)) {
        return NULL;
    }
    V parts = call_method(argv[0], "split", argc > 1 ? 1 : 0, argv + 1);
    if (parts == NULL) {
        return NULL;
    }
    for (int64_t i = 0; i < AS_LIST(parts)->n; i++) {
        V c = call_method(AS_LIST(parts)->items[i], "capitalize", 0, NULL);
        if (c == NULL) {
            return NULL;
        }
        AS_LIST(parts)->items[i] = c;
    }
    return str_join(argc > 1 ? argv[1] : str_intern(" "), parts);
}

void modules_init(void)
{
    type_ready(&FileType);
    static const struct {
        const char *name;
        cfunc_t     fn;
    } fm[] = {
        { "read", f_read },       { "readline", f_readline }, { "readlines", f_readlines }, { "write", f_write },
        { "writelines", f_writelines }, { "flush", f_flush }, { "close", f_close },         { "__enter__", f_enter },
        { "__exit__", f_exit },   { "seek", f_seek },         { "tell", f_tell },           { "fileno", f_fileno },
        { "isatty", f_isatty },   { "readable", f_readable }, { "writable", f_writable },
    };
    for (unsigned i = 0; i < sizeof(fm) / sizeof(fm[0]); i++) {
        add_method(&FileType, fm[i].name, fm[i].fn, CF_METHOD);
    }
    add_getset(&FileType, "closed", f_get_closed, NULL);
    add_getset(&FileType, "name", f_get_name, NULL);
    add_getset(&FileType, "mode", f_get_mode, NULL);
    add_getset(&FileType, "encoding", f_get_encoding, NULL);
    dict_set(builtins_dict, str_intern("open"), cfunc_new("open", b_open, NULL, 0));

    /* sys */
    V sys    = make_module("sys");
    sys_dict = ((Module *)sys)->dict;
    sys_stdout = new_file(1, str_intern("<stdout>"), str_intern("w"), 0, 1, 0);
    ((File *)sys_stdout)->std = 1;
    ((File *)sys_stdout)->tty = plat_isatty(1);
    sys_stderr                = new_file(2, str_intern("<stderr>"), str_intern("w"), 0, 1, 0);
    ((File *)sys_stderr)->std = 1;
    ((File *)sys_stderr)->tty = 1;
    sys_stdin                 = new_file(0, str_intern("<stdin>"), str_intern("r"), 1, 0, 0);
    ((File *)sys_stdin)->std  = 1;
    mod_set(sys, "stdout", sys_stdout);
    mod_set(sys, "stderr", sys_stderr);
    mod_set(sys, "stdin", sys_stdin);
    mod_set(sys, "__stdout__", sys_stdout);
    mod_set(sys, "__stderr__", sys_stderr);
    mod_set(sys, "__stdin__", sys_stdin);
    mod_set(sys, "modules", sys_modules);
    mod_set(sys, "argv", list_new(0));
    mod_set(sys, "path", list_new(0));
    mod_set(sys, "version", str_cstr("3.14.0 (nyrf) [nyrf's own Python, in C]"));
    mod_set(sys, "version_info", tuple_pack(5, MKSMALL(3), MKSMALL(14), MKSMALL(0), str_intern("final"), MKSMALL(0)));
    mod_set(sys, "hexversion", MKSMALL(0x030E00F0));
#ifdef PLAT_NYRF
    mod_set(sys, "platform", str_intern("nyrf"));
#else
    mod_set(sys, "platform", str_intern("linux"));
#endif
    mod_set(sys, "executable", str_intern("/bin/python"));
    mod_set(sys, "byteorder", str_intern("little"));
    mod_set(sys, "maxsize", int_from_i64(INT64_MAX));
    mod_set(sys, "maxunicode", MKSMALL(0x10FFFF));
    mod_set(sys, "builtin_module_names", tuple_pack(9, str_intern("builtins"), str_intern("sys"), str_intern("os"),
                                                    str_intern("time"), str_intern("math"), str_intern("random"),
                                                    str_intern("string"), str_intern("gc"), str_intern("nyrf")));
    mod_set(sys, "_environ", dict_new());
    mod_fn(sys, "exit", s_exit);
    mod_fn(sys, "getrecursionlimit", s_getrecursionlimit);
    mod_fn(sys, "setrecursionlimit", s_setrecursionlimit);
    mod_fn(sys, "exc_info", s_exc_info);
    mod_fn(sys, "exception", s_exception);
    mod_fn(sys, "getsizeof", s_getsizeof);
    mod_fn(sys, "intern", s_intern);
    mod_fn(sys, "set_int_max_str_digits", s_set_int_max);
    mod_fn(sys, "get_int_max_str_digits", s_get_int_max);
    dict_set(sys_modules, str_intern("builtins"), module_new(str_intern("builtins")));
    ((Module *)dict_get_str(sys_modules, "builtins"))->dict = builtins_dict;

    /* os and os.path */
    V os = make_module("os");
    mod_fn(os, "getcwd", o_getcwd);
    mod_fn(os, "chdir", o_chdir);
    mod_fn(os, "listdir", o_listdir);
    mod_fn(os, "mkdir", o_mkdir);
    mod_fn(os, "makedirs", o_makedirs);
    mod_fn(os, "remove", o_remove);
    mod_fn(os, "unlink", o_remove);
    mod_fn(os, "rmdir", o_rmdir);
    mod_fn(os, "rename", o_rename);
    mod_fn(os, "replace", o_rename);
    mod_fn(os, "stat", o_stat);
    mod_fn(os, "getenv", o_getenv);
    mod_fn(os, "walk", o_walk);
    mod_fn(os, "getpid", o_getpid);
    mod_fn(os, "urandom", o_urandom);
    mod_set(os, "sep", str_intern("/"));
    mod_set(os, "linesep", str_intern("\n"));
    mod_set(os, "curdir", str_intern("."));
    mod_set(os, "pardir", str_intern(".."));
    mod_set(os, "name", str_intern("posix"));
    mod_set(os, "environ", dict_get_str(sys_dict, "_environ"));
    mod_set(os, "error", (V)Exc_OSError);
    StatResultType = (Type *)type_new_heap(str_intern("stat_result"), tuple_new(0), dict_new());
    V path         = make_module("os.path");
    mod_fn(path, "join", p_join);
    mod_fn(path, "exists", p_exists);
    mod_fn(path, "isdir", p_isdir);
    mod_fn(path, "isfile", p_isfile);
    mod_fn(path, "getsize", p_getsize);
    mod_fn(path, "getmtime", p_getmtime);
    mod_fn(path, "split", p_split);
    mod_fn(path, "basename", p_basename);
    mod_fn(path, "dirname", p_dirname);
    mod_fn(path, "splitext", p_splitext);
    mod_fn(path, "normpath", p_normpath);
    mod_fn(path, "abspath", p_abspath);
    mod_fn(path, "realpath", p_abspath);
    mod_fn(path, "isabs", p_isabs);
    mod_fn(path, "expanduser", p_expanduser);
    mod_set(path, "sep", str_intern("/"));
    mod_set(os, "path", path);
    dict_set(sys_modules, str_intern("posixpath"), path);

    /* time */
    V tm = make_module("time");
    mod_fn(tm, "time", t_time);
    mod_fn(tm, "time_ns", t_time_ns);
    mod_fn(tm, "perf_counter", t_perf);
    mod_fn(tm, "perf_counter_ns", t_perf_ns);
    mod_fn(tm, "monotonic", t_perf);
    mod_fn(tm, "monotonic_ns", t_perf_ns);
    mod_fn(tm, "process_time", t_perf);
    mod_fn(tm, "sleep", t_sleep);
    mod_fn(tm, "gmtime", t_gmtime);
    mod_fn(tm, "localtime", t_gmtime);
    mod_fn(tm, "strftime", t_strftime);
    mod_fn(tm, "mktime", t_mktime);
    mod_fn(tm, "ctime", t_ctime);
    mod_fn(tm, "asctime", t_ctime);
    mod_set(tm, "timezone", MKSMALL(0));
    mod_set(tm, "tzname", tuple_pack(2, str_intern("UTC"), str_intern("UTC")));
    StructTimeType = (Type *)type_new_heap(str_intern("struct_time"), tuple_pack(1, (V)&TupleType), dict_new());
    StructTimeType->module = str_intern("time");
    mod_set(tm, "struct_time", (V)StructTimeType);

    /* math */
    V m = make_module("math");
    static const struct {
        const char *name;
        cfunc_t     fn;
    } mm[] = {
        { "sin", m_sin },         { "cos", m_cos },         { "tan", m_tan },         { "asin", m_asin },
        { "acos", m_acos },       { "atan", m_atan },       { "sinh", m_sinh },       { "cosh", m_cosh },
        { "tanh", m_tanh },       { "exp", m_exp },         { "fabs", m_fabs },       { "log2", m_log2 },
        { "log10", m_log10 },     { "degrees", m_degrees }, { "radians", m_radians }, { "expm1", m_expm1 },
        { "log1p", m_log1p },     { "cbrt", m_cbrt },       { "sqrt", m_sqrt },       { "log", m_log },
        { "pow", m_pow },         { "atan2", m_atan2 },     { "hypot", m_hypot },     { "floor", m_floor },
        { "ceil", m_ceil },       { "trunc", m_trunc },     { "factorial", m_factorial }, { "gcd", m_gcd },
        { "lcm", m_lcm },         { "isqrt", m_isqrt },     { "comb", m_comb },       { "perm", m_perm },
        { "isfinite", m_isfinite }, { "isinf", m_isinf },   { "isnan", m_isnan },     { "isclose", m_isclose },
        { "copysign", m_copysign }, { "fmod", m_fmod },     { "modf", m_modf },       { "frexp", m_frexp },
        { "ldexp", m_ldexp },     { "fsum", m_fsum },       { "prod", m_prod },       { "dist", m_dist },
        { "erf", m_erf },         { "erfc", m_erfc },       { "gamma", m_gamma },     { "lgamma", m_lgamma },
    };
    for (unsigned i = 0; i < sizeof(mm) / sizeof(mm[0]); i++) {
        mod_fn(m, mm[i].name, mm[i].fn);
    }
    mod_set(m, "pi", float_new(M_PI));
    mod_set(m, "e", float_new(M_E));
    mod_set(m, "tau", float_new(2 * M_PI));
    mod_set(m, "inf", float_new(INFINITY));
    mod_set(m, "nan", float_new(NAN));

    /* random */
    V r = make_module("random");
    rng_seed(plat_clock_ns() ^ 0x5DEECE66Dull);
    mod_fn(r, "seed", r_seed);
    mod_fn(r, "random", r_random);
    mod_fn(r, "uniform", r_uniform);
    mod_fn(r, "randrange", r_randrange);
    mod_fn(r, "randint", r_randint);
    mod_fn(r, "choice", r_choice);
    mod_fn(r, "choices", r_choices);
    mod_fn(r, "shuffle", r_shuffle);
    mod_fn(r, "sample", r_sample);
    mod_fn(r, "gauss", r_gauss);
    mod_fn(r, "normalvariate", r_gauss);
    mod_fn(r, "getrandbits", r_getrandbits);

    /* string */
    V s = make_module("string");
    mod_set(s, "ascii_lowercase", str_intern("abcdefghijklmnopqrstuvwxyz"));
    mod_set(s, "ascii_uppercase", str_intern("ABCDEFGHIJKLMNOPQRSTUVWXYZ"));
    mod_set(s, "ascii_letters", str_intern("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"));
    mod_set(s, "digits", str_intern("0123456789"));
    mod_set(s, "hexdigits", str_intern("0123456789abcdefABCDEF"));
    mod_set(s, "octdigits", str_intern("01234567"));
    mod_set(s, "punctuation", str_cstr("!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~"));
    mod_set(s, "whitespace", str_cstr(" \t\n\r\x0b\x0c"));
    mod_set(s, "printable", str_cstr("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~ \t\n\r\x0b\x0c"));
    mod_fn(s, "capwords", string_capwords);

    /* gc */
    V g = make_module("gc");
    mod_fn(g, "collect", g_collect);
    mod_fn(g, "enable", g_noop);
    mod_fn(g, "disable", g_noop);
    mod_fn(g, "isenabled", g_isenabled);
    mod_fn(g, "stats", g_stats);

    /* nyrf */
    V n = make_module("nyrf");
    mod_fn(n, "getkey", n_getkey);
    mod_fn(n, "termsize", n_termsize);
    mod_fn(n, "sleep", n_sleep);
    mod_fn(n, "clock", n_clock);
    mod_set(n, "KEY_UP", MKSMALL(0x100));
    mod_set(n, "KEY_DOWN", MKSMALL(0x101));
    mod_set(n, "KEY_LEFT", MKSMALL(0x102));
    mod_set(n, "KEY_RIGHT", MKSMALL(0x103));
    mod_set(n, "KEY_HOME", MKSMALL(0x104));
    mod_set(n, "KEY_END", MKSMALL(0x105));
    mod_set(n, "KEY_DELETE", MKSMALL(0x106));
    mod_set(n, "KEY_ENTER", MKSMALL('\n'));
    mod_set(n, "KEY_ESC", MKSMALL(0x1B));
    mod_set(n, "KEY_BACKSPACE", MKSMALL(0x08));
}

void modules_trace_static(void)
{
    gc_mark(sys_stdout);
    gc_mark(sys_stdin);
    gc_mark(sys_stderr);
    gc_mark((V)StatResultType);
    gc_mark((V)StructTimeType);
}
