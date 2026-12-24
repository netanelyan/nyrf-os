/* After the scene: the lens vignette, the menu's darkening, and the picture
 * scaled into the window.
 *
 * The vignette is the original's CSS radial gradient - clear inside 40% of
 * an ellipse 78% by 68% of the frame, the condition's colour at its edge -
 * worked out once per size as a mask, and applied only outside the clear
 * part of each row.
 *
 * Scaling: by a whole number, each pixel is simply repeated, which is the
 * cheapest thing there is and stays sharp. Otherwise bilinear, in 8-bit
 * fixed point two channels at a time, the weights for each column worked out
 * once per size. */

#include "r3d.h"

static uint8_t *vmask;
static int16_t *vclear0, *vclear1; /* each row's clear span */
static int      vw, vh;

static void vignette_mask(void)
{
    free(vmask);
    free(vclear0);
    free(vclear1);
    vw      = FB.w, vh = FB.h;
    vmask   = malloc((size_t)vw * vh);
    vclear0 = malloc((size_t)vh * sizeof(int16_t));
    vclear1 = malloc((size_t)vh * sizeof(int16_t));
    if (vmask == NULL || vclear0 == NULL || vclear1 == NULL) {
        return;
    }
    const float cx = vw * 0.5f, cy = vh * 0.46f, rx = vw * 0.78f, ry = vh * 0.68f;
    for (int y = 0; y < vh; y++) {
        int first = vw, last = -1;
        for (int x = 0; x < vw; x++) {
            const float dx = (x + 0.5f - cx) / rx, dy = (y + 0.5f - cy) / ry;
            const float d  = fsqrt(dx * dx + dy * dy);
            const float t  = clampf((d - 0.40f) / 0.60f, 0, 1);
            const int   a  = (int)(t * 255 + 0.5f);
            vmask[y * vw + x] = (uint8_t)a;
            if (a == 0) {
                first = x < first ? x : first;
                last  = x;
            }
        }
        vclear0[y] = (int16_t)first;
        vclear1[y] = (int16_t)(last + 1);
    }
}

void post_vignette(uint32_t rgb, float alpha)
{
    if (vw != FB.w || vh != FB.h || vmask == NULL) {
        vignette_mask();
        if (vmask == NULL) {
            return;
        }
    }
    const int k = (int)(alpha * 256);
    for (int y = 0; y < FB.h; y++) {
        uint32_t      *p  = FB.px + (size_t)y * FB.w;
        const uint8_t *m  = vmask + (size_t)y * FB.w;
        const int      c0 = vclear0[y] < FB.w ? vclear0[y] : FB.w, c1 = vclear1[y] > c0 ? vclear1[y] : c0;
        for (int x = 0; x < c0; x++) {
            p[x] = fogmix(p[x], rgb, m[x] * k >> 8);
        }
        for (int x = c1; x < FB.w; x++) {
            p[x] = fogmix(p[x], rgb, m[x] * k >> 8);
        }
    }
}

void post_gradient(const float *alpha_by_row, uint32_t rgb)
{
    for (int y = 0; y < FB.h; y++) {
        const int a = (int)(alpha_by_row[y] * 256);
        if (a <= 0) {
            continue;
        }
        uint32_t *p = FB.px + (size_t)y * FB.w;
        for (int x = 0; x < FB.w; x++) {
            p[x] = fogmix(p[x], rgb, a);
        }
    }
}

static int32_t *colx;  /* bilinear: each output column's source column ... */
static uint8_t *colt;  /* ... and its weight */
static int      col_w, col_ow;

void post_present(gwin_t *w, int ox, int oy, int ow, int oh)
{
    if (ow <= 0 || oh <= 0) {
        return;
    }
    const int sw = FB.w, sh = FB.h;
    if (ow % sw == 0 && oh % sh == 0 && ow / sw == oh / sh) {
        const int k = ow / sw;
        for (int y = 0; y < sh; y++) {
            const uint32_t *s = FB.px + (size_t)y * sw;
            uint32_t       *d = w->px + (size_t)(oy + y * k) * w->stride + ox;
            if (k == 2) {
                for (int x = 0; x < sw; x++) {
                    d[2 * x] = d[2 * x + 1] = s[x];
                }
            } else {
                for (int x = 0; x < sw; x++) {
                    for (int i = 0; i < k; i++) {
                        d[x * k + i] = s[x];
                    }
                }
            }
            for (int r = 1; r < k; r++) {
                memcpy(d + (size_t)r * w->stride, d, (size_t)ow * 4);
            }
        }
        return;
    }
    if (col_w != sw || col_ow != ow || colx == NULL) {
        free(colx);
        free(colt);
        colx   = malloc((size_t)ow * sizeof(int32_t));
        colt   = malloc((size_t)ow);
        col_w  = sw;
        col_ow = ow;
        if (colx == NULL || colt == NULL) {
            return;
        }
        for (int x = 0; x < ow; x++) {
            float sx = ((float)x + 0.5f) * sw / ow - 0.5f;
            sx       = sx < 0 ? 0 : sx;
            int i    = (int)sx;
            if (i >= sw - 1) {
                i = sw - 2, sx = (float)(sw - 1);
            }
            colx[x] = i;
            colt[x] = (uint8_t)((sx - i) * 255);
        }
    }
    for (int y = 0; y < oh; y++) {
        float sy = ((float)y + 0.5f) * sh / oh - 0.5f;
        sy       = sy < 0 ? 0 : sy;
        int j    = (int)sy;
        if (j >= sh - 1) {
            j = sh - 2, sy = (float)(sh - 1);
        }
        const int       ty = (int)((sy - j) * 256);
        const uint32_t *s0 = FB.px + (size_t)j * sw, *s1 = s0 + sw;
        uint32_t       *d  = w->px + (size_t)(oy + y) * w->stride + ox;
        for (int x = 0; x < ow; x++) {
            const int i  = colx[x];
            const int tx = colt[x];
            d[x]         = fogmix(fogmix(s0[i], s0[i + 1], tx), fogmix(s1[i], s1[i + 1], tx), ty);
        }
    }
}
