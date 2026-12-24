/* A PNG writer, for the icon the dock shows (with an alpha channel: its
 * corners are rounded away) and for a screenshot taken from inside the game
 * (outbound --shot). Deflate's stored blocks: no compression,
 * which is what a few hundred kilobytes once in a while can afford, and so
 * the whole of it is the CRC, the Adler checksum and the chunk framing. */

#include "ob.h"

static uint32_t crc_tab[256];

static uint32_t crc(uint32_t c, const uint8_t *p, size_t n)
{
    if (crc_tab[1] == 0) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t k = i;
            for (int j = 0; j < 8; j++) {
                k = k & 1 ? 0xEDB88320u ^ (k >> 1) : k >> 1;
            }
            crc_tab[i] = k;
        }
    }
    c = ~c;
    for (size_t i = 0; i < n; i++) {
        c = crc_tab[(c ^ p[i]) & 255] ^ (c >> 8);
    }
    return ~c;
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

static int chunk(int fd, const char *type, const uint8_t *data, uint32_t n)
{
    uint8_t h[8];
    be32(h, n);
    memcpy(h + 4, type, 4);
    uint32_t c = crc(0, (const uint8_t *)type, 4);
    c          = crc(c, data, n);
    uint8_t t[4];
    be32(t, c);
    return write(fd, h, 8) == 8 && (n == 0 || write(fd, data, n) == (long)n) && write(fd, t, 4) == 4;
}

int png_write(const char *path, const uint32_t *px, int w, int h, int stride, int alpha)
{
    const int    bpp = alpha ? 4 : 3;
    const size_t row = (size_t)w * bpp + 1, raw = row * (size_t)h;
    /* stored blocks of at most 65535 bytes, five bytes of header each */
    const size_t blocks = (raw + 65534) / 65535;
    const size_t zn     = 2 + raw + blocks * 5 + 4;
    uint8_t     *img    = malloc(raw);
    uint8_t     *z      = malloc(zn);
    if (img == NULL || z == NULL) {
        free(img);
        free(z);
        return 0;
    }
    for (int y = 0; y < h; y++) {
        uint8_t *r = img + (size_t)y * row;
        r[0]       = 0;
        for (int x = 0; x < w; x++) {
            const uint32_t c = px[(size_t)y * stride + x];
            r[1 + x * bpp]   = (uint8_t)(c >> 16);
            r[2 + x * bpp]   = (uint8_t)(c >> 8);
            r[3 + x * bpp]   = (uint8_t)c;
            if (alpha) {
                r[4 + x * bpp] = (uint8_t)(c >> 24);
            }
        }
    }
    size_t o = 0;
    z[o++]   = 0x78;
    z[o++]   = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw; i++) {
        a = (a + img[i]) % 65521;
        b = (b + a) % 65521;
    }
    for (size_t at = 0; at < raw; at += 65535) {
        const size_t n = raw - at < 65535 ? raw - at : 65535;
        z[o++]         = at + n >= raw ? 1 : 0;
        z[o++]         = (uint8_t)n, z[o++] = (uint8_t)(n >> 8);
        z[o++]         = (uint8_t)~n, z[o++] = (uint8_t)(~n >> 8);
        memcpy(z + o, img + at, n);
        o += n;
    }
    be32(z + o, b << 16 | a);
    o += 4;
    const int fd = open(path, O_WRITE);
    int       ok = fd >= 0;
    if (ok) {
        static const uint8_t sig[8] = { 137, 'P', 'N', 'G', 13, 10, 26, 10 };
        uint8_t              ihdr[13];
        be32(ihdr, (uint32_t)w);
        be32(ihdr + 4, (uint32_t)h);
        ihdr[8] = 8, ihdr[9] = (uint8_t)(alpha ? 6 : 2), ihdr[10] = 0, ihdr[11] = 0, ihdr[12] = 0;
        ok      = write(fd, sig, 8) == 8 && chunk(fd, "IHDR", ihdr, 13) && chunk(fd, "IDAT", z, (uint32_t)o) &&
             chunk(fd, "IEND", NULL, 0);
        close(fd);
    }
    free(img);
    free(z);
    return ok;
}
