/* Pictures, by their first bytes. See include/kernel/image.h. */

#include <kernel/image.h>
#include <kernel/png.h>
#include <kernel/string.h>

int image_kind(const uint8_t *d, size_t n)
{
    if (n >= 8 && d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G') {
        return IMG_PNG;
    }
    if (n >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) {
        return IMG_JPEG;
    }
    if (n >= 6 && memcmp(d, "GIF8", 4) == 0) {
        return IMG_GIF;
    }
    if (n >= 16 && memcmp(d, "RIFF", 4) == 0 && memcmp(d + 8, "WEBP", 4) == 0) {
        return IMG_WEBP;
    }
    if (n >= 4 && d[0] == 0 && d[1] == 0 && d[2] == 1 && d[3] == 0) {
        return IMG_ICO;
    }
    /* SVG is text: an <svg, perhaps after an XML declaration, a doctype,
     * comments and white space. */
    for (size_t i = 0; i + 4 < n && i < 65536; i++) {
        if (d[i] == '<' && d[i + 1] == 's' && d[i + 2] == 'v' && d[i + 3] == 'g' &&
            (d[i + 4] == ' ' || d[i + 4] == '>' || d[i + 4] == '\n' || d[i + 4] == '\t' || d[i + 4] == '\r')) {
            return IMG_SVG;
        }
    }
    return IMG_UNKNOWN;
}

/* An icon file: the largest picture in it, each kept as a PNG or a BMP
 * without its file header. Only PNG ones are drawn: that is what modern
 * favicons hold. */
static surface_t *ico_decode(const uint8_t *d, size_t n, const char **why)
{
    const int count = d[4] | d[5] << 8;
    int       best  = -1, best_w = 0;
    for (int i = 0; i < count && 6 + (size_t)(i + 1) * 16 <= n; i++) {
        const uint8_t *e = d + 6 + i * 16;
        const int      w = e[0] == 0 ? 256 : e[0];
        const uint32_t off = (uint32_t)e[12] | (uint32_t)e[13] << 8 | (uint32_t)e[14] << 16 | (uint32_t)e[15] << 24;
        const uint32_t sz  = (uint32_t)e[8] | (uint32_t)e[9] << 8 | (uint32_t)e[10] << 16 | (uint32_t)e[11] << 24;
        if ((size_t)off + sz <= n && sz > 8 && d[off] == 0x89 && w > best_w) {
            best = i, best_w = w;
        }
    }
    if (best < 0) {
        *why = "an icon with no PNG in it";
        return NULL;
    }
    const uint8_t *e   = d + 6 + best * 16;
    const uint32_t off = (uint32_t)e[12] | (uint32_t)e[13] << 8 | (uint32_t)e[14] << 16 | (uint32_t)e[15] << 24;
    const uint32_t sz  = (uint32_t)e[8] | (uint32_t)e[9] << 8 | (uint32_t)e[10] << 16 | (uint32_t)e[11] << 24;
    return png_decode(d + off, sz, why);
}

surface_t *image_decode(const uint8_t *data, size_t len, int want_w, int want_h, const char **why)
{
    *why = NULL;
    switch (image_kind(data, len)) {
    case IMG_PNG: return png_decode(data, len, why);
    case IMG_JPEG: return jpeg_decode(data, len, why);
    case IMG_GIF: return gif_decode(data, len, why);
    case IMG_WEBP: return webp_decode(data, len, why);
    case IMG_ICO: return ico_decode(data, len, why);
    case IMG_SVG: {
        int w = 0, h = 0;
        svg_size((const char *)data, len, &w, &h);
        /* As asked; else its own size; else a square of what was asked or 150. */
        if (want_w > 0 && want_h > 0) {
            w = want_w, h = want_h;
        } else if (want_w > 0) {
            h = w > 0 && h > 0 ? want_w * h / w : want_w;
            w = want_w;
        } else if (want_h > 0) {
            w = w > 0 && h > 0 ? want_h * w / h : want_h;
            h = want_h;
        } else if (w <= 0 || h <= 0) {
            w = w > 0 ? w : h > 0 ? h : 150;
            h = h > 0 ? h : w;
        }
        w = w < 1 ? 1 : w > 2048 ? 2048 : w;
        h = h < 1 ? 1 : h > 2048 ? 2048 : h;
        return svg_render((const char *)data, len, w, h, why);
    }
    default: *why = "not a picture this knows"; return NULL;
    }
}
