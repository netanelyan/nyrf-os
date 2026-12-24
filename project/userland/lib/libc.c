/* nyrf's user library. See userland/include/nyrf.h. */

#include <nyrf.h>

/* -- system calls: int 0x80, the number in rax, arguments in rdi, rsi, rdx -- */

static long sc(long n, long a, long b, long c)
{
    long r;
    __asm__ __volatile__("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "memory");
    return r;
}

void exit(int status)
{
    sc(0, status, 0, 0);
    for (;;) {
    }
}

long     write(int fd, const void *buf, size_t n) { return sc(1, fd, (long)buf, (long)n); }
long     read(int fd, void *buf, size_t n) { return sc(2, fd, (long)buf, (long)n); }
int      open(const char *path, int mode) { return (int)sc(3, (long)path, mode, 0); }
int      close(int fd) { return (int)sc(4, fd, 0, 0); }
int      getpid(void) { return (int)sc(5, 0, 0, 0); }
uint64_t time(void) { return (uint64_t)sc(6, 0, 0, 0); }
void     sleep_ms(uint64_t ms) { sc(7, (long)ms, 0, 0); }
uint64_t uptime_ns(void) { return (uint64_t)sc(8, 0, 0, 0); }
void    *sbrk(long inc) { return (void *)sc(9, inc, 0, 0); }
int      readdir(const char *path, uint64_t i, dirent_t *out) { return (int)sc(10, (long)path, (long)i, (long)out); }
int      getcwd(char *buf, size_t n) { return (int)sc(11, (long)buf, (long)n, 0); }
void     yield(void) { sc(12, 0, 0, 0); }
int      getkey(uint64_t timeout_ms) { return (int)sc(13, (long)timeout_ms, 0, 0); }
int      sysinfo(sysinfo_t *out) { return (int)sc(14, (long)out, 0, 0); }
int      spawn(const char *path, char *const argv[]) { return (int)sc(15, (long)path, (long)argv, 0); }
int      wait(int pid, int *status) { return (int)sc(16, pid, (long)status, 0); }
int      stat(const char *path, stat_t *out) { return (int)sc(19, (long)path, (long)out, 0); }
int      unlink(const char *path) { return (int)sc(20, (long)path, 0, 0); }
int      mkdir(const char *path) { return (int)sc(21, (long)path, 0, 0); }
int      rename(const char *from, const char *to) { return (int)sc(22, (long)from, (long)to, 0); }
long     lseek(int fd, long offset, int whence) { return sc(23, fd, offset, whence); }
int      chdir(const char *path) { return (int)sc(24, (long)path, 0, 0); }

int isatty(int fd)
{
    return sc(18, fd, 0, 0) == 1;
}

void termsize(int *cols, int *rows)
{
    const long r = sc(17, 0, 0, 0);
    *cols        = r > 0 ? (int)(r & 0xFFFF) : 80;
    *rows        = r > 0 ? (int)(r >> 16 & 0xFFFF) : 24;
}

/* -- strings -- */

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++, b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i] || a[i] == '\0') {
            return (unsigned char)a[i] - (unsigned char)b[i];
        }
    }
    return 0;
}

char *strcpy(char *d, const char *s)
{
    char *r = d;
    while ((*d++ = *s++) != '\0') {
    }
    return r;
}

char *strrchr(const char *s, int c)
{
    const char *last = NULL;
    for (;; s++) {
        if (*s == (char)c) {
            last = s;
        }
        if (*s == '\0') {
            return (char *)last;
        }
    }
}

char *strstr(const char *s, const char *needle)
{
    const size_t n = strlen(needle);
    for (; *s != '\0'; s++) {
        if (strncmp(s, needle, n) == 0) {
            return (char *)s;
        }
    }
    return n == 0 ? (char *)s : NULL;
}

char *strcat(char *d, const char *s)
{
    strcpy(d + strlen(d), s);
    return d;
}

char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i] != '\0'; i++) {
        d[i] = s[i];
    }
    for (; i < n; i++) {
        d[i] = '\0';
    }
    return d;
}

char *strchr(const char *s, int c)
{
    for (;; s++) {
        if (*s == (char)c) {
            return (char *)s;
        }
        if (*s == '\0') {
            return NULL;
        }
    }
}

void *memcpy(void *d, const void *s, size_t n)
{
    unsigned char *dd = d;
    const unsigned char *ss = s;
    while (n--) {
        *dd++ = *ss++;
    }
    return d;
}

