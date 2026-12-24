/* Small maths and randomness, as util.js has them.
 *
 * Two kinds of randomness, as in the original. The world comes from a seed
 * through mulberry32 and an integer hash, ported bit for bit (JavaScript's
 * Math.imul and >>> are 32-bit unsigned arithmetic in C), so a seed draws
 * the same map in both. Everything else - a wolf's choice, a particle's
 * speed - is Math.random's job there and a xorshift's here, seeded from the
 * clock unless a test asks for a fixed seed. */

#include "le.h"

static uint64_t xs = 0x9E3779B97F4A7C15ULL;

void frand_seed(uint64_t seed)
{
    xs = seed ? seed : 0x9E3779B97F4A7C15ULL;
}

double frand(void)
{
    xs ^= xs << 13;
    xs ^= xs >> 7;
    xs ^= xs << 17;
    return (double)(xs >> 11) / 9007199254740992.0;
}

double randf(double a, double b)
{
    return a + frand() * (b - a);
}

int randi(int a, int b)
{
    return (int)floor(a + frand() * (b - a + 1));
}

int chance(double p)
{
    return frand() < p;
}

double hypotd(double x, double y)
{
    return sqrt(x * x + y * y);
}

double angle_diff(double a, double b)
{
    double d = fmod(b - a, TAU);
    if (d > M_PI) {
        d -= TAU;
    } else if (d < -M_PI) {
        d += TAU;
    }
    return d;
}

double approach_angle(double a, double b, double max_step)
{
    return a + clampd(angle_diff(a, b), -max_step, max_step);
}

/* A frame-rate independent smoothing factor. */
double damp(double rate, double dt)
{
    return 1 - exp(-rate * dt);
}

double ease_out_cubic(double t)
{
    const double u = 1 - t;
    return 1 - u * u * u;
}

double ease_in_out_sine(double t)
{
    return -(cos(M_PI * t) - 1) / 2;
}

double rng_next(rng_t *r)
{
    r->s += 0x6D2B79F5u;
    uint32_t t = r->s;
    t = (t ^ (t >> 15)) * (t | 1);
    t ^= t + (t ^ (t >> 7)) * (t | 61);
    return (double)(t ^ (t >> 14)) / 4294967296.0;
}

/* A value in [0, 1) for a point of the integer lattice. */
double hash2(int x, int y, int seed)
{
    uint32_t h = (uint32_t)x * 374761393u ^ (uint32_t)y * 668265263u ^ (uint32_t)seed * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return (double)h / 4294967296.0;
}

double noise2(int seed, double x, double y)
{
    const double xi = floor(x), yi = floor(y);
    const double xf = x - xi, yf = y - yi;
    const double u = xf * xf * (3 - 2 * xf), v = yf * yf * (3 - 2 * yf);
    const int    ix = (int)xi, iy = (int)yi;
    const double a = hash2(ix, iy, seed), b = hash2(ix + 1, iy, seed);
    const double c = hash2(ix, iy + 1, seed), d = hash2(ix + 1, iy + 1, seed);
    return lerpd(lerpd(a, b, u), lerpd(c, d, u), v);
}

double fbm(int seed, double x, double y, int oct)
{
    double f = 1, amp = 1, sum = 0, norm = 0;
    for (int i = 0; i < oct; i++) {
        sum += noise2(seed, x * f, y * f) * amp;
        norm += amp;
        f *= 2;
        amp *= 0.5;
    }
    return sum / norm;
}

void fmt_clock(char *out, size_t cap, double minutes)
{
    const int m = (((int)floor(minutes) % 1440) + 1440) % 1440;
    snprintf(out, cap, "%02d:%02d", m / 60, m % 60);
}

void fmt_duration(char *out, size_t cap, double sec)
{
    const int s = sec < 0 ? 0 : (int)ceil(sec);
    snprintf(out, cap, "%d:%02d", s / 60, s % 60);
}
