/* stdlib.c: memory, numbers from text, sorting and searching.
 *
 * malloc carves blocks in turn from chunks that sbrk gives, 64 KiB at
 * least; a freed block goes on a list, which malloc looks through first,
 * splitting what is too big. Neither costs more as the heap grows.
 *
 * strtod is exact: the digits as a big integer, divided or multiplied by
 * the power of ten, rounded once to the nearest double - so "0.1" is the
 * double gcc's library makes of it, bit for bit. */

/* -- memory -- */

typedef struct __block {
    size_t          size; /* of the space after the header */
    struct __block *next; /* while it is free: the next free one */
} __block_t;

static __block_t *free_list;
static char      *arena, *arena_end;

static __block_t *carve(size_t n)
{
    const size_t need = sizeof(__block_t) + n;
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
    __block_t *b = (__block_t *)arena;
    arena += need;
    b->size = n;
    b->next = NULL;
    return b;
}

void *malloc(size_t n)
{
    if (n > ((size_t)1 << 40)) {
        errno = ENOMEM;
        return NULL;
    }
    n = (n + 15) & ~(size_t)15;
    if (n == 0) {
        n = 16;
    }
    for (__block_t **pp = &free_list; *pp != NULL; pp = &(*pp)->next) {
        __block_t *b = *pp;
        if (b->size < n) {
            continue;
        }
        *pp = b->next;
        if (b->size >= n + sizeof(__block_t) + 64) {
            /* The rest of it back on the list. */
            __block_t *rest = (__block_t *)((char *)(b + 1) + n);
            rest->size      = b->size - n - sizeof(__block_t);
            rest->next      = free_list;
            free_list       = rest;
            b->size         = n;
        }
        return b + 1;
    }
    __block_t *b = carve(n);
    if (b == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    return b + 1;
}

void free(void *p)
{
    if (p == NULL) {
        return;
    }
    __block_t *b = (__block_t *)p - 1;
    b->next      = free_list;
    free_list    = b;
}

void *calloc(size_t n, size_t size)
{
    if (size != 0 && n > ((size_t)-1) / size) {
        errno = ENOMEM;
        return NULL;
    }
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
    if (n == 0) {
        free(p);
        return NULL;
    }
    __block_t *b = (__block_t *)p - 1;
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

void *reallocarray(void *p, size_t n, size_t size)
{
    if (size != 0 && n > ((size_t)-1) / size) {
        errno = ENOMEM;
        return NULL;
    }
    return realloc(p, n * size);
}

void *aligned_alloc(size_t align, size_t n)
{
    if (align <= 16) {
        return malloc(n);
    }
    /* over-allocated, and never freed back to the list: rare enough */
    char *p = malloc(n + align);
    if (p == NULL) {
        return NULL;
    }
    return (void *)(((uintptr_t)p + align - 1) & ~(uintptr_t)(align - 1));
}

/* -- integers from text -- */

static int digit_value(int c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'Z') {
        return c - 'A' + 10;
    }
    return 99;
}

/* The digits after the sign, as an unsigned value, with whether it overflowed. */
static unsigned long scan_unsigned(const char *s, char **end, int base, int *neg, int *over)
{
    const char *start = s;
    while (isspace((unsigned char)*s)) {
        s++;
    }
    *neg = 0;
    if (*s == '-' || *s == '+') {
        *neg = *s++ == '-';
    }
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X') && digit_value((unsigned char)s[2]) < 16) {
        s += 2, base = 16;
    } else if ((base == 0 || base == 2) && s[0] == '0' && (s[1] == 'b' || s[1] == 'B') && (s[2] == '0' || s[2] == '1')) {
        s += 2, base = 2;
    } else if (base == 0 && s[0] == '0') {
        base = 8;
    } else if (base == 0) {
        base = 10;
    }
    unsigned long v = 0;
    int           any = 0;
    *over             = 0;
    for (;; s++) {
        const int d = digit_value((unsigned char)*s);
        if (d >= base) {
            break;
        }
        any = 1;
        if (v > (ULONG_MAX - (unsigned long)d) / (unsigned long)base) {
            *over = 1;
        }
        v = v * (unsigned long)base + (unsigned long)d;
    }
    if (end != NULL) {
        *end = (char *)(any ? s : start);
    }
    return v;
}

