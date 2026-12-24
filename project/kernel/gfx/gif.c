/* GIF: the first frame. See include/kernel/image.h.
 *
 * A GIF is a logical screen, a palette, and frames drawn onto the screen
 * one after another, each a rectangle of palette indices compressed with
 * variable-width LZW. Only the first frame is drawn: a still picture of an
 * animation is what most pages' small GIFs need, and it costs one decode.
 *
 * The LZW decoder is the usual one: codes start one bit wider than the
 * minimum the frame names and grow as the table fills, up to 12 bits; a
 * clear code starts the table again. Each table entry is a prefix entry and
 * one more byte, so a string is written backwards from its last byte, which
 * is why the entry's length is kept: the string goes straight to its place
 * in the row, no stack. Interlaced frames come in four passes (every
 * eighth row from 0, from 4, every fourth from 2, every second from 1). The
 * graphic control extension before the frame gives its transparent index. */

#include <kernel/heap.h>
#include <kernel/image.h>
#include <kernel/string.h>

typedef struct {
    const uint8_t *p, *e;
} rd_t;

static int u8(rd_t *r)
{
    return r->p < r->e ? *r->p++ : -1;
}

static int u16(rd_t *r)
{
    const int a = u8(r), b = u8(r);
    return a < 0 || b < 0 ? -1 : a | b << 8;
}

/* The bytes of a frame's sub-blocks, joined: their total into *n. */
static uint8_t *gather(rd_t *r, size_t *n)
{
    size_t total = 0;
    for (const uint8_t *q = r->p; q < r->e && *q != 0;) {
        total += *q;
        q += *q + 1;
    }
    uint8_t *out = kmalloc(total + 4);
    if (out == NULL) {
        return NULL;
    }
    size_t o = 0;
    for (;;) {
        const int k = u8(r);
        if (k <= 0) {
            break;
        }
        if (r->p + k > r->e) {
            break;
        }
        memcpy(out + o, r->p, (size_t)k);
        o += (size_t)k;
        r->p += k;
    }
    *n = o;
    return out;
}

static void skip_blocks(rd_t *r)
{
    for (;;) {
        const int k = u8(r);
        if (k <= 0 || r->p + k > r->e) {
            return;
        }
        r->p += k;
    }
}

