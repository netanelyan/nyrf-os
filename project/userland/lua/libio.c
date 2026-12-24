/* Lua's io and os libraries, over userland/lang/plat.h.
 *
 * A file is a userdata holding a descriptor and a buffer each way. Writes
 * to io.stdout go through the same buffer as print, so the two keep their
 * order; io.stderr flushes it first. Reading the terminal goes a line at a
 * time through plat_readline, so a program's io.read() gets nyrf's line
 * editing and history. nyrf has no time zones for programs, so os.date
 * and os.time both work in UTC, and agree with each other. */

#include "lua.h"

#define RBUF 4096
#define WBUF 4096

typedef struct {
    int    fd;
    int    readable, writable;
    int    closed;
    int    std; /* 1 stdin, 2 stdout, 3 stderr */
    int    eof;
    char  *rbuf;
    size_t rpos, rlen;
    char  *wbuf;
    size_t wlen;
    int    werr; /* a write that failed since it was last asked: its errno */
} LFile;

static Table *file_meta;

/* -- buffered input and output -- */

/* A write to the file itself, its failure kept for the next write, flush
 * or close to answer with - as C's stdio does, so a full disk is reported
 * instead of the script writing on into nothing. */
static void put_fd(LFile *f, const char *s, size_t n)
{
    const long w = plat_write(f->fd, s, n);
    if (w != (long)n && f->werr == 0) {
        f->werr = w < 0 ? (int)-w : 28; /* a short write: the disk is full */
    }
}

static void flush_w(LFile *f)
{
    if (f->wlen > 0) {
        put_fd(f, f->wbuf, f->wlen);
        f->wlen = 0;
    }
}

/* nil, why, errno - or 0 for none: the answer of a write that failed. */
static int write_failed(lua_State *L, LFile *f);

static void f_putn(LFile *f, const char *s, size_t n)
{
    if (f->std == 2) {
        out_write(1, s, n);
        return;
    }
    if (f->std == 3) {
        out_flush();
        plat_write(2, s, n);
        return;
    }
    if (f->wbuf == NULL) {
        f->wbuf = mem_alloc(WBUF);
    }
    if (f->wlen + n > WBUF) {
        flush_w(f);
        if (n > WBUF) {
            put_fd(f, s, n);
            return;
        }
    }
    memcpy(f->wbuf + f->wlen, s, n);
    f->wlen += n;
}

static int fill(LFile *f)
{
    if (f->rpos < f->rlen) {
        return 1;
    }
    if (f->eof) {
        return 0;
    }
    if (f->rbuf == NULL) {
        f->rbuf = mem_alloc(RBUF);
    }
    f->rpos = f->rlen = 0;
    if (f->std == 1) {
        out_flush();
        if (plat_isatty(0)) {
            const int k = plat_readline("", f->rbuf, RBUF - 1);
            if (k < 0) {
                return 0; /* the end, for now: the terminal can give more later */
            }
            f->rbuf[k] = '\n';
            f->rlen    = (size_t)k + 1;
            return 1;
        }
    }
    const long n = plat_read(f->fd, f->rbuf, RBUF);
    if (n <= 0) {
        f->eof = 1;
        return 0;
    }
    f->rlen = (size_t)n;
    return 1;
}

static int f_getc(LFile *f)
{
    return fill(f) ? (unsigned char)f->rbuf[f->rpos++] : -1;
}

static int f_peek(LFile *f)
{
    return fill(f) ? (unsigned char)f->rbuf[f->rpos] : -1;
}

/* -- files as values -- */

static Udata *new_file(lua_State *L, int fd, int r, int w, int std)
{
    Udata *u   = luaU_new(sizeof(LFile), UD_FILE);
    u->meta    = file_meta;
    LFile *f   = (LFile *)u->data;
    f->fd      = fd;
    f->readable = r;
    f->writable = w;
    f->std     = std;
    lua_push(L, vobj(T_UDATA, u));
    return u;
}

void lua_file_finalize(Udata *u)
{
    LFile *f = (LFile *)u->data;
    if (!f->closed) {
        flush_w(f);
        if (f->std == 0) {
            plat_close(f->fd);
        }
        f->closed = 1;
    }
    mem_free(f->rbuf);
    mem_free(f->wbuf);
    f->rbuf = f->wbuf = NULL;
}

