/* nyrf's C library for programs that cc compiles on nyrf: compiled with
 * each one, in the C cc takes. System calls are __syscall(number, ...),
 * which cc makes int 0x80; the numbers are the kernel's (proc.h). */

#include <nyrf.h>

/* -- system calls -- */

void exit(int status)
{
    __syscall(0, status);
    for (;;) {
    }
}

void abort(void)
{
    write(2, "abort\n", 6);
    exit(134);
}

long     write(int fd, const void *buf, size_t n) { return __syscall(1, fd, buf, n); }
long     read(int fd, void *buf, size_t n) { return __syscall(2, fd, buf, n); }
int      open(const char *path, int mode) { return __syscall(3, path, mode); }
int      close(int fd) { return __syscall(4, fd); }
int      getpid(void) { return __syscall(5); }
uint64_t time(void) { return __syscall(6); }
void     sleep_ms(uint64_t ms) { __syscall(7, ms); }
uint64_t uptime_ns(void) { return __syscall(8); }
void    *sbrk(long inc) { return (void *)__syscall(9, inc); }
int      readdir(const char *path, uint64_t i, dirent_t *out) { return __syscall(10, path, i, out); }
int      getcwd(char *buf, size_t n) { return __syscall(11, buf, n); }
void     yield(void) { __syscall(12); }
int      getkey(uint64_t timeout_ms) { return __syscall(13, timeout_ms); }
int      sysinfo(sysinfo_t *out) { return __syscall(14, out); }
int      spawn(const char *path, char **argv) { return __syscall(15, path, argv); }
int      wait(int pid, int *status) { return __syscall(16, pid, status); }
int      stat(const char *path, stat_t *out) { return __syscall(19, path, out); }
int      unlink(const char *path) { return __syscall(20, path); }
int      mkdir(const char *path) { return __syscall(21, path); }
int      rename(const char *from, const char *to) { return __syscall(22, from, to); }
long     lseek(int fd, long offset, int whence) { return __syscall(23, fd, offset, whence); }
int      chdir(const char *path) { return __syscall(24, path); }
int      isatty(int fd) { return __syscall(18, fd) == 1; }

void termsize(int *cols, int *rows)
{
    long r = __syscall(17);
    *cols  = r > 0 ? (int)(r & 0xFFFF) : 80;
    *rows  = r > 0 ? (int)((r >> 16) & 0xFFFF) : 24;
}

int readline(char *buf, size_t cap)
{
    long n = read(0, buf, cap - 1);
    if (n <= 0) {
        return -1;
    }
    if (buf[n - 1] == '\n') {
        n--;
    }
    buf[n] = 0;
    return (int)n;
}

/* -- strings -- */

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n]) {
        n++;
    }
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++, b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i] || !a[i]) {
            return (unsigned char)a[i] - (unsigned char)b[i];
        }
    }
    return 0;
}

char *strcpy(char *d, const char *s)
{
    char *r = d;
    while ((*d++ = *s++)) {
    }
    return r;
}

char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) {
        d[i] = s[i];
    }
    for (; i < n; i++) {
        d[i] = 0;
    }
    return d;
}

char *strcat(char *d, const char *s)
{
    strcpy(d + strlen(d), s);
    return d;
}

char *strncat(char *d, const char *s, size_t n)
{
    char *e = d + strlen(d);
    size_t i = 0;
    for (; i < n && s[i]; i++) {
        e[i] = s[i];
    }
    e[i] = 0;
    return d;
}

char *strchr(const char *s, int c)
{
    for (;; s++) {
        if (*s == (char)c) {
            return (char *)s;
        }
        if (!*s) {
            return NULL;
        }
    }
}

char *strrchr(const char *s, int c)
{
    const char *last = NULL;
    for (;; s++) {
        if (*s == (char)c) {
            last = s;
        }
        if (!*s) {
            return (char *)last;
        }
    }
}