surface_t *gif_decode(const uint8_t *data, size_t len, const char **why)
{
    *why = NULL;
    if (len < 13 || memcmp(data, "GIF8", 4) != 0) {
        *why = "not a GIF";
        return NULL;
    }
    rd_t r = { data + 6, data + len };
    const int sw = u16(&r), sh = u16(&r), packed = u8(&r);
    u8(&r);
    u8(&r);
    if (sw <= 0 || sh <= 0 || (uint64_t)sw * (uint64_t)sh > IMAGE_MAX_PIXELS) {
        *why = "a GIF too large";
        return NULL;
    }
    uint32_t global[256] = { 0 };
    int      nglobal     = 0;
    if (packed & 0x80) {
        nglobal = 2 << (packed & 7);
        for (int i = 0; i < nglobal; i++) {
            const int R = u8(&r), G = u8(&r), B = u8(&r);
            global[i]   = 0xFF000000u | (uint32_t)(R & 255) << 16 | (uint32_t)(G & 255) << 8 | (uint32_t)(B & 255);
        }
    }
    int transparent = -1;
    for (;;) {
        const int kind = u8(&r);
        if (kind == 0x21) {
            const int label = u8(&r);
            if (label == 0xF9) {
                const int size = u8(&r);
                if (size >= 4 && r.p + size <= r.e) {
                    transparent = (r.p[0] & 1) ? r.p[3] : -1;
                    r.p += size;
                }
            }
            skip_blocks(&r);
            continue;
        }
        if (kind != 0x2C) {
            *why = kind == 0x3B ? "a GIF with no picture" : "a damaged GIF";
            return NULL;
        }
        break;
    }

    /* The first frame. */
    const int fx = u16(&r), fy = u16(&r), fw = u16(&r), fh = u16(&r), fp = u8(&r);
    if (fw <= 0 || fh <= 0 || fp < 0) {
        *why = "a damaged GIF";
        return NULL;
    }
    uint32_t local[256];
    uint32_t *pal = global;
    int       npal = nglobal;
    if (fp & 0x80) {
        npal = 2 << (fp & 7);
        for (int i = 0; i < npal; i++) {
            const int R = u8(&r), G = u8(&r), B = u8(&r);
            local[i]    = 0xFF000000u | (uint32_t)(R & 255) << 16 | (uint32_t)(G & 255) << 8 | (uint32_t)(B & 255);
        }
        pal = local;
    }
    const int interlaced = (fp & 0x40) != 0;
    const int min_size   = u8(&r);
    if (min_size < 1 || min_size > 11) {
        *why = "a damaged GIF";
        return NULL;
    }
    size_t   n;
    uint8_t *lzw = gather(&r, &n);
    if (lzw == NULL) {
        *why = "out of memory";
        return NULL;
    }
    surface_t *s = surface_new(sw, sh);
    uint16_t  *prefix = kmalloc(sizeof(uint16_t) * 4096);
    uint8_t   *suffix = kmalloc(4096), *first = kmalloc(4096);
    uint16_t  *length = kmalloc(sizeof(uint16_t) * 4096);
    uint8_t   *pixels = kmalloc((size_t)fw * (size_t)fh);
    if (s == NULL || prefix == NULL || suffix == NULL || first == NULL || length == NULL || pixels == NULL) {
        surface_free(s);
        s    = NULL;
        *why = "out of memory";
        goto out;
    }
    memset(pixels, transparent >= 0 ? (uint8_t)transparent : 0, (size_t)fw * (size_t)fh);
    {
        const int clear = 1 << min_size, end = clear + 1;
        int       size = min_size + 1, next = clear + 2, prev = -1;
        uint32_t  acc = 0;
        int       bits = 0;
        size_t    in = 0, out_at = 0;
        const size_t total = (size_t)fw * (size_t)fh;
        for (int i = 0; i < clear; i++) {
            prefix[i] = 0xFFFF, suffix[i] = (uint8_t)i, first[i] = (uint8_t)i, length[i] = 1;
        }
        while (out_at < total) {
            while (bits < size && in < n) {
                acc |= (uint32_t)lzw[in++] << bits;
                bits += 8;
            }
            if (bits < size) {
                break;
            }
            const int code = (int)(acc & ((1u << size) - 1));
            acc >>= size;
            bits -= size;
            if (code == clear) {
                size = min_size + 1, next = clear + 2, prev = -1;
                continue;
            }
            if (code == end) {
                break;
            }
            int emit = code;
            if (code >= next || code == end) {
                if (prev < 0 || code > next) {
                    break; /* a code that cannot be: the rest is damaged */
                }
                emit = -1; /* the KwKwK case: prev's string and its own first byte */
            }
            if (prev >= 0 && next < 4096) {
                prefix[next] = (uint16_t)prev;
                suffix[next] = emit >= 0 ? first[emit] : first[prev];
                first[next]  = first[prev];
                length[next] = (uint16_t)(length[prev] + 1);
                next++;
                if (next == (1 << size) && size < 12) {
                    size++;
                }
            }
            const int c = emit >= 0 ? emit : next - 1;
            if (c < 0 || c >= next) {
                break;
            }
            /* The string, backwards into its place. */
            size_t l = length[c];
            if (out_at + l > total) {
                l = total - out_at;
            }
            int k = c;
            for (size_t j = length[c]; j > 0 && k != 0xFFFF; j--) {
                if (j <= l) {
                    pixels[out_at + j - 1] = suffix[k];
                }
                k = prefix[k];
            }
            out_at += l;
            prev = code;
        }
    }
    /* Onto the screen, rows in their order. */
    for (int row = 0; row < fh; row++) {
        int y = row;
        if (interlaced) {
            const int p1 = (fh + 7) / 8, p2 = (fh + 3) / 8, p3 = (fh + 1) / 4;
            y = row < p1 ? row * 8 : row < p1 + p2 ? (row - p1) * 8 + 4 : row < p1 + p2 + p3 ? (row - p1 - p2) * 4 + 2
                                                                         : (row - p1 - p2 - p3) * 2 + 1;
        }
        const int dy = fy + y;
        if (dy < 0 || dy >= sh) {
            continue;
        }
        const uint8_t *src = pixels + (size_t)row * (size_t)fw;
        uint32_t      *dst = s->px + (size_t)dy * (size_t)s->stride;
        for (int x = 0; x < fw; x++) {
            const int dx = fx + x;
            if (dx < 0 || dx >= sw || src[x] == transparent || src[x] >= npal) {
                continue;
            }
            dst[dx] = pal[src[x]];
        }
    }
out:
    kfree(lzw);
    kfree(prefix);
    kfree(suffix);
    kfree(first);
    kfree(length);
    kfree(pixels);
    return s;
}
