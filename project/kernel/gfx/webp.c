/* WebP: lossless (VP8L) and lossy (VP8) pictures, with or without alpha.
 * See include/kernel/image.h.
 *
 * Most of the pictures the web serves now are WebP - Wikimedia's
 * thumbnails are, to a browser that says it takes them - so this is the
 * whole of the still format, from the two specifications: RFC 9649 for the
 * container and lossless, RFC 6386 for the VP8 key frame lossy WebP is.
 *
 * The container is RIFF: a "VP8 " or a "VP8L" chunk, or a VP8X header
 * followed by an ALPH chunk (the alpha of a lossy picture) and the
 * picture, or an animation whose first frame is shown.
 *
 * Lossless is a stream of LSB-first bits: up to four transforms (predictor,
 * colour, subtract-green, colour-indexing), each with a little image of its
 * own, then the picture as canonical prefix codes over green-or-length,
 * red, blue, alpha and distance, with LZ77 back-references (the nearest 120
 * distances by the spec's map of neighbouring pixels) and a colour cache.
 * Codes up to eight bits long are looked up in a table at once; longer ones
 * are walked bit by bit. The transforms are then undone in reverse order.
 *
 * Lossy is a VP8 key frame: a boolean entropy decoder over the frame
 * header, every macroblock's modes (16x16 luma, ten 4x4 subblock modes,
 * chroma) and the DCT tokens in their own partitions; coefficients
 * dequantised per segment, the luma DC through the inverse WHT, the inverse
 * DCT, intra prediction, and the loop filter (normal or simple) once the
 * whole frame is built, since prediction reads the unfiltered pixels. The
 * edges follow libwebp, which matches the reference decoder bit for bit:
 * 127 above the frame, 129 to its left, and the right column's subblocks
 * predicting from the macroblock's own top-right. Chroma is upsampled with
 * the 9-3-3-1 "fancy" filter and turned into RGB with libwebp's integer
 * BT.601. The tables (probabilities, quantizers) were taken out of RFC
 * 6386 by a script, into webp_tables.h. */

#include <kernel/heap.h>
#include <kernel/image.h>
#include <kernel/string.h>

#include "webp_tables.h"

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t le24(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
}

/* ============================================================================================
 * Lossless
 * ============================================================================================ */

typedef struct {
    const uint8_t *p, *e;
    uint64_t       acc;
    int            bits;
    int            past; /* bytes asked for beyond the end: a damaged stream */
} br_t;

static void br_fill(br_t *b, int n)
{
    while (b->bits < n) {
        if (b->p < b->e) {
            b->acc |= (uint64_t)*b->p++ << b->bits;
        } else {
            b->past++;
        }
        b->bits += 8;
    }
}

static uint32_t br_read(br_t *b, int n)
{
    if (n == 0) {
        return 0;
    }
    br_fill(b, n);
    const uint32_t v = (uint32_t)(b->acc & ((1ULL << n) - 1));
    b->acc >>= n;
    b->bits -= n;
    return v;
}

#define HUFF_FAST 8

typedef struct {
    int16_t   count[16];   /* codes of each length */
    uint16_t *symbol;      /* in code order */
    int       single;      /* one symbol only: it takes no bits */
    uint16_t  single_sym;
    uint16_t  fast[1 << HUFF_FAST]; /* the next 8 bits: length << 12 | symbol, 0 if longer */
} huff_t;

static uint32_t reverse_bits(uint32_t v, int n)
{
    uint32_t r = 0;
    for (int i = 0; i < n; i++) {
        r = r << 1 | (v & 1);
        v >>= 1;
    }
    return r;
}

/* A canonical code from its lengths: 0, or -1 if they make no code. */
static int huff_build(huff_t *h, const uint8_t *len, int n)
{
    memset(h->count, 0, sizeof(h->count));
    memset(h->fast, 0, sizeof(h->fast));
    h->single = 0;
    int used  = 0, last = 0;
    for (int i = 0; i < n; i++) {
        if (len[i] > 15) {
            return -1;
        }
        if (len[i] != 0) {
            h->count[len[i]]++;
            used++;
            last = i;
        }
    }
    if (used <= 1) {
        h->single     = 1;
        h->single_sym = (uint16_t)last; /* none at all: symbol 0, as the spec has it */
        h->symbol     = NULL;
        return 0;
    }
    h->symbol = kmalloc(sizeof(uint16_t) * (size_t)used);
    if (h->symbol == NULL) {
        return -1;
    }
    int offs[16];
    offs[1] = 0;
    for (int l = 1; l < 15; l++) {
        offs[l + 1] = offs[l] + h->count[l];
    }
    for (int i = 0; i < n; i++) {
        if (len[i] != 0) {
            h->symbol[offs[len[i]]++] = (uint16_t)i;
        }
    }
    /* The fast table: each short code reversed, as the bits arrive. next[l]
     * is the canonical first code of length l. */
    int next[16];
    int code = 0;
    next[0]  = 0;
    for (int l = 1; l <= 15; l++) {
        next[l] = code;
        code    = (code + h->count[l]) << 1;
    }
    for (int i = 0; i < n; i++) {
        const int l = len[i];
        if (l == 0) {
            continue;
        }
        const uint32_t c = (uint32_t)next[l]++;
        if (l <= HUFF_FAST) {
            const uint32_t r = reverse_bits(c, l);
            for (uint32_t f = r; f < (1u << HUFF_FAST); f += 1u << l) {
                h->fast[f] = (uint16_t)(l << 12 | i);
            }
        }
    }
    return 0;
}

static void huff_free(huff_t *h)
{
    kfree(h->symbol);
    h->symbol = NULL;
}