static LFile *to_file(lua_State *L, int i, int open)
{
    const Value *v = luaL_arg(L, i);
    if (v->tt != T_UDATA || udv(v)->kind != UD_FILE) {
        luaL_typeerror(L, i, "FILE*");
    }
    LFile *f = (LFile *)udv(v)->data;
    if (open && f->closed) {
        luaL_error(L, "attempt to use a closed file");
    }
    return f;
}

static Value reg_get(const char *k)
{
    return luaH_getstr(G.registry, luaS_new(k));
}

static void reg_set(lua_State *L, const char *k, Value v)
{
    luaH_setstr(L, G.registry, luaS_new(k), &v);
}

/* The words C's strerror has for the errors nyrf's calls give. */
static const char *errtext(int err)
{
    switch (err) {
    case 2: return "No such file or directory";
    case 9: return "Bad file descriptor";
    case 12: return "Cannot allocate memory";
    case 13: return "Permission denied";
    case 17: return "File exists";
    case 20: return "Not a directory";
    case 21: return "Is a directory";
    case 22: return "Invalid argument";
    case 24: return "Too many open files";
    case 28: return "No space left on device";
    case 29: return "Illegal seek";
    case 36: return "File name too long";
    case 39: return "Directory not empty";
    default: return "Input/output error";
    }
}

/* nil, "what: why", errno: how a failed io or os function answers. err is
 * the call's negative answer, or a positive errno. */
static int fail(lua_State *L, const char *what, int err)
{
    if (err < 0) {
        err = -err;
    }
    if (err == 1 || err == 0) {
        err = 2; /* a bare -1: the commonest cause */
    }
    lua_push(L, vnil());
    lua_pushfstr(L, "%s: %s", what, errtext(err));
    lua_push(L, vint(err));
    return 3;
}

static int write_failed(lua_State *L, LFile *f)
{
    if (f->werr == 0) {
        return 0;
    }
    const int err = f->werr;
    f->werr       = 0;
    lua_push(L, vnil());
    lua_pushfstr(L, "%s", errtext(err));
    lua_push(L, vint(err));
    return 3;
}

/* -- reading -- */

static int read_line(lua_State *L, LFile *f, int chop)
{
    Buf b = { 0 };
    int c = -1;
    while ((c = f_getc(f)) != -1 && c != '\n') {
        buf_addc(&b, (char)c);
    }
    if (c == '\n' && !chop) {
        buf_addc(&b, '\n');
    }
    if (c == -1 && b.n == 0) {
        buf_free(&b);
        lua_push(L, vnil());
        return 0;
    }
    lua_pushlstr(L, b.p != NULL ? b.p : "", b.n);
    buf_free(&b);
    return 1;
}

static void read_all(lua_State *L, LFile *f)
{
    Buf b = { 0 };
    while (fill(f)) {
        buf_add(&b, f->rbuf + f->rpos, f->rlen - f->rpos);
        f->rpos = f->rlen;
    }
    lua_pushlstr(L, b.p != NULL ? b.p : "", b.n);
    buf_free(&b);
}

static int read_chars(lua_State *L, LFile *f, int64_t n)
{
    if (n == 0) {
        const int ok = f_peek(f) != -1;
        if (ok) {
            lua_pushlstr(L, "", 0);
        } else {
            lua_push(L, vnil());
        }
        return ok;
    }
    Buf b = { 0 };
    while (n > 0 && fill(f)) {
        size_t k = f->rlen - f->rpos;
        if ((int64_t)k > n) {
            k = (size_t)n;
        }
        buf_add(&b, f->rbuf + f->rpos, k);
        f->rpos += k;
        n -= (int64_t)k;
    }
    if (b.n == 0) {
        lua_push(L, vnil());
        return 0;
    }
    lua_pushlstr(L, b.p, b.n);
    buf_free(&b);
    return 1;
}

