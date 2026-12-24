/* stdio.c: streams, printf and scanf.
 *
 * A FILE is a file descriptor with a buffer. stdout fills its buffer and
 * empties it at each newline - a write a line instead of a write a
 * character - and before the program reads, waits or ends (sys.c); stderr
 * writes at once; a file when its buffer is full, it seeks, or it closes.
 *
 * printf's %f, %e, %g and %a are exact: the double is a whole number
 * times a power of two, and its decimal digits come from big-integer
 * arithmetic on that (stdlib.c's), rounded once, half to even - the
 * digits gcc's library prints, to as many places as are asked for. */

#define F_READ  1
#define F_WRITE 2

struct _FILE {
    int           fd;       /* -1: a string (fmemopen) */
    int           flags;
    int           buf_mode; /* _IOFBF, _IOLBF, _IONBF */
    int           eof, err;
    char         *buf;
    size_t        cap;
    size_t        wlen;       /* bytes waiting to be written */
    size_t        rpos, rlen; /* the part of buf read but not yet handed out */
    int           ungot[4];   /* what ungetc gave back, the last first: C promises one, scanf needs a few */
    int           nungot;
    int           own_buf;
    char         *mem;        /* a string's bytes, for fmemopen */
    size_t        mem_size, mem_pos, mem_len;
    struct _FILE *next;
};

static char  stdin_buf[4096], stdout_buf[4096];
static FILE  stdin_file  = { 0, F_READ, _IOLBF, 0, 0, stdin_buf, sizeof(stdin_buf), 0, 0, 0, { 0 }, 0 };
static FILE  stdout_file = { 1, F_WRITE, _IOLBF, 0, 0, stdout_buf, sizeof(stdout_buf), 0, 0, 0, { 0 }, 0 };
static FILE  stderr_file = { 2, F_WRITE, _IONBF, 0, 0, NULL, 0, 0, 0, 0, { 0 }, 0 };
FILE        *stdin  = &stdin_file;
FILE        *stdout = &stdout_file;
FILE        *stderr = &stderr_file;
static FILE *open_files;

static int raw_write(int fd, const char *p, size_t n)
{
    while (n > 0) {
        const long w = __syscall(1, fd, p, n);
        if (w <= 0) {
            errno = w < 0 ? (int)-w : EIO;
            return -1;
        }
        p += w, n -= (size_t)w;
    }
    return 0;
}

static int flush_writes(FILE *f)
{
    if (f->wlen == 0) {
        return 0;
    }
    if (f->fd < 0) {
        f->wlen = 0;
        return 0;
    }
    const int r = raw_write(f->fd, f->buf, f->wlen);
    f->wlen     = 0;
    if (r < 0) {
        f->err = 1;
        return EOF;
    }
    return 0;
}

static void __flush_stdout(void)
{
    flush_writes(&stdout_file);
}

static void __flush_all(void)
{
    flush_writes(&stdout_file);
    flush_writes(&stderr_file);
    for (FILE *f = open_files; f != NULL; f = f->next) {
        flush_writes(f);
    }
}

int fflush(FILE *f)
{
    if (f == NULL) {
        __flush_all();
        return 0;
    }
    if (f->rlen > f->rpos && f->fd >= 3) {
        /* read ahead: the file's place put back where the program is */
        __syscall(23, f->fd, -(long)(f->rlen - f->rpos), SEEK_CUR);
    }
    f->rpos = f->rlen = 0;
    return flush_writes(f);
}

/* n bytes into a stream's buffer, out when it fills (or at a newline, a line at a time). */
static size_t put_bytes(FILE *f, const char *p, size_t n)
{
    if (!(f->flags & F_WRITE)) {
        f->err = 1;
        errno  = EBADF;
        return 0;
    }
    if (f->rlen > f->rpos) {
        fflush(f);
    }
    if (f->fd < 0) {
        /* a string: as much as there is room for */
        size_t k = 0;
        for (; k < n && f->mem_pos < f->mem_size; k++) {
            f->mem[f->mem_pos++] = p[k];
        }
        if (f->mem_pos > f->mem_len) {
            f->mem_len = f->mem_pos;
        }
        if (f->mem_pos < f->mem_size) {
            f->mem[f->mem_pos] = '\0';
        }
        return k;
    }
    if (f->buf_mode == _IONBF || f->cap == 0) {
        if (f == stderr) {
            __flush_stdout();
        }
        return raw_write(f->fd, p, n) == 0 ? n : 0;
    }
    size_t done = 0;
    while (done < n) {
        if (f->wlen == f->cap && flush_writes(f) != 0) {
            return done;
        }
        size_t k = f->cap - f->wlen;
        if (k > n - done) {
            k = n - done;
        }
        memcpy(f->buf + f->wlen, p + done, k);
        f->wlen += k;
        done += k;
    }
    if (f->buf_mode == _IOLBF && memchr(p, '\n', n) != NULL) {
        if (flush_writes(f) != 0) {
            return 0;
        }
    }
    return n;
}

/* The next byte, or EOF; the buffer filled as needed. */
static int get_byte(FILE *f)
{
    if (f->nungot > 0) {
        return f->ungot[--f->nungot];
    }
    if (!(f->flags & F_READ)) {
        f->err = 1;
        errno  = EBADF;
        return EOF;
    }
    if (f->fd < 0) {
        if (f->mem_pos >= f->mem_len) {
            f->eof = 1;
            return EOF;
        }
        return (unsigned char)f->mem[f->mem_pos++];
    }
    if (f->rpos >= f->rlen) {
        if (f->wlen > 0) {
            flush_writes(f);
        }
        if (f->fd == 0) {
            __flush_stdout(); /* a prompt is seen before the answer is typed */
        }
        if (f->cap == 0) {
            unsigned char c;
            const long    r = __syscall(2, f->fd, &c, 1);
            if (r <= 0) {
                if (r < 0) {
                    f->err = 1;
                } else {
                    f->eof = 1;
                }
                return EOF;
            }
            return c;
        }
        const long r = __syscall(2, f->fd, f->buf, f->cap);
        if (r <= 0) {
            if (r < 0) {
                f->err = 1;
            } else {
                f->eof = 1;
            }
            return EOF;
        }
        f->rpos = 0;
        f->rlen = (size_t)r;
    }
    return (unsigned char)f->buf[f->rpos++];
}

