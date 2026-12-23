/* JPEG: baseline and progressive, Huffman-coded (ITU T.81), into a surface.
 *
 * Every scan's coefficients go into each component's array of blocks -
 * a baseline picture's in its one scan, a progressive one's a few bits and
 * a band of frequencies at a time - and only at the end are they
 * dequantized and transformed back, each block by a separable inverse DCT
 * from a table of cosines in 1/2048ths (computed once, exactly, and kept
 * here), then the YCbCr converted to RGB, chroma repeated to the luma's
 * size. Greyscale too; CMYK and arithmetic coding are not, nor lossless.
 * Integers only. */

#include <kernel/gfx.h>
#include <kernel/heap.h>
#include <kernel/string.h>

#define JPEG_MAX_PIXELS (3200u * 3200u)

static const int16_t idct_t[8][8] = {
    { 1448, 2009, 1892, 1703, 1448, 1138, 784, 400 },      { 1448, 1703, 784, -400, -1448, -2009, -1892, -1138 },
    { 1448, 1138, -784, -2009, -1448, 400, 1892, 1703 },   { 1448, 400, -1892, -1138, 1448, 1703, -784, -2009 },
    { 1448, -400, -1892, 1138, 1448, -1703, -784, 2009 },  { 1448, -1138, -784, 2009, -1448, -400, 1892, -1703 },
    { 1448, -1703, 784, 400, -1448, 2009, -1892, 1138 },   { 1448, -2009, 1892, -1703, 1448, -1138, 784, -400 },
};

static const uint8_t zigzag[64] = { 0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
                                    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                                    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
                                    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };

typedef struct {
    int      maxcode[18], mincode[17], valptr[17];
    uint8_t  vals[256];
    int      present;
} huff_t;

typedef struct {
    int      id, h, v, tq;
    int      bw, bh;     /* blocks across and down, padded to whole MCUs */
    int16_t *coef;       /* bw * bh blocks of 64 */
    int      pred;       /* the DC predictor */
    int      td, ta;
    uint8_t *plane;      /* samples, bw * 8 by bh * 8 */
} comp_t;

typedef struct {
    const uint8_t *p, *end;
    uint32_t       buf;
    int            bits, marker;
} br_t;

typedef struct {
    uint16_t q[4][64];
    huff_t   dc[4], ac[4];
    comp_t   c[4];
    int      nc, w, h, hmax, vmax, mcux, mcuy, progressive, restart;
    br_t     b;
    int      eobrun;
} jpeg_t;

/* -- bits -------------------------------------------------------------------------------------- */

static void fill(br_t *b)
{
    while (b->bits <= 24) {
        uint32_t c = 0;
        if (!b->marker && b->p < b->end) {
            c = *b->p;
            if (c == 0xFF) {
                const uint8_t n = b->p + 1 < b->end ? b->p[1] : 0;
                if (n == 0) {
                    b->p += 2; /* a stuffed 0xFF */
                } else {
                    b->marker = n; /* the end of the scan's data: zeros from here */
                    c         = 0;
                }
            } else {
                b->p++;
            }
        }
        b->buf |= c << (24 - b->bits);
        b->bits += 8;
    }
}

static int bits(br_t *b, int n)
{
    if (n == 0) {
        return 0;
    }
    fill(b);
    const int v = (int)(b->buf >> (32 - n));
    b->buf <<= n;
    b->bits -= n;
    return v;
}

static int bit(br_t *b)
{
    return bits(b, 1);
}

static int extend(int v, int s)
{
    return s == 0 ? 0 : v < (1 << (s - 1)) ? v - (1 << s) + 1 : v;
}

static int decode(br_t *b, const huff_t *h)
{
    fill(b);
    const uint32_t peek = b->buf >> 16;
    for (int l = 1; l <= 16; l++) {
        const int code = (int)(peek >> (16 - l));
        if (code <= h->maxcode[l]) {
            b->buf <<= l;
            b->bits -= l;
            const int i = h->valptr[l] + code - h->mincode[l];
            return i >= 0 && i < 256 ? h->vals[i] : 0;
        }
    }
    b->buf <<= 16;
    b->bits -= 16;
    return 0;
}

static int build(huff_t *h, const uint8_t *counts, const uint8_t *vals, int total)
{
    int code = 0, k = 0;
    memcpy(h->vals, vals, (size_t)total);
    for (int l = 1; l <= 16; l++) {
        h->valptr[l]  = k;
        h->mincode[l] = code;
        code += counts[l - 1];
        k += counts[l - 1];
        h->maxcode[l] = counts[l - 1] ? code - 1 : -1;
        code <<= 1;
    }
    h->maxcode[17] = 0x7FFFFFFF;
    h->present     = 1;
    return 1;
}