long strtol(const char *s, char **end, int base)
{
    int                 neg, over;
    const unsigned long v = scan_unsigned(s, end, base, &neg, &over);
    if (over || (!neg && v > (unsigned long)LONG_MAX) || (neg && v > (unsigned long)LONG_MAX + 1)) {
        errno = ERANGE;
        return neg ? LONG_MIN : LONG_MAX;
    }
    return neg ? (long)(0 - v) : (long)v;
}

unsigned long strtoul(const char *s, char **end, int base)
{
    int                 neg, over;
    const unsigned long v = scan_unsigned(s, end, base, &neg, &over);
    if (over) {
        errno = ERANGE;
        return ULONG_MAX;
    }
    return neg ? 0 - v : v;
}

long long strtoll(const char *s, char **end, int base) { return strtol(s, end, base); }
unsigned long long strtoull(const char *s, char **end, int base) { return strtoul(s, end, base); }
intmax_t  strtoimax(const char *s, char **end, int base) { return strtol(s, end, base); }
uintmax_t strtoumax(const char *s, char **end, int base) { return strtoul(s, end, base); }

int       atoi(const char *s) { return (int)strtol(s, NULL, 10); }
long      atol(const char *s) { return strtol(s, NULL, 10); }
long long atoll(const char *s) { return strtol(s, NULL, 10); }
int       abs(int x) { return x < 0 ? -x : x; }
long      labs(long x) { return x < 0 ? -x : x; }
long long llabs(long long x) { return x < 0 ? -x : x; }
intmax_t  imaxabs(intmax_t x) { return x < 0 ? -x : x; }

div_t div(int n, int d)
{
    div_t r;
    r.quot = n / d;
    r.rem  = n % d;
    return r;
}

ldiv_t ldiv(long n, long d)
{
    ldiv_t r;
    r.quot = n / d;
    r.rem  = n % d;
    return r;
}

lldiv_t lldiv(long long n, long long d)
{
    lldiv_t r;
    r.quot = n / d;
    r.rem  = n % d;
    return r;
}

imaxdiv_t imaxdiv(intmax_t n, intmax_t d)
{
    imaxdiv_t r;
    r.quot = n / d;
    r.rem  = n % d;
    return r;
}

/* -- random numbers: xorshift, not the same sequence as another library's -- */

static unsigned long rand_state = 2463534242UL;

void srand(unsigned int s)
{
    rand_state = s ? s : 1;
    rand_state = rand_state * 6364136223846793005UL + 1442695040888963407UL;
}

int rand(void)
{
    rand_state ^= rand_state << 13;
    rand_state ^= rand_state >> 7;
    rand_state ^= rand_state << 17;
    return (int)(rand_state >> 33);
}

int rand_r(unsigned int *seed)
{
    unsigned int x = *seed ? *seed : 1;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *seed = x;
    return (int)(x & 0x7FFFFFFF);
}

long random(void) { return rand(); }
void srandom(unsigned int s) { srand(s); }

/* -- sorting: quicksort, median of three, insertion sort for the short and
 * heapsort if the quicksort goes too deep - never worse than n log n -- */

static void swap_bytes(char *a, char *b, size_t size)
{
    while (size >= 8) {
        uint64_t t     = *(uint64_t *)a;
        *(uint64_t *)a = *(uint64_t *)b;
        *(uint64_t *)b = t;
        a += 8, b += 8, size -= 8;
    }
    while (size > 0) {
        char t = *a;
        *a++   = *b;
        *b++   = t;
        size--;
    }
}