/* -- opening and closing -- */

static FILE *new_file(int fd, int flags)
{
    FILE *f = calloc(1, sizeof(FILE));
    if (f == NULL) {
        return NULL;
    }
    f->fd       = fd;
    f->flags    = flags;
    f->buf_mode = _IOFBF;
    f->nungot   = 0;
    f->cap      = BUFSIZ;
    f->buf      = malloc(f->cap);
    f->own_buf  = 1;
    if (f->buf == NULL) {
        f->cap = 0;
    }
    f->next    = open_files;
    open_files = f;
    return f;
}

static int mode_flags(const char *mode, int *open_mode)
{
    const int plus = strchr(mode, '+') != NULL;
    switch (mode[0]) {
    case 'r': *open_mode = O_READ; return F_READ | (plus ? F_WRITE : 0);
    case 'w': *open_mode = O_WRITE; return F_WRITE | (plus ? F_READ : 0);
    case 'a': *open_mode = O_APPEND; return F_WRITE | (plus ? F_READ : 0);
    default: return 0;
    }
}

FILE *fopen(const char *path, const char *mode)
{
    int       om;
    const int flags = mode_flags(mode, &om);
    if (flags == 0) {
        errno = EINVAL;
        return NULL;
    }
    const int fd = open(path, om);
    if (fd < 0) {
        errno = -fd;
        return NULL;
    }
    FILE *f = new_file(fd, flags);
    if (f == NULL) {
        close(fd);
        errno = ENOMEM;
    }
    return f;
}

FILE *fdopen(int fd, const char *mode)
{
    int       om;
    const int flags = mode_flags(mode, &om);
    if (flags == 0) {
        errno = EINVAL;
        return NULL;
    }
    return new_file(fd, flags);
}

FILE *fmemopen(void *buf, size_t size, const char *mode)
{
    int       om;
    const int flags = mode_flags(mode, &om);
    FILE     *f     = calloc(1, sizeof(FILE));
    if (f == NULL || flags == 0) {
        free(f);
        errno = EINVAL;
        return NULL;
    }
    f->fd       = -1;
    f->flags    = flags;
    f->nungot   = 0;
    f->mem      = buf;
    f->mem_size = size;
    f->mem_len  = mode[0] == 'r' ? size : 0;
    if (mode[0] == 'r' && strchr(mode, 'b') == NULL) {
        f->mem_len = strnlen(buf, size);
    }
    if (mode[0] == 'w' && size > 0) {
        ((char *)buf)[0] = '\0';
    }
    return f;
}

int fclose(FILE *f)
{
    if (f == NULL) {
        return EOF;
    }
    int r = fflush(f);
    if (f->fd >= 3) {
        close(f->fd);
    }
    for (FILE **p = &open_files; *p != NULL; p = &(*p)->next) {
        if (*p == f) {
            *p = f->next;
            break;
        }
    }
    if (f == stdin || f == stdout || f == stderr) {
        return r;
    }
    if (f->own_buf) {
        free(f->buf);
    }
    free(f);
    return r;
}

FILE *freopen(const char *path, const char *mode, FILE *f)
{
    fflush(f);
    if (path == NULL) {
        return f;
    }
    int       om;
    const int flags = mode_flags(mode, &om);
    const int fd    = open(path, om);
    if (fd < 0) {
        errno = -fd;
        return NULL;
    }
    if (f->fd >= 3) {
        close(f->fd);
    }
    f->fd    = fd;
    f->flags = flags;
    f->eof = f->err = 0;
    f->rpos = f->rlen = f->wlen = 0;
    f->nungot                   = 0;
    return f;
}

FILE *tmpfile(void)
{
    static int n;
    char       name[48];
    snprintf(name, sizeof(name), "/tmp/.tmp-%d-%d", getpid(), n++);
    return fopen(name, "w+");
}

char *tmpnam(char *s)
{
    static char buf[L_tmpnam];
    static int  n;
    char       *out = s != NULL ? s : buf;
    snprintf(out, L_tmpnam, "/tmp/.tmp%d-%d", getpid(), n++);
    return out;
}

int remove(const char *path)
{
    const int r = unlink(path);
    if (r < 0) {
        errno = -r;
        return -1;
    }
    return 0;
}

void setbuf(FILE *f, char *buf)
{
    setvbuf(f, buf, buf != NULL ? _IOFBF : _IONBF, BUFSIZ);
}

int setvbuf(FILE *f, char *buf, int mode, size_t size)
{
    fflush(f);
    if (f->own_buf) {
        free(f->buf);
        f->own_buf = 0;
    }
    f->buf_mode = mode;
    if (mode == _IONBF) {
        f->buf = NULL;
        f->cap = 0;
        return 0;
    }
    if (buf == NULL) {
        buf        = malloc(size > 0 ? size : BUFSIZ);
        f->own_buf = 1;
    }
    f->buf = buf;
    f->cap = size > 0 ? size : BUFSIZ;
    return 0;
}

int fileno(FILE *f) { return f->fd; }
int feof(FILE *f) { return f->eof; }
int ferror(FILE *f) { return f->err; }

void clearerr(FILE *f)
{
    f->eof = f->err = 0;
}

