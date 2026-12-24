/* The original's noise, hashes and colour conversions.
 *
 * hash2 is the shader-style fract(sin(...) * 43758.5453) the original used
 * everywhere it wanted a number that depends on a place: which lanes a block
 * of road has, which field a piece of ground belongs to, whether a hedge
 * takes a gap. Those calls are few and their arguments are arbitrary, so they
 * keep the sine.
 *
 * Value noise is another matter. Building one chunk asks for the height of
 * the ground tens of thousands of times, each four octaves of four lattice
 * corners, and a sine of a large argument per corner is the single most
 * expensive thing in the world builder. The lattice corners are integers, so
 * they get an integer hash instead: a different set of hills from the
 * browser's, but the same kind of hills, and deterministic, which is the
 * property the original actually depends on - the same arc length always
 * makes the same road, the same hills and the same village.
 *
 * Colours: three.js takes hex and HSL as sRGB and holds them linear, and so
 * does everything here, so that the lighting in weather.c works on the same
 * numbers the browser's shaders did. */

#include "ob.h"

double hash2(double x, double z)
{
    return fract(sin(x * 127.1 + z * 311.7) * 43758.5453);
}

static inline double lattice(long long x, long long z)
{
    uint32_t h = (uint32_t)x * 0x8da6b343u ^ (uint32_t)z * 0xd8163841u ^ 0x9e3779b9u;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return (double)h * (1.0 / 4294967296.0);
}

double vnoise(double x, double z)
{
    const double fx0 = ffloor(x), fz0 = ffloor(z);
    const long long ix = (long long)fx0, iz = (long long)fz0;
    const double fx = x - fx0, fz = z - fz0;
    const double a = lattice(ix, iz), b = lattice(ix + 1, iz), c = lattice(ix, iz + 1), d = lattice(ix + 1, iz + 1);
    const double ux = fx * fx * (3 - 2 * fx), uz = fz * fz * (3 - 2 * fz);
    return a + (b - a) * ux + (c - a) * uz + (a - b - c + d) * ux * uz;
}

/* Value noise over the unit square that wraps: each octave takes its lattice
 * index modulo its own frequency, so the left edge hashes against the same
 * corners as the right one. The clouds are drawn with this and tile with no
 * seam to find. */
double tile_noise(double u, double v, int f)
{
    const double x = u * f, y = v * f;
    const double fx0 = ffloor(x), fy0 = ffloor(y);
    const long long ix = (long long)fx0, iy = (long long)fy0;
    const double fx = x - fx0, fy = y - fy0;
    const double ux = fx * fx * (3 - 2 * fx), uy = fy * fy * (3 - 2 * fy);
#define W(k) ((((k) % f) + f) % f)
    const double a = lattice(W(ix), W(iy)), b = lattice(W(ix + 1), W(iy));
    const double c = lattice(W(ix), W(iy + 1)), d = lattice(W(ix + 1), W(iy + 1));
#undef W
    return a + (b - a) * ux + (c - a) * uy + (a - b - c + d) * ux * uy;
}

/* mulberry32, as the original wrote it, in 32-bit arithmetic. The seed is a
 * double there (ci * 2654435761 + 7) and `seed |= 0` takes it to int32 by
 * ECMAScript's ToInt32: modulo 2^32. */
uint32_t mulberry_seed(double seed)
{
    const double m = seed - ffloor(seed / 4294967296.0) * 4294967296.0;
    return (uint32_t)(long long)m;
}

double mulberry(uint32_t *state)
{
    uint32_t s = *state + 0x6D2B79F5u;
    *state     = s;
    uint32_t t = (s ^ (s >> 15)) * (1u | s);
    t          = (t + (t ^ (t >> 7)) * (61u | t)) ^ t;
    return (double)(t ^ (t >> 14)) * (1.0 / 4294967296.0);
}

/* Math.random(): xorshift, which is all the traffic and the rain need. */
static uint64_t rs = 0x9E3779B97F4A7C15ull;

void frand_seed(uint32_t s)
{
    rs = 0x9E3779B97F4A7C15ull ^ ((uint64_t)s * 0xD1B54A32D192ED03ull);
    if (rs == 0) {
        rs = 1;
    }
}

double frand(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 7;
    rs ^= rs << 17;
    return (double)(rs >> 11) * (1.0 / 9007199254740992.0);
}

float srgb_to_lin(float c)
{
    return c < 0.04045f ? c * 0.0773993808f : (float)pow(c * 0.9478672986 + 0.0521327014, 2.4);
}

void hex_lin(uint32_t hex, float out[3])
{
    out[0] = srgb_to_lin((float)((hex >> 16) & 255) / 255.0f);
    out[1] = srgb_to_lin((float)((hex >> 8) & 255) / 255.0f);
    out[2] = srgb_to_lin((float)(hex & 255) / 255.0f);
}

static double hue2rgb(double p, double q, double t)
{
    if (t < 0) {
        t += 1;
    }
    if (t > 1) {
        t -= 1;
    }
    if (t < 1.0 / 6) {
        return p + (q - p) * 6 * t;
    }
    if (t < 0.5) {
        return q;
    }
    if (t < 2.0 / 3) {
        return p + (q - p) * 6 * (2.0 / 3 - t);
    }
    return p;
}

/* Color.setHSL(h, s, l, SRGBColorSpace). */
void hsl_lin(double h, double s, double l, float out[3])
{
    h = h - ffloor(h);
    s = clampd(s, 0, 1);
    l = clampd(l, 0, 1);
    double r, g, b;
    if (s == 0) {
        r = g = b = l;
    } else {
        const double p = l <= 0.5 ? l * (1 + s) : l + s - l * s;
        const double q = 2 * l - p;
        r              = hue2rgb(q, p, h + 1.0 / 3);
        g              = hue2rgb(q, p, h);
        b              = hue2rgb(q, p, h - 1.0 / 3);
    }
    out[0] = srgb_to_lin((float)r);
    out[1] = srgb_to_lin((float)g);
    out[2] = srgb_to_lin((float)b);
}
