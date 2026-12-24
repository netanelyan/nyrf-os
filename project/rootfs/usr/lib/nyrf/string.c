/* string.c: string.h and ctype.h. memcpy and memset are rep movsb and
 * rep stosb (cc's __builtin_memcpy and __builtin_memset), which a
 * byte-at-a-time loop in cc's code cannot come near. */

void *memcpy(void *d, const void *s, size_t n)
{
    return __builtin_memcpy(d, s, n);
}

void *mempcpy(void *d, const void *s, size_t n)
{
    return (char *)__builtin_memcpy(d, s, n) + n;
}

void *memmove(void *d, const void *s, size_t n)
{
    char       *dd = d;
    const char *ss = s;
    if (dd <= ss || dd >= ss + n) {
        return __builtin_memcpy(d, s, n); /* forward is safe */
    }
    /* overlapping, the destination after: from the end */
    while (n >= 8) {
        n -= 8;
        *(uint64_t *)(dd + n) = *(const uint64_t *)(ss + n);
    }
    while (n > 0) {
        n--;
        dd[n] = ss[n];
    }
    return d;
}

void *memset(void *d, int c, size_t n)
{
    return __builtin_memset(d, c, n);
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

void *memrchr(const void *s, int c, size_t n)
{
    const unsigned char *p = s;
    while (n > 0) {
        if (p[--n] == (unsigned char)c) {
            return (void *)(p + n);
        }
    }
    return NULL;
}

void *memmem(const void *h, size_t hn, const void *nd, size_t nn)
{
    const char *hp = h;
    if (nn == 0) {
        return (void *)h;
    }
    for (size_t i = 0; i + nn <= hn; i++) {
        if (hp[i] == *(const char *)nd && memcmp(hp + i, nd, nn) == 0) {
            return (void *)(hp + i);
        }
    }
    return NULL;
}

size_t strlen(const char *s)
{
    const char *p = s;
    while (*p) {
        p++;
    }
    return (size_t)(p - s);
}

size_t strnlen(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n && s[i]) {
        i++;
    }
    return i;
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

int strcoll(const char *a, const char *b)
{
    return strcmp(a, b);
}

size_t strxfrm(char *d, const char *s, size_t n)
{
    const size_t l = strlen(s);
    if (n > 0) {
        strncpy(d, s, n);
        if (l >= n) {
            d[n - 1] = 0;
        }
    }
    return l;
}

char *strcpy(char *d, const char *s)
{
    char *r = d;
    while ((*d++ = *s++)) {
    }
    return r;
}

char *stpcpy(char *d, const char *s)
{
    while ((*d = *s++)) {
        d++;
    }
    return d;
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

char *stpncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) {
        d[i] = s[i];
    }
    char *end = d + i;
    for (; i < n; i++) {
        d[i] = 0;
    }
    return end;
}

size_t strlcpy(char *d, const char *s, size_t n)
{
    const size_t l = strlen(s);
    if (n > 0) {
        const size_t k = l < n - 1 ? l : n - 1;
        memcpy(d, s, k);
        d[k] = 0;
    }
    return l;
}

size_t strlcat(char *d, const char *s, size_t n)
{
    const size_t dl = strnlen(d, n);
    if (dl == n) {
        return n + strlen(s);
    }
    return dl + strlcpy(d + dl, s, n - dl);
}

char *strcat(char *d, const char *s)
{
    strcpy(d + strlen(d), s);
    return d;
}