static void sift_down(char *a, size_t root, size_t n, size_t size, int (*cmp)(const void *, const void *))
{
    for (;;) {
        size_t child = 2 * root + 1;
        if (child >= n) {
            return;
        }
        if (child + 1 < n && cmp(a + child * size, a + (child + 1) * size) < 0) {
            child++;
        }
        if (cmp(a + root * size, a + child * size) >= 0) {
            return;
        }
        swap_bytes(a + root * size, a + child * size, size);
        root = child;
    }
}

static void heap_sort(char *a, size_t n, size_t size, int (*cmp)(const void *, const void *))
{
    for (size_t i = n / 2; i > 0; i--) {
        sift_down(a, i - 1, n, size, cmp);
    }
    for (size_t end = n; end > 1; end--) {
        swap_bytes(a, a + (end - 1) * size, size);
        sift_down(a, 0, end - 1, size, cmp);
    }
}

static void intro_sort(char *a, size_t n, size_t size, int (*cmp)(const void *, const void *), int depth)
{
    while (n > 12) {
        if (depth == 0) {
            heap_sort(a, n, size, cmp);
            return;
        }
        depth--;
        char *lo = a, *mid = a + (n / 2) * size, *hi = a + (n - 1) * size;
        if (cmp(mid, lo) < 0) {
            swap_bytes(mid, lo, size);
        }
        if (cmp(hi, mid) < 0) {
            swap_bytes(hi, mid, size);
            if (cmp(mid, lo) < 0) {
                swap_bytes(mid, lo, size);
            }
        }
        /* the pivot to the second place; Hoare's partition around it */
        swap_bytes(mid, a + size, size);
        char  *pivot = a + size;
        size_t i = 1, j = n - 1;
        for (;;) {
            do {
                i++;
            } while (i < n && cmp(a + i * size, pivot) < 0);
            do {
                j--;
            } while (cmp(a + j * size, pivot) > 0);
            if (i >= j) {
                break;
            }
            swap_bytes(a + i * size, a + j * size, size);
        }
        swap_bytes(pivot, a + j * size, size);
        /* the smaller side by recursion, the larger by the loop */
        if (j < n - j - 1) {
            intro_sort(a, j, size, cmp, depth);
            a += (j + 1) * size;
            n -= j + 1;
        } else {
            intro_sort(a + (j + 1) * size, n - j - 1, size, cmp, depth);
            n = j;
        }
    }
    /* insertion sort for what is left */
    for (size_t i = 1; i < n; i++) {
        for (size_t k = i; k > 0 && cmp(a + (k - 1) * size, a + k * size) > 0; k--) {
            swap_bytes(a + (k - 1) * size, a + k * size, size);
        }
    }
}

void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *))
{
    if (n < 2 || size == 0) {
        return;
    }
    int depth = 0;
    for (size_t m = n; m > 0; m >>= 1) {
        depth += 2;
    }
    intro_sort(base, n, size, cmp, depth);
}

void *bsearch(const void *key, const void *base, size_t n, size_t size, int (*cmp)(const void *, const void *))
{
    const char *a  = base;
    size_t      lo = 0, hi = n;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int    c   = cmp(key, a + mid * size);
        if (c == 0) {
            return (void *)(a + mid * size);
        }
        if (c < 0) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return NULL;
}

/* -- exact numbers: big integers, for strtod and printf's %f and %e -- */

#define __BIG_LIMBS 200

typedef struct {
    uint32_t d[__BIG_LIMBS]; /* least significant first */
    int      n;
} __big;

static void big_set(__big *b, uint64_t v)
{
    b->n = 0;
    while (v != 0) {
        b->d[b->n++] = (uint32_t)v;
        v >>= 32;
    }
}

static void big_trim(__big *b)
{
    while (b->n > 0 && b->d[b->n - 1] == 0) {
        b->n--;
    }
}