int fseek(FILE *f, long offset, int whence)
{
    if (f->fd < 0) {
        long base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (long)f->mem_pos : (long)f->mem_len;
        if (base + offset < 0 || (size_t)(base + offset) > f->mem_size) {
            errno = EINVAL;
            return -1;
        }
        f->mem_pos = (size_t)(base + offset);
        f->nungot  = 0;
        f->eof     = 0;
        return 0;
    }
    if (whence == SEEK_CUR) {
        offset -= (long)(f->rlen - f->rpos) + f->nungot;
    }
    flush_writes(f);
    f->rpos = f->rlen = 0;
    f->nungot         = 0;
    const long r      = lseek(f->fd, offset, whence);
    if (r < 0) {
        errno = (int)-r;
        return -1;
    }
    f->eof = 0;
    return 0;
}

long ftell(FILE *f)
{
    if (f->fd < 0) {
        return (long)f->mem_pos - f->nungot;
    }
    const long r = lseek(f->fd, 0, SEEK_CUR);
    if (r < 0) {
        errno = (int)-r;
        return -1;
    }
    return r - (long)(f->rlen - f->rpos) + (long)f->wlen - f->nungot;
}

void rewind(FILE *f)
{
    fseek(f, 0, SEEK_SET);
    f->err = 0;
}

int fgetpos(FILE *f, fpos_t *pos)
{
    const long p = ftell(f);
    if (p < 0) {
        return -1;
    }
    *pos = p;
    return 0;
}

int fsetpos(FILE *f, const fpos_t *pos)
{
    return fseek(f, *pos, SEEK_SET);
}

/* -- characters and lines -- */

int fputc(int c, FILE *f)
{
    const char ch = (char)c;
    return put_bytes(f, &ch, 1) == 1 ? (unsigned char)c : EOF;
}

int putc(int c, FILE *f) { return fputc(c, f); }
int putchar(int c) { return fputc(c, stdout); }

int fputs(const char *s, FILE *f)
{
    const size_t n = strlen(s);
    return put_bytes(f, s, n) == n ? 1 : EOF;
}

int puts(const char *s)
{
    if (fputs(s, stdout) == EOF) {
        return EOF;
    }
    return fputc('\n', stdout) == EOF ? EOF : 1;
}

int fgetc(FILE *f) { return get_byte(f); }
int getc(FILE *f) { return get_byte(f); }
int getchar(void) { return get_byte(stdin); }

int ungetc(int c, FILE *f)
{
    if (c == EOF || f->nungot == 4) {
        return EOF;
    }
    f->ungot[f->nungot++] = (unsigned char)c;
    f->eof   = 0;
    return (unsigned char)c;
}

char *fgets(char *buf, int cap, FILE *f)
{
    int n = 0;
    while (n + 1 < cap) {
        const int c = get_byte(f);
        if (c == EOF) {
            break;
        }
        buf[n++] = (char)c;
        if (c == '\n') {
            break;
        }
    }
    if (n == 0 && cap > 1) {
        return NULL;
    }
    buf[n] = 0;
    return buf;
}

char *gets(char *buf)
{
    int n = 0;
    for (;;) {
        const int c = get_byte(stdin);
        if (c == EOF) {
            if (n == 0) {
                return NULL;
            }
            break;
        }
        if (c == '\n') {
            break;
        }
        buf[n++] = (char)c;
    }
    buf[n] = 0;
    return buf;
}

long getdelim(char **line, size_t *cap, int delim, FILE *f)
{
    if (line == NULL || cap == NULL) {
        errno = EINVAL;
        return -1;
    }
    size_t n = 0;
    for (;;) {
        const int c = get_byte(f);
        if (c == EOF) {
            if (n == 0) {
                return -1;
            }
            break;
        }
        if (*line == NULL || n + 2 > *cap) {
            const size_t nc = *cap < 64 ? 128 : *cap * 2;
            char        *g  = realloc(*line, nc);
            if (g == NULL) {
                errno = ENOMEM;
                return -1;
            }
            *line = g, *cap = nc;
        }
        (*line)[n++] = (char)c;
        if (c == delim) {
            break;
        }
    }
    (*line)[n] = 0;
    return (long)n;
}

long getline(char **line, size_t *cap, FILE *f)
{
    return getdelim(line, cap, '\n', f);
}

size_t fread(void *p, size_t size, size_t n, FILE *f)
{
    if (size == 0 || n == 0) {
        return 0;
    }
    char        *out   = p;
    const size_t total = size * n;
    size_t       got   = 0;
    while (f->nungot > 0 && got < total) {
        out[got++] = (char)f->ungot[--f->nungot];
    }
    while (got < total) {
        if (f->rpos < f->rlen) {
            size_t k = f->rlen - f->rpos;
            if (k > total - got) {
                k = total - got;
            }
            memcpy(out + got, f->buf + f->rpos, k);
            f->rpos += k;
            got += k;
            continue;
        }
        if (f->fd >= 0 && total - got >= f->cap && f->nungot == 0) {
            /* big reads straight in */
            if (f->fd == 0) {
                __flush_stdout();
            }
            const long r = __syscall(2, f->fd, out + got, total - got);
            if (r <= 0) {
                if (r < 0) {
                    f->err = 1;
                } else {
                    f->eof = 1;
                }
                break;
            }
            got += (size_t)r;
            continue;
        }
        const int c = get_byte(f);
        if (c == EOF) {
            break;
        }
        out[got++] = (char)c;
    }
    return got / size;
}

size_t fwrite(const void *p, size_t size, size_t n, FILE *f)
{
    if (size == 0 || n == 0) {
        return 0;
    }
    return put_bytes(f, p, size * n) / size;
}

void perror(const char *s)
{
    if (s != NULL && *s) {
        fprintf(stderr, "%s: %s\n", s, strerror(errno));
    } else {
        fprintf(stderr, "%s\n", strerror(errno));
    }
}

/* -- printf -- */

typedef struct {
    FILE  *f;   /* a stream, or */
    char  *buf; /* a string of cap */
    size_t cap;
    size_t n;   /* what has been put, whether it fitted or not */
} __sink;

