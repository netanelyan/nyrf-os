/* The launcher's icon, drawn by the game itself: `lastember --icon PATH`
 * writes rootfs/usr/share/icons/lastember.png's 128 pixels square.
 *
 * It is the campfire, by the game's own drawing of it (render.c), lit and
 * on a tile of night ground, made into pixel art the way the world is - a
 * hard edge and a dark outline - at 32 art pixels, then each art pixel four
 * window pixels. The PNG is written with stored (uncompressed) deflate
 * blocks: no compressor is needed for a file this small. */

#include "gfx.h"

static uint32_t crc_table[256];

static uint32_t crc32(uint32_t c, const uint8_t *b, size_t n)
{
    if (crc_table[1] == 0) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++) {
                v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            }
            crc_table[i] = v;
        }
    }
    c = ~c;
    for (size_t i = 0; i < n; i++) {
        c = crc_table[(c ^ b[i]) & 255] ^ (c >> 8);
    }
    return ~c;
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

static size_t chunk(uint8_t *out, const char *type, const uint8_t *data, size_t n)
{
    be32(out, (uint32_t)n);
    memcpy(out + 4, type, 4);
    if (n) {
        memcpy(out + 8, data, n);
    }
    be32(out + 8 + n, crc32(0, out + 4, n + 4));
    return n + 12;
}

/* An RGBA PNG of w x h straight-alpha pixels (0xAARRGGBB). */
static int png_write(const char *path, const uint32_t *px, int w, int h)
{
    const size_t raw_n = (size_t)h * (1 + (size_t)w * 4);
    uint8_t     *raw   = malloc(raw_n);
    size_t       k     = 0;
    for (int y = 0; y < h; y++) {
        raw[k++] = 0;
        for (int x = 0; x < w; x++) {
            const uint32_t p = px[y * w + x];
            raw[k++]         = (uint8_t)(p >> 16);
            raw[k++]         = (uint8_t)(p >> 8);
            raw[k++]         = (uint8_t)p;
            raw[k++]         = (uint8_t)(p >> 24);
        }
    }
    const size_t blocks = (raw_n + 65534) / 65535;
    uint8_t     *z      = malloc(raw_n + blocks * 5 + 6);
    size_t       zn     = 0;
    z[zn++]             = 0x78;
    z[zn++]             = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw_n; i++) {
        a = (a + raw[i]) % 65521;
        b = (b + a) % 65521;
    }
    for (size_t off = 0; off < raw_n; off += 65535) {
        const size_t n = raw_n - off < 65535 ? raw_n - off : 65535;
        z[zn++]        = off + n >= raw_n;
        z[zn++]        = (uint8_t)(n & 255);
        z[zn++]        = (uint8_t)(n >> 8);
        z[zn++]        = (uint8_t)(~n & 255);
        z[zn++]        = (uint8_t)((~n >> 8) & 255);
        memcpy(z + zn, raw + off, n);
        zn += n;
    }
    be32(z + zn, b << 16 | a);
    zn += 4;
    uint8_t *file = malloc(zn + 64);
    size_t   fn   = 0;
    memcpy(file, "\x89PNG\r\n\x1a\n", 8);
    fn += 8;
    uint8_t ihdr[13];
    be32(ihdr, (uint32_t)w);
    be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8, ihdr[9] = 6, ihdr[10] = 0, ihdr[11] = 0, ihdr[12] = 0;
    fn += chunk(file + fn, "IHDR", ihdr, 13);
    fn += chunk(file + fn, "IDAT", z, zn);
    fn += chunk(file + fn, "IEND", NULL, 0);
    const int ok = file_write_all(path, (const char *)file, fn);
    free(raw);
    free(z);
    free(file);
    return ok;
}

#define ART 32

int icon_write(const char *path)
{
    /* the ground: a rounded tile of grass at night, dithered towards the
     * firelight in the middle */
    static uint32_t art[ART * ART];
    const double    c = (ART - 1) / 2.0;
    for (int y = 0; y < ART; y++) {
        for (int x = 0; x < ART; x++) {
            /* the tile's rounded corners */
            const double qx = fabs(x - c) - (c - 5), qy = fabs(y - c) - (c - 5);
            const double out = sqrt(maxd(qx, 0) * maxd(qx, 0) + maxd(qy, 0) * maxd(qy, 0));
            if (out > 5.2) {
                art[y * ART + x] = 0;
                continue;
            }
            const double d    = hypotd(x - c, y - c + 2) / 16;
            const double glow = clampd(1 - d, 0, 1);
            const float  th   = bayer_at(x, y);
            uint32_t     col;
            if (glow * 1.25 > th + 0.55) {
                col = 0x6a8a3a; /* grass in the firelight */
            } else if (glow * 1.1 > th + 0.25) {
                col = 0x4a6a32;
            } else if (glow > th * 0.6) {
                col = 0x2e4a2c;
            } else {
                col = 0x1d3326; /* the ground's dark under the night */
            }
            /* the tile's own edge, a pixel of darker green */
            if (out > 4.2) {
                col = 0x101c16;
            }
            art[y * ART + x] = 0xFF000000u | col;
        }
    }
    /* the fire, drawn as the world draws it, then made into pixel art */
    surf_t fire;
    surf_init(&fire, ART, ART);
    canvas_t cv;
    cv_init(&cv, &fire);
    cv_translate(&cv, ART / 2.0, ART / 2.0 + 2.5);
    cv_scale(&cv, 0.52, 0.52);
    strct_t s;
    memset(&s, 0, sizeof(s));
    s.type   = ST_CAMPFIRE;
    s.hp     = 1;
    s.max_hp = 1;
    s.fuel   = 85;
    draw_structure(&cv, &s, 1.3, 0, 1);
    const pixelize_t o = { 0, 0, 1 };
    pixelize(&fire, &o);
    for (int i = 0; i < ART * ART; i++) {
        if (fire.px[i] >> 24) {
            art[i] = fire.px[i];
        }
    }
    /* four window pixels an art pixel */
    static uint32_t big[128 * 128];
    for (int y = 0; y < 128; y++) {
        for (int x = 0; x < 128; x++) {
            big[y * 128 + x] = art[(y / 4) * ART + x / 4];
        }
    }
    surf_free(&fire);
    const int ok = png_write(path, big, 128, 128);
    printf(ok ? "lastember: wrote %s\n" : "lastember: could not write %s\n", path);
    return ok;
}