static int read_number(lua_State *L, LFile *f)
{
    char buf[201];
    int  n = 0, c;
    while ((c = f_peek(f)) == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
        f->rpos++;
    }
    int hex = 0;
    if ((c = f_peek(f)) == '+' || c == '-') {
        buf[n++] = (char)f_getc(f);
    }
    if (f_peek(f) == '0') {
        buf[n++] = (char)f_getc(f);
        if ((c = f_peek(f)) == 'x' || c == 'X') {
            buf[n++] = (char)f_getc(f);
            hex      = 1;
        }
    }
    int expo = 0;
    while (n < 200) {
        c = f_peek(f);
        if (c == -1) {
            break;
        }
        const int digit = (c >= '0' && c <= '9') || (hex && ((c | 0x20) >= 'a' && (c | 0x20) <= 'f'));
        if (digit || c == '.') {
            buf[n++] = (char)f_getc(f);
        } else if (!expo && ((hex && (c == 'p' || c == 'P')) || (!hex && (c == 'e' || c == 'E')))) {
            buf[n++] = (char)f_getc(f);
            expo     = 1;
            if ((c = f_peek(f)) == '+' || c == '-') {
                buf[n++] = (char)f_getc(f);
            }
        } else {
            break;
        }
    }
    buf[n] = '\0';
    Value v;
    if (n > 0 && luaO_str2num(buf, (size_t)n, &v)) {
        lua_push(L, v);
        return 1;
    }
    lua_push(L, vnil());
    return 0;
}

/* The formats from argument first on: the values read. */
static int g_read(lua_State *L, LFile *f, int first)
{
    const int n = nargs(L);
    if (!f->readable) {
        lua_push(L, vnil());
        lua_pushstr(L, "file not open for reading");
        lua_push(L, vint(9));
        return 3;
    }
    if (n < first) {
        read_line(L, f, 1);
        return 1;
    }
    int count = 0;
    for (int i = first; i <= n; i++) {
        const Value *fmt = ARG(L, i);
        int          ok;
        if (fmt->tt == T_INT || fmt->tt == T_FLT) {
            ok = read_chars(L, f, luaL_checkint(L, i));
        } else {
            const char *p = luaL_checkstr(L, i)->s;
            if (*p == '*') {
                p++;
            }
            switch (*p) {
            case 'n': ok = read_number(L, f); break;
            case 'l': ok = read_line(L, f, 1); break;
            case 'L': ok = read_line(L, f, 0); break;
            case 'a': read_all(L, f), ok = 1; break;
            default: luaL_argerror(L, i, "invalid format");
            }
        }
        count++;
        if (!ok) {
            break;
        }
    }
    return count;
}

static int g_write(lua_State *L, LFile *f, int first, const Value *self)
{
    const int n = nargs(L);
    for (int i = first; i <= n; i++) {
        const Value *v = ARG(L, i);
        if (isnum(v)) {
            /* as C's "%.14g": io.write(1.0) is "1", where tostring gives "1.0" */
            char buf[64];
            int  k;
            if (v->tt == T_FLT && v->u.n == v->u.n) {
                k = dtoa_format(buf, sizeof(buf), v->u.n, 'g', 14, 0);
            } else {
                k = luaO_fmtnum(buf, v);
            }
            f_putn(f, buf, (size_t)k);
        } else {
            String *s = luaL_checkstr(L, i);
            f_putn(f, s->s, s->len);
        }
    }
    const int failed = write_failed(L, f);
    if (failed) {
        return failed;
    }
    lua_push(L, *self);
    return 1;
}

/* -- file methods -- */

static int f_read(lua_State *L)
{
    return g_read(L, to_file(L, 1, 1), 2);
}

static int f_write(lua_State *L)
{
    LFile      *f    = to_file(L, 1, 1);
    const Value self = *ARG(L, 1);
    return g_write(L, f, 2, &self);
}

static int close_file(lua_State *L, LFile *f)
{
    if (f->std != 0) {
        lua_push(L, vnil());
        lua_pushstr(L, "cannot close standard file");
        return 2;
    }
    flush_w(f);
    plat_close(f->fd);
    f->closed = 1;
    const int failed = write_failed(L, f);
    if (failed) {
        return failed;
    }
    lua_push(L, vbool(1));
    return 1;
}

static int f_close(lua_State *L)
{
    if (nargs(L) == 0) {
        const Value out = reg_get("io.output");
        lua_push(L, out);
    }
    return close_file(L, to_file(L, 1, 1));
}

