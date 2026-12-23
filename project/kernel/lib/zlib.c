/* DEFLATE, both ways. See include/kernel/zlib.h.
 *
 * Inflating decodes Huffman codes through a table of the first 9 bits, which
 * settles most symbols in one look; a longer code is found by comparing the
 * next 16 bits, reversed, against the largest code of each length - the
 * canonical codes DEFLATE uses make that a short loop. */

#include <kernel/heap.h>
#include <kernel/string.h>
#include <kernel/zlib.h>

/* -- checksums --------------------------------------------------------------------------- */

uint32_t crc32_update(uint32_t crc, const void *p, size_t n)
{
    static uint32_t table[256];
    if (table[1] == 0) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) {
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }
            table[i] = c;
        }
    }
    const uint8_t *b = p;
    crc              = ~crc;
    for (size_t i = 0; i < n; i++) {
        crc = table[(crc ^ b[i]) & 0xFF] ^ (crc >> 8);
    }
    return ~crc;
}

uint32_t adler32_update(uint32_t adler, const void *p, size_t n)
{
    const uint8_t *b = p;
    uint32_t       a = adler & 0xFFFF, s = adler >> 16;
    while (n > 0) {
        const size_t k = n < 5552 ? n : 5552; /* as long as the sums cannot overflow */
        for (size_t i = 0; i < k; i++) {
            a += *b++;
            s += a;
        }
        a %= 65521;
        s %= 65521;
        n -= k;
    }
    return (s << 16) | a;
}

/* -- inflating --------------------------------------------------------------------------- */

#define FAST_BITS 9

typedef struct {
    uint16_t fast[1 << FAST_BITS]; /* (length << 9) | symbol; 0: not settled in 9 bits */
    uint16_t first_code[16];
    uint16_t first_symbol[16];
    int32_t  max_code[17];         /* past the largest code of each length, shifted to 16 bits */
    uint8_t  size[288];
    uint16_t value[288];
} huff_t;

typedef struct {
    const uint8_t *in;
    size_t         len, pos;
    uint32_t       bits;
    int            nbits;
    int            overrun; /* zero bytes made up past the end */
    uint8_t       *out;
    size_t         olen, cap, max;
    int            grow;
} inf_t;

static int reverse(int v, int n)
{
    int r = 0;
    for (int i = 0; i < n; i++) {
        r = (r << 1) | (v & 1);
        v >>= 1;
    }
    return r;
}

static int build(huff_t *h, const uint8_t *sizes, int n)
{
    int count[17] = { 0 }, next[16];
    memset(h->fast, 0, sizeof(h->fast));
    for (int i = 0; i < n; i++) {
        count[sizes[i]]++;
    }
    count[0] = 0;
    int code = 0, k = 0;
    for (int i = 1; i < 16; i++) {
        if (count[i] > (1 << i)) {
            return 0;
        }
        next[i]            = code;
        h->first_code[i]   = (uint16_t)code;
        h->first_symbol[i] = (uint16_t)k;
        code += count[i];
        if (count[i] != 0 && code - 1 >= (1 << i)) {
            return 0; /* more codes than the length holds */
        }
        h->max_code[i] = code << (16 - i);
        code <<= 1;
        k += count[i];
    }
    h->max_code[16] = 0x10000;
    for (int i = 0; i < n; i++) {
        const int s = sizes[i];
        if (s == 0) {
            continue;
        }
        const int c = next[s] - h->first_code[s] + h->first_symbol[s];
        h->size[c]  = (uint8_t)s;
        h->value[c] = (uint16_t)i;
        if (s <= FAST_BITS) {
            for (int j = reverse(next[s], s); j < (1 << FAST_BITS); j += 1 << s) {
                h->fast[j] = (uint16_t)((s << 9) | i);
            }
        }
        next[s]++;
    }
    return 1;
}

static void refill(inf_t *s)
{
    while (s->nbits <= 24) {
        uint32_t b = 0;
        if (s->pos < s->len) {
            b = s->in[s->pos++];
        } else {
            s->overrun++;
        }
        s->bits |= b << s->nbits;
        s->nbits += 8;
    }
}

static uint32_t take(inf_t *s, int n)
{
    if (s->nbits < n) {
        refill(s);
    }
    const uint32_t v = s->bits & ((1u << n) - 1);
    s->bits >>= n;
    s->nbits -= n;
    return v;
}