static void sink_put(__sink *s, const char *p, size_t len)
{
    if (s->f != NULL) {
        put_bytes(s->f, p, len);
    } else if (s->buf != NULL) {
        for (size_t i = 0; i < len; i++) {
            if (s->n + i + 1 < s->cap) {
                s->buf[s->n + i] = p[i];
            }
        }
    }
    s->n += len;
}

static void sink_pad(__sink *s, char c, int n)
{
    char block[32];
    memset(block, c, sizeof(block));
    while (n > 0) {
        const int k = n < 32 ? n : 32;
        sink_put(s, block, (size_t)k);
        n -= k;
    }
}

typedef struct {
    int left, plus, space, alt, zero, width, prec;
} __spec;

/* sign, prefix, the digits: padded to the width as the flags say. */
static void put_field(__sink *s, __spec *sp, const char *sign, const char *prefix, const char *body, int body_len,
                      int zeros)
{
    const int len = (int)strlen(sign) + (int)strlen(prefix) + zeros + body_len;
    const int pad = sp->width > len ? sp->width - len : 0;
    if (!sp->left && !sp->zero) {
        sink_pad(s, ' ', pad);
    }
    sink_put(s, sign, strlen(sign));
    sink_put(s, prefix, strlen(prefix));
    if (!sp->left && sp->zero) {
        sink_pad(s, '0', pad);
    }
    sink_pad(s, '0', zeros);
    sink_put(s, body, (size_t)body_len);
    if (sp->left) {
        sink_pad(s, ' ', pad);
    }
}

static void fmt_int(__sink *s, __spec *sp, unsigned long v, int neg, int base, int upper, int conv)
{
    char        tmp[72];
    int         k      = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    while (v != 0) {
        tmp[sizeof(tmp) - 1 - k++] = digits[v % (unsigned long)base];
        v /= (unsigned long)base;
    }
    const char *prefix = "";
    int         zeros  = 0;
    if (sp->prec >= 0) {
        zeros    = sp->prec > k ? sp->prec - k : 0;
        sp->zero = 0;
    } else if (k == 0) {
        zeros = 1; /* 0, unless the precision was 0 */
    }
    if (sp->alt && base == 8 && zeros == 0 && (k == 0 || tmp[sizeof(tmp) - k] != '0')) {
        zeros = 1;
    }
    if (sp->alt && base == 16 && k > 0) {
        prefix = upper ? "0X" : "0x";
    }
    const char *sign = neg ? "-" : (conv == 'd' || conv == 'i') && sp->plus ? "+" : (conv == 'd' || conv == 'i') && sp->space ? " " : "";
    put_field(s, sp, sign, prefix, tmp + sizeof(tmp) - k, k, zeros);
}

/* -- exact decimal digits of a double -- */

static __big pf_a, pf_b, pf_q, pf_r;

/* v = mant * 2^e2, mant < 2^53 */
static void decompose(double v, uint64_t *mant, int *e2)
{
    uint64_t b;
    memcpy(&b, &v, 8);
    const int ex = (int)((b >> 52) & 0x7FF);
    uint64_t  m  = b & 0xFFFFFFFFFFFFFULL;
    if (ex == 0) {
        *e2 = -1074;
    } else {
        m |= (uint64_t)1 << 52;
        *e2 = ex - 1075;
    }
    *mant = m;
}

/* The decimal digits of a big integer into out (most significant first): their count. */
static int big_digits(__big *b, char *out, int cap)
{
    char tmp[1600];
    int  n = 0;
    if (b->n == 0) {
        out[0] = '0';
        return 1;
    }
    while (b->n > 0 && n < (int)sizeof(tmp) - 9) {
        uint32_t r = big_div_small(b, 1000000000u);
        for (int i = 0; i < 9; i++) {
            tmp[n++] = (char)('0' + r % 10);
            r /= 10;
        }
    }
    while (n > 1 && tmp[n - 1] == '0') {
        n--;
    }
    int k = 0;
    for (int i = n - 1; i >= 0 && k < cap; i--) {
        out[k++] = tmp[i];
    }
    return k;
}

/* round(v * 10^prec), half to even, as digits: v >= 0 and finite. */
static int digits_fixed(double v, int prec, char *out, int cap)
{
    uint64_t mant;
    int      e2;
    decompose(v, &mant, &e2);
    big_set(&pf_a, mant);
    if (e2 >= 0) {
        big_shl(&pf_a, e2);
        big_mul_pow10(&pf_a, prec);
    } else {
        big_mul_pow10(&pf_a, prec);
        /* divided by 2^-e2, rounded to nearest even */
        const int sh   = -e2;
        const int half = big_bit(&pf_a, sh - 1);
        int       rest = 0;
        for (int i = sh - 2; i >= 0 && !rest; i--) {
            rest = big_bit(&pf_a, i);
        }
        /* pf_a >>= sh */
        const int bits = big_bits(&pf_a);
        __big    *q    = &pf_q;
        q->n           = 0;
        if (bits > sh) {
            const int nb = bits - sh;
            q->n         = (nb + 31) / 32;
            for (int i = 0; i < q->n; i++) {
                q->d[i] = 0;
            }
            for (int i = 0; i < nb; i++) {
                if (big_bit(&pf_a, i + sh)) {
                    q->d[i / 32] |= 1u << (i % 32);
                }
            }
            big_trim(q);
        }
        if (half && (rest || (q->n > 0 && (q->d[0] & 1)))) {
            big_mul_add(q, 1, 1);
        }
        pf_a = *q;
    }
    return big_digits(&pf_a, out, cap);
}