void *memmove(void *d, const void *s, size_t n)
{
    unsigned char *dd = d;
    const unsigned char *ss = s;
    if (dd < ss) {
        while (n--) {
            *dd++ = *ss++;
        }
    } else {
        while (n--) {
            dd[n] = ss[n];
        }
    }
    return d;
}

void *memset(void *d, int c, size_t n)
{
    unsigned char *dd = d;
    while (n--) {
        *dd++ = (unsigned char)c;
    }
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    for (size_t i = 0; i < n; i++) {
        if (x[i] != y[i]) {
            return x[i] - y[i];
        }
    }
    return 0;
}

long atol(const char *s)
{
    long v = 0;
    int  neg = 0;
    while (*s == ' ') {
        s++;
    }
    if (*s == '-' || *s == '+') {
        neg = *s++ == '-';
    }
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s++ - '0');
    }
    return neg ? -v : v;
}

int atoi(const char *s)
{
    return (int)atol(s);
}

/* -- memory: blocks carved in turn from chunks that sbrk gives, 64 KiB at
 * least; a freed block goes on a list, which malloc looks through first.
 * Neither costs more as the heap grows: a program that makes a hundred
 * thousand small things (cc's tokens) makes them as fast as the first. -- */

typedef struct block {
    size_t        size; /* of the space after the header */
    struct block *next; /* while it is free: the next free one */
} block_t;

static block_t *free_list;
static char    *arena, *arena_end;

static block_t *carve(size_t n)
{
    const size_t need = sizeof(block_t) + n;
    if (arena == NULL || (size_t)(arena_end - arena) < need) {
        const size_t chunk = need > 65536 ? (need + 4095) & ~(size_t)4095 : 65536;
        char        *c     = sbrk((long)chunk);
        if ((long)c < 0 || c == NULL) {
            return NULL;
        }
        if (c != arena_end) {
            /* Not after the last chunk: start in this one, its first 16 bytes aligned. */
            arena = (char *)(((uintptr_t)c + 15) & ~(uintptr_t)15);
        }
        arena_end = c + chunk;
        if ((size_t)(arena_end - arena) < need) {
            return NULL;
        }
    }
    block_t *b = (block_t *)arena;
    arena += need;
    b->size = n;
    b->next = NULL;
    return b;
}

void *malloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    for (block_t **pp = &free_list; *pp != NULL; pp = &(*pp)->next) {
        block_t *b = *pp;
        if (b->size < n) {
            continue;
        }
        *pp = b->next;
        if (b->size >= n + sizeof(block_t) + 64) {
            /* The rest of it back on the list. */
            block_t *rest = (block_t *)((char *)(b + 1) + n);
            rest->size    = b->size - n - sizeof(block_t);
            rest->next    = free_list;
            free_list     = rest;
            b->size       = n;
        }
        return b + 1;
    }
    block_t *b = carve(n);
    return b != NULL ? b + 1 : NULL;
}

void free(void *p)
{
    if (p == NULL) {
        return;
    }
    block_t *b = (block_t *)p - 1;
    b->next    = free_list;
    free_list  = b;
}

void *calloc(size_t n, size_t size)
{
    void *p = malloc(n * size);
    if (p != NULL) {
        memset(p, 0, n * size);
    }
    return p;
}

void *realloc(void *p, size_t n)
{
    if (p == NULL) {
        return malloc(n);
    }
    block_t *b = (block_t *)p - 1;
    if (b->size >= n) {
        return p;
    }
    void *q = malloc(n);
    if (q != NULL) {
        memcpy(q, p, b->size);
        free(p);
    }
    return q;
}

/* -- formatting -- */

typedef struct {
    char  *buf;
    size_t cap, n;
} out_t;

static void emit(out_t *o, char c)
{
    if (o->n + 1 < o->cap) {
        o->buf[o->n] = c;
    }
    o->n++;
}

static void number(out_t *o, unsigned long long v, int base, int neg, int width, int zero, int left, int upper)
{
    char tmp[24];
    int  k = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    do {
        tmp[k++] = digits[v % (unsigned)base];
        v /= (unsigned)base;
    } while (v != 0);
    const int len = k + neg;
    if (!left && !zero) {
        for (int i = len; i < width; i++) {
            emit(o, ' ');
        }
    }
    if (neg) {
        emit(o, '-');
    }
    if (!left && zero) {
        for (int i = len; i < width; i++) {
            emit(o, '0');
        }
    }
    while (k > 0) {
        emit(o, tmp[--k]);
    }
    if (left) {
        for (int i = len; i < width; i++) {
            emit(o, ' ');
        }
    }
}

/* -- doubles, for %f, %e and %g ---------------------------------------------------------- */

