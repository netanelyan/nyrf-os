/* PNG images, both ways. See include/kernel/png.h. */

#include <kernel/heap.h>
#include <kernel/png.h>
#include <kernel/string.h>
#include <kernel/zlib.h>

static const uint8_t signature[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

int png_info(const uint8_t *data, size_t len, int *w, int *h)
{
    if (len < 33 || memcmp(data, signature, 8) != 0 || memcmp(data + 12, "IHDR", 4) != 0) {
        return 0;
    }
    *w = (int)be32(data + 16);
    *h = (int)be32(data + 20);
    return 1;
}

/* -- decoding ---------------------------------------------------------------------------- */

typedef struct {
    uint32_t w, h;
    int      depth, type, channels, interlace;
    uint32_t palette[256]; /* premultiplied */
    int      npalette;
    int      has_key;      /* tRNS on grey or RGB: one colour is see-through */
    uint16_t key[3];
} png_t;

static uint8_t paeth(int a, int b, int c)
{
    const int p = a + b - c;
    int       pa = p - a, pb = p - b, pc = p - c;
    pa           = pa < 0 ? -pa : pa;
    pb           = pb < 0 ? -pb : pb;
    pc           = pc < 0 ? -pc : pc;
    return (uint8_t)(pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
}

/* Undoes each row's filter, in place; rows are 1 + rowbytes long. */
static int unfilter(uint8_t *data, uint32_t rows, size_t rowbytes, int bpp)
{
    uint8_t *prev = NULL;
    for (uint32_t y = 0; y < rows; y++) {
        uint8_t      *row = data + y * (rowbytes + 1);
        const uint8_t f   = row[0];
        uint8_t      *cur = row + 1;
        for (size_t i = 0; i < rowbytes; i++) {
            const int a = i >= (size_t)bpp ? cur[i - (size_t)bpp] : 0;
            const int b = prev != NULL ? prev[i] : 0;
            const int c = prev != NULL && i >= (size_t)bpp ? prev[i - (size_t)bpp] : 0;
            switch (f) {
            case 0: break;
            case 1: cur[i] = (uint8_t)(cur[i] + a); break;
            case 2: cur[i] = (uint8_t)(cur[i] + b); break;
            case 3: cur[i] = (uint8_t)(cur[i] + ((a + b) >> 1)); break;
            case 4: cur[i] = (uint8_t)(cur[i] + paeth(a, b, c)); break;
            default: return 0;
            }
        }
        prev = cur;
    }
    return 1;
}

/* Sample i of a row of n-bit samples. */
static uint32_t sample(const uint8_t *row, uint32_t i, int depth)
{
    switch (depth) {
    case 16: return row[i * 2]; /* the high byte is enough for the screen */
    case 8: return row[i];
    default: {
        const uint32_t bit = i * (uint32_t)depth;
        return (row[bit / 8] >> (8 - depth - bit % 8)) & ((1u << depth) - 1);
    }
    }
}

static uint32_t sample16(const uint8_t *row, uint32_t i, int depth)
{
    return depth == 16 ? (uint32_t)row[i * 2] << 8 | row[i * 2 + 1] : sample(row, i, depth);
}

static uint32_t scale(uint32_t v, int depth)
{
    return depth >= 8 ? v : v * 255 / ((1u << depth) - 1);
}

/* Pixel x of a row, as premultiplied ARGB. */
static uint32_t pixel(const png_t *p, const uint8_t *row, uint32_t x)
{
    const int d = p->depth;
    uint32_t  r, g, b, a = 255;
    switch (p->type) {
    case 0: /* grey */
        if (p->has_key && sample16(row, x, d) == p->key[0]) {
            return 0;
        }
        r = g = b = scale(sample(row, x, d), d);
        break;
    case 2: /* RGB */
        if (p->has_key && sample16(row, x * 3, d) == p->key[0] && sample16(row, x * 3 + 1, d) == p->key[1] &&
            sample16(row, x * 3 + 2, d) == p->key[2]) {
            return 0;
        }
        r = sample(row, x * 3, d), g = sample(row, x * 3 + 1, d), b = sample(row, x * 3 + 2, d);
        break;
    case 3: { /* palette */
        const uint32_t i = sample(row, x, d);
        return i < (uint32_t)p->npalette ? p->palette[i] : 0xFF000000u;
    }
    case 4: /* grey and alpha */
        r = g = b = sample(row, x * 2, d), a = sample(row, x * 2 + 1, d);
        break;
    default: /* RGBA */
        r = sample(row, x * 4, d), g = sample(row, x * 4 + 1, d), b = sample(row, x * 4 + 2, d);
        a = sample(row, x * 4 + 3, d);
        break;
    }
    const uint32_t rgb = r << 16 | g << 8 | b;
    return a == 255 ? 0xFF000000u | rgb : gfx_rgba(rgb, a);
}

static size_t row_bytes(const png_t *p, uint32_t w)
{
    return ((size_t)w * (size_t)p->channels * (size_t)p->depth + 7) / 8;
}

static int bpp_of(const png_t *p)
{
    const int b = p->channels * p->depth / 8;
    return b < 1 ? 1 : b;
}

surface_t *png_decode(const uint8_t *data, size_t len, const char **why)
{
    static const char *dummy;
    why = why != NULL ? why : &dummy;
    if (len < 8 || memcmp(data, signature, 8) != 0) {
        *why = "not a PNG image";
        return NULL;
    }
    png_t p;
    memset(&p, 0, sizeof(p));
    uint8_t *z = NULL;
    size_t   zlen = 0, zcap = 0;
    int      seen_header = 0, ended = 0;
    for (size_t at = 8; at + 12 <= len && !ended;) {
        const uint32_t n    = be32(data + at);
        const uint8_t *type = data + at + 4, *body = data + at + 8;
        if (n > len - at - 12) {
            *why = "the file is cut short";
            kfree(z);
            return NULL;
        }
        if (crc32_update(0, type, n + 4) != be32(body + n)) {
            *why = "a chunk is damaged (its CRC does not match)";
            kfree(z);
            return NULL;
        }
        if (memcmp(type, "IHDR", 4) == 0 && n >= 13) {
            p.w = be32(body), p.h = be32(body + 4), p.depth = body[8], p.type = body[9];
            p.interlace = body[12];
            static const int channels[7] = { 1, 0, 3, 1, 2, 0, 4 };
            p.channels = p.type <= 6 ? channels[p.type] : 0;
            const int d = p.depth;
            const int ok_depth = p.type == 0 ? (d == 1 || d == 2 || d == 4 || d == 8 || d == 16)
                               : p.type == 3 ? (d == 1 || d == 2 || d == 4 || d == 8)
                                             : (d == 8 || d == 16);
            if (p.channels == 0 || !ok_depth || body[10] != 0 || body[11] != 0 || p.interlace > 1) {
                *why = "a kind of PNG that does not exist";
                return NULL;
            }
            if (p.w == 0 || p.h == 0 || (uint64_t)p.w * p.h > PNG_MAX_PIXELS) {
                *why = "too large: more than 4096 x 4096 pixels";
                return NULL;
            }
            seen_header = 1;
        } else if (memcmp(type, "PLTE", 4) == 0) {
            p.npalette = (int)(n / 3 > 256 ? 256 : n / 3);
            for (int i = 0; i < p.npalette; i++) {
                p.palette[i] = 0xFF000000u | (uint32_t)body[i * 3] << 16 | (uint32_t)body[i * 3 + 1] << 8 | body[i * 3 + 2];
            }
        } else if (memcmp(type, "tRNS", 4) == 0) {
            if (p.type == 3) {
                for (uint32_t i = 0; i < n && i < (uint32_t)p.npalette; i++) {
                    p.palette[i] = gfx_rgba(p.palette[i] & 0xFFFFFF, body[i]);
                }
            } else if (p.type == 0 && n >= 2) {
                p.has_key = 1, p.key[0] = (uint16_t)(body[0] << 8 | body[1]);
            } else if (p.type == 2 && n >= 6) {
                p.has_key = 1;
                for (int i = 0; i < 3; i++) {
                    p.key[i] = (uint16_t)(body[i * 2] << 8 | body[i * 2 + 1]);
                }
            }
        } else if (memcmp(type, "IDAT", 4) == 0) {
            if (zlen + n > zcap) {
                size_t cap = zcap != 0 ? zcap : 65536;
                while (cap < zlen + n) {
                    cap *= 2;
                }
                uint8_t *b = kmalloc(cap);
                if (b == NULL) {
                    kfree(z);
                    *why = "not enough memory";
                    return NULL;
                }
                memcpy(b, z, zlen);
                kfree(z);
                z = b, zcap = cap;
            }
            memcpy(z + zlen, body, n);
            zlen += n;
        } else if (memcmp(type, "IEND", 4) == 0) {
            ended = 1;
        } else if (!(type[0] & 0x20)) {
            *why = "it needs a chunk this decoder does not know";
            kfree(z);
            return NULL;
        }
        at += 12 + n;
    }
    if (!seen_header || zlen == 0) {
        *why = seen_header ? "it has no image data" : "it has no header";
        kfree(z);
        return NULL;
    }

    /* Each of the 7 interlaced passes - or the one plain image. */
    static const uint8_t pass[7][4] = { { 0, 0, 8, 8 }, { 4, 0, 8, 8 }, { 0, 4, 4, 8 }, { 2, 0, 4, 4 },
                                        { 0, 2, 2, 4 }, { 1, 0, 2, 2 }, { 0, 1, 1, 2 } };
    const int passes = p.interlace ? 7 : 1;
    size_t    total  = 0;
    for (int k = 0; k < passes; k++) {
        const uint32_t x0 = p.interlace ? pass[k][0] : 0, y0 = p.interlace ? pass[k][1] : 0;
        const uint32_t dx = p.interlace ? pass[k][2] : 1, dy = p.interlace ? pass[k][3] : 1;
        const uint32_t pw = p.w > x0 ? (p.w - x0 + dx - 1) / dx : 0, ph = p.h > y0 ? (p.h - y0 + dy - 1) / dy : 0;
        if (pw != 0 && ph != 0) {
            total += ph * (row_bytes(&p, pw) + 1);
        }
    }
    uint8_t      *raw = kmalloc(total);
    const int64_t got = raw != NULL ? zlib_inflate(ZLIB_ZLIB, z, zlen, &raw, total) : -1;
    kfree(z);
    if (got != (int64_t)total) {
        kfree(raw);
        *why = got < 0 ? "its image data is damaged" : "its image data is the wrong size";
        return NULL;
    }
    surface_t *s = surface_new((int)p.w, (int)p.h);
    if (s == NULL) {
        kfree(raw);
        *why = "not enough memory";
        return NULL;
    }
    uint8_t *at = raw;
    for (int k = 0; k < passes; k++) {
        const uint32_t x0 = p.interlace ? pass[k][0] : 0, y0 = p.interlace ? pass[k][1] : 0;
        const uint32_t dx = p.interlace ? pass[k][2] : 1, dy = p.interlace ? pass[k][3] : 1;
        const uint32_t pw = p.w > x0 ? (p.w - x0 + dx - 1) / dx : 0, ph = p.h > y0 ? (p.h - y0 + dy - 1) / dy : 0;
        if (pw == 0 || ph == 0) {
            continue;
        }
        const size_t rb = row_bytes(&p, pw);
        if (!unfilter(at, ph, rb, bpp_of(&p))) {
            kfree(raw);
            surface_free(s);
            *why = "a row has a filter that does not exist";
            return NULL;
        }
        for (uint32_t y = 0; y < ph; y++) {
            const uint8_t *row = at + y * (rb + 1) + 1;
            uint32_t      *out = s->px + (size_t)(y0 + y * dy) * (size_t)s->stride;
            for (uint32_t x = 0; x < pw; x++) {
                out[x0 + x * dx] = pixel(&p, row, x);
            }
        }
        at += ph * (rb + 1);
    }
    kfree(raw);
    return s;
}

/* -- encoding ---------------------------------------------------------------------------- */

static uint8_t *chunk(uint8_t *o, const char *type, const uint8_t *body, uint32_t n)
{
    put_be32(o, n);
    memcpy(o + 4, type, 4);
    if (n != 0) {
        memcpy(o + 8, body, n);
    }
    put_be32(o + 8 + n, crc32_update(0, o + 4, n + 4));
    return o + 12 + n;
}

int64_t png_encode(const surface_t *s, uint8_t **out)
{
    int alpha = 0;
    for (int y = 0; y < s->h && !alpha; y++) {
        for (int x = 0; x < s->w; x++) {
            if ((s->px[(size_t)y * (size_t)s->stride + (size_t)x] >> 24) != 255) {
                alpha = 1;
                break;
            }
        }
    }
    const int    bpp = alpha ? 4 : 3;
    const size_t rb  = (size_t)s->w * (size_t)bpp;
    uint8_t     *raw = kmalloc((rb + 1) * (size_t)s->h);
    uint8_t     *cur = kmalloc(rb), *prev = kzalloc(rb), *best = kmalloc(rb), *tryf = kmalloc(rb);
    if (raw == NULL || cur == NULL || prev == NULL || best == NULL || tryf == NULL) {
        kfree(raw), kfree(cur), kfree(prev), kfree(best), kfree(tryf);
        return -1;
    }
    for (int y = 0; y < s->h; y++) {
        const uint32_t *row = s->px + (size_t)y * (size_t)s->stride;
        for (int x = 0; x < s->w; x++) {
            uint32_t       c = row[x];
            const uint32_t a = c >> 24;
            if (a != 0 && a != 255) { /* back from premultiplied */
                const uint32_t r = ((c >> 16) & 255) * 255 / a, g = ((c >> 8) & 255) * 255 / a, b = (c & 255) * 255 / a;
                c = a << 24 | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
            }
            uint8_t *o = cur + (size_t)x * (size_t)bpp;
            o[0] = (uint8_t)(c >> 16), o[1] = (uint8_t)(c >> 8), o[2] = (uint8_t)c;
            if (alpha) {
                o[3] = (uint8_t)a;
            }
        }
        /* The filter whose bytes, as signed numbers, add up to the least. */
        uint32_t best_sum = 0xFFFFFFFFu;
        int      best_f   = 0;
        for (int f = 0; f < 5; f++) {
            uint32_t sum = 0;
            for (size_t i = 0; i < rb; i++) {
                const int a = i >= (size_t)bpp ? cur[i - (size_t)bpp] : 0, b = prev[i];
                const int c = i >= (size_t)bpp ? prev[i - (size_t)bpp] : 0;
                const uint8_t v = (uint8_t)(f == 0 ? cur[i] : f == 1 ? cur[i] - a : f == 2 ? cur[i] - b
                                            : f == 3 ? cur[i] - ((a + b) >> 1) : cur[i] - paeth(a, b, c));
                tryf[i] = v;
                sum += v < 128 ? v : 256u - v;
            }
            if (sum < best_sum) {
                best_sum = sum, best_f = f;
                memcpy(best, tryf, rb);
            }
        }
        uint8_t *line = raw + (size_t)y * (rb + 1);
        line[0]       = (uint8_t)best_f;
        memcpy(line + 1, best, rb);
        memcpy(prev, cur, rb);
    }
    kfree(cur), kfree(prev), kfree(best), kfree(tryf);

    uint8_t      *z    = NULL;
    const int64_t zlen = zlib_deflate(raw, (rb + 1) * (size_t)s->h, &z);
    kfree(raw);
    if (zlen < 0) {
        return -1;
    }
    uint8_t *png = kmalloc(8 + 25 + 12 + (size_t)zlen + 12);
    if (png == NULL) {
        kfree(z);
        return -1;
    }
    uint8_t ihdr[13];
    put_be32(ihdr, (uint32_t)s->w);
    put_be32(ihdr + 4, (uint32_t)s->h);
    ihdr[8] = 8, ihdr[9] = alpha ? 6 : 2, ihdr[10] = 0, ihdr[11] = 0, ihdr[12] = 0;
    memcpy(png, signature, 8);
    uint8_t *o = chunk(png + 8, "IHDR", ihdr, 13);
    o          = chunk(o, "IDAT", z, (uint32_t)zlen);
    o          = chunk(o, "IEND", NULL, 0);
    kfree(z);
    *out = png;
    return o - png;
}