/* -- blocks ------------------------------------------------------------------------------------------ */

static int16_t *block_at(comp_t *c, int bx, int by)
{
    return c->coef + ((size_t)by * (size_t)c->bw + (size_t)bx) * 64;
}

static void decode_block(jpeg_t *j, comp_t *c, int16_t *blk, int ss, int se, int ah, int al)
{
    br_t *b = &j->b;
    if (!j->progressive) {
        const int t = decode(b, &j->dc[c->td]);
        c->pred += extend(bits(b, t), t);
        blk[0] = (int16_t)c->pred;
        for (int k = 1; k < 64;) {
            const int rs = decode(b, &j->ac[c->ta]), r = rs >> 4, s = rs & 15;
            if (s == 0) {
                if (r != 15) {
                    break;
                }
                k += 16;
                continue;
            }
            k += r;
            if (k > 63) {
                break;
            }
            blk[zigzag[k]] = (int16_t)extend(bits(b, s), s);
            k++;
        }
        return;
    }
    if (ss == 0) { /* DC, first or a refinement bit */
        if (ah == 0) {
            const int t = decode(b, &j->dc[c->td]);
            c->pred += extend(bits(b, t), t);
            blk[0] = (int16_t)(c->pred * (1 << al));
        } else if (bit(b)) {
            blk[0] = (int16_t)(blk[0] | (1 << al));
        }
        return;
    }
    if (ah == 0) { /* AC, first */
        if (j->eobrun > 0) {
            j->eobrun--;
            return;
        }
        for (int k = ss; k <= se;) {
            const int rs = decode(b, &j->ac[c->ta]), r = rs >> 4, s = rs & 15;
            if (s == 0) {
                if (r < 15) {
                    j->eobrun = (1 << r) - 1;
                    if (r) {
                        j->eobrun += bits(b, r);
                    }
                    break;
                }
                k += 16;
                continue;
            }
            k += r;
            if (k > 63) {
                break;
            }
            blk[zigzag[k]] = (int16_t)(extend(bits(b, s), s) * (1 << al));
            k++;
        }
        return;
    }
    /* AC, a refinement: a bit for each coefficient already there, new ones placed among the zeros. */
    const int p1 = 1 << al, m1 = -1 * (1 << al);
    int       k  = ss;
    if (j->eobrun == 0) {
        for (; k <= se; k++) {
            const int rs = decode(b, &j->ac[c->ta]);
            int       r  = rs >> 4, s = rs & 15, val = 0;
            if (s != 0) {
                val = bit(b) ? p1 : m1;
            } else if (r != 15) {
                j->eobrun = 1 << r;
                if (r) {
                    j->eobrun += bits(b, r);
                }
                break;
            }
            while (k <= se) {
                int16_t *coef = &blk[zigzag[k]];
                if (*coef != 0) {
                    if (bit(b) && (*coef & p1) == 0) {
                        *coef = (int16_t)(*coef + (*coef >= 0 ? p1 : m1));
                    }
                } else {
                    if (r == 0) {
                        break;
                    }
                    r--;
                }
                k++;
            }
            if (s != 0 && k <= se) {
                blk[zigzag[k]] = (int16_t)val;
            }
        }
    }
    if (j->eobrun > 0) {
        for (; k <= se; k++) {
            int16_t *coef = &blk[zigzag[k]];
            if (*coef != 0 && bit(b) && (*coef & p1) == 0) {
                *coef = (int16_t)(*coef + (*coef >= 0 ? p1 : m1));
            }
        }
        j->eobrun--;
    }
}

static void restart(jpeg_t *j)
{
    br_t *b = &j->b;
    /* To the marker, past it. */
    while (b->p + 1 < b->end && !(b->p[0] == 0xFF && b->p[1] >= 0xD0 && b->p[1] <= 0xD7)) {
        b->p++;
    }
    if (b->p + 1 < b->end) {
        b->p += 2;
    }
    b->bits = 0, b->buf = 0, b->marker = 0;
    for (int i = 0; i < j->nc; i++) {
        j->c[i].pred = 0;
    }
    j->eobrun = 0;
}