static const double p10[18] = { 1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9,
                                1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17 };

/* v >= 0 with prec places after the point, into b: its length. */
static int fixed(char *b, double v, int prec)
{
    prec = prec > 17 ? 17 : prec;
    uint64_t       ip = (uint64_t)v;
    const uint64_t fd0 = (uint64_t)((v - (double)ip) * p10[prec] + 0.5);
    uint64_t       fd  = fd0;
    if (fd >= (uint64_t)p10[prec]) {
        fd -= (uint64_t)p10[prec];
        ip++;
    }
    char t[24];
    int  n = 0, k = 0;
    do {
        t[k++] = (char)('0' + ip % 10);
        ip /= 10;
    } while (ip > 0);
    while (k > 0) {
        b[n++] = t[--k];
    }
    if (prec > 0) {
        b[n++] = '.';
        for (int i = prec - 1; i >= 0; i--) {
            b[n + i] = (char)('0' + fd % 10);
            fd /= 10;
        }
        n += prec;
    }
    return n;
}

/* v > 0 as `digits` significant digits (1 to 17) and the power of ten of the first. */
static int significant(double v, int digits, char *d)
{
    int e = 0;
    while (v >= 1e100) {
        v /= 1e100, e += 100;
    }
    while (v < 1e-100) {
        v *= 1e100, e -= 100;
    }
    while (v >= 10) {
        v /= 10, e++;
    }
    while (v < 1) {
        v *= 10, e--;
    }
    uint64_t m = (uint64_t)(v * p10[digits - 1] + 0.5);
    if (m >= (uint64_t)p10[digits > 17 ? 17 : digits] && digits < 18) {
        m /= 10, e++;
    }
    for (int i = digits - 1; i >= 0; i--) {
        d[i] = (char)('0' + m % 10);
        m /= 10;
    }
    return e;
}

static int expform(char *b, const char *d, int digits, int e)
{
    int n = 0;
    b[n++] = d[0];
    if (digits > 1) {
        b[n++] = '.';
        for (int i = 1; i < digits; i++) {
            b[n++] = d[i];
        }
    }
    b[n++] = 'e';
    b[n++] = e < 0 ? '-' : '+';
    e      = e < 0 ? -e : e;
    if (e >= 100) {
        b[n++] = (char)('0' + e / 100);
    }
    b[n++] = (char)('0' + e / 10 % 10);
    b[n++] = (char)('0' + e % 10);
    return n;
}

/* Trailing zeros after a point, and the point if nothing is left after it - %g's way. */
static int strip(char *b, int n)
{
    int dot = -1, ex = n;
    for (int i = 0; i < n; i++) {
        if (b[i] == '.') {
            dot = i;
        } else if (b[i] == 'e') {
            ex = i;
        }
    }
    if (dot < 0) {
        return n;
    }
    int k = ex;
    while (k > dot + 1 && b[k - 1] == '0') {
        k--;
    }
    if (k == dot + 1) {
        k = dot;
    }
    for (int i = ex; i < n; i++) {
        b[k + i - ex] = b[i];
    }
    return k + (n - ex);
}

static void number_d(out_t *o, double v, int prec, char conv, int width, int zero, int left, char sign)
{
    char     b[64];
    int      n = 0;
    uint64_t bits;
    memcpy(&bits, &v, 8);
    const int neg = (int)(bits >> 63);
    v             = neg ? -v : v;
    prec          = prec < 0 ? 6 : prec;
    if (v != v) {
        memcpy(b, "nan", 3), n = 3, zero = 0;
    } else if (v > 1.7976931348623157e308) {
        memcpy(b, "inf", 3), n = 3, zero = 0;
    } else if (conv == 'f' && v < 1e18) {
        n = fixed(b, v, prec);
    } else if (conv == 'e' || conv == 'f') {
        char d[18];
        prec = prec > 16 ? 16 : prec;
        n    = v == 0 ? (memcpy(d, "00000000000000000", 17), expform(b, d, prec + 1, 0))
                      : expform(b, d, prec + 1, significant(v, prec + 1, d));
    } else { /* g */
        const int P = prec == 0 ? 1 : prec > 17 ? 17 : prec;
        char      d[18];
        const int X = v == 0 ? 0 : significant(v, P, d);
        if (v == 0) {
            memcpy(d, "00000000000000000", 17);
        }
        if (X < P && X >= -4 && v < 1e18) {
            n = strip(b, fixed(b, v, P - 1 - X));
        } else {
            n = strip(b, expform(b, d, P, X));
        }
    }
    const int len = n + (neg || sign != 0);
    if (!left && !zero) {
        for (int i = len; i < width; i++) {
            emit(o, ' ');
        }
    }
    if (neg || sign != 0) {
        emit(o, neg ? '-' : sign);
    }
    if (!left && zero) {
        for (int i = len; i < width; i++) {
            emit(o, '0');
        }
    }
    for (int i = 0; i < n; i++) {
        emit(o, b[i]);
    }
    if (left) {
        for (int i = len; i < width; i++) {
            emit(o, ' ');
        }
    }
}