static int huff_read(br_t *b, const huff_t *h)
{
    if (h->single) {
        return h->single_sym;
    }
    br_fill(b, HUFF_FAST);
    const uint16_t e = h->fast[b->acc & ((1u << HUFF_FAST) - 1)];
    if (e != 0) {
        b->acc >>= e >> 12;
        b->bits -= e >> 12;
        return e & 0xFFF;
    }
    /* Longer than the table: bit by bit, the canonical way. */
    int code = 0, first = 0, index = 0;
    for (int l = 1; l <= 15; l++) {
        code |= (int)br_read(b, 1);
        const int count = h->count[l];
        if (code - first < count) {
            return h->symbol[index + code - first];
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return 0;
}

static const uint8_t cl_order[19] = { 17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

#define ALPHA_MAX (256 + 24 + 2048)

static int read_code(br_t *b, int alphabet, huff_t *h)
{
    uint8_t *len = kzalloc((size_t)alphabet);
    if (len == NULL) {
        return -1;
    }
    int ok = 0;
    if (br_read(b, 1)) {
        const int n = (int)br_read(b, 1) + 1;
        const int first8 = (int)br_read(b, 1);
        const int s0     = (int)br_read(b, 1 + 7 * first8);
        if (s0 < alphabet) {
            len[s0] = 1;
        }
        if (n == 2) {
            const int s1 = (int)br_read(b, 8);
            if (s1 < alphabet) {
                len[s1] = 1;
            }
        }
    } else {
        uint8_t   cl[19] = { 0 };
        const int n      = 4 + (int)br_read(b, 4);
        for (int i = 0; i < n; i++) {
            cl[cl_order[i]] = (uint8_t)br_read(b, 3);
        }
        huff_t clh;
        if (huff_build(&clh, cl, 19) != 0) {
            kfree(len);
            return -1;
        }
        int max_symbol = alphabet;
        if (br_read(b, 1)) {
            const int nbits = 2 + 2 * (int)br_read(b, 3);
            max_symbol      = 2 + (int)br_read(b, nbits);
            if (max_symbol > alphabet) {
                ok = -1;
            }
        }
        int prev = 8;
        for (int sym = 0; sym < alphabet && ok == 0;) {
            if (max_symbol-- == 0) {
                break;
            }
            const int c = huff_read(b, &clh);
            if (c < 16) {
                len[sym++] = (uint8_t)c;
                if (c != 0) {
                    prev = c;
                }
                continue;
            }
            const int rep = c == 16 ? 3 + (int)br_read(b, 2) : c == 17 ? 3 + (int)br_read(b, 3) : 11 + (int)br_read(b, 7);
            const int val = c == 16 ? prev : 0;
            if (sym + rep > alphabet) {
                ok = -1;
                break;
            }
            for (int k = 0; k < rep; k++) {
                len[sym++] = (uint8_t)val;
            }
        }
        huff_free(&clh);
    }
    if (ok == 0) {
        ok = huff_build(h, len, alphabet);
    }
    kfree(len);
    return ok;
}

typedef struct {
    huff_t code[5]; /* green+length+cache, red, blue, alpha, distance */
} group_t;

static const int8_t dist_map[120][2] = {
    { 0, 1 }, { 1, 0 }, { 1, 1 }, { -1, 1 }, { 0, 2 }, { 2, 0 }, { 1, 2 }, { -1, 2 }, { 2, 1 }, { -2, 1 },
    { 2, 2 }, { -2, 2 }, { 0, 3 }, { 3, 0 }, { 1, 3 }, { -1, 3 }, { 3, 1 }, { -3, 1 }, { 2, 3 }, { -2, 3 },
    { 3, 2 }, { -3, 2 }, { 0, 4 }, { 4, 0 }, { 1, 4 }, { -1, 4 }, { 4, 1 }, { -4, 1 }, { 3, 3 }, { -3, 3 },
    { 2, 4 }, { -2, 4 }, { 4, 2 }, { -4, 2 }, { 0, 5 }, { 3, 4 }, { -3, 4 }, { 4, 3 }, { -4, 3 }, { 5, 0 },
    { 1, 5 }, { -1, 5 }, { 5, 1 }, { -5, 1 }, { 2, 5 }, { -2, 5 }, { 5, 2 }, { -5, 2 }, { 4, 4 }, { -4, 4 },
    { 3, 5 }, { -3, 5 }, { 5, 3 }, { -5, 3 }, { 0, 6 }, { 6, 0 }, { 1, 6 }, { -1, 6 }, { 6, 1 }, { -6, 1 },
    { 2, 6 }, { -2, 6 }, { 6, 2 }, { -6, 2 }, { 4, 5 }, { -4, 5 }, { 5, 4 }, { -5, 4 }, { 3, 6 }, { -3, 6 },
    { 6, 3 }, { -6, 3 }, { 0, 7 }, { 7, 0 }, { 1, 7 }, { -1, 7 }, { 5, 5 }, { -5, 5 }, { 7, 1 }, { -7, 1 },
    { 4, 6 }, { -4, 6 }, { 6, 4 }, { -6, 4 }, { 2, 7 }, { -2, 7 }, { 7, 2 }, { -7, 2 }, { 3, 7 }, { -3, 7 },
    { 7, 3 }, { -7, 3 }, { 5, 6 }, { -5, 6 }, { 6, 5 }, { -6, 5 }, { 8, 0 }, { 4, 7 }, { -4, 7 }, { 7, 4 },
    { -7, 4 }, { 8, 1 }, { 8, 2 }, { 6, 6 }, { -6, 6 }, { 8, 3 }, { 5, 7 }, { -5, 7 }, { 7, 5 }, { -7, 5 },
    { 8, 4 }, { 6, 7 }, { -6, 7 }, { 7, 6 }, { -7, 6 }, { 8, 5 }, { 7, 7 }, { -7, 7 }, { 8, 6 }, { 8, 7 },
};

static int prefix_value(br_t *b, int code)
{
    if (code < 4) {
        return code + 1;
    }
    const int extra  = (code - 2) >> 1;
    const int offset = (2 + (code & 1)) << extra;
    return offset + (int)br_read(b, extra) + 1;
}

#define DIV_UP(a, s) (((a) + (1 << (s)) - 1) >> (s))

/* An entropy-coded image of w x h; level0 for the ARGB picture itself,
 * which alone may have meta prefix codes. NULL if it is damaged. */
static uint32_t *decode_image(br_t *b, int w, int h, int level0, int depth)
{
    if (depth > 3 || w <= 0 || h <= 0 || (uint64_t)w * (uint64_t)h > IMAGE_MAX_PIXELS) {
        return NULL;
    }
    int cache_bits = 0;
    if (br_read(b, 1)) {
        cache_bits = (int)br_read(b, 4);
        if (cache_bits < 1 || cache_bits > 11) {
            return NULL;
        }
    }
    int       meta_bits = 0, mw = 0, groups = 1;
    uint32_t *meta      = NULL;
    if (level0 && br_read(b, 1)) {
        meta_bits = (int)br_read(b, 3) + 2;
        mw        = DIV_UP(w, meta_bits);
        const int mh = DIV_UP(h, meta_bits);
        meta         = decode_image(b, mw, mh, 0, depth + 1);
        if (meta == NULL) {
            return NULL;
        }
        for (int i = 0; i < mw * mh; i++) {
            meta[i]     = (meta[i] >> 8) & 0xFFFF;
            groups      = (int)meta[i] + 1 > groups ? (int)meta[i] + 1 : groups;
        }
        if (groups > 1024) {
            kfree(meta);
            return NULL; /* more than any sane encoder makes: refused, not allocated */
        }
    }
    group_t  *g     = kzalloc(sizeof(group_t) * (size_t)groups);
    uint32_t *px    = kmalloc(sizeof(uint32_t) * (size_t)w * (size_t)h);
    uint32_t *cache = cache_bits ? kzalloc(sizeof(uint32_t) << cache_bits) : NULL;
    int       bad   = g == NULL || px == NULL || (cache_bits && cache == NULL);
    const int cache_size = cache_bits ? 1 << cache_bits : 0;
    for (int k = 0; k < groups && !bad; k++) {
        for (int c = 0; c < 5 && !bad; c++) {
            const int alphabet = c == 0 ? 256 + 24 + cache_size : c == 4 ? 40 : 256;
            bad                = read_code(b, alphabet, &g[k].code[c]) != 0;
        }
    }
    const size_t total = (size_t)w * (size_t)h;
    size_t       i = 0, cached = 0;
    int          x = 0, y = 0;
    while (!bad && i < total) {
        const group_t *gr  = meta != NULL ? &g[meta[(y >> meta_bits) * mw + (x >> meta_bits)]] : &g[0];
        const int      sym = huff_read(b, &gr->code[0]);
        if (sym < 256) {
            const uint32_t r = (uint32_t)huff_read(b, &gr->code[1]);
            const uint32_t bl = (uint32_t)huff_read(b, &gr->code[2]);
            const uint32_t a = (uint32_t)huff_read(b, &gr->code[3]);
            px[i++]          = a << 24 | r << 16 | (uint32_t)sym << 8 | bl;
            if (++x == w) {
                x = 0, y++;
            }
        } else if (sym < 280) {
            const int len   = prefix_value(b, sym - 256);
            const int dsym  = huff_read(b, &gr->code[4]);
            const int dcode = prefix_value(b, dsym);
            int       dist;
            if (dcode > 120) {
                dist = dcode - 120;
            } else {
                dist = dist_map[dcode - 1][0] + dist_map[dcode - 1][1] * w;
                dist = dist < 1 ? 1 : dist;
            }
            if ((size_t)dist > i || i + (size_t)len > total) {
                bad = 1;
                break;
            }
            for (int k = 0; k < len; k++, i++) {
                px[i] = px[i - (size_t)dist];
            }
            x += len;
            while (x >= w) {
                x -= w, y++;
            }
        } else {
            const int idx = sym - 280;
            if (cache == NULL || idx >= cache_size) {
                bad = 1;
                break;
            }
            /* Up to date before the look-up: every pixel before this one is in. */
            while (cached < i) {
                const uint32_t c = px[cached++];
                cache[(0x1E35A7BDu * c) >> (32 - cache_bits)] = c;
            }
            px[i++] = cache[idx];
            if (++x == w) {
                x = 0, y++;
            }
        }
        if (cache != NULL) {
            while (cached < i) {
                const uint32_t c = px[cached++];
                cache[(0x1E35A7BDu * c) >> (32 - cache_bits)] = c;
            }
        }
        if (b->past > 64) {
            bad = 1;
        }
    }
    for (int k = 0; g != NULL && k < groups; k++) {
        for (int c = 0; c < 5; c++) {
            huff_free(&g[k].code[c]);
        }
    }
    kfree(g);
    kfree(cache);
    kfree(meta);
    if (bad) {
        kfree(px);
        return NULL;
    }
    return px;
}

/* -- the transforms, undone -- */

static uint32_t add_px(uint32_t a, uint32_t b)
{
    return (((a & 0xFF00FF00u) + (b & 0xFF00FF00u)) & 0xFF00FF00u) | (((a & 0x00FF00FFu) + (b & 0x00FF00FFu)) & 0x00FF00FFu);
}

static uint32_t avg2(uint32_t a, uint32_t b)
{
    return (((a ^ b) & 0xFEFEFEFEu) >> 1) + (a & b);
}

static int clamp255(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

static uint32_t select_px(uint32_t L, uint32_t T, uint32_t TL)
{
    int pl = 0, pt = 0;
    for (int s = 0; s < 32; s += 8) {
        const int l = (int)(L >> s & 255), t = (int)(T >> s & 255), tl = (int)(TL >> s & 255);
        pl += t - tl < 0 ? tl - t : t - tl; /* |estimate - L| */
        pt += l - tl < 0 ? tl - l : l - tl; /* |estimate - T| */
    }
    return pl < pt ? L : T;
}

static uint32_t clamp_full(uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) {
        r |= (uint32_t)clamp255((int)(a >> s & 255) + (int)(b >> s & 255) - (int)(c >> s & 255)) << s;
    }
    return r;
}

static uint32_t clamp_half(uint32_t a, uint32_t b)
{
    uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) {
        const int x = (int)(a >> s & 255), y = (int)(b >> s & 255);
        r |= (uint32_t)clamp255(x + (x - y) / 2) << s;
    }
    return r;
}

static void undo_predictor(uint32_t *px, int w, int h, int bits, const uint32_t *modes)
{
    const int bw = DIV_UP(w, bits);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t *p = px + (size_t)y * (size_t)w + (size_t)x;
            uint32_t  pred;
            if (y == 0) {
                pred = x == 0 ? 0xFF000000u : p[-1];
            } else if (x == 0) {
                pred = p[-w];
            } else {
                const uint32_t L = p[-1], T = p[-w], TL = p[-w - 1], TR = p[-w + 1]; /* the row's start, at its end */
                switch ((modes[(y >> bits) * bw + (x >> bits)] >> 8) & 15) {
                case 0: pred = 0xFF000000u; break;
                case 1: pred = L; break;
                case 2: pred = T; break;
                case 3: pred = TR; break;
                case 4: pred = TL; break;
                case 5: pred = avg2(avg2(L, TR), T); break;
                case 6: pred = avg2(L, TL); break;
                case 7: pred = avg2(L, T); break;
                case 8: pred = avg2(TL, T); break;
                case 9: pred = avg2(T, TR); break;
                case 10: pred = avg2(avg2(L, TL), avg2(T, TR)); break;
                case 11: pred = select_px(L, T, TL); break;
                case 12: pred = clamp_full(L, T, TL); break;
                case 13: pred = clamp_half(avg2(L, T), TL); break;
                default: pred = 0xFF000000u; break;
                }
            }
            *p = add_px(*p, pred);
        }
    }
}