/* ndig significant digits of v > 0, rounded half to even; *x the decimal exponent of the first. */
static int digits_sci(double v, int ndig, char *out, int *x)
{
    uint64_t mant;
    int      e2;
    decompose(v, &mant, &e2);
    int bl = 0;
    for (uint64_t m = mant; m != 0; m >>= 1) {
        bl++;
    }
    /* 10^X <= v < 10^(X+1): from the binary exponent, then checked */
    int X = (int)((bl - 1 + e2) * 0.30102999566398119521);
    if ((bl - 1 + e2) < 0 && (double)X != (bl - 1 + e2) * 0.30102999566398119521) {
        X--;
    }
    for (int tries = 0; tries < 4; tries++) {
        const int scale = ndig - 1 - X;
        big_set(&pf_a, mant);
        big_set(&pf_b, 1);
        if (e2 >= 0) {
            big_shl(&pf_a, e2);
        } else {
            big_shl(&pf_b, -e2);
        }
        if (scale >= 0) {
            big_mul_pow10(&pf_a, scale);
        } else {
            big_mul_pow10(&pf_b, -scale);
        }
        big_divmod(&pf_a, &pf_b, &pf_q, &pf_r);
        /* 2r against b: past half up, at half to even */
        big_shl(&pf_r, 1);
        const int c = big_cmp(&pf_r, &pf_b);
        if (c > 0 || (c == 0 && pf_q.n > 0 && (pf_q.d[0] & 1))) {
            big_mul_add(&pf_q, 1, 1);
        }
        char d[800];
        int  n = big_digits(&pf_q, d, (int)sizeof(d));
        if (n > ndig) {
            X++; /* rounded up past a power of ten, or the guess was low */
            continue;
        }
        if (n < ndig) {
            X--;
            continue;
        }
        memcpy(out, d, (size_t)n);
        *x = X;
        return n;
    }
    /* should not come here: the digits as they are */
    memset(out, '0', (size_t)ndig);
    *x = X;
    return ndig;
}

static void fmt_float(__sink *s, __spec *sp, double v, int conv)
{
    const int upper = conv == 'F' || conv == 'E' || conv == 'G' || conv == 'A';
    uint64_t  bits;
    memcpy(&bits, &v, 8);
    const int   neg  = (int)(bits >> 63);
    const char *sign = neg ? "-" : sp->plus ? "+" : sp->space ? " " : "";
    if (neg) {
        v = -v;
    }
    if (v != v || v > DBL_MAX) {
        const char *t = v != v ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        sp->zero      = 0;
        put_field(s, sp, sign, "", t, 3, 0);
        return;
    }
    static char body[1700];
    int         n = 0;
    int         c = conv | 32;
    if (c == 'a') {
        uint64_t mant;
        int      e2;
        decompose(v, &mant, &e2);
        int lead = (int)(mant >> 52);
        int exp  = mant == 0 ? 0 : e2 + 52;
        if (lead == 0 && mant != 0) {
            exp = -1022; /* subnormal: 0x0.xxxp-1022, as gcc's library writes it */
        }
        uint64_t frac = mant & 0xFFFFFFFFFFFFFULL;
        int      nd   = 13;
        if (sp->prec >= 0 && sp->prec < 13) {
            /* rounded to prec hex digits, half to even */
            const int      drop = (13 - sp->prec) * 4;
            const uint64_t rem  = frac & (((uint64_t)1 << drop) - 1);
            const uint64_t half = (uint64_t)1 << (drop - 1);
            frac >>= drop;
            if (rem > half || (rem == half && (frac & 1))) {
                frac++;
                if (frac >> (sp->prec * 4)) {
                    frac = 0;
                    lead++;
                }
            }
            nd = sp->prec;
        } else if (sp->prec < 0) {
            while (nd > 0 && (frac & 15) == 0) {
                frac >>= 4;
                nd--;
            }
        }
        const char *hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
        body[n++]       = (char)('0' + lead);
        const int prec  = sp->prec > 13 ? sp->prec : nd;
        if (prec > 0 || sp->alt) {
            body[n++] = '.';
        }
        for (int i = nd - 1; i >= 0; i--) {
            body[n++] = hex[(frac >> (i * 4)) & 15];
        }
        for (int i = nd; i < prec; i++) {
            body[n++] = '0';
        }
        n += snprintf(body + n, sizeof(body) - (size_t)n, "%c%+d", upper ? 'P' : 'p', exp);
        put_field(s, sp, sign, upper ? "0X" : "0x", body, n, 0);
        return;
    }
    int prec = sp->prec < 0 ? 6 : sp->prec;
    if (prec > 1100) {
        prec = 1100;
    }
    if (c == 'g') {
        const int P = prec == 0 ? 1 : prec;
        int       X = 0;
        char      d[800];
        if (v != 0) {
            digits_sci(v, P > 780 ? 780 : P, d, &X);
        }
        if (P > X && X >= -4) {
            c    = 'f';
            prec = P - 1 - X;
        } else {
            c    = 'e';
            prec = P - 1;
        }
        if (!sp->alt) {
            /* without #, no trailing zeros: worked out below, after the digits */
            sp->prec = -2; /* a mark: strip */
        }
    }
    const int strip = sp->prec == -2;
    if (c == 'f') {
        char d[1600];
        int  k = digits_fixed(v, prec, d, (int)sizeof(d));
        /* the integer part, the point, prec digits */
        if (k <= prec) {
            body[n++] = '0';
            if (prec > 0 || sp->alt) {
                body[n++] = '.';
            }
            for (int i = 0; i < prec - k; i++) {
                body[n++] = '0';
            }
            memcpy(body + n, d, (size_t)k);
            n += k;
        } else {
            memcpy(body + n, d, (size_t)(k - prec));
            n += k - prec;
            if (prec > 0 || sp->alt) {
                body[n++] = '.';
            }
            memcpy(body + n, d + k - prec, (size_t)prec);
            n += prec;
        }
        if (strip && memchr(body, '.', (size_t)n) != NULL) {
            while (n > 0 && body[n - 1] == '0') {
                n--;
            }
            if (n > 0 && body[n - 1] == '.') {
                n--;
            }
        }
    } else {
        char d[800];
        int  X = 0;
        if (prec > 780) {
            prec = 780;
        }
        if (v == 0) {
            memset(d, '0', (size_t)(prec + 1));
        } else {
            digits_sci(v, prec + 1, d, &X);
        }
        body[n++] = d[0];
        if (prec > 0 || sp->alt) {
            body[n++] = '.';
        }
        memcpy(body + n, d + 1, (size_t)prec);
        n += prec;
        if (strip) {
            while (n > 1 && body[n - 1] == '0') {
                n--;
            }
            if (body[n - 1] == '.') {
                n--;
            }
        }
        n += snprintf(body + n, sizeof(body) - (size_t)n, "%c%c%02d", upper ? 'E' : 'e', X < 0 ? '-' : '+', X < 0 ? -X : X);
    }
    put_field(s, sp, sign, "", body, n, 0);
}