char *strstr(const char *s, const char *needle)
{
    size_t n = strlen(needle);
    for (; *s; s++) {
        if (strncmp(s, needle, n) == 0) {
            return (char *)s;
        }
    }
    return n == 0 ? (char *)s : NULL;
}

void *memcpy(void *d, const void *s, size_t n)
{
    char *dd = d;
    const char *ss = s;
    for (size_t i = 0; i < n; i++) {
        dd[i] = ss[i];
    }
    return d;
}

void *memmove(void *d, const void *s, size_t n)
{
    char *dd = d;
    const char *ss = s;
    if (dd < ss) {
        for (size_t i = 0; i < n; i++) {
            dd[i] = ss[i];
        }
    } else {
        for (size_t i = n; i > 0; i--) {
            dd[i - 1] = ss[i - 1];
        }
    }
    return d;
}

void *memset(void *d, int c, size_t n)
{
    char *dd = d;
    for (size_t i = 0; i < n; i++) {
        dd[i] = (char)c;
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

void *memchr(const void *s, int c, size_t n)
{
    const unsigned char *p = s;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == (unsigned char)c) {
            return (void *)(p + i);
        }
    }
    return NULL;
}

char *strdup(const char *s)
{
    size_t n = strlen(s);
    char  *d = malloc(n + 1);
    if (d) {
        memcpy(d, s, n + 1);
    }
    return d;
}

/* -- characters -- */

int isdigit(int c) { return c >= '0' && c <= '9'; }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int isalpha(int c) { return isupper(c) || islower(c); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
int isprint(int c) { return c >= 32 && c < 127; }
int iscntrl(int c) { return (c >= 0 && c < 32) || c == 127; }
int ispunct(int c) { return isprint(c) && !isalnum(c) && c != ' '; }
int toupper(int c) { return islower(c) ? c - 32 : c; }
int tolower(int c) { return isupper(c) ? c + 32 : c; }

/* -- numbers -- */

long strtol(const char *s, char **end, int base)
{
    while (isspace(*s)) {
        s++;
    }
    int neg = 0;
    if (*s == '-' || *s == '+') {
        neg = *s++ == '-';
    }
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2, base = 16;
    } else if (base == 0 && s[0] == '0') {
        base = 8;
    } else if (base == 0) {
        base = 10;
    }
    long v = 0;
    for (;; s++) {
        int d = isdigit(*s) ? *s - '0' : isalpha(*s) ? tolower(*s) - 'a' + 10 : 99;
        if (d >= base) {
            break;
        }
        v = v * base + d;
    }
    if (end) {
        *end = (char *)s;
    }
    return neg ? -v : v;
}

unsigned long strtoul(const char *s, char **end, int base)
{
    return (unsigned long)strtol(s, end, base);
}

int  atoi(const char *s) { return (int)strtol(s, NULL, 10); }
long atol(const char *s) { return strtol(s, NULL, 10); }
int  abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }

static unsigned long seed = 2463534242;

void srand(unsigned int s)
{
    seed = s ? s : 1;
}

int rand(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return (int)(seed & 0x7FFFFFFF);
}

char *getenv(const char *name)
{
    return NULL;
}

/* An insertion sort for the short, a shell sort past them: no recursion, no extra memory. */
void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *))
{
    char  *a = base;
    char   tmp[256];
    char  *t = size <= 256 ? tmp : malloc(size);
    size_t gap = 1;
    while (gap < n / 3) {
        gap = gap * 3 + 1;
    }
    for (; gap > 0; gap /= 3) {
        for (size_t i = gap; i < n; i++) {
            memcpy(t, a + i * size, size);
            size_t j = i;
            while (j >= gap && cmp(a + (j - gap) * size, t) > 0) {
                memcpy(a + j * size, a + (j - gap) * size, size);
                j -= gap;
            }
            memcpy(a + j * size, t, size);
        }
    }
    if (t != tmp) {
        free(t);
    }
}

/* -- memory: blocks with their size before them; freed ones in a list, first fit -- */