static int delta(int8_t t, int8_t c)
{
    return ((int)t * (int)c) >> 5;
}

static void undo_color(uint32_t *px, int w, int h, int bits, const uint32_t *data)
{
    const int bw = DIV_UP(w, bits);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t      *p   = px + (size_t)y * (size_t)w + (size_t)x;
            const uint32_t m   = data[(y >> bits) * bw + (x >> bits)];
            const int8_t   g2r = (int8_t)(m & 255), g2b = (int8_t)(m >> 8 & 255), r2b = (int8_t)(m >> 16 & 255);
            const int8_t   g   = (int8_t)(*p >> 8 & 255);
            int            r   = (int)(*p >> 16 & 255), b = (int)(*p & 255);
            r                  = (r + delta(g2r, g)) & 255;
            b                  = (b + delta(g2b, g)) & 255;
            b                  = (b + delta(r2b, (int8_t)r)) & 255;
            *p                 = (*p & 0xFF00FF00u) | (uint32_t)r << 16 | (uint32_t)b;
        }
    }
}

typedef struct {
    int       type, bits, xsize, ncolors;
    uint32_t *data;
} xform_t;

/* A VP8L image stream: with its transforms if level0 (the picture), into
 * ARGB of w x h. */
static uint32_t *decode_stream(br_t *b, int w, int h, int with_transforms)
{
    xform_t xf[4];
    int     nxf = 0, seen = 0, xs = w;
    while (with_transforms && br_read(b, 1)) {
        const int type = (int)br_read(b, 2);
        if ((seen >> type) & 1 || nxf == 4) {
            goto fail;
        }
        seen |= 1 << type;
        xform_t *t = &xf[nxf++];
        t->type    = type;
        t->xsize   = xs;
        t->data    = NULL;
        t->bits    = 0;
        if (type == 0 || type == 1) {
            t->bits = (int)br_read(b, 3) + 2;
            t->data = decode_image(b, DIV_UP(xs, t->bits), DIV_UP(h, t->bits), 0, 1);
            if (t->data == NULL) {
                goto fail;
            }
        } else if (type == 3) {
            const int n = (int)br_read(b, 8) + 1;
            t->ncolors  = n;
            t->data     = decode_image(b, n, 1, 0, 1);
            if (t->data == NULL) {
                goto fail;
            }
            for (int i = 1; i < n; i++) {
                t->data[i] = add_px(t->data[i], t->data[i - 1]);
            }
            t->bits = n <= 2 ? 3 : n <= 4 ? 2 : n <= 16 ? 1 : 0;
            xs      = DIV_UP(xs, t->bits);
        }
    }
    uint32_t *px = decode_image(b, xs, h, 1, 0);
    if (px == NULL) {
        goto fail;
    }
    for (int k = nxf - 1; k >= 0; k--) {
        xform_t *t = &xf[k];
        switch (t->type) {
        case 0: undo_predictor(px, t->xsize, h, t->bits, t->data); break;
        case 1: undo_color(px, t->xsize, h, t->bits, t->data); break;
        case 2:
            for (size_t i = 0; i < (size_t)t->xsize * (size_t)h; i++) {
                const uint32_t g = px[i] >> 8 & 255;
                px[i] = (px[i] & 0xFF00FF00u) | ((((px[i] >> 16) + g) & 255) << 16) | ((px[i] + g) & 255);
            }
            break;
        case 3: {
            /* Indices packed several to a pixel's green, into the colours they name. */
            uint32_t *out = kmalloc(sizeof(uint32_t) * (size_t)t->xsize * (size_t)h);
            if (out == NULL) {
                kfree(px);
                goto fail;
            }
            const int pw     = DIV_UP(t->xsize, t->bits);
            const int per    = 1 << t->bits, width = 8 >> t->bits;
            const uint32_t m = (1u << width) - 1;
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < t->xsize; x++) {
                    const uint32_t packed = px[(size_t)y * (size_t)pw + (size_t)(x >> t->bits)] >> 8 & 255;
                    const uint32_t idx    = (packed >> ((x & (per - 1)) * width)) & m;
                    out[(size_t)y * (size_t)t->xsize + (size_t)x] = (int)idx < t->ncolors ? t->data[idx] : 0;
                }
            }
            kfree(px);
            px = out;
            break;
        }
        default: break;
        }
    }
    for (int k = 0; k < nxf; k++) {
        kfree(xf[k].data);
    }
    return px;
fail:
    for (int k = 0; k < nxf; k++) {
        kfree(xf[k].data);
    }
    return NULL;
}

static surface_t *argb_surface(const uint32_t *px, int w, int h)
{
    surface_t *s = surface_new(w, h);
    if (s == NULL) {
        return NULL;
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const uint32_t c = px[(size_t)y * (size_t)w + (size_t)x];
            const uint32_t a = c >> 24;
            s->px[(size_t)y * (size_t)s->stride + (size_t)x] = a == 255 ? c : gfx_mul(c | 0xFF000000u, a);
        }
    }
    return s;
}

static surface_t *vp8l_decode(const uint8_t *d, size_t n, const char **why)
{
    if (n < 5 || d[0] != 0x2F) {
        *why = "not a lossless WebP";
        return NULL;
    }
    br_t b = { d + 1, d + n, 0, 0, 0 };
    const int w = (int)br_read(&b, 14) + 1, h = (int)br_read(&b, 14) + 1;
    br_read(&b, 1); /* alpha_is_used: a hint only */
    if (br_read(&b, 3) != 0) {
        *why = "a lossless WebP of a version this does not know";
        return NULL;
    }
    if ((uint64_t)w * (uint64_t)h > IMAGE_MAX_PIXELS) {
        *why = "a WebP too large";
        return NULL;
    }
    uint32_t *px = decode_stream(&b, w, h, 1);
    if (px == NULL) {
        *why = "a damaged lossless WebP";
        return NULL;
    }
    surface_t *s = argb_surface(px, w, h);
    kfree(px);
    if (s == NULL) {
        *why = "out of memory";
    }
    return s;
}

/* ============================================================================================
 * Lossy: a VP8 key frame
 * ============================================================================================ */

typedef struct {
    const uint8_t *p, *e;
    uint32_t       value, range;
    int            bit_count;
} bd_t;

static void bd_init(bd_t *d, const uint8_t *p, size_t n)
{
    d->p         = p;
    d->e         = p + n;
    d->value     = 0;
    d->range     = 255;
    d->bit_count = 0;
    for (int i = 0; i < 2; i++) {
        d->value = d->value << 8 | (d->p < d->e ? *d->p++ : 0);
    }
}