static void scan(jpeg_t *j, comp_t **sc, int n, int ss, int se, int ah, int al)
{
    int done = 0;
    if (n == 1) {
        /* Not interleaved: the component's own blocks, only those inside the picture. */
        comp_t   *c  = sc[0];
        const int cw = (j->w * c->h + j->hmax - 1) / j->hmax, chh = (j->h * c->v + j->vmax - 1) / j->vmax;
        const int bw = (cw + 7) / 8, bh = (chh + 7) / 8;
        for (int by = 0; by < bh; by++) {
            for (int bx = 0; bx < bw; bx++) {
                if (j->restart && done > 0 && done % j->restart == 0) {
                    restart(j);
                }
                decode_block(j, c, block_at(c, bx, by), ss, se, ah, al);
                done++;
            }
        }
        return;
    }
    for (int my = 0; my < j->mcuy; my++) {
        for (int mx = 0; mx < j->mcux; mx++) {
            if (j->restart && done > 0 && done % j->restart == 0) {
                restart(j);
            }
            for (int i = 0; i < n; i++) {
                comp_t *c = sc[i];
                for (int y = 0; y < c->v; y++) {
                    for (int x = 0; x < c->h; x++) {
                        decode_block(j, c, block_at(c, mx * c->h + x, my * c->v + y), ss, se, ah, al);
                    }
                }
            }
            done++;
        }
    }
}

static void idct_block(const int16_t *in, const uint16_t *q, uint8_t *out, int stride)
{
    int32_t f[64], t[64];
    for (int i = 0; i < 64; i++) {
        f[i] = (int32_t)in[i] * q[i];
    }
    for (int y = 0; y < 8; y++) { /* rows */
        for (int x = 0; x < 8; x++) {
            int32_t s = 0;
            for (int u = 0; u < 8; u++) {
                s += f[y * 8 + u] * idct_t[x][u];
            }
            t[y * 8 + x] = s >> 8;
        }
    }
    for (int x = 0; x < 8; x++) { /* columns */
        for (int y = 0; y < 8; y++) {
            int32_t s = 0;
            for (int v = 0; v < 8; v++) {
                s += t[v * 8 + x] * idct_t[y][v];
            }
            s = ((s + (1 << 15)) >> 16) + 128;
            out[y * stride + x] = (uint8_t)(s < 0 ? 0 : s > 255 ? 255 : s);
        }
    }
}

/* -- the file ---------------------------------------------------------------------------------------------- */

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static void release(jpeg_t *j)
{
    for (int i = 0; i < 4; i++) {
        kfree(j->c[i].coef);
        kfree(j->c[i].plane);
    }
    kfree(j);
}