static int f_flush(lua_State *L)
{
    LFile *f = to_file(L, 1, 1);
    if (f->std == 2) {
        out_flush();
    }
    flush_w(f);
    const int failed = write_failed(L, f);
    if (failed) {
        return failed;
    }
    lua_push(L, *ARG(L, 1));
    return 1;
}

static int f_seek(lua_State *L)
{
    LFile        *f      = to_file(L, 1, 1);
    const char   *whence = luaL_optstr(L, 2, "cur");
    const int64_t off    = luaL_optint(L, 3, 0);
    if (f->std != 0) {
        lua_push(L, vnil());
        lua_pushstr(L, "Illegal seek");
        lua_push(L, vint(29));
        return 3;
    }
    flush_w(f);
    long pos = plat_seek(f->fd, 0, 1);
    if (pos >= 0 && f->readable) {
        pos -= (long)(f->rlen - f->rpos);
    }
    long r;
    if (strcmp(whence, "set") == 0) {
        r = plat_seek(f->fd, (long)off, 0);
    } else if (strcmp(whence, "cur") == 0) {
        r = plat_seek(f->fd, pos + (long)off, 0);
    } else if (strcmp(whence, "end") == 0) {
        r = plat_seek(f->fd, (long)off, 2);
    } else {
        luaL_argerror(L, 2, "invalid option");
    }
    f->rpos = f->rlen = 0;
    f->eof  = 0;
    if (r < 0) {
        return fail(L, "seek", 22);
    }
    lua_push(L, vint(r));
    return 1;
}

static int f_setvbuf(lua_State *L)
{
    to_file(L, 1, 1);
    lua_push(L, vbool(1));
    return 1;
}

static int lines_aux(lua_State *L)
{
    CClosure *c = cclv(&L->stack[L->ci->func]);
    LFile    *f = (LFile *)udv(&c->up[0])->data;
    if (f->closed) {
        luaL_error(L, "file is already closed");
    }
    /* the formats, as arguments of a read */
    const int base = L->top;
    const int nf   = (int)c->up[1].u.i;
    luaD_checkstack(L, nf + 1);
    for (int i = 0; i < nf; i++) {
        L->stack[L->top++] = c->up[3 + i];
    }
    const int saved = L->ci->base;
    L->ci->base     = base - 0;
    const int n     = nf == 0 ? (read_line(L, f, 1), 1) : g_read(L, f, 1);
    L->ci->base     = saved;
    /* the results are the last n pushed */
    const Value first = L->stack[L->top - n];
    if (first.tt == T_NIL && c->up[2].u.b) {
        close_file(L, f);
        L->top--;
    }
    return n;
}

static int make_lines(lua_State *L, const Value *file, int firstfmt, int toclose)
{
    const int nf = nargs(L) >= firstfmt ? nargs(L) - firstfmt + 1 : 0;
    if (nf > 250) {
        luaL_argerror(L, firstfmt + 250, "too many arguments");
    }
    CClosure *c = luaF_newcclosure(lines_aux, 3 + nf);
    c->up[0]    = *file;
    c->up[1]    = vint(nf);
    c->up[2]    = vbool(toclose);
    for (int i = 0; i < nf; i++) {
        c->up[3 + i] = *ARG(L, firstfmt + i);
    }
    lua_push(L, vobj(T_CCL, c));
    return 1;
}

static int f_lines(lua_State *L)
{
    to_file(L, 1, 1);
    const Value f = *ARG(L, 1);
    return make_lines(L, &f, 2, 0);
}

static int f_tostring(lua_State *L)
{
    LFile *f = to_file(L, 1, 0);
    if (f->closed) {
        lua_pushstr(L, "file (closed)");
    } else {
        lua_pushfstr(L, "file (%p)", (void *)f);
    }
    return 1;
}

/* -- the io table -- */

static int open_mode(const char *m, int *r, int *w, int *pm)
{
    if (m[0] != 'r' && m[0] != 'w' && m[0] != 'a') {
        return 0;
    }
    const char *q    = m + 1;
    const int   plus = *q == '+';
    if (plus) {
        q++;
    }
    while (*q == 'b') {
        q++;
    }
    if (*q != '\0') {
        return 0;
    }
    *r  = m[0] == 'r' || plus;
    *w  = m[0] != 'r' || plus;
    *pm = m[0] == 'r' ? PLAT_READ : m[0] == 'w' ? PLAT_WRITE : PLAT_APPEND;
    if (m[0] == 'r' && plus) {
        *w = 0; /* nyrf has no file open both ways: read */
    }
    return 1;
}