static int bd_bool(bd_t *d, int prob)
{
    const uint32_t split = 1 + (((d->range - 1) * (uint32_t)prob) >> 8);
    const uint32_t SPLIT = split << 8;
    int            r;
    if (d->value >= SPLIT) {
        r = 1;
        d->range -= split;
        d->value -= SPLIT;
    } else {
        r        = 0;
        d->range = split;
    }
    while (d->range < 128) {
        d->value <<= 1;
        d->range <<= 1;
        if (++d->bit_count == 8) {
            d->bit_count = 0;
            d->value |= d->p < d->e ? *d->p++ : 0;
        }
    }
    return r;
}

static int bd_lit(bd_t *d, int n)
{
    int v = 0;
    while (n-- > 0) {
        v = v << 1 | bd_bool(d, 128);
    }
    return v;
}

/* A signed value: magnitude in n bits, then the sign. */
static int bd_signed(bd_t *d, int n)
{
    const int v = bd_lit(d, n);
    return bd_bool(d, 128) ? -v : v;
}

static int bd_tree(bd_t *d, const int8_t *tree, const uint8_t *probs)
{
    int i = 0;
    while ((i = tree[i + bd_bool(d, probs[i >> 1])]) > 0) {
    }
    return -i;
}

enum { DC_PRED, V_PRED, H_PRED, TM_PRED, B_PRED };
enum { B_DC, B_TM, B_VE, B_HE, B_LD, B_RD, B_VR, B_VL, B_HD, B_HU };

static const int8_t kf_ymode_tree[8]   = { -B_PRED, 2, 4, 6, -DC_PRED, -V_PRED, -H_PRED, -TM_PRED };
static const int8_t uv_mode_tree[6]    = { -DC_PRED, 2, -V_PRED, 4, -H_PRED, -TM_PRED };
static const int8_t bmode_tree[18]     = { -B_DC, 2, -B_TM, 4, -B_VE, 6, 8, 12, -B_HE, 10, -B_RD, -B_VR, -B_LD, 14, -B_VL, 16, -B_HD, -B_HU };
static const int8_t segment_tree[6]    = { 2, 4, -0, -1, -2, -3 };
static const uint8_t kf_ymode_prob[4]  = { 145, 156, 163, 128 };
static const uint8_t kf_uv_mode_prob[3] = { 142, 114, 183 };
static const uint8_t pcat3[] = { 173, 148, 140, 0 }, pcat4[] = { 176, 155, 140, 135, 0 },
                     pcat5[] = { 180, 157, 141, 134, 130, 0 };
static const uint8_t *const pcat_3456[4] = { pcat3, pcat4, pcat5, pcat6 };

typedef struct {
    uint8_t level, ilevel, hev, inner;
} mbf_t;

typedef struct {
    int      w, h, mbw, mbh;
    int      segmentation, update_map, seg_abs;
    int8_t   seg_q[4], seg_lf[4];
    uint8_t  seg_probs[3];
    int      simple, level, sharpness, use_delta;
    int8_t   ref_delta[4], mode_delta[4];
    int      nparts;
    bd_t     part[8];
    int      skip_enabled;
    uint8_t  skip_prob;
    uint8_t  probs[4][8][3][11];
    int16_t  dq[4][3][2]; /* segment, Y1 Y2 UV, DC AC */
    uint8_t *Y, *U, *V;
    int      ys, uvs;
    mbf_t   *mbf;
    uint8_t *above_nz; /* per macroblock column: 4 Y, 2 U, 2 V, 1 Y2 */
    uint8_t *above_bm; /* per column: the 4 subblock modes along the bottom */
} vp8_t;

static int clampq(int q)
{
    return q < 0 ? 0 : q > 127 ? 127 : q;
}

static int parse_header(vp8_t *v, bd_t *d)
{
    bd_bool(d, 128); /* colour space */
    bd_bool(d, 128); /* clamping type */
    v->segmentation = bd_bool(d, 128);
    if (v->segmentation) {
        v->update_map    = bd_bool(d, 128);
        const int update = bd_bool(d, 128);
        if (update) {
            v->seg_abs = bd_bool(d, 128);
            for (int i = 0; i < 4; i++) {
                v->seg_q[i] = (int8_t)(bd_bool(d, 128) ? bd_signed(d, 7) : 0);
            }
            for (int i = 0; i < 4; i++) {
                v->seg_lf[i] = (int8_t)(bd_bool(d, 128) ? bd_signed(d, 6) : 0);
            }
        }
        if (v->update_map) {
            for (int i = 0; i < 3; i++) {
                v->seg_probs[i] = (uint8_t)(bd_bool(d, 128) ? bd_lit(d, 8) : 255);
            }
        }
    }
    v->simple    = bd_bool(d, 128);
    v->level     = bd_lit(d, 6);
    v->sharpness = bd_lit(d, 3);
    v->use_delta = bd_bool(d, 128);
    if (v->use_delta && bd_bool(d, 128)) {
        for (int i = 0; i < 4; i++) {
            if (bd_bool(d, 128)) {
                v->ref_delta[i] = (int8_t)bd_signed(d, 6);
            }
        }
        for (int i = 0; i < 4; i++) {
            if (bd_bool(d, 128)) {
                v->mode_delta[i] = (int8_t)bd_signed(d, 6);
            }
        }
    }
    v->nparts = 1 << bd_lit(d, 2);
    const int q   = bd_lit(d, 7);
    const int ydc = bd_bool(d, 128) ? bd_signed(d, 4) : 0;
    const int y2dc = bd_bool(d, 128) ? bd_signed(d, 4) : 0;
    const int y2ac = bd_bool(d, 128) ? bd_signed(d, 4) : 0;
    const int uvdc = bd_bool(d, 128) ? bd_signed(d, 4) : 0;
    const int uvac = bd_bool(d, 128) ? bd_signed(d, 4) : 0;
    for (int s = 0; s < 4; s++) {
        int qs = q;
        if (v->segmentation) {
            qs = v->seg_abs ? v->seg_q[s] : q + v->seg_q[s];
        }
        v->dq[s][0][0] = dc_qlookup[clampq(qs + ydc)];
        v->dq[s][0][1] = ac_qlookup[clampq(qs)];
        v->dq[s][1][0] = (int16_t)(dc_qlookup[clampq(qs + y2dc)] * 2);
        int y2a        = ac_qlookup[clampq(qs + y2ac)] * 155 / 100;
        v->dq[s][1][1] = (int16_t)(y2a < 8 ? 8 : y2a);
        int uvd        = dc_qlookup[clampq(qs + uvdc)];
        v->dq[s][2][0] = (int16_t)(uvd > 132 ? 132 : uvd);
        v->dq[s][2][1] = ac_qlookup[clampq(qs + uvac)];
    }
    bd_bool(d, 128); /* refresh_entropy_probs: one frame, nothing to keep */
    memcpy(v->probs, default_coeff_probs, sizeof(v->probs));
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 8; j++) {
            for (int k = 0; k < 3; k++) {
                for (int t = 0; t < 11; t++) {
                    if (bd_bool(d, coeff_update_probs[i][j][k][t])) {
                        v->probs[i][j][k][t] = (uint8_t)bd_lit(d, 8);
                    }
                }
            }
        }
    }
    v->skip_enabled = bd_bool(d, 128);
    v->skip_prob    = (uint8_t)(v->skip_enabled ? bd_lit(d, 8) : 0);
    return 0;
}

/* One block's coefficients, dequantised into out (raster order): 1 if it
 * had any, as the neighbours' context counts it. */
static int read_coeffs(bd_t *d, const uint8_t (*probs)[3][11], int first, int ctx, int16_t dc, int16_t ac, int16_t *out)
{
    int            n = first;
    const uint8_t *p = probs[coeff_bands[n]][ctx];
    if (!bd_bool(d, p[0])) {
        return 0; /* end of block at once */
    }
    for (;;) {
        while (!bd_bool(d, p[1])) { /* DCT_0 */
            if (++n == 16) {
                return 1;
            }
            p = probs[coeff_bands[n]][0];
        }
        int v, next_ctx;
        if (!bd_bool(d, p[2])) {
            v = 1, next_ctx = 1;
        } else {
            if (!bd_bool(d, p[3])) {
                v = !bd_bool(d, p[4]) ? 2 : 3 + bd_bool(d, p[5]);
            } else if (!bd_bool(d, p[6])) {
                v = !bd_bool(d, p[7]) ? 5 + bd_bool(d, 159) : 7 + 2 * bd_bool(d, 165) + bd_bool(d, 145);
            } else {
                const int b1  = bd_bool(d, p[8]);
                const int b0  = bd_bool(d, p[9 + b1]);
                const int cat = 2 * b1 + b0;
                v             = 0;
                for (const uint8_t *t = pcat_3456[cat]; *t != 0; t++) {
                    v += v + bd_bool(d, *t);
                }
                v += 3 + (8 << cat);
            }
            next_ctx = 2;
        }
        if (bd_bool(d, 128)) {
            v = -v;
        }
        out[zigzag[n]] = (int16_t)(v * (n > 0 ? ac : dc));
        if (++n == 16) {
            return 1;
        }
        p = probs[coeff_bands[n]][next_ctx];
        if (!bd_bool(d, p[0])) {
            return 1;
        }
    }
}

