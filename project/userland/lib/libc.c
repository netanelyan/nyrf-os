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

/* -- memory: first fit over a list of blocks, grown by sbrk -- */

typedef struct block {
    size_t        size; /* of the space after the header */
    int           free;
    struct block *next;
} block_t;

static block_t *heap;

void *malloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    for (block_t *b = heap; b != NULL; b = b->next) {
        if (b->free && b->size >= n) {
            if (b->size >= n + sizeof(block_t) + 32) { /* split */
                block_t *rest = (block_t *)((char *)(b + 1) + n);
                rest->size    = b->size - n - sizeof(block_t);
                rest->free    = 1;
                rest->next    = b->next;
                b->next       = rest;
                b->size       = n;
            }
            b->free = 0;
            return b + 1;
        }
    }
    block_t *b = sbrk((long)(sizeof(block_t) + n));
    if ((long)b < 0) {
        return NULL;
    }
    b->size = n;
    b->free = 0;
    b->next = NULL;
    if (heap == NULL) {
        heap = b;
    } else {
        block_t *t = heap;
        while (t->next != NULL) {
            t = t->next;
        }
        t->next = b;
    }
    return b + 1;
}

void free(void *p)
{
    if (p == NULL) {
        return;
    }
    block_t *b = (block_t *)p - 1;
    b->free    = 1;
    /* Neighbours that are free too become one. */
    for (block_t *t = heap; t != NULL; t = t->next) {
        while (t->free && t->next != NULL && t->next->free &&
               (char *)(t + 1) + t->size == (char *)t->next) {
            t->size += sizeof(block_t) + t->next->size;
            t->next = t->next->next;
        }
    }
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

int vsnprintf(char *buf, size_t cap, const char *f, va_list ap)
{
    out_t o = { buf, cap, 0 };
    for (; *f != '\0'; f++) {
        if (*f != '%') {
            emit(&o, *f);
            continue;
        }
        f++;
        int left = 0, zero = 0, width = 0, lng = 0;
        while (*f == '-' || *f == '0') {
            left |= *f == '-';
            zero |= *f == '0';
            f++;
        }
        while (*f >= '0' && *f <= '9') {
            width = width * 10 + (*f++ - '0');
        }
        while (*f == 'l') {
            lng++, f++;
        }
        switch (*f) {
        case 'd':
        case 'i': {
            long long v = lng ? va_arg(ap, long) : va_arg(ap, int);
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
        case 's': {
            const char *s = va_arg(ap, const char *);
            s             = s != NULL ? s : "(null)";
            const int l   = (int)strlen(s);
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