static int __vformat(__sink *s, const char *f, va_list ap)
{
    for (; *f; f++) {
        if (*f != '%') {
            const char *e = f;
            while (*e && *e != '%') {
                e++;
            }
            sink_put(s, f, (size_t)(e - f));
            f = e - 1;
            continue;
        }
        f++;
        __spec sp;
        memset(&sp, 0, sizeof(sp));
        sp.prec = -1;
        for (;; f++) {
            if (*f == '-') sp.left = 1;
            else if (*f == '+') sp.plus = 1;
            else if (*f == ' ') sp.space = 1;
            else if (*f == '#') sp.alt = 1;
            else if (*f == '0') sp.zero = 1;
            else if (*f == '\'') { /* grouping: there is none in the C locale */ }
            else break;
        }
        if (*f == '*') {
            sp.width = va_arg(ap, int);
            if (sp.width < 0) {
                sp.left  = 1;
                sp.width = -sp.width;
            }
            f++;
        } else {
            while (isdigit((unsigned char)*f)) {
                sp.width = sp.width * 10 + *f++ - '0';
            }
        }
        if (*f == '.') {
            f++;
            sp.prec = 0;
            if (*f == '*') {
                sp.prec = va_arg(ap, int);
                if (sp.prec < 0) {
                    sp.prec = -1;
                }
                f++;
            } else {
                while (isdigit((unsigned char)*f)) {
                    sp.prec = sp.prec * 10 + *f++ - '0';
                }
            }
        }
        if (sp.left) {
            sp.zero = 0;
        }
        int len = 0; /* 1 h, 2 hh, 3 l (and ll, j, z, t), 4 L */
        for (;; f++) {
            if (*f == 'h') len = len == 1 ? 2 : 1;
            else if (*f == 'l' || *f == 'j' || *f == 'z' || *f == 't' || *f == 'q') len = 3;
            else if (*f == 'L') len = 4;
            else break;
        }
        const int conv = *f;
        switch (conv) {
        case 'd':
        case 'i': {
            long v = len == 3 ? va_arg(ap, long) : va_arg(ap, int);
            if (len == 1) {
                v = (short)v;
            } else if (len == 2) {
                v = (signed char)v;
            }
            fmt_int(s, &sp, v < 0 ? 0 - (unsigned long)v : (unsigned long)v, v < 0, 10, 0, conv);
            break;
        }
        case 'u': case 'x': case 'X': case 'o': case 'b': {
            unsigned long v = len == 3 ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
            if (len == 1) {
                v = (unsigned short)v;
            } else if (len == 2) {
                v = (unsigned char)v;
            }
            fmt_int(s, &sp, v, 0, conv == 'u' ? 10 : conv == 'o' ? 8 : conv == 'b' ? 2 : 16, conv == 'X', conv);
            break;
        }
        case 'p': {
            void *p = va_arg(ap, void *);
            if (p == NULL) {
                put_field(s, &sp, "", "", "(nil)", 5, 0);
                break;
            }
            sp.alt = 1;
            fmt_int(s, &sp, (unsigned long)p, 0, 16, 0, 'x');
            break;
        }
        case 'c': {
            const char ch = (char)va_arg(ap, int);
            sp.zero       = 0;
            put_field(s, &sp, "", "", &ch, 1, 0);
            break;
        }
        case 's': {
            const char *str = va_arg(ap, const char *);
            if (str == NULL) {
                str = "(null)";
            }
            const int l = sp.prec >= 0 ? (int)strnlen(str, (size_t)sp.prec) : (int)strlen(str);
            sp.zero     = 0;
            put_field(s, &sp, "", "", str, l, 0);
            break;
        }
        case 'm': {
            const char *str = strerror(errno);
            put_field(s, &sp, "", "", str, (int)strlen(str), 0);
            break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
            fmt_float(s, &sp, va_arg(ap, double), conv);
            break;
        case 'n':
            if (len == 3) {
                *va_arg(ap, long *) = (long)s->n;
            } else if (len == 1) {
                *va_arg(ap, short *) = (short)s->n;
            } else if (len == 2) {
                *va_arg(ap, signed char *) = (signed char)s->n;
            } else {
                *va_arg(ap, int *) = (int)s->n;
            }
            break;
        case '%': sink_put(s, "%", 1); break;
        case '\0': return (int)s->n;
        default:
            sink_put(s, "%", 1);
            sink_put(s, f, 1);
            break;
        }
    }
    return (int)s->n;
}

int vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap)
{
    __sink s = { NULL, buf, cap, 0 };
    const int n = __vformat(&s, fmt, ap);
    if (cap > 0) {
        buf[s.n < cap ? s.n : cap - 1] = 0;
    }
    return n;
}

int vsprintf(char *buf, const char *fmt, va_list ap)
{
    return vsnprintf(buf, (size_t)1 << 40, fmt, ap);
}

int vfprintf(FILE *f, const char *fmt, va_list ap)
{
    __sink s = { f, NULL, 0, 0 };
    return __vformat(&s, fmt, ap);
}

int vprintf(const char *fmt, va_list ap)
{
    return vfprintf(stdout, fmt, ap);
}