surface_t *jpeg_decode(const uint8_t *data, size_t len, const char **why)
{
    static const char *dummy;
    why = why != NULL ? why : &dummy;
    if (len < 4 || data[0] != 0xFF || data[1] != 0xD8) {
        *why = "not a JPEG";
        return NULL;
    }
    jpeg_t *j = kzalloc(sizeof(jpeg_t));
    if (j == NULL) {
        *why = "not enough memory";
        return NULL;
    }
    const uint8_t *p = data + 2, *e = data + len;
    int            frame = 0;
    while (p + 4 <= e) {
        if (p[0] != 0xFF) {
            p++;
            continue;
        }
        const uint8_t m = p[1];
        if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7) || m == 0xFF) {
            p += m == 0xFF ? 1 : 2;
            continue;
        }
        if (m == 0xD9) {
            break; /* the end */
        }
        const size_t seg = be16(p + 2);
        const uint8_t *s = p + 4, *se = p + 2 + seg;
        if (se > e || seg < 2) {
            break;
        }
        if (m == 0xDB) { /* quantization tables */
            while (s < se) {
                const int pq = s[0] >> 4, tq = s[0] & 3;
                s++;
                for (int i = 0; i < 64 && s < se; i++) {
                    j->q[tq][zigzag[i]] = pq ? be16(s) : s[0];
                    s += pq ? 2 : 1;
                }
            }
        } else if (m == 0xC4) { /* Huffman tables */
            while (s + 17 <= se) {
                const int tc = s[0] >> 4, th = s[0] & 3;
                int       total = 0;
                for (int i = 0; i < 16; i++) {
                    total += s[1 + i];
                }
                if (total > 256 || s + 17 + total > se) {
                    break;
                }
                build(tc ? &j->ac[th] : &j->dc[th], s + 1, s + 17, total);
                s += 17 + total;
            }
        } else if (m == 0xDD && seg >= 4) {
            j->restart = be16(s);
        } else if (m == 0xC0 || m == 0xC1 || m == 0xC2) { /* the frame */
            j->progressive = m == 0xC2;
            j->h           = be16(s + 1);
            j->w           = be16(s + 3);
            j->nc          = s[5];
            if (s[0] != 8 || j->w == 0 || j->h == 0 || (j->nc != 1 && j->nc != 3) ||
                (uint64_t)j->w * (uint64_t)j->h > JPEG_MAX_PIXELS) {
                *why = j->nc == 4 ? "a CMYK JPEG" : "a JPEG of a kind or size this does not take";
                release(j);
                return NULL;
            }
            for (int i = 0; i < j->nc; i++) {
                comp_t *c = &j->c[i];
                c->id     = s[6 + i * 3];
                c->h      = s[7 + i * 3] >> 4;
                c->v      = s[7 + i * 3] & 15;
                c->tq     = s[8 + i * 3] & 3;
                if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4) {
                    *why = "a JPEG with odd sampling";
                    release(j);
                    return NULL;
                }
                j->hmax = c->h > j->hmax ? c->h : j->hmax;
                j->vmax = c->v > j->vmax ? c->v : j->vmax;
            }
            j->mcux = (j->w + 8 * j->hmax - 1) / (8 * j->hmax);
            j->mcuy = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
            for (int i = 0; i < j->nc; i++) {
                comp_t *c = &j->c[i];
                c->bw     = j->mcux * c->h;
                c->bh     = j->mcuy * c->v;
                c->coef   = kzalloc((size_t)c->bw * (size_t)c->bh * 64 * sizeof(int16_t));
                if (c->coef == NULL) {
                    *why = "not enough memory";
                    release(j);
                    return NULL;
                }
            }
            frame = 1;
        } else if (m >= 0xC3 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            *why = "a lossless or arithmetic-coded JPEG";
            release(j);
            return NULL;
        } else if (m == 0xDA && frame) { /* a scan, and its data after it */
            const int ns = s[0];
            comp_t   *sc[4];
            int       n = 0;
            for (int i = 0; i < ns && i < 4; i++) {
                const int id = s[1 + i * 2];
                for (int k = 0; k < j->nc; k++) {
                    if (j->c[k].id == id) {
                        j->c[k].td = s[2 + i * 2] >> 4;
                        j->c[k].ta = s[2 + i * 2] & 15;
                        sc[n++]    = &j->c[k];
                    }
                }
            }
            const uint8_t *t = s + 1 + ns * 2;
            const int      ss = t[0], sse = t[1], ah = t[2] >> 4, al = t[2] & 15;
            for (int i = 0; i < j->nc; i++) {
                j->c[i].pred = 0;
            }
            j->eobrun = 0;
            j->b      = (br_t){ se, e, 0, 0, 0 };
            scan(j, sc, n, j->progressive ? ss : 0, j->progressive ? sse : 63, ah, al);
            /* Past the data, to the next marker. */
            p = j->b.p;
            while (p + 1 < e && !(p[0] == 0xFF && p[1] != 0 && !(p[1] >= 0xD0 && p[1] <= 0xD7))) {
                p++;
            }
            continue;
        }
        p = se;
    }
    if (!frame) {
        *why = "a JPEG with no picture in it";
        release(j);
        return NULL;
    }
    /* The blocks, back into samples. */
    for (int i = 0; i < j->nc; i++) {
        comp_t *c = &j->c[i];
        c->plane  = kmalloc((size_t)c->bw * 8 * (size_t)c->bh * 8);
        if (c->plane == NULL) {
            *why = "not enough memory";
            release(j);
            return NULL;
        }
        const int stride = c->bw * 8;
        for (int by = 0; by < c->bh; by++) {
            for (int bx = 0; bx < c->bw; bx++) {
                idct_block(block_at(c, bx, by), j->q[c->tq], c->plane + (size_t)by * 8 * (size_t)stride + (size_t)bx * 8, stride);
            }
        }
        kfree(c->coef);
        c->coef = NULL;
    }
    surface_t *out = surface_new(j->w, j->h);
    if (out == NULL) {
        *why = "not enough memory";
        release(j);
        return NULL;
    }
    for (int y = 0; y < j->h; y++) {
        uint32_t *o = out->px + (size_t)y * (size_t)out->stride;
        for (int x = 0; x < j->w; x++) {
            int v[3];
            for (int i = 0; i < j->nc; i++) {
                const comp_t *c  = &j->c[i];
                const int     sx = x * c->h / j->hmax, sy = y * c->v / j->vmax;
                v[i]             = c->plane[(size_t)sy * (size_t)(c->bw * 8) + (size_t)sx];
            }
            if (j->nc == 1) {
                o[x] = 0xFF000000u | (uint32_t)v[0] * 0x010101u;
                continue;
            }
            const int yy = v[0] << 16, cb = v[1] - 128, cr = v[2] - 128;
            int       r = (yy + 91881 * cr + 32768) >> 16;
            int       g = (yy - 22554 * cb - 46802 * cr + 32768) >> 16;
            int       b = (yy + 116130 * cb + 32768) >> 16;
            r = r < 0 ? 0 : r > 255 ? 255 : r;
            g = g < 0 ? 0 : g > 255 ? 255 : g;
            b = b < 0 ? 0 : b > 255 ? 255 : b;
            o[x] = 0xFF000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
        }
    }
    release(j);
    return out;
}