/* b = b * m + a */
static void big_mul_add(__big *b, uint32_t m, uint32_t a)
{
    uint64_t carry = a;
    for (int i = 0; i < b->n; i++) {
        const uint64_t v = (uint64_t)b->d[i] * m + carry;
        b->d[i]          = (uint32_t)v;
        carry            = v >> 32;
    }
    if (carry != 0 && b->n < __BIG_LIMBS) {
        b->d[b->n++] = (uint32_t)carry;
    }
}

/* b = b * 10^k */
static void big_mul_pow10(__big *b, int k)
{
    while (k >= 9) {
        big_mul_add(b, 1000000000u, 0);
        k -= 9;
    }
    static const uint32_t p10[9] = { 1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000 };
    if (k > 0) {
        big_mul_add(b, p10[k], 0);
    }
}

static int big_bits(const __big *b)
{
    if (b->n == 0) {
        return 0;
    }
    int      bits = (b->n - 1) * 32;
    uint32_t top  = b->d[b->n - 1];
    while (top != 0) {
        bits++, top >>= 1;
    }
    return bits;
}

static int big_bit(const __big *b, int i)
{
    return i / 32 < b->n ? (int)((b->d[i / 32] >> (i % 32)) & 1) : 0;
}

static void big_shl(__big *b, int k)
{
    if (b->n == 0 || k == 0) {
        return;
    }
    const int words = k / 32, bits = k % 32;
    int       n     = b->n + words + 1;
    if (n > __BIG_LIMBS) {
        n = __BIG_LIMBS;
    }
    for (int i = n - 1; i >= 0; i--) {
        const int      src = i - words;
        const uint64_t hi  = src >= 0 && src < b->n ? b->d[src] : 0;
        const uint64_t lo  = src - 1 >= 0 && src - 1 < b->n ? b->d[src - 1] : 0;
        b->d[i]            = bits == 0 ? (uint32_t)hi : (uint32_t)((hi << bits) | (lo >> (32 - bits)));
    }
    b->n = n;
    big_trim(b);
}

static int big_cmp(const __big *a, const __big *b)
{
    if (a->n != b->n) {
        return a->n < b->n ? -1 : 1;
    }
    for (int i = a->n - 1; i >= 0; i--) {
        if (a->d[i] != b->d[i]) {
            return a->d[i] < b->d[i] ? -1 : 1;
        }
    }
    return 0;
}

static void big_sub(__big *a, const __big *b) /* a -= b, a >= b */
{
    int64_t borrow = 0;
    for (int i = 0; i < a->n; i++) {
        int64_t v = (int64_t)a->d[i] - (i < b->n ? (int64_t)b->d[i] : 0) - borrow;
        borrow    = v < 0;
        a->d[i]   = (uint32_t)(v + (borrow ? ((int64_t)1 << 32) : 0));
    }
    big_trim(a);
}

/* q = n / d and r = n % d, a bit at a time. */
static void big_divmod(const __big *n, const __big *d, __big *q, __big *r)
{
    const int nb = big_bits(n);
    q->n         = (nb + 31) / 32;
    for (int i = 0; i < q->n; i++) {
        q->d[i] = 0;
    }
    r->n = 0;
    for (int i = nb - 1; i >= 0; i--) {
        big_shl(r, 1);
        if (big_bit(n, i)) {
            if (r->n == 0) {
                r->n = 1, r->d[0] = 0;
            }
            r->d[0] |= 1;
        }
        if (big_cmp(r, d) >= 0) {
            big_sub(r, d);
            q->d[i / 32] |= 1u << (i % 32);
        }
    }
    big_trim(q);
}

/* b / 10^k by repeated short division: the remainder's being zero in *exact. */
static uint32_t big_div_small(__big *b, uint32_t m)
{
    uint64_t rem = 0;
    for (int i = b->n - 1; i >= 0; i--) {
        const uint64_t cur = rem << 32 | b->d[i];
        b->d[i]            = (uint32_t)(cur / m);
        rem                = cur % m;
    }
    big_trim(b);
    return (uint32_t)rem;
}