int vsnprintf(char *buf, size_t cap, const char *f, va_list ap)
{
    out_t o = { buf, cap, 0 };
    for (; *f != '\0'; f++) {
        if (*f != '%') {
            emit(&o, *f);
            continue;
        }
        f++;
        int  left = 0, zero = 0, width = 0, lng = 0;
        char sign = 0; /* '+' or ' ': what a number that is not negative starts with */
        while (*f == '-' || *f == '0' || *f == '+' || *f == ' ') {
            left |= *f == '-';
            zero |= *f == '0';
            sign = *f == '+' ? '+' : *f == ' ' && sign == 0 ? ' ' : sign;
            f++;
        }
        if (*f == '*') { /* the width from the arguments */
            width = va_arg(ap, int);
            if (width < 0) {
                left = 1, width = -width;
            }
            f++;
        }
        while (*f >= '0' && *f <= '9') {
            width = width * 10 + (*f++ - '0');
        }
        int prec = -1;
        if (*f == '.') {
            f++, prec = 0;
            if (*f == '*') {
                prec = va_arg(ap, int);
                f++;
            }
            while (*f >= '0' && *f <= '9') {
                prec = prec * 10 + (*f++ - '0');
            }
        }
        while (*f == 'l') {
            lng++, f++;
        }
        switch (*f) {
        case 'd':
        case 'i': {
            long long v = lng ? va_arg(ap, long) : va_arg(ap, int);
            if (v >= 0 && sign != 0) {
                emit(&o, sign), width = width > 0 ? width - 1 : 0;
            }
            number(&o, v < 0 ? (unsigned long long)-v : (unsigned long long)v, 10, v < 0, width, zero, left, 0);
            break;
        }
        case 'u': number(&o, lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned), 10, 0, width, zero, left, 0); break;
        case 'x': number(&o, lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned), 16, 0, width, zero, left, 0); break;
        case 'X': number(&o, lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned), 16, 0, width, zero, left, 1); break;
        case 'p':
            emit(&o, '0'), emit(&o, 'x');
            number(&o, (unsigned long)va_arg(ap, void *), 16, 0, 0, 0, 0, 0);
            break;
        case 'c': emit(&o, (char)va_arg(ap, int)); break;
        case 'f':
        case 'e':
        case 'g': number_d(&o, va_arg(ap, double), prec, *f, width, zero, left, sign); break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            s             = s != NULL ? s : "(null)";
            int l         = (int)strlen(s);
            l             = prec >= 0 && prec < l ? prec : l;
            if (!left) {
                for (int i = l; i < width; i++) {
                    emit(&o, ' ');
                }
            }
            for (int i = 0; i < l; i++) {
                emit(&o, s[i]);
            }
            if (left) {
                for (int i = l; i < width; i++) {
                    emit(&o, ' ');
                }
            }
            break;
        }
        case '%': emit(&o, '%'); break;
        default: emit(&o, '%'), emit(&o, *f); break;
        }
    }
    if (cap > 0) {
        o.buf[o.n < cap ? o.n : cap - 1] = '\0';
    }
    return (int)o.n;
}

int snprintf(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}

int printf(const char *fmt, ...)
{
    char    buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    write(1, buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1));
    return n;
}

int puts(const char *s)
{
    write(1, s, strlen(s));
    write(1, "\n", 1);
    return 0;
}

int putchar(int c)
{
    char ch = (char)c;
    write(1, &ch, 1);
    return c;
}

int readline(char *buf, size_t cap)
{
    if (isatty(0)) {
        return readline_edit(buf, cap); /* userland/lib/readline.c */
    }
    const long n = read(0, buf, cap - 1);
    if (n <= 0) {
        return -1;
    }
    int len = (int)n;
    if (len > 0 && buf[len - 1] == '\n') {
        len--;
    }
    buf[len] = '\0';
    return len;
}

static uint32_t seed = 2463534242u;

void srand(uint32_t s)
{
    seed = s != 0 ? s : 1;
}

uint32_t rand(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}