static void iwht(const int16_t *in, int16_t *out)
{
    int tmp[16];
    for (int i = 0; i < 4; i++) {
        const int a1 = in[i] + in[12 + i], b1 = in[4 + i] + in[8 + i];
        const int c1 = in[4 + i] - in[8 + i], d1 = in[i] - in[12 + i];
        tmp[i]      = a1 + b1;
        tmp[4 + i]  = c1 + d1;
        tmp[8 + i]  = a1 - b1;
        tmp[12 + i] = d1 - c1;
    }
    for (int i = 0; i < 4; i++) {
        const int a1 = tmp[4 * i] + tmp[4 * i + 3], b1 = tmp[4 * i + 1] + tmp[4 * i + 2];
        const int c1 = tmp[4 * i + 1] - tmp[4 * i + 2], d1 = tmp[4 * i] - tmp[4 * i + 3];
        out[4 * i]     = (int16_t)((a1 + b1 + 3) >> 3);
        out[4 * i + 1] = (int16_t)((c1 + d1 + 3) >> 3);
        out[4 * i + 2] = (int16_t)((a1 - b1 + 3) >> 3);
        out[4 * i + 3] = (int16_t)((d1 - c1 + 3) >> 3);
    }
}

static uint8_t clip8(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* The inverse DCT of in, added to the 4x4 at dst. */
static void idct_add(const int16_t *in, uint8_t *dst, int stride)
{
    static const int c1k = 20091, s1k = 35468;
    int              tmp[16];
    for (int i = 0; i < 4; i++) {
        const int a1 = in[i] + in[8 + i], b1 = in[i] - in[8 + i];
        int       t1 = (in[4 + i] * s1k) >> 16, t2 = in[12 + i] + ((in[12 + i] * c1k) >> 16);
        const int c  = t1 - t2;
        t1           = in[4 + i] + ((in[4 + i] * c1k) >> 16);
        t2           = (in[12 + i] * s1k) >> 16;
        const int dd = t1 + t2;
        tmp[i]       = a1 + dd;
        tmp[12 + i]  = a1 - dd;
        tmp[4 + i]   = b1 + c;
        tmp[8 + i]   = b1 - c;
    }
    for (int i = 0; i < 4; i++) {
        const int *ip = tmp + 4 * i;
        const int  a1 = ip[0] + ip[2], b1 = ip[0] - ip[2];
        int        t1 = (ip[1] * s1k) >> 16, t2 = ip[3] + ((ip[3] * c1k) >> 16);
        const int  c  = t1 - t2;
        t1            = ip[1] + ((ip[1] * c1k) >> 16);
        t2            = (ip[3] * s1k) >> 16;
        const int dd  = t1 + t2;
        uint8_t  *o   = dst + i * stride;
        o[0]          = clip8(o[0] + ((a1 + dd + 4) >> 3));
        o[3]          = clip8(o[3] + ((a1 - dd + 4) >> 3));
        o[1]          = clip8(o[1] + ((b1 + c + 4) >> 3));
        o[2]          = clip8(o[2] + ((b1 - c + 4) >> 3));
    }
}

/* -- prediction, in a working buffer with the edges around it -- */

#define BPS 32
#define AVG3(a, b, c) ((uint8_t)(((a) + 2 * (b) + (c) + 2) >> 2))
#define AVG2(a, b)    ((uint8_t)(((a) + (b) + 1) >> 1))

static void pred_block(uint8_t *dst, int size, int mode, int has_top, int has_left)
{
    const uint8_t *top = dst - BPS;
    if (mode == DC_PRED) {
        int sum = 0, shift = size == 16 ? 3 : 2;
        if (has_top && has_left) {
            for (int i = 0; i < size; i++) {
                sum += top[i] + dst[i * BPS - 1];
            }
            sum = (sum + size) >> (shift + 2);
        } else if (has_top || has_left) {
            for (int i = 0; i < size; i++) {
                sum += has_top ? top[i] : dst[i * BPS - 1];
            }
            sum = (sum + size / 2) >> (shift + 1);
        } else {
            sum = 128;
        }
        for (int y = 0; y < size; y++) {
            memset(dst + y * BPS, sum, (size_t)size);
        }
    } else if (mode == V_PRED) {
        for (int y = 0; y < size; y++) {
            memcpy(dst + y * BPS, top, (size_t)size);
        }
    } else if (mode == H_PRED) {
        for (int y = 0; y < size; y++) {
            memset(dst + y * BPS, dst[y * BPS - 1], (size_t)size);
        }
    } else { /* TM_PRED */
        const int tl = top[-1];
        for (int y = 0; y < size; y++) {
            const int l = dst[y * BPS - 1];
            for (int x = 0; x < size; x++) {
                dst[y * BPS + x] = clip8(l + top[x] - tl);
            }
        }
    }
}

#define DST(x, y) dst[(x) + (y) * BPS]

static void pred4(uint8_t *dst, int mode)
{
    const uint8_t *t = dst - BPS;
    const int      I = dst[-1], J = dst[BPS - 1], K = dst[2 * BPS - 1], L = dst[3 * BPS - 1];
    const int      X = t[-1], A = t[0], B = t[1], C = t[2], D = t[3], E = t[4], F = t[5], G = t[6], H = t[7];
    switch (mode) {
    case B_DC: {
        const int dc = (A + B + C + D + I + J + K + L + 4) >> 3;
        for (int y = 0; y < 4; y++) {
            memset(dst + y * BPS, dc, 4);
        }
        break;
    }
    case B_TM:
        for (int y = 0; y < 4; y++) {
            const int l = dst[y * BPS - 1];
            for (int x = 0; x < 4; x++) {
                DST(x, y) = clip8(l + t[x] - X);
            }
        }
        break;
    case B_VE: {
        const uint8_t v[4] = { AVG3(X, A, B), AVG3(A, B, C), AVG3(B, C, D), AVG3(C, D, E) };
        for (int y = 0; y < 4; y++) {
            memcpy(dst + y * BPS, v, 4);
        }
        break;
    }
    case B_HE: {
        const uint8_t v[4] = { AVG3(X, I, J), AVG3(I, J, K), AVG3(J, K, L), AVG3(K, L, L) };
        for (int y = 0; y < 4; y++) {
            memset(dst + y * BPS, v[y], 4);
        }
        break;
    }
    case B_LD:
        DST(0, 0)                                     = AVG3(A, B, C);
        DST(1, 0) = DST(0, 1)                         = AVG3(B, C, D);
        DST(2, 0) = DST(1, 1) = DST(0, 2)             = AVG3(C, D, E);
        DST(3, 0) = DST(2, 1) = DST(1, 2) = DST(0, 3) = AVG3(D, E, F);
        DST(3, 1) = DST(2, 2) = DST(1, 3)             = AVG3(E, F, G);
        DST(3, 2) = DST(2, 3)                         = AVG3(F, G, H);
        DST(3, 3)                                     = AVG3(G, H, H);
        break;
    case B_RD:
        DST(0, 3)                                     = AVG3(J, K, L);
        DST(1, 3) = DST(0, 2)                         = AVG3(I, J, K);
        DST(2, 3) = DST(1, 2) = DST(0, 1)             = AVG3(X, I, J);
        DST(3, 3) = DST(2, 2) = DST(1, 1) = DST(0, 0) = AVG3(A, X, I);
        DST(3, 2) = DST(2, 1) = DST(1, 0)             = AVG3(B, A, X);
        DST(3, 1) = DST(2, 0)                         = AVG3(C, B, A);
        DST(3, 0)                                     = AVG3(D, C, B);
        break;
    case B_VR:
        DST(0, 0) = DST(1, 2) = AVG2(X, A);
        DST(1, 0) = DST(2, 2) = AVG2(A, B);
        DST(2, 0) = DST(3, 2) = AVG2(B, C);
        DST(3, 0)             = AVG2(C, D);
        DST(0, 3)             = AVG3(K, J, I);
        DST(0, 2)             = AVG3(J, I, X);
        DST(0, 1) = DST(1, 3) = AVG3(I, X, A);
        DST(1, 1) = DST(2, 3) = AVG3(X, A, B);
        DST(2, 1) = DST(3, 3) = AVG3(A, B, C);
        DST(3, 1)             = AVG3(B, C, D);
        break;
    case B_VL:
        DST(0, 0)             = AVG2(A, B);
        DST(1, 0) = DST(0, 2) = AVG2(B, C);
        DST(2, 0) = DST(1, 2) = AVG2(C, D);
        DST(3, 0) = DST(2, 2) = AVG2(D, E);
        DST(0, 1)             = AVG3(A, B, C);
        DST(1, 1) = DST(0, 3) = AVG3(B, C, D);
        DST(2, 1) = DST(1, 3) = AVG3(C, D, E);
        DST(3, 1) = DST(2, 3) = AVG3(D, E, F);
        DST(3, 2)             = AVG3(E, F, G);
        DST(3, 3)             = AVG3(F, G, H);
        break;
    case B_HD:
        DST(0, 0) = DST(2, 1) = AVG2(I, X);
        DST(0, 1) = DST(2, 2) = AVG2(J, I);
        DST(0, 2) = DST(2, 3) = AVG2(K, J);
        DST(0, 3)             = AVG2(L, K);
        DST(3, 0)             = AVG3(A, B, C);
        DST(2, 0)             = AVG3(X, A, B);
        DST(1, 0) = DST(3, 1) = AVG3(I, X, A);
        DST(1, 1) = DST(3, 2) = AVG3(J, I, X);
        DST(1, 2) = DST(3, 3) = AVG3(K, J, I);
        DST(1, 3)             = AVG3(L, K, J);
        break;
    default: /* B_HU */
        DST(0, 0)             = AVG2(I, J);
        DST(2, 0) = DST(0, 1) = AVG2(J, K);
        DST(2, 1) = DST(0, 2) = AVG2(K, L);
        DST(1, 0)             = AVG3(I, J, K);
        DST(3, 0) = DST(1, 1) = AVG3(J, K, L);
        DST(3, 1) = DST(1, 2) = AVG3(K, L, L);
        DST(3, 2) = DST(2, 2) = DST(0, 3) = DST(1, 3) = DST(2, 3) = DST(3, 3) = (uint8_t)L;
        break;
    }
}

/* The macroblock (mx, my): its modes from the first partition, its
 * coefficients from its row's, predicted and reconstructed into the planes. */
static void macroblock(vp8_t *v, bd_t *hd, int mx, int my, uint8_t *left_nz, uint8_t *left_bm, uint8_t *work)
{
    bd_t *td  = &v->part[my % v->nparts];
    int   seg = 0;
    if (v->segmentation && v->update_map) {
        seg = bd_tree(hd, segment_tree, v->seg_probs);
    }
    const int skip  = v->skip_enabled ? bd_bool(hd, v->skip_prob) : 0;
    const int ymode = bd_tree(hd, kf_ymode_tree, kf_ymode_prob);
    uint8_t   bmodes[16];
    uint8_t  *above_bm = v->above_bm + mx * 4;
    if (ymode == B_PRED) {
        for (int y = 0; y < 4; y++) {
            for (int x = 0; x < 4; x++) {
                const int A = y > 0 ? bmodes[(y - 1) * 4 + x] : above_bm[x];
                const int L = x > 0 ? bmodes[y * 4 + x - 1] : left_bm[y];
                bmodes[y * 4 + x] = (uint8_t)bd_tree(hd, bmode_tree, kf_bmode_probs[A][L]);
            }
        }
    } else {
        const int implied = ymode == V_PRED ? B_VE : ymode == H_PRED ? B_HE : ymode == TM_PRED ? B_TM : B_DC;
        memset(bmodes, implied, sizeof(bmodes));
    }
    for (int i = 0; i < 4; i++) {
        above_bm[i] = bmodes[12 + i];
        left_bm[i]  = bmodes[i * 4 + 3];
    }
    const int uvmode = bd_tree(hd, uv_mode_tree, kf_uv_mode_prob);

    /* The coefficients. */
    int16_t   coef[25][16];
    int       nz_any = 0;
    uint8_t  *above_nz = v->above_nz + mx * 9;
    memset(coef, 0, sizeof(coef));
    if (!skip) {
        const int has_y2 = ymode != B_PRED;
        if (has_y2) {
            int16_t   y2[16] = { 0 };
            const int ctx    = above_nz[8] + left_nz[8];
            const int nz     = read_coeffs(td, v->probs[1], 0, ctx, v->dq[seg][1][0], v->dq[seg][1][1], y2);
            above_nz[8] = left_nz[8] = (uint8_t)nz;
            int16_t dc[16];
            iwht(y2, dc);
            for (int i = 0; i < 16; i++) {
                coef[i][0] = dc[i];
                nz_any |= dc[i] != 0;
            }
        }
        for (int y = 0; y < 4; y++) {
            for (int x = 0; x < 4; x++) {
                const int ctx = above_nz[x] + left_nz[y];
                const int nz  = read_coeffs(td, v->probs[has_y2 ? 0 : 3], has_y2 ? 1 : 0, ctx, v->dq[seg][0][0],
                                            v->dq[seg][0][1], coef[y * 4 + x]);
                above_nz[x] = left_nz[y] = (uint8_t)nz;
                nz_any |= nz;
            }
        }
        for (int c = 0; c < 2; c++) {
            for (int y = 0; y < 2; y++) {
                for (int x = 0; x < 2; x++) {
                    const int ctx = above_nz[4 + c * 2 + x] + left_nz[4 + c * 2 + y];
                    const int nz  = read_coeffs(td, v->probs[2], 0, ctx, v->dq[seg][2][0], v->dq[seg][2][1],
                                                coef[16 + c * 4 + y * 2 + x]);
                    above_nz[4 + c * 2 + x] = left_nz[4 + c * 2 + y] = (uint8_t)nz;
                    nz_any |= nz;
                }
            }
        }
    } else {
        for (int i = 0; i < 8; i++) {
            above_nz[i] = left_nz[i] = 0;
        }
        if (ymode != B_PRED) {
            above_nz[8] = left_nz[8] = 0;
        }
    }

    /* The loop filter's say for this macroblock. */
    mbf_t *f     = &v->mbf[my * v->mbw + mx];
    int    level = v->level;
    if (v->segmentation) {
        level = v->seg_abs ? v->seg_lf[seg] : level + v->seg_lf[seg];
    }
    if (v->use_delta) {
        level += v->ref_delta[0];
        if (ymode == B_PRED) {
            level += v->mode_delta[0];
        }
    }
    level        = level < 0 ? 0 : level > 63 ? 63 : level;
    int ilevel   = level;
    if (v->sharpness > 0) {
        ilevel >>= v->sharpness > 4 ? 2 : 1;
        if (ilevel > 9 - v->sharpness) {
            ilevel = 9 - v->sharpness;
        }
    }
    f->level  = (uint8_t)level;
    f->ilevel = (uint8_t)(ilevel < 1 ? 1 : ilevel);
    f->hev    = (uint8_t)(level >= 40 ? 2 : level >= 15 ? 1 : 0);
    f->inner  = (uint8_t)(ymode == B_PRED || nz_any);

    /* Luma: the working buffer's edges from the planes, 127 above the frame, 129 left of it. */
    uint8_t  *yb  = work + BPS + 1;
    uint8_t  *Yp  = v->Y + (size_t)my * 16 * (size_t)v->ys + (size_t)mx * 16;
    const int ys  = v->ys;
    for (int y = 0; y < 16; y++) {
        yb[y * BPS - 1] = mx > 0 ? Yp[y * ys - 1] : 129;
    }
    if (my > 0) {
        memcpy(yb - BPS, Yp - ys, 16);
        yb[-BPS - 1] = mx > 0 ? Yp[-ys - 1] : 129;
        if (mx + 1 < v->mbw) {
            memcpy(yb - BPS + 16, Yp - ys + 16, 4);
        } else {
            memset(yb - BPS + 16, Yp[-ys + 15], 4);
        }
    } else {
        memset(yb - BPS - 1, 127, 21);
    }
    if (ymode == B_PRED) {
        /* The right column's subblocks see the macroblock's own top-right. */
        for (int r = 3; r < 12; r += 4) {
            memcpy(yb + r * BPS + 16, yb - BPS + 16, 4);
        }
        for (int i = 0; i < 16; i++) {
            uint8_t *dst = yb + (i >> 2) * 4 * BPS + (i & 3) * 4;
            pred4(dst, bmodes[i]);
            idct_add(coef[i], dst, BPS);
        }
    } else {
        pred_block(yb, 16, ymode, my > 0, mx > 0);
        for (int i = 0; i < 16; i++) {
            idct_add(coef[i], yb + (i >> 2) * 4 * BPS + (i & 3) * 4, BPS);
        }
    }
    for (int y = 0; y < 16; y++) {
        memcpy(Yp + y * ys, yb + y * BPS, 16);
    }

    /* Chroma, the same way, 8x8 each. */
    for (int c = 0; c < 2; c++) {
        uint8_t  *P   = (c == 0 ? v->U : v->V) + (size_t)my * 8 * (size_t)v->uvs + (size_t)mx * 8;
        const int s   = v->uvs;
        uint8_t  *cb  = work + 18 * BPS + 1 + c * 12;
        for (int y = 0; y < 8; y++) {
            cb[y * BPS - 1] = mx > 0 ? P[y * s - 1] : 129;
        }
        if (my > 0) {
            memcpy(cb - BPS, P - s, 8);
            cb[-BPS - 1] = mx > 0 ? P[-s - 1] : 129;
        } else {
            memset(cb - BPS - 1, 127, 9);
        }
        pred_block(cb, 8, uvmode, my > 0, mx > 0);
        for (int i = 0; i < 4; i++) {
            idct_add(coef[16 + c * 4 + i], cb + (i >> 1) * 4 * BPS + (i & 1) * 4, BPS);
        }
        for (int y = 0; y < 8; y++) {
            memcpy(P + y * s, cb + y * BPS, 8);
        }
    }
}

/* -- the loop filter -- */

static int s8(int v)
{
    return v < -128 ? -128 : v > 127 ? 127 : v;
}

static int u2s(uint8_t v)
{
    return (int)v - 128;
}

static uint8_t s2u(int v)
{
    return (uint8_t)(s8(v) + 128);
}

static int iabs(int v)
{
    return v < 0 ? -v : v;
}

/* p points at the first pixel after the edge (q0); step crosses the edge. */
static int common_adjust(int outer, uint8_t *p, int step)
{
    const int p1 = u2s(p[-2 * step]), p0 = u2s(p[-step]), q0 = u2s(p[0]), q1 = u2s(p[step]);
    int       a  = s8((outer ? s8(p1 - q1) : 0) + 3 * (q0 - p0));
    const int b  = s8(a + 3) >> 3;
    a            = s8(a + 4) >> 3;
    p[0]         = s2u(q0 - a);
    p[-step]     = s2u(p0 + b);
    return a;
}

static int filter_yes(int I, int E, const uint8_t *p, int step)
{
    const int p3 = p[-4 * step], p2 = p[-3 * step], p1 = p[-2 * step], p0 = p[-step];
    const int q0 = p[0], q1 = p[step], q2 = p[2 * step], q3 = p[3 * step];
    return iabs(p0 - q0) * 2 + iabs(p1 - q1) / 2 <= E && iabs(p3 - p2) <= I && iabs(p2 - p1) <= I &&
           iabs(p1 - p0) <= I && iabs(q3 - q2) <= I && iabs(q2 - q1) <= I && iabs(q1 - q0) <= I;
}

static int hev(int t, const uint8_t *p, int step)
{
    return iabs(p[-2 * step] - p[-step]) > t || iabs(p[step] - p[0]) > t;
}

static void mb_filter(uint8_t *p, int step, int I, int E, int H)
{
    if (!filter_yes(I, E, p, step)) {
        return;
    }
    if (hev(H, p, step)) {
        common_adjust(1, p, step);
        return;
    }
    const int p2 = u2s(p[-3 * step]), p1 = u2s(p[-2 * step]), p0 = u2s(p[-step]);
    const int q0 = u2s(p[0]), q1 = u2s(p[step]), q2 = u2s(p[2 * step]);
    const int w  = s8(s8(p1 - q1) + 3 * (q0 - p0));
    int       a  = s8((27 * w + 63) >> 7);
    p[0]         = s2u(q0 - a);
    p[-step]     = s2u(p0 + a);
    a            = s8((18 * w + 63) >> 7);
    p[step]      = s2u(q1 - a);
    p[-2 * step] = s2u(p1 + a);
    a            = s8((9 * w + 63) >> 7);
    p[2 * step]  = s2u(q2 - a);
    p[-3 * step] = s2u(p2 + a);
}

static void sub_filter(uint8_t *p, int step, int I, int E, int H)
{
    if (!filter_yes(I, E, p, step)) {
        return;
    }
    const int hv = hev(H, p, step);
    const int p1 = u2s(p[-2 * step]), q1 = u2s(p[step]);
    const int a  = (common_adjust(hv, p, step) + 1) >> 1;
    if (!hv) {
        p[step]      = s2u(q1 - a);
        p[-2 * step] = s2u(p1 + a);
    }
}

static void simple_filter(uint8_t *p, int step, int E)
{
    if (iabs(p[-step] - p[0]) * 2 + iabs(p[-2 * step] - p[step]) / 2 <= E) {
        common_adjust(1, p, step);
    }
}

/* An edge len pixels long: along is the step from one segment to the next. */
static void edge(uint8_t *p, int along, int across, int len, int I, int E, int H, int mb, int simple)
{
    for (int i = 0; i < len; i++, p += along) {
        if (simple) {
            simple_filter(p, across, E);
        } else if (mb) {
            mb_filter(p, across, I, E, H);
        } else {
            sub_filter(p, across, I, E, H);
        }
    }
}

static void loop_filter(vp8_t *v)
{
    for (int my = 0; my < v->mbh; my++) {
        for (int mx = 0; mx < v->mbw; mx++) {
            const mbf_t *f = &v->mbf[my * v->mbw + mx];
            if (f->level == 0) {
                continue;
            }
            const int I = f->ilevel, H = f->hev;
            const int mbE = (f->level + 2) * 2 + I, subE = f->level * 2 + I;
            uint8_t  *y   = v->Y + (size_t)my * 16 * (size_t)v->ys + (size_t)mx * 16;
            uint8_t  *u   = v->U + (size_t)my * 8 * (size_t)v->uvs + (size_t)mx * 8;
            uint8_t  *w   = v->V + (size_t)my * 8 * (size_t)v->uvs + (size_t)mx * 8;
            const int ys = v->ys, uvs = v->uvs, s = v->simple;
            if (mx > 0) {
                edge(y, ys, 1, 16, I, mbE, H, 1, s);
                if (!s) {
                    edge(u, uvs, 1, 8, I, mbE, H, 1, 0);
                    edge(w, uvs, 1, 8, I, mbE, H, 1, 0);
                }
            }
            if (f->inner) {
                for (int x = 4; x < 16; x += 4) {
                    edge(y + x, ys, 1, 16, I, subE, H, 0, s);
                }
                if (!s) {
                    edge(u + 4, uvs, 1, 8, I, subE, H, 0, 0);
                    edge(w + 4, uvs, 1, 8, I, subE, H, 0, 0);
                }
            }
            if (my > 0) {
                edge(y, 1, ys, 16, I, mbE, H, 1, s);
                if (!s) {
                    edge(u, 1, uvs, 8, I, mbE, H, 1, 0);
                    edge(w, 1, uvs, 8, I, mbE, H, 1, 0);
                }
            }
            if (f->inner) {
                for (int r = 4; r < 16; r += 4) {
                    edge(y + r * ys, 1, ys, 16, I, subE, H, 0, s);
                }
                if (!s) {
                    edge(u + 4 * uvs, 1, uvs, 8, I, subE, H, 0, 0);
                    edge(w + 4 * uvs, 1, uvs, 8, I, subE, H, 0, 0);
                }
            }
        }
    }
}

/* -- into RGB -- */

static int yuv_clip(int v)
{
    return (v & ~((256 << 6) - 1)) == 0 ? v >> 6 : v < 0 ? 0 : 255;
}

static int mult_hi(int v, int c)
{
    return (v * c) >> 8;
}

/* The chroma sample for luma (x, y): 9-3-3-1 of the four nearest. */
static int chroma_at(const uint8_t *P, int s, int cw, int ch, int x, int y)
{
    const int cx = x >> 1, cy = y >> 1;
    int       nx = (x & 1) ? cx + 1 : cx - 1, ny = (y & 1) ? cy + 1 : cy - 1;
    nx           = nx < 0 ? 0 : nx >= cw ? cw - 1 : nx;
    ny           = ny < 0 ? 0 : ny >= ch ? ch - 1 : ny;
    const int a = P[cy * s + cx], b = P[cy * s + nx], c = P[ny * s + cx], d = P[ny * s + nx];
    return (9 * a + 3 * b + 3 * c + d + 8) >> 4;
}

static surface_t *vp8_decode(const uint8_t *d, size_t n, const uint8_t *alpha, const char **why)
{
    if (n < 10) {
        *why = "a damaged WebP";
        return NULL;
    }
    const uint32_t tag   = le24(d);
    const int      key   = !(tag & 1);
    const uint32_t first = tag >> 5;
    if (!key || d[3] != 0x9D || d[4] != 0x01 || d[5] != 0x2A) {
        *why = "a WebP that is not a VP8 key frame";
        return NULL;
    }
    vp8_t *v = kzalloc(sizeof(vp8_t));
    if (v == NULL) {
        *why = "out of memory";
        return NULL;
    }
    v->w   = (d[6] | d[7] << 8) & 0x3FFF;
    v->h   = (d[8] | d[9] << 8) & 0x3FFF;
    v->mbw = (v->w + 15) / 16;
    v->mbh = (v->h + 15) / 16;
    surface_t *out = NULL;
    if (v->w == 0 || v->h == 0 || (uint64_t)v->w * (uint64_t)v->h > IMAGE_MAX_PIXELS || 10 + first > n) {
        *why = "a damaged WebP";
        goto done;
    }
    bd_t hd;
    bd_init(&hd, d + 10, first);
    parse_header(v, &hd);
    /* The token partitions: their sizes after the first, the last taking the rest. */
    {
        const uint8_t *p   = d + 10 + first;
        const uint8_t *end = d + n;
        const uint8_t *sz  = p;
        p += 3 * (size_t)(v->nparts - 1);
        if (p > end) {
            *why = "a damaged WebP";
            goto done;
        }
        for (int i = 0; i < v->nparts; i++) {
            size_t len = i + 1 < v->nparts ? le24(sz + 3 * i) : (size_t)(end - p);
            if (p + len > end) {
                len = (size_t)(end - p);
            }
            bd_init(&v->part[i], p, len);
            p += len;
        }
    }
    v->ys       = v->mbw * 16;
    v->uvs      = v->mbw * 8;
    v->Y        = kmalloc((size_t)v->ys * (size_t)v->mbh * 16);
    v->U        = kmalloc((size_t)v->uvs * (size_t)v->mbh * 8);
    v->V        = kmalloc((size_t)v->uvs * (size_t)v->mbh * 8);
    v->mbf      = kzalloc(sizeof(mbf_t) * (size_t)v->mbw * (size_t)v->mbh);
    v->above_nz = kzalloc((size_t)v->mbw * 9);
    v->above_bm = kzalloc((size_t)v->mbw * 4);
    uint8_t *work = kzalloc(BPS * 32);
    if (v->Y == NULL || v->U == NULL || v->V == NULL || v->mbf == NULL || v->above_nz == NULL || v->above_bm == NULL ||
        work == NULL) {
        *why = "out of memory";
        kfree(work);
        goto done;
    }
    for (int my = 0; my < v->mbh; my++) {
        uint8_t left_nz[9] = { 0 }, left_bm[4] = { B_DC, B_DC, B_DC, B_DC };
        for (int mx = 0; mx < v->mbw; mx++) {
            macroblock(v, &hd, mx, my, left_nz, left_bm, work);
        }
    }
    kfree(work);
    if (v->level > 0) {
        loop_filter(v);
    }
    out = surface_new(v->w, v->h);
    if (out == NULL) {
        *why = "out of memory";
        goto done;
    }
    const int cw = (v->w + 1) / 2, ch = (v->h + 1) / 2;
    for (int y = 0; y < v->h; y++) {
        uint32_t      *row = out->px + (size_t)y * (size_t)out->stride;
        const uint8_t *Yr  = v->Y + (size_t)y * (size_t)v->ys;
        for (int x = 0; x < v->w; x++) {
            const int Y = Yr[x];
            const int U = chroma_at(v->U, v->uvs, cw, ch, x, y), V = chroma_at(v->V, v->uvs, cw, ch, x, y);
            const int yy = mult_hi(Y, 19077);
            const int r  = yuv_clip(yy + mult_hi(V, 26149) - 14234);
            const int g  = yuv_clip(yy - mult_hi(U, 6419) - mult_hi(V, 13320) + 8708);
            const int b  = yuv_clip(yy + mult_hi(U, 33050) - 17685);
            const uint32_t a = alpha != NULL ? alpha[(size_t)y * (size_t)v->w + (size_t)x] : 255;
            const uint32_t c = 0xFF000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
            row[x]           = a == 255 ? c : gfx_mul(c, a);
        }
    }
done:
    kfree(v->Y);
    kfree(v->U);
    kfree(v->V);
    kfree(v->mbf);
    kfree(v->above_nz);
    kfree(v->above_bm);
    kfree(v);
    return out;
}

/* ALPH: a lossy picture's alpha, raw or as a lossless image's green, filtered. */
static uint8_t *decode_alpha(const uint8_t *d, size_t n, int w, int h)
{
    if (n < 1) {
        return NULL;
    }
    const int method = d[0] & 3, filter = (d[0] >> 2) & 3;
    uint8_t  *a      = kmalloc((size_t)w * (size_t)h);
    if (a == NULL) {
        return NULL;
    }
    if (method == 0) {
        if (n - 1 < (size_t)w * (size_t)h) {
            kfree(a);
            return NULL;
        }
        memcpy(a, d + 1, (size_t)w * (size_t)h);
    } else if (method == 1) {
        br_t      b  = { d + 1, d + n, 0, 0, 0 };
        uint32_t *px = decode_stream(&b, w, h, 1);
        if (px == NULL) {
            kfree(a);
            return NULL;
        }
        for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
            a[i] = (uint8_t)(px[i] >> 8);
        }
        kfree(px);
    } else {
        kfree(a);
        return NULL;
    }
    /* The filter undone: each value was the difference from a prediction. */
    for (int y = 0; y < h && filter != 0; y++) {
        uint8_t       *r  = a + (size_t)y * (size_t)w;
        const uint8_t *up = y > 0 ? r - w : NULL;
        for (int x = 0; x < w; x++) {
            int pred;
            if (y == 0) {
                pred = x == 0 ? 0 : r[x - 1];
            } else if (x == 0) {
                pred = up[0];
            } else if (filter == 1) {
                pred = r[x - 1];
            } else if (filter == 2) {
                pred = up[x];
            } else {
                pred = clamp255(r[x - 1] + up[x] - up[x - 1]);
            }
            r[x] = (uint8_t)(r[x] + pred);
        }
    }
    return a;
}