/* (m + a little if sticky) * 2^e2, rounded to a binary float of p bits -
 * 53 a double, 24 a float - to nearest, ties to even, as its bits. */
static uint64_t round_float(__big *m, int e2, int sticky, int p, int emin, int emax, int *overflow)
{
    *overflow = 0;
    if (m->n == 0) {
        return 0;
    }
    const int L       = big_bits(m);
    const int lsb_min = emin - (p - 1);
    int       lsb     = L - 1 + e2 - (p - 1);
    if (lsb < lsb_min) {
        lsb = lsb_min;
    }
    const int drop = lsb - e2;
    uint64_t  q    = 0;
    if (drop <= 0) {
        for (int i = L - 1; i >= 0; i--) {
            q = q << 1 | (uint64_t)big_bit(m, i);
        }
        q <<= -drop;
    } else {
        for (int i = L - 1; i >= drop; i--) {
            q = q << 1 | (uint64_t)big_bit(m, i);
        }
        const int half = big_bit(m, drop - 1);
        int       rest = sticky;
        for (int i = drop - 2; i >= 0 && !rest; i--) {
            rest = big_bit(m, i);
        }
        if (half && (rest || (q & 1))) {
            q++;
        }
    }
    if (q == 0) {
        return 0;
    }
    if (q >> p) {
        q >>= 1;
        lsb++;
    }
    if (lsb == lsb_min && !(q >> (p - 1))) {
        return q; /* subnormal */
    }
    const int exp = lsb + (p - 1) + emax;
    if (exp >= 2 * emax + 1) {
        *overflow = 1;
        return (uint64_t)(2 * emax + 1) << (p - 1);
    }
    return (uint64_t)exp << (p - 1) | (q & (((uint64_t)1 << (p - 1)) - 1));
}

static __big sd_m, sd_n, sd_q, sd_r, sd_d;