static int decode(inf_t *s, const huff_t *h)
{
    if (s->nbits < 16) {
        refill(s);
    }
    const uint16_t f = h->fast[s->bits & ((1 << FAST_BITS) - 1)];
    if (f != 0) {
        const int n = f >> 9;
        s->bits >>= n;
        s->nbits -= n;
        return f & 511;
    }
    const int k = reverse((int)(s->bits & 0xFFFF), 16);
    int       n = FAST_BITS + 1;
    while (n < 16 && k >= h->max_code[n]) {
        n++;
    }
    if (n >= 16) {
        return -1;
    }
    const int c = (k >> (16 - n)) - h->first_code[n] + h->first_symbol[n];
    if (c < 0 || c >= 288 || h->size[c] != n) {
        return -1;
    }
    s->bits >>= n;
    s->nbits -= n;
    return h->value[c];
}

static int room(inf_t *s, size_t n)
{
    if (s->olen + n <= s->cap) {
        return 1;
    }
    if (!s->grow || s->olen + n > s->max) {
        return 0;
    }
    size_t cap = s->cap != 0 ? s->cap : 4096;
    while (cap < s->olen + n) {
        cap *= 2;
    }
    cap          = cap < s->max ? cap : s->max;
    uint8_t *out = kmalloc(cap);
    if (out == NULL) {
        return 0;
    }
    memcpy(out, s->out, s->olen);
    kfree(s->out);
    s->out = out;
    s->cap = cap;
    return 1;
}