int vdprintf(int fd, const char *fmt, va_list ap)
{
    char    small[512];
    va_list ap2;
    va_copy(ap2, ap);
    const int n = vsnprintf(small, sizeof(small), fmt, ap);
    if (n < (int)sizeof(small)) {
        write(fd, small, (size_t)n);
        return n;
    }
    char *big = malloc((size_t)n + 1);
    if (big == NULL) {
        return -1;
    }
    vsnprintf(big, (size_t)n + 1, fmt, ap2);
    write(fd, big, (size_t)n);
    free(big);
    return n;
}

int vasprintf(char **out, const char *fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);
    const int n = vsnprintf(NULL, 0, fmt, ap);
    *out        = malloc((size_t)n + 1);
    if (*out == NULL) {
        return -1;
    }
    vsnprintf(*out, (size_t)n + 1, fmt, ap2);
    return n;
}

int printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return n;
}

int fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}

int sprintf(char *buf, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vsprintf(buf, fmt, ap);
    va_end(ap);
    return n;
}

int snprintf(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}

int dprintf(int fd, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vdprintf(fd, fmt, ap);
    va_end(ap);
    return n;
}

int asprintf(char **out, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vasprintf(out, fmt, ap);
    va_end(ap);
    return n;
}

/* -- scanf -- */

typedef struct {
    FILE       *f;
    const char *s;
    int         count; /* characters taken */
} __src;

static int src_get(__src *r)
{
    int c;
    if (r->f != NULL) {
        c = get_byte(r->f);
    } else {
        c = *r->s ? (unsigned char)*r->s++ : EOF;
    }
    if (c != EOF) {
        r->count++;
    }
    return c;
}

static void src_unget(__src *r, int c)
{
    if (c == EOF) {
        return;
    }
    r->count--;
    if (r->f != NULL) {
        ungetc(c, r->f);
    } else {
        r->s--;
    }
}

static void store_int(void *p, int len, unsigned long v)
{
    switch (len) {
    case 1: *(short *)p = (short)v; break;
    case 2: *(signed char *)p = (signed char)v; break;
    case 3: *(long *)p = (long)v; break;
    default: *(int *)p = (int)v; break;
    }
}

/* How far s[0..n) is a floating number, as strtod reads one: 0 if it cannot
 * begin one, 1 if it begins one that is not finished, 2 if it is one. scanf
 * takes characters while they can still make a number, as C says it must,
 * so what follows is never more than one character to give back: "1e+" is
 * a matching failure, as C's "100ergs" example says, not 1 and "e+". */
static int float_prefix(const char *s, int n)
{
    int i = 0;
    if (s[0] == '+' || s[0] == '-') {
        i++;
    }
    if (i == n) {
        return 1;
    }
    const char first = (char)(s[i] | 32);
    if (first == 'i' || first == 'n') {
        const char *word = first == 'i' ? "infinity" : "nan";
        int         k    = 0;
        while (i < n && word[k] != 0 && (s[i] | 32) == word[k]) {
            i++;
            k++;
        }
        if (first == 'n' && word[k] == 0 && i < n) {
            /* nan(letters, digits and _) */
            if (s[i] != '(') {
                return 0;
            }
            for (i++; i < n && (isalnum((unsigned char)s[i]) || s[i] == '_'); i++) {
            }
            if (i == n) {
                return 1;
            }
            return s[i] == ')' && i + 1 == n ? 2 : 0;
        }
        if (i < n) {
            return 0;
        }
        return k == 3 || k == 8 ? 2 : 1;
    }
    int hex = 0;
    if (s[i] == '0' && i + 1 < n && (s[i + 1] | 32) == 'x') {
        hex = 1;
        i += 2;
    }
    int digits = 0, dot = 0;
    for (; i < n; i++) {
        const unsigned char ch = (unsigned char)s[i];
        if (hex ? isxdigit(ch) : isdigit(ch)) {
            digits++;
        } else if (ch == '.' && !dot) {
            dot = 1;
        } else {
            break;
        }
    }
    if (i == n) {
        return digits > 0 ? 2 : 1;
    }
    if (digits == 0 || (s[i] | 32) != (hex ? 'p' : 'e')) {
        return 0;
    }
    i++;
    if (i < n && (s[i] == '+' || s[i] == '-')) {
        i++;
    }
    int exp_digits = 0;
    for (; i < n && isdigit((unsigned char)s[i]); i++) {
        exp_digits++;
    }
    if (i < n) {
        return 0;
    }
    return exp_digits > 0 ? 2 : 1;
}