/* The text of a number at s, as the bits of a float of p bits; *end after it. */
static uint64_t scan_float(const char *s, char **end, int is_float, int *ok, int *range)
{
    const int   p = is_float ? 24 : 53, emin = is_float ? -126 : -1022, emax = is_float ? 127 : 1023;
    const char *start = s;
    *ok = 0, *range = 0;
    while (isspace((unsigned char)*s)) {
        s++;
    }
    int neg = 0;
    if (*s == '+' || *s == '-') {
        neg = *s++ == '-';
    }
    const uint64_t sign = neg ? (uint64_t)1 << (is_float ? 31 : 63) : 0;
    const uint64_t inf  = (uint64_t)(2 * emax + 1) << (p - 1);
    if (strncasecmp(s, "inf", 3) == 0) {
        s += strncasecmp(s, "infinity", 8) == 0 ? 8 : 3;
        *ok = 1;
        if (end) {
            *end = (char *)s;
        }
        return sign | inf;
    }
    if (strncasecmp(s, "nan", 3) == 0) {
        s += 3;
        if (*s == '(') {
            const char *q = s + 1;
            while (isalnum((unsigned char)*q) || *q == '_') {
                q++;
            }
            if (*q == ')') {
                s = q + 1;
            }
        }
        *ok = 1;
        if (end) {
            *end = (char *)s;
        }
        return sign | inf | ((uint64_t)1 << (p - 2));
    }
    big_set(&sd_m, 0);
    uint64_t bits = 0;
    int      overflow = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X') && (isxdigit((unsigned char)s[2]) || (s[2] == '.' && isxdigit((unsigned char)s[3])))) {
        s += 2;
        int e2 = 0, any = 0, dot = 0, sticky = 0;
        for (; isxdigit((unsigned char)*s) || (*s == '.' && !dot); s++) {
            if (*s == '.') {
                dot = 1;
                continue;
            }
            any = 1;
            if (sd_m.n < __BIG_LIMBS - 2) {
                big_mul_add(&sd_m, 16, (uint32_t)digit_value((unsigned char)*s));
                e2 -= dot ? 4 : 0;
            } else {
                sticky |= *s != '0';
                e2 += dot ? 0 : 4;
            }
        }
        if (!any) {
            if (end) {
                *end = (char *)start;
            }
            return 0;
        }
        if (*s == 'p' || *s == 'P') {
            const char *q   = s + 1;
            int         en  = 0, e = 0;
            if (*q == '+' || *q == '-') {
                en = *q++ == '-';
            }
            if (isdigit((unsigned char)*q)) {
                while (isdigit((unsigned char)*q)) {
                    e = e < 100000 ? e * 10 + (*q++ - '0') : e;
                }
                e2 += en ? -e : e;
                s = q;
            }
        }
        big_trim(&sd_m);
        bits = round_float(&sd_m, e2, sticky, p, emin, emax, &overflow);
    } else {
        int e10 = 0, any = 0, dot = 0, digits = 0, sticky = 0;
        for (; isdigit((unsigned char)*s) || (*s == '.' && !dot); s++) {
            if (*s == '.') {
                dot = 1;
                continue;
            }
            any = 1;
            if (digits < 780) {
                if (digits > 0 || *s != '0') {
                    digits++;
                }
                big_mul_add(&sd_m, 10, (uint32_t)(*s - '0'));
                if (sd_m.n == 0 && *s != '0') {
                    big_set(&sd_m, (uint64_t)(*s - '0'));
                }
                e10 -= dot ? 1 : 0;
            } else {
                sticky |= *s != '0';
                e10 += dot ? 0 : 1;
            }
        }
        if (!any) {
            if (end) {
                *end = (char *)start;
            }
            return 0;
        }
        if (*s == 'e' || *s == 'E') {
            const char *q  = s + 1;
            int         en = 0, e = 0;
            if (*q == '+' || *q == '-') {
                en = *q++ == '-';
            }
            if (isdigit((unsigned char)*q)) {
                while (isdigit((unsigned char)*q)) {
                    e = e < 100000 ? e * 10 + (*q++ - '0') : e;
                }
                e10 += en ? -e : e;
                s = q;
            }
        }
        big_trim(&sd_m);
        if (sd_m.n == 0) {
            bits = 0;
        } else if (e10 > 400) {
            overflow = 1;
            bits     = inf;
        } else if (e10 < -1200) {
            bits = 0;
        } else if (e10 >= 0) {
            big_mul_pow10(&sd_m, e10);
            bits = round_float(&sd_m, 0, sticky, p, emin, emax, &overflow);
        } else {
            big_set(&sd_d, 1);
            big_mul_pow10(&sd_d, -e10);
            int sh = p + 3 + big_bits(&sd_d) - big_bits(&sd_m);
            if (sh < 0) {
                sh = 0;
            }
            sd_n = sd_m;
            big_shl(&sd_n, sh);
            big_divmod(&sd_n, &sd_d, &sd_q, &sd_r);
            bits = round_float(&sd_q, -sh, sticky || sd_r.n != 0, p, emin, emax, &overflow);
        }
    }
    *ok = 1;
    if (overflow || bits == 0) {
        *range = overflow || sd_m.n != 0;
    }
    if (end) {
        *end = (char *)s;
    }
    return sign | bits;
}

double strtod(const char *s, char **end)
{
    int            ok, range;
    const uint64_t b = scan_float(s, end, 0, &ok, &range);
    if (range) {
        errno = ERANGE;
    }
    double d;
    memcpy(&d, &b, 8);
    return d;
}

float strtof(const char *s, char **end)
{
    int            ok, range;
    const uint32_t b = (uint32_t)scan_float(s, end, 1, &ok, &range);
    if (range) {
        errno = ERANGE;
    }
    float f;
    memcpy(&f, &b, 4);
    return f;
}

long double strtold(const char *s, char **end)
{
    return strtod(s, end);
}

double atof(const char *s)
{
    return strtod(s, NULL);
}