char *strncat(char *d, const char *s, size_t n)
{
    char  *e = d + strlen(d);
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

char *strchrnul(const char *s, int c)
{
    while (*s && *s != (char)c) {
        s++;
    }
    return (char *)s;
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
    const size_t n = strlen(needle);
    if (n == 0) {
        return (char *)s;
    }
    for (; *s; s++) {
        if (*s == *needle && strncmp(s, needle, n) == 0) {
            return (char *)s;
        }
    }
    return NULL;
}

char *strcasestr(const char *s, const char *needle)
{
    const size_t n = strlen(needle);
    if (n == 0) {
        return (char *)s;
    }
    for (; *s; s++) {
        if (strncasecmp(s, needle, n) == 0) {
            return (char *)s;
        }
    }
    return NULL;
}

size_t strspn(const char *s, const char *accept)
{
    size_t n = 0;
    while (s[n] && strchr(accept, s[n]) != NULL) {
        n++;
    }
    return n;
}

size_t strcspn(const char *s, const char *reject)
{
    size_t n = 0;
    while (s[n] && strchr(reject, s[n]) == NULL) {
        n++;
    }
    return n;
}

char *strpbrk(const char *s, const char *accept)
{
    s += strcspn(s, accept);
    return *s ? (char *)s : NULL;
}

char *strtok_r(char *s, const char *delim, char **save)
{
    if (s == NULL) {
        s = *save;
    }
    if (s == NULL) {
        return NULL;
    }
    s += strspn(s, delim);
    if (*s == '\0') {
        *save = NULL;
        return NULL;
    }
    char *end = s + strcspn(s, delim);
    if (*end) {
        *end++ = '\0';
        *save  = end;
    } else {
        *save = NULL;
    }
    return s;
}

char *strtok(char *s, const char *delim)
{
    static char *save;
    return strtok_r(s, delim, &save);
}

char *strsep(char **sp, const char *delim)
{
    char *s = *sp;
    if (s == NULL) {
        return NULL;
    }
    char *end = s + strcspn(s, delim);
    if (*end) {
        *end++ = '\0';
        *sp    = end;
    } else {
        *sp = NULL;
    }
    return s;
}

char *strdup(const char *s)
{
    const size_t n = strlen(s);
    char        *d = malloc(n + 1);
    if (d != NULL) {
        memcpy(d, s, n + 1);
    }
    return d;
}

char *strndup(const char *s, size_t n)
{
    const size_t l = strnlen(s, n);
    char        *d = malloc(l + 1);
    if (d != NULL) {
        memcpy(d, s, l);
        d[l] = 0;
    }
    return d;
}

char *strrev(char *s)
{
    size_t n = strlen(s);
    for (size_t i = 0; i < n / 2; i++) {
        char c       = s[i];
        s[i]         = s[n - 1 - i];
        s[n - 1 - i] = c;
    }
    return s;
}

int strcasecmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        const int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
        if (x != y || !x) {
            return x - y;
        }
    }
}

int strncasecmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const int x = tolower((unsigned char)a[i]), y = tolower((unsigned char)b[i]);
        if (x != y || !x) {
            return x - y;
        }
    }
    return 0;
}

int ffs(int x)
{
    if (x == 0) {
        return 0;
    }
    int i = 1;
    while (!(x & 1)) {
        x >>= 1, i++;
    }
    return i;
}

char *strerror(int e)
{
    switch (e) {
    case 0: return "Success";
    case EPERM: return "Operation not permitted";
    case ENOENT: return "No such file or directory";
    case EINTR: return "Interrupted system call";
    case EIO: return "Input/output error";
    case E2BIG: return "Argument list too long";
    case EBADF: return "Bad file descriptor";
    case ECHILD: return "No child processes";
    case EAGAIN: return "Resource temporarily unavailable";
    case ENOMEM: return "Cannot allocate memory";
    case EACCES: return "Permission denied";
    case EFAULT: return "Bad address";
    case EBUSY: return "Device or resource busy";
    case EEXIST: return "File exists";
    case ENOTDIR: return "Not a directory";
    case EISDIR: return "Is a directory";
    case EINVAL: return "Invalid argument";
    case EMFILE: return "Too many open files";
    case ENOTTY: return "Inappropriate ioctl for device";
    case EFBIG: return "File too large";
    case ENOSPC: return "No space left on device";
    case ESPIPE: return "Illegal seek";
    case EROFS: return "Read-only file system";
    case EPIPE: return "Broken pipe";
    case EDOM: return "Numerical argument out of domain";
    case ERANGE: return "Numerical result out of range";
    case ENAMETOOLONG: return "File name too long";
    case ENOSYS: return "Function not implemented";
    case ENOTEMPTY: return "Directory not empty";
    default: {
        static char buf[32];
        snprintf(buf, sizeof(buf), "Unknown error %d", e);
        return buf;
    }
    }
}

char *strsignal(int sig)
{
    switch (sig) {
    case SIGINT: return "Interrupt";
    case SIGABRT: return "Aborted";
    case SIGFPE: return "Floating point exception";
    case SIGSEGV: return "Segmentation fault";
    case SIGILL: return "Illegal instruction";
    case SIGTERM: return "Terminated";
    default: return "Unknown signal";
    }
}

/* -- characters, for the C locale -- */

int isdigit(int c) { return c >= '0' && c <= '9'; }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int isalpha(int c) { return isupper(c) || islower(c); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
int isblank(int c) { return c == ' ' || c == '\t'; }
int isprint(int c) { return c >= 32 && c < 127; }
int isgraph(int c) { return c > 32 && c < 127; }
int iscntrl(int c) { return (c >= 0 && c < 32) || c == 127; }
int ispunct(int c) { return isgraph(c) && !isalnum(c); }
int isascii(int c) { return c >= 0 && c < 128; }
int toascii(int c) { return c & 127; }
int toupper(int c) { return islower(c) ? c - 32 : c; }
int tolower(int c) { return isupper(c) ? c + 32 : c; }