static int io_open(lua_State *L)
{
    const char *name = luaL_checkstr(L, 1)->s;
    const char *mode = luaL_optstr(L, 2, "r");
    int         r, w, pm;
    if (!open_mode(mode, &r, &w, &pm)) {
        luaL_argerror(L, 2, "invalid mode");
    }
    (void)r;
    (void)w;
    plat_stat_t st;
    if (pm == PLAT_READ && plat_stat(name, &st) != 0) {
        return fail(L, name, 2);
    }
    if (pm == PLAT_READ && st.isdir) {
        return fail(L, name, 21);
    }
    const int fd = plat_open(name, pm);
    if (fd < 0) {
        return fail(L, name, fd);
    }
    new_file(L, fd, pm == PLAT_READ, pm != PLAT_READ, 0);
    return 1;
}

static int io_close(lua_State *L)
{
    if (nargs(L) == 0) {
        lua_push(L, reg_get("io.output"));
    }
    return close_file(L, to_file(L, 1, 1));
}

static int io_read(lua_State *L)
{
    const Value in = reg_get("io.input");
    LFile      *f  = (LFile *)udv(&in)->data;
    if (f->closed) {
        luaL_error(L, "default input file is closed");
    }
    return g_read(L, f, 1);
}

static int io_write(lua_State *L)
{
    const Value out = reg_get("io.output");
    LFile      *f   = (LFile *)udv(&out)->data;
    if (f->closed) {
        luaL_error(L, "default output file is closed");
    }
    return g_write(L, f, 1, &out);
}

static int io_lines(lua_State *L)
{
    if (isnil(luaL_arg(L, 1))) {
        const Value in = reg_get("io.input");
        return make_lines(L, &in, 2, 0);
    }
    const char *name = luaL_checkstr(L, 1)->s;
    plat_stat_t st;
    const int   fd = plat_stat(name, &st) == 0 && !st.isdir ? plat_open(name, PLAT_READ) : -1;
    if (fd < 0) {
        luaL_error(L, "cannot open file '%s' (No such file or directory)", name);
    }
    new_file(L, fd, 1, 0, 0);
    const Value f = L->stack[--L->top]; /* not one of the formats */
    return make_lines(L, &f, 2, 1);
}

static int io_setdefault(lua_State *L, const char *key, int mode)
{
    if (nargs(L) >= 1 && !isnil(ARG(L, 1))) {
        const Value *v = ARG(L, 1);
        if (v->tt == T_STR) {
            const int fd = plat_open(strv(v)->s, mode);
            if (fd < 0) {
                luaL_error(L, "%s: No such file or directory", strv(v)->s);
            }
            new_file(L, fd, mode == PLAT_READ, mode != PLAT_READ, 0);
            reg_set(L, key, L->stack[L->top - 1]);
        } else {
            to_file(L, 1, 1);
            reg_set(L, key, *v);
        }
    }
    lua_push(L, reg_get(key));
    return 1;
}

static int io_input(lua_State *L)
{
    return io_setdefault(L, "io.input", PLAT_READ);
}

static int io_output(lua_State *L)
{
    return io_setdefault(L, "io.output", PLAT_WRITE);
}

static int io_type(lua_State *L)
{
    luaL_checkany(L, 1);
    const Value *v = ARG(L, 1);
    if (v->tt != T_UDATA || udv(v)->kind != UD_FILE) {
        lua_push(L, vnil());
    } else {
        lua_pushstr(L, ((LFile *)udv(v)->data)->closed ? "closed file" : "file");
    }
    return 1;
}

static int io_flush(lua_State *L)
{
    const Value out = reg_get("io.output");
    LFile      *f   = (LFile *)udv(&out)->data;
    if (f->std == 2) {
        out_flush();
    }
    flush_w(f);
    lua_push(L, out);
    return 1;
}

static int io_popen(lua_State *L)
{
    luaL_error(L, "'popen' not supported");
}