static int __vscan(__src *r, const char *f, va_list ap)
{
    int assigned = 0, any_input = 0;
    for (; *f; f++) {
        if (isspace((unsigned char)*f)) {
            int c;
            do {
                c = src_get(r);
            } while (isspace(c));
            src_unget(r, c);
            continue;
        }
        if (*f != '%' || f[1] == '%') {
            if (*f == '%') {
                f++;
                int c;
                do {
                    c = src_get(r);
                } while (isspace(c));
                if (c != '%') {
                    src_unget(r, c);
                    return any_input || c != EOF ? assigned : EOF;
                }
                continue;
            }
            const int c = src_get(r);
            if (c != (unsigned char)*f) {
                src_unget(r, c);
                return c == EOF && !any_input ? EOF : assigned;
            }
            continue;
        }
        f++;
        int suppress = 0, width = 0, len = 0;
        if (*f == '*') {
            suppress = 1, f++;
        }
        while (isdigit((unsigned char)*f)) {
            width = width * 10 + *f++ - '0';
        }
        for (;; f++) {
            if (*f == 'h') len = len == 1 ? 2 : 1;
            else if (*f == 'l' || *f == 'j' || *f == 'z' || *f == 't' || *f == 'q') len = len == 3 ? 3 : (*f == 'l' && len == 3 ? 3 : 3);
            else if (*f == 'L') len = 4;
            else break;
        }
        const int conv = *f;
        if (conv == 'n') {
            if (!suppress) {
                store_int(va_arg(ap, void *), len, (unsigned long)r->count);
            }
            continue;
        }
        if (conv != 'c' && conv != '[') {
            int c;
            do {
                c = src_get(r);
            } while (isspace(c));
            src_unget(r, c);
        }
        if (width == 0) {
            width = conv == 'c' ? 1 : 1 << 30;
        }
        switch (conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'p': {
            char buf[80];
            int  n = 0;
            int  c = src_get(r);
            if ((c == '-' || c == '+') && n < width) {
                buf[n++] = (char)c;
                c        = src_get(r);
            }
            int base = conv == 'o' ? 8 : (conv == 'x' || conv == 'X' || conv == 'p') ? 16 : conv == 'i' ? 0 : 10;
            if ((base == 16 || base == 0) && c == '0' && n < width) {
                buf[n++] = '0';
                c        = src_get(r);
                if ((c == 'x' || c == 'X') && n < width) {
                    buf[n++] = (char)c;
                    c        = src_get(r);
                    base     = 16;
                } else if (base == 0) {
                    base = 8;
                }
            }
            if (base == 0) {
                base = 10;
            }
            while (c != EOF && n < width && n < 78 && digit_value(c) < base) {
                buf[n++] = (char)c;
                c        = src_get(r);
            }
            src_unget(r, c);
            buf[n] = 0;
            /* digits there must be: a sign alone, or 0x alone, does not do */
            int digits = 0;
            for (int i = 0; i < n; i++) {
                digits += digit_value((unsigned char)buf[i]) < base && !(i == 1 && (buf[i] | 32) == 'x');
            }
            if (digits == 0) {
                return any_input || c != EOF ? assigned : EOF;
            }
            any_input = 1;
            if (!suppress) {
                const unsigned long v = conv == 'd' || conv == 'i' ? (unsigned long)strtol(buf, NULL, base)
                                                                   : strtoul(buf, NULL, base);
                if (conv == 'p') {
                    *va_arg(ap, void **) = (void *)v;
                } else {
                    store_int(va_arg(ap, void *), len, v);
                }
                assigned++;
            }
            break;
        }
        case 'f': case 'e': case 'g': case 'a': case 'E': case 'G': case 'F': case 'A': {
            char buf[512];
            int  n = 0, c = src_get(r);
            /* as long as the characters can still make a number */
            while (c != EOF && n < width && n < 510) {
                buf[n] = (char)c;
                if (float_prefix(buf, n + 1) == 0) {
                    break;
                }
                n++;
                c = src_get(r);
            }
            buf[n] = 0;
            src_unget(r, c);
            if (n == 0 || float_prefix(buf, n) != 2) {
                return n == 0 && c == EOF && !any_input ? EOF : assigned;
            }
            const double d = strtod(buf, NULL);
            any_input = 1;
            if (!suppress) {
                if (len == 3 || len == 4) {
                    *va_arg(ap, double *) = d;
                } else {
                    *va_arg(ap, float *) = (float)d;
                }
                assigned++;
            }
            break;
        }
        case 's': {
            char *out = suppress ? NULL : va_arg(ap, char *);
            int   n = 0, c = src_get(r);
            if (c == EOF) {
                return any_input ? assigned : EOF;
            }
            while (c != EOF && !isspace(c) && n < width) {
                if (out != NULL) {
                    out[n] = (char)c;
                }
                n++;
                c = src_get(r);
            }
            src_unget(r, c);
            if (out != NULL) {
                out[n] = 0;
                assigned++;
            }
            any_input = 1;
            break;
        }
        case 'c': {
            char *out = suppress ? NULL : va_arg(ap, char *);
            for (int i = 0; i < width; i++) {
                const int c = src_get(r);
                if (c == EOF) {
                    return any_input || i > 0 ? assigned : EOF;
                }
                if (out != NULL) {
                    out[i] = (char)c;
                }
            }
            any_input = 1;
            if (out != NULL) {
                assigned++;
            }
            break;
        }
        case '[': {
            f++;
            int invert = 0;
            if (*f == '^') {
                invert = 1, f++;
            }
            char set[256];
            memset(set, 0, sizeof(set));
            if (*f == ']') {
                set[(unsigned char)']'] = 1, f++;
            }
            while (*f && *f != ']') {
                if (f[1] == '-' && f[2] && f[2] != ']') {
                    for (int ch = (unsigned char)f[0]; ch <= (unsigned char)f[2]; ch++) {
                        set[ch] = 1;
                    }
                    f += 3;
                } else {
                    set[(unsigned char)*f++] = 1;
                }
            }
            char *out = suppress ? NULL : va_arg(ap, char *);
            int   n = 0, c = src_get(r);
            while (c != EOF && n < width && (set[c] != 0) != invert) {
                if (out != NULL) {
                    out[n] = (char)c;
                }
                n++;
                c = src_get(r);
            }
            src_unget(r, c);
            if (n == 0) {
                return any_input || c != EOF ? assigned : EOF;
            }
            any_input = 1;
            if (out != NULL) {
                out[n] = 0;
                assigned++;
            }
            if (*f == '\0') {
                return assigned;
            }
            break;
        }
        default: return assigned;
        }
    }
    return assigned;
}

int vsscanf(const char *s, const char *fmt, va_list ap)
{
    __src r = { NULL, s, 0 };
    return __vscan(&r, fmt, ap);
}

int vfscanf(FILE *f, const char *fmt, va_list ap)
{
    __src r = { f, NULL, 0 };
    return __vscan(&r, fmt, ap);
}

int vscanf(const char *fmt, va_list ap)
{
    return vfscanf(stdin, fmt, ap);
}

int sscanf(const char *s, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vsscanf(s, fmt, ap);
    va_end(ap);
    return n;
}

int fscanf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vfscanf(f, fmt, ap);
    va_end(ap);
    return n;
}

int scanf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vfscanf(stdin, fmt, ap);
    va_end(ap);
    return n;
}