static const uint16_t len_base[29]  = { 3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t  len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t dist_base[30] = { 1,    2,    3,    4,    5,    7,     9,     13,    17,  25,
                                        33,   49,   65,   97,   129,  193,   257,   385,   513, 769,
                                        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t  dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                         6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static int codes(inf_t *s, const huff_t *lit, const huff_t *dist)
{
    for (;;) {
        int sym = decode(s, lit);
        if (sym < 0 || s->overrun > 4) {
            return 0;
        }
        if (sym < 256) {
            if (!room(s, 1)) {
                return 0;
            }
            s->out[s->olen++] = (uint8_t)sym;
            continue;
        }
        if (sym == 256) {
            return 1;
        }
        sym -= 257;
        if (sym >= 29) {
            return 0;
        }
        const size_t n = len_base[sym] + take(s, len_extra[sym]);
        const int    d = decode(s, dist);
        if (d < 0 || d >= 30) {
            return 0;
        }
        const size_t back = dist_base[d] + take(s, dist_extra[d]);
        if (back > s->olen || !room(s, n)) {
            return 0;
        }
        uint8_t       *o = s->out + s->olen;
        const uint8_t *f = o - back;
        for (size_t i = 0; i < n; i++) {
            o[i] = f[i]; /* byte by byte: a copy may overlap what it makes */
        }
        s->olen += n;
    }
}

static int stored(inf_t *s)
{
    take(s, s->nbits & 7); /* to a byte boundary */
    uint8_t h[4];
    for (int i = 0; i < 4; i++) {
        h[i] = (uint8_t)take(s, 8);
    }
    const uint32_t n = h[0] | (uint32_t)h[1] << 8, nn = h[2] | (uint32_t)h[3] << 8;
    if ((n ^ 0xFFFF) != nn || !room(s, n)) {
        return 0;
    }
    uint32_t i = 0;
    while (i < n && s->nbits >= 8) {
        s->out[s->olen++] = (uint8_t)take(s, 8); /* what the bit buffer already holds */
        i++;
    }
    if (n - i > s->len - s->pos) {
        return 0;
    }
    memcpy(s->out + s->olen, s->in + s->pos, n - i);
    s->olen += n - i;
    s->pos += n - i;
    return 1;
}

static int dynamic(inf_t *s, huff_t *lit, huff_t *dist)
{
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    uint8_t              sizes[286 + 30];
    uint8_t              clen[19];
    huff_t               cl;
    const int            hlit = (int)take(s, 5) + 257, hdist = (int)take(s, 5) + 1, hclen = (int)take(s, 4) + 4;
    if (hlit > 286 || hdist > 30) {
        return 0;
    }
    memset(clen, 0, sizeof(clen));
    for (int i = 0; i < hclen; i++) {
        clen[order[i]] = (uint8_t)take(s, 3);
    }
    if (!build(&cl, clen, 19)) {
        return 0;
    }
    int n = 0;
    while (n < hlit + hdist) {
        const int c = decode(s, &cl);
        int       rep = 0, val = 0;
        if (c < 0 || c > 18) {
            return 0;
        }
        if (c < 16) {
            sizes[n++] = (uint8_t)c;
            continue;
        }
        if (c == 16) {
            if (n == 0) {
                return 0;
            }
            rep = 3 + (int)take(s, 2), val = sizes[n - 1];
        } else if (c == 17) {
            rep = 3 + (int)take(s, 3);
        } else {
            rep = 11 + (int)take(s, 7);
        }
        if (n + rep > hlit + hdist) {
            return 0;
        }
        memset(sizes + n, val, (size_t)rep);
        n += rep;
    }
    if (sizes[256] == 0) {
        return 0; /* no end-of-block code */
    }
    return build(lit, sizes, hlit) && build(dist, sizes + hlit, hdist);
}

static int raw(inf_t *s)
{
    static huff_t fixed_lit, fixed_dist;
    static int    fixed_made;
    huff_t       *lit = kmalloc(sizeof(huff_t) * 2);
    if (lit == NULL) {
        return 0;
    }
    huff_t *dist = lit + 1;
    int     ok   = 1, last = 0;
    while (ok && !last) {
        last           = (int)take(s, 1);
        const int type = (int)take(s, 2);
        if (type == 0) {
            ok = stored(s);
        } else if (type == 1) {
            if (!fixed_made) {
                uint8_t sz[288];
                memset(sz, 8, 144);
                memset(sz + 144, 9, 112);
                memset(sz + 256, 7, 24);
                memset(sz + 280, 8, 8);
                build(&fixed_lit, sz, 288);
                memset(sz, 5, 30);
                build(&fixed_dist, sz, 30);
                fixed_made = 1;
            }
            ok = codes(s, &fixed_lit, &fixed_dist);
        } else if (type == 2) {
            ok = dynamic(s, lit, dist) && codes(s, lit, dist);
        } else {
            ok = 0;
        }
    }
    kfree(lit);
    return ok;
}

/* The bytes the bit buffer read ahead go back, so a trailer can be read. */
static void unread(inf_t *s)
{
    take(s, s->nbits & 7);
    while (s->nbits >= 8) {
        s->nbits -= 8;
        if (s->overrun > 0) {
            s->overrun--;
        } else {
            s->pos--;
        }
    }
    s->bits = 0;
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

int64_t zlib_inflate(int format, const uint8_t *in, size_t len, uint8_t **out, size_t cap)
{
    inf_t s;
    memset(&s, 0, sizeof(s));
    s.in   = in;
    s.len  = len;
    s.grow = *out == NULL;
    s.out  = *out;
    s.cap  = s.grow ? 0 : cap;
    s.max  = cap;
    if (format == ZLIB_ZLIB) {
        if (len < 6 || (in[0] & 0x0F) != 8 || ((in[0] << 8) | in[1]) % 31 != 0 || (in[1] & 0x20)) {
            return -1;
        }
        s.pos = 2;
    } else if (format == ZLIB_GZIP) {
        if (len < 18 || in[0] != 0x1F || in[1] != 0x8B || in[2] != 8) {
            return -1;
        }
        const uint8_t flags = in[3];
        size_t        p     = 10;
        if (flags & 4) { /* extra field */
            p += 2 + (in[p] | (size_t)in[p + 1] << 8);
        }
        for (int field = 8; field <= 16; field *= 2) { /* name, comment: 0-ended */
            if (flags & field) {
                while (p < len && in[p] != 0) {
                    p++;
                }
                p++;
            }
        }
        if (flags & 2) {
            p += 2; /* the header's own CRC */
        }
        if (p >= len) {
            return -1;
        }
        s.pos = p;
    }
    int ok = raw(&s);
    if (ok && format != ZLIB_RAW) {
        unread(&s);
        if (format == ZLIB_ZLIB) {
            ok = s.pos + 4 <= len && be32(in + s.pos) == adler32_update(1, s.out, s.olen);
        } else {
            ok = s.pos + 8 <= len && le32(in + s.pos) == crc32_update(0, s.out, s.olen) &&
                 le32(in + s.pos + 4) == (uint32_t)s.olen;
        }
    }
    if (!ok) {
        if (s.grow) {
            kfree(s.out);
        }
        return -1;
    }
    *out = s.out;
    return (int64_t)s.olen;
}

/* -- deflating --------------------------------------------------------------------------- */

#define WINDOW     32768
#define HASH_BITS  15
#define CHAIN_MAX  24
#define MATCH_MAX  258

typedef struct {
    uint8_t *out;
    size_t   len, cap;
    uint64_t bits;
    int      nbits;
} bw_t;

static void put(bw_t *w, uint32_t v, int n)
{
    w->bits |= (uint64_t)v << w->nbits;
    w->nbits += n;
    while (w->nbits >= 8) {
        if (w->len < w->cap) {
            w->out[w->len++] = (uint8_t)w->bits;
        }
        w->bits >>= 8;
        w->nbits -= 8;
    }
}

/* A fixed-table literal or length symbol, its code sent first bit first. */
static void put_sym(bw_t *w, int sym)
{
    if (sym < 144) {
        put(w, (uint32_t)reverse(0x30 + sym, 8), 8);
    } else if (sym < 256) {
        put(w, (uint32_t)reverse(0x190 + sym - 144, 9), 9);
    } else if (sym < 280) {
        put(w, (uint32_t)reverse(sym - 256, 7), 7);
    } else {
        put(w, (uint32_t)reverse(0xC0 + sym - 280, 8), 8);
    }
}

static void put_match(bw_t *w, int n, int d)
{
    int i = 28;
    while (len_base[i] > n) {
        i--;
    }
    put_sym(w, 257 + i);
    put(w, (uint32_t)(n - len_base[i]), len_extra[i]);
    int j = 29;
    while (dist_base[j] > d) {
        j--;
    }
    put(w, (uint32_t)reverse(j, 5), 5);
    put(w, (uint32_t)(d - dist_base[j]), dist_extra[j]);
}

static uint32_t hash3(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]) * 2654435761u >> (32 - HASH_BITS);
}

int64_t zlib_deflate(const uint8_t *in, size_t len, uint8_t **out)
{
    bw_t w = { 0 };
    w.cap  = len + len / 8 + 64;
    w.out  = kmalloc(w.cap);
    int32_t *head = kmalloc(sizeof(int32_t) << HASH_BITS);
    int32_t *prev = kmalloc(sizeof(int32_t) * WINDOW);
    if (w.out == NULL || head == NULL || prev == NULL) {
        kfree(w.out);
        kfree(head);
        kfree(prev);
        return -1;
    }
    memset(head, 0xFF, sizeof(int32_t) << HASH_BITS);
    w.out[w.len++] = 0x78; /* deflate, 32 KiB window */
    w.out[w.len++] = 0x01;
    put(&w, 1, 1);         /* the last block, */
    put(&w, 1, 2);         /* of the fixed codes */

    size_t i = 0;
    while (i < len) {
        int best = 0, best_d = 0;
        if (i + 3 <= len) {
            const uint32_t h     = hash3(in + i);
            int32_t        cand  = head[h];
            const size_t   limit = len - i < MATCH_MAX ? len - i : MATCH_MAX;
            for (int chain = 0; cand >= 0 && chain < CHAIN_MAX; chain++) {
                const size_t d = i - (size_t)cand;
                if (d > WINDOW - 1 || d == 0) {
                    break;
                }
                if (in[cand + best] == in[i + best]) {
                    size_t n = 0;
                    while (n < limit && in[cand + n] == in[i + n]) {
                        n++;
                    }
                    if ((int)n > best) {
                        best   = (int)n;
                        best_d = (int)d;
                        if (n == limit) {
                            break;
                        }
                    }
                }
                cand = prev[cand % WINDOW];
            }
        }
        const size_t step = best >= 3 ? (size_t)best : 1;
        if (best >= 3) {
            put_match(&w, best, best_d);
        } else {
            put_sym(&w, in[i]);
        }
        for (size_t k = 0; k < step; k++, i++) {
            if (i + 3 <= len) {
                const uint32_t h  = hash3(in + i);
                prev[i % WINDOW] = head[h];
                head[h]          = (int32_t)i;
            }
        }
        if (w.len + 16 >= w.cap) {
            break; /* cannot happen: a symbol is never longer than its bytes and a bit */
        }
    }
    put_sym(&w, 256);
    put(&w, 0, 7); /* to the byte */
    const uint32_t a = adler32_update(1, in, len);
    for (int k = 3; k >= 0; k--) {
        if (w.len < w.cap) {
            w.out[w.len++] = (uint8_t)(a >> (k * 8));
        }
    }
    kfree(head);
    kfree(prev);
    if (i < len || w.len >= w.cap) {
        kfree(w.out);
        return -1;
    }
    *out = w.out;
    return (int64_t)w.len;
}