/* -- os -- */

static int os_time(lua_State *L);
static int os_date(lua_State *L);

static int os_clock(lua_State *L)
{
    lua_push(L, vflt((double)(plat_clock_ns() - G.clock0) / 1e9));
    return 1;
}

static int os_getenv(lua_State *L)
{
    const char *v = plat_getenv(luaL_checkstr(L, 1)->s);
    if (v == NULL) {
        lua_push(L, vnil());
    } else {
        lua_pushstr(L, v);
    }
    return 1;
}

static int os_remove(lua_State *L)
{
    const char *n = luaL_checkstr(L, 1)->s;
    const int   r = plat_remove(n);
    if (r != 0) {
        return fail(L, n, r);
    }
    lua_push(L, vbool(1));
    return 1;
}

static int os_rename(lua_State *L)
{
    const char *a = luaL_checkstr(L, 1)->s;
    const char *b = luaL_checkstr(L, 2)->s;
    const int   r = plat_rename(a, b);
    if (r != 0) {
        return fail(L, a, r);
    }
    lua_push(L, vbool(1));
    return 1;
}

static int os_exit(lua_State *L)
{
    const Value *v = luaL_arg(L, 1);
    int          code;
    if (v->tt == T_BOOL) {
        code = v->u.b ? 0 : 1;
    } else {
        code = (int)luaL_optint(L, 1, 0);
    }
    out_flush();
    plat_exit(code);
}

static int os_difftime(lua_State *L)
{
    lua_push(L, vflt(luaL_checknum(L, 1) - luaL_optnum(L, 2, 0)));
    return 1;
}

static int os_tmpname(lua_State *L)
{
    static int n;
    lua_pushfstr(L, "/tmp/lua_%llx_%d", (unsigned long long)(plat_clock_ns() & 0xFFFFFF), n++);
    return 1;
}

static int os_setlocale(lua_State *L)
{
    const char *l = luaL_optstr(L, 1, NULL);
    if (l == NULL || l[0] == '\0' || strcmp(l, "C") == 0 || strcmp(l, "POSIX") == 0) {
        lua_pushstr(L, "C");
    } else {
        lua_push(L, vnil());
    }
    return 1;
}