typedef struct Block {
    size_t        size;
    struct Block *next;
} Block;

static Block *free_list;

void *malloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    Block **p = &free_list;
    for (Block *b = free_list; b; p = &b->next, b = b->next) {
        if (b->size >= n) {
            *p = b->next;
            return (char *)b + 16;
        }
    }
    Block *b = sbrk((long)(n + 16));
    if ((long)b == -1 || b == NULL) {
        return NULL;
    }
    b->size = n;
    return (char *)b + 16;
}

void free(void *p)
{
    if (!p) {
        return;
    }
    Block *b  = (Block *)((char *)p - 16);
    b->next   = free_list;
    free_list = b;
}

void *calloc(size_t n, size_t size)
{
    void *p = malloc(n * size);
    if (p) {
        memset(p, 0, n * size);
    }
    return p;
}

void *realloc(void *p, size_t n)
{
    if (!p) {
        return malloc(n);
    }
    Block *b = (Block *)((char *)p - 16);
    if (b->size >= n) {
        return p;
    }
    void *q = malloc(n);
    if (q) {
        memcpy(q, p, b->size);
        free(p);
    }
    return q;
}

/* -- printing -- */

typedef struct {
    char  *buf;
    size_t cap, n;
} Out;

static void emit(Out *o, char c)
{
    if (o->n + 1 < o->cap) {
        o->buf[o->n] = c;
    }
    o->n++;
}

static void number(Out *o, unsigned long v, int base, int neg, int width, int zero, int left, int upper, char sign, int prec)
{
    char tmp[24];
    int  k = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    do {
        tmp[k++] = digits[v % base];
        v /= base;
    } while (v);
    while (k < prec) {
        tmp[k++] = '0';
    }
    int len = k + (neg || sign);
    if (!left && !zero) {
        for (int i = len; i < width; i++) {
            emit(o, ' ');
        }
    }
    if (neg) {
        emit(o, '-');
    } else if (sign) {
        emit(o, sign);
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
    Out o;
    o.buf = buf, o.cap = cap, o.n = 0;
    for (; *f; f++) {
        if (*f != '%') {
            emit(&o, *f);
            continue;
        }
        f++;
        int  left = 0, zero = 0, width = 0, prec = -1, lng = 0;
        char sign = 0;
        for (;; f++) {
            if (*f == '-') {
                left = 1;
            } else if (*f == '0') {
                zero = 1;
            } else if (*f == '+') {
                sign = '+';
            } else if (*f == ' ') {
                if (!sign) {
                    sign = ' ';
                }
            } else {
                break;
            }
        }
        if (*f == '*') {
            width = va_arg(ap, int);
            f++;
        }
        while (isdigit(*f)) {
            width = width * 10 + *f++ - '0';
        }
        if (*f == '.') {
            f++, prec = 0;
            if (*f == '*') {
                prec = va_arg(ap, int);
                f++;
            }
            while (isdigit(*f)) {
                prec = prec * 10 + *f++ - '0';
            }
        }
        while (*f == 'l' || *f == 'z' || *f == 'h' || *f == 'j' || *f == 't') {
            if (*f == 'l' || *f == 'z' || *f == 'j' || *f == 't') {
                lng = 1;
            }
            f++;
        }
        switch (*f) {
        case 'd':
        case 'i': {
            long v = lng ? va_arg(ap, long) : va_arg(ap, int);
            number(&o, v < 0 ? -(unsigned long)v : (unsigned long)v, 10, v < 0, width, zero, left, 0, sign, prec);
            break;
        }
        case 'u': number(&o, lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int), 10, 0, width, zero, left, 0, 0, prec); break;
        case 'x': number(&o, lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int), 16, 0, width, zero, left, 0, 0, prec); break;
        case 'X': number(&o, lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int), 16, 0, width, zero, left, 1, 0, prec); break;
        case 'o': number(&o, lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int), 8, 0, width, zero, left, 0, 0, prec); break;
        case 'p':
            emit(&o, '0'), emit(&o, 'x');
            number(&o, (unsigned long)va_arg(ap, void *), 16, 0, 0, 0, 0, 0, 0, -1);
            break;
        case 'c': emit(&o, (char)va_arg(ap, int)); break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) {
                s = "(null)";
            }
            int l = (int)strlen(s);
            if (prec >= 0 && prec < l) {
                l = prec;
            }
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
        default:
            emit(&o, '%');
            emit(&o, *f);
            break;
        }
        if (!*f) {
            break;
        }
    }
    if (cap > 0) {
        buf[o.n < cap ? o.n : cap - 1] = 0;
    }
    return (int)o.n;
}