/* ============================================================================================
 * The container
 * ============================================================================================ */

typedef struct {
    const uint8_t *vp8, *vp8l, *alph;
    size_t         vp8_n, vp8l_n, alph_n;
} parts_t;

static void chunks(const uint8_t *p, const uint8_t *e, parts_t *out, int depth)
{
    while (p + 8 <= e) {
        const uint32_t size = le32(p + 4);
        const uint8_t *body = p + 8;
        if (size > (size_t)(e - body)) {
            return;
        }
        if (memcmp(p, "VP8 ", 4) == 0 && out->vp8 == NULL) {
            out->vp8 = body, out->vp8_n = size;
        } else if (memcmp(p, "VP8L", 4) == 0 && out->vp8l == NULL) {
            out->vp8l = body, out->vp8l_n = size;
        } else if (memcmp(p, "ALPH", 4) == 0 && out->alph == NULL) {
            out->alph = body, out->alph_n = size;
        } else if (memcmp(p, "ANMF", 4) == 0 && depth == 0 && size > 16 && out->vp8 == NULL && out->vp8l == NULL) {
            chunks(body + 16, body + size, out, 1); /* the first frame's own chunks */
        }
        p = body + size + (size & 1);
    }
}

surface_t *webp_decode(const uint8_t *data, size_t len, const char **why)
{
    *why = NULL;
    if (len < 20 || memcmp(data, "RIFF", 4) != 0 || memcmp(data + 8, "WEBP", 4) != 0) {
        *why = "not a WebP";
        return NULL;
    }
    size_t riff = le32(data + 4) + 8;
    riff        = riff < len ? riff : len;
    parts_t p   = { 0 };
    chunks(data + 12, data + riff, &p, 0);
    if (p.vp8l != NULL) {
        return vp8l_decode(p.vp8l, p.vp8l_n, why);
    }
    if (p.vp8 == NULL) {
        *why = "a WebP with no picture in it";
        return NULL;
    }
    uint8_t *alpha = NULL;
    if (p.alph != NULL && p.vp8_n >= 10) {
        const int w = (p.vp8[6] | p.vp8[7] << 8) & 0x3FFF, h = (p.vp8[8] | p.vp8[9] << 8) & 0x3FFF;
        if (w > 0 && h > 0 && (uint64_t)w * (uint64_t)h <= IMAGE_MAX_PIXELS) {
            alpha = decode_alpha(p.alph, p.alph_n, w, h);
        }
    }
    surface_t *s = vp8_decode(p.vp8, p.vp8_n, alpha, why);
    kfree(alpha);
    return s;
}