/* Days since 1970-01-01 of a date, and back (proleptic Gregorian). */
static int64_t days_from_civil(int64_t y, int64_t m, int64_t d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(int64_t z, int64_t *y, int *m, int *d)
{
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp  = (5 * doy + 2) / 153;
    *d                = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m                = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y                = yoe + era * 400 + (*m <= 2);
}

typedef struct {
    int64_t year;
    int     month, day, hour, min, sec, wday, yday;
} Tm;

static void to_tm(int64_t t, Tm *tm)
{
    int64_t days = t / 86400, secs = t % 86400;
    if (secs < 0) {
        secs += 86400;
        days--;
    }
    civil_from_days(days, &tm->year, &tm->month, &tm->day);
    tm->hour = (int)(secs / 3600);
    tm->min  = (int)(secs / 60 % 60);
    tm->sec  = (int)(secs % 60);
    tm->wday = (int)(((days % 7) + 11) % 7); /* 0 Sunday: 1970-01-01 was a Thursday */
    tm->yday = (int)(days - days_from_civil(tm->year, 1, 1));
}

static int64_t field(lua_State *L, Table *t, const char *k, int64_t def, int required)
{
    const Value v = luaH_getstr(t, luaS_new(k));
    if (v.tt == T_NIL) {
        if (required) {
            luaL_error(L, "field '%s' missing in date table", k);
        }
        return def;
    }
    int64_t r;
    if (!luaV_tointeger(&v, &r)) {
        luaL_error(L, "field '%s' is not an integer", k);
    }
    return r;
}

static int os_time(lua_State *L)
{
    if (isnil(luaL_arg(L, 1))) {
        lua_push(L, vint((int64_t)floor(plat_time())));
        return 1;
    }
    Table  *t   = luaL_checktable(L, 1);
    int64_t y   = field(L, t, "year", 0, 1);
    int64_t mon = field(L, t, "month", 0, 1);
    int64_t d   = field(L, t, "day", 0, 1);
    int64_t h   = field(L, t, "hour", 12, 0);
    int64_t mi  = field(L, t, "min", 0, 0);
    int64_t s   = field(L, t, "sec", 0, 0);
    mon -= 1;
    y += mon >= 0 ? mon / 12 : -((11 - mon) / 12);
    mon = ((mon % 12) + 12) % 12 + 1;
    const int64_t days = days_from_civil(y, mon, 1) + d - 1;
    lua_push(L, vint(days * 86400 + h * 3600 + mi * 60 + s));
    return 1;
}

static void setint_field(lua_State *L, Table *t, const char *k, int64_t v)
{
    const Value x = vint(v);
    luaH_setstr(L, t, luaS_new(k), &x);
}

static int os_date(lua_State *L)
{
    const char   *fmt = luaL_optstr(L, 1, "%c");
    const int64_t t   = isnil(luaL_arg(L, 2)) ? (int64_t)floor(plat_time()) : luaL_checkint(L, 2);
    if (*fmt == '!') {
        fmt++;
    }
    Tm tm;
    to_tm(t, &tm);
    if (strncmp(fmt, "*t", 2) == 0) {
        Table *r = luaH_new(0, 9);
        lua_push(L, vobj(T_TABLE, r));
        setint_field(L, r, "year", tm.year);
        setint_field(L, r, "month", tm.month);
        setint_field(L, r, "day", tm.day);
        setint_field(L, r, "hour", tm.hour);
        setint_field(L, r, "min", tm.min);
        setint_field(L, r, "sec", tm.sec);
        setint_field(L, r, "wday", tm.wday + 1);
        setint_field(L, r, "yday", tm.yday + 1);
        const Value f = vbool(0);
        luaH_setstr(L, r, luaS_new("isdst"), &f);
        return 1;
    }
    static const char *const days[]   = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char *const months[] = { "January", "February", "March",     "April",   "May",      "June",
                                          "July",    "August",   "September", "October", "November", "December" };
    Buf b = { 0 };
    for (const char *p = fmt; *p != '\0'; p++) {
        if (*p != '%') {
            buf_addc(&b, *p);
            continue;
        }
        p++;
        char t2[64];
        t2[0] = '\0';
        switch (*p) {
        case 'a': snprintf(t2, sizeof(t2), "%.3s", days[tm.wday]); break;
        case 'A': snprintf(t2, sizeof(t2), "%s", days[tm.wday]); break;
        case 'b':
        case 'h': snprintf(t2, sizeof(t2), "%.3s", months[tm.month - 1]); break;
        case 'B': snprintf(t2, sizeof(t2), "%s", months[tm.month - 1]); break;
        case 'c':
            snprintf(t2, sizeof(t2), "%.3s %.3s %2d %02d:%02d:%02d %lld", days[tm.wday], months[tm.month - 1], tm.day,
                     tm.hour, tm.min, tm.sec, (long long)tm.year);
            break;
        case 'C': snprintf(t2, sizeof(t2), "%02lld", (long long)(tm.year / 100)); break;
        case 'd': snprintf(t2, sizeof(t2), "%02d", tm.day); break;
        case 'D': snprintf(t2, sizeof(t2), "%02d/%02d/%02lld", tm.month, tm.day, (long long)(tm.year % 100)); break;
        case 'e': snprintf(t2, sizeof(t2), "%2d", tm.day); break;
        case 'F': snprintf(t2, sizeof(t2), "%lld-%02d-%02d", (long long)tm.year, tm.month, tm.day); break;
        case 'H': snprintf(t2, sizeof(t2), "%02d", tm.hour); break;
        case 'I': snprintf(t2, sizeof(t2), "%02d", tm.hour % 12 == 0 ? 12 : tm.hour % 12); break;
        case 'j': snprintf(t2, sizeof(t2), "%03d", tm.yday + 1); break;
        case 'm': snprintf(t2, sizeof(t2), "%02d", tm.month); break;
        case 'M': snprintf(t2, sizeof(t2), "%02d", tm.min); break;
        case 'n': snprintf(t2, sizeof(t2), "\n"); break;
        case 'p': snprintf(t2, sizeof(t2), "%s", tm.hour < 12 ? "AM" : "PM"); break;
        case 'r':
            snprintf(t2, sizeof(t2), "%02d:%02d:%02d %s", tm.hour % 12 == 0 ? 12 : tm.hour % 12, tm.min, tm.sec,
                     tm.hour < 12 ? "AM" : "PM");
            break;
        case 'R': snprintf(t2, sizeof(t2), "%02d:%02d", tm.hour, tm.min); break;
        case 'S': snprintf(t2, sizeof(t2), "%02d", tm.sec); break;
        case 't': snprintf(t2, sizeof(t2), "\t"); break;
        case 'T':
        case 'X': snprintf(t2, sizeof(t2), "%02d:%02d:%02d", tm.hour, tm.min, tm.sec); break;
        case 'u': snprintf(t2, sizeof(t2), "%d", tm.wday == 0 ? 7 : tm.wday); break;
        case 'w': snprintf(t2, sizeof(t2), "%d", tm.wday); break;
        case 'x': snprintf(t2, sizeof(t2), "%02d/%02d/%02lld", tm.month, tm.day, (long long)(tm.year % 100)); break;
        case 'y': snprintf(t2, sizeof(t2), "%02lld", (long long)(tm.year % 100)); break;
        case 'Y': snprintf(t2, sizeof(t2), "%lld", (long long)tm.year); break;
        case 'z': snprintf(t2, sizeof(t2), "+0000"); break;
        case 'Z': snprintf(t2, sizeof(t2), "UTC"); break;
        case '%': snprintf(t2, sizeof(t2), "%%"); break;
        default: {
            char m[48];
            const int n = (*p == 'E' || *p == 'O') && p[1] != '\0' ? 2 : 1;
            snprintf(m, sizeof(m), "invalid conversion specifier '%%%.*s'", n, p);
            buf_free(&b);
            luaL_argerror(L, 1, m);
        }
        }
        buf_addstr(&b, t2);
    }
    lua_pushlstr(L, b.p != NULL ? b.p : "", b.n);
    buf_free(&b);
    return 1;
}

void luaopen_io(lua_State *L)
{
    static const luaL_Reg methods[] = {
        { "read", f_read },   { "write", f_write },     { "close", f_close }, { "flush", f_flush },
        { "seek", f_seek },   { "setvbuf", f_setvbuf }, { "lines", f_lines }, { NULL, NULL },
    };
    static const luaL_Reg funcs[] = {
        { "open", io_open },     { "close", io_close }, { "read", io_read },   { "write", io_write },
        { "lines", io_lines },   { "input", io_input }, { "output", io_output }, { "type", io_type },
        { "flush", io_flush },   { "popen", io_popen }, { NULL, NULL },
    };
    Table *io = luaL_newlib(L, "io", funcs);
    file_meta = luaH_new(0, 8);
    reg_set(L, "FILE*", vobj(T_TABLE, file_meta));
    Table *m = luaH_new(0, 8);
    luaL_setfuncs(L, m, "file", methods);
    Value v = vobj(T_TABLE, m);
    luaH_setstr(L, file_meta, G.tmname[TM_INDEX], &v);
    v = vobj(T_STR, luaS_new("FILE*"));
    luaH_setstr(L, file_meta, G.tmname[TM_NAME], &v);
    v = (Value){ { .f = f_tostring }, T_CFN };
    luaH_setstr(L, file_meta, G.tmname[TM_TOSTRING], &v);
    static const char *const names[] = { "stdin", "stdout", "stderr" };
    for (int i = 0; i < 3; i++) {
        new_file(L, i, i == 0, i != 0, i + 1);
        const Value f = L->stack[--L->top];
        luaH_setstr(L, io, luaS_new(names[i]), &f);
        if (i == 0) {
            reg_set(L, "io.input", f);
        } else if (i == 1) {
            reg_set(L, "io.output", f);
        }
    }
}

void luaopen_os(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        { "time", os_time },         { "date", os_date },       { "clock", os_clock },   { "getenv", os_getenv },
        { "remove", os_remove },     { "rename", os_rename },   { "exit", os_exit },     { "difftime", os_difftime },
        { "tmpname", os_tmpname },   { "setlocale", os_setlocale }, { NULL, NULL },
    };
    luaL_newlib(L, "os", funcs);
}