int snprintf(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}

int sprintf(char *buf, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, 1 << 30, fmt, ap);
    va_end(ap);
    return n;
}

static int fd_of(FILE *f)
{
    long v = (long)f;
    return v >= 1 && v <= 3 ? (int)(v - 1) : (int)(v - 1);
}

int vfprintf(FILE *f, const char *fmt, va_list ap)
{
    char small[512];
    int  n = vsnprintf(small, sizeof(small), fmt, ap);
    if (n < (int)sizeof(small)) {
        write(fd_of(f), small, n);
        return n;
    }
    char *big = malloc(n + 1);
    if (!big) {
        return -1;
    }
    vsnprintf(big, n + 1, fmt, ap);
    write(fd_of(f), big, n);
    free(big);
    return n;
}

int vprintf(const char *fmt, va_list ap)
{
    return vfprintf(stdout, fmt, ap);
}

int printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return n;
}

int fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}

int fputs(const char *s, FILE *f)
{
    return (int)write(fd_of(f), s, strlen(s));
}

int puts(const char *s)
{
    fputs(s, stdout);
    return (int)write(1, "\n", 1);
}

int fputc(int c, FILE *f)
{
    char ch = (char)c;
    write(fd_of(f), &ch, 1);
    return c;
}

int putc(int c, FILE *f) { return fputc(c, f); }
int putchar(int c) { return fputc(c, stdout); }

static char line_buf[1024];
static int  line_len, line_at, at_eof;

int fgetc(FILE *f)
{
    int fd = fd_of(f);
    if (fd != 0) {
        unsigned char c;
        return read(fd, &c, 1) == 1 ? c : EOF;
    }
    /* The terminal gives a line at a time: kept, and handed out a character each. */
    if (line_at >= line_len) {
        long n = read(0, line_buf, sizeof(line_buf));
        if (n <= 0) {
            at_eof = 1;
            return EOF;
        }
        line_len = (int)n, line_at = 0;
    }
    return (unsigned char)line_buf[line_at++];
}

int getchar(void) { return fgetc(stdin); }

char *fgets(char *buf, int cap, FILE *f)
{
    int n = 0;
    while (n + 1 < cap) {
        int c = fgetc(f);
        if (c == EOF) {
            break;
        }
        buf[n++] = (char)c;
        if (c == '\n') {
            break;
        }
    }
    if (n == 0) {
        return NULL;
    }
    buf[n] = 0;
    return buf;
}

int feof(FILE *f) { return at_eof; }

FILE *fopen(const char *path, const char *mode)
{
    int m = mode[0] == 'w' ? O_WRITE : mode[0] == 'a' ? O_APPEND : O_READ;
    int fd = open(path, m);
    return fd < 0 ? NULL : (FILE *)(long)(fd + 1);
}

int fclose(FILE *f) { return close(fd_of(f)); }

size_t fread(void *p, size_t size, size_t n, FILE *f)
{
    long r = read(fd_of(f), p, size * n);
    return r > 0 ? (size_t)r / size : 0;
}

size_t fwrite(const void *p, size_t size, size_t n, FILE *f)
{
    long w = write(fd_of(f), p, size * n);
    return w > 0 ? (size_t)w / size : 0;
}

int fflush(FILE *f) { return 0; }
