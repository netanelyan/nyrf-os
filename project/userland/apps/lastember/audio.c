/* All sound is synthesised - audio.js, without WebAudio.
 *
 * The original builds each sound from WebAudio nodes: an oscillator or a
 * burst of white noise, through a biquad filter, under an envelope that
 * rises and falls exponentially, all into a bus, a master gain and a
 * compressor. This file is those nodes as plain arithmetic, a voice for
 * each sound playing, mixed into 48 kHz stereo and handed to the kernel's
 * stream a little ahead of the card: enough that a slow frame does not
 * starve it, little enough that a swing is heard when it is seen.
 *
 * The recipes - which waves, which filters, how long, how loud - are the
 * original's, sound for sound. The filters follow the Web Audio
 * specification's formulas (its lowpass and highpass take their Q in
 * decibels), and frequencies and envelopes ramp the way its
 * exponentialRampToValueAtTime does. The wind and the fire are two noise
 * sources that never stop, their loudness eased towards what the frame
 * asks, as setTargetAtTime eases it. */

#include "le.h"

#define RATE      48000
#define MAX_VOICE 64
#define AHEAD     4000 /* frames kept queued: about 80 ms */

enum { W_SINE, W_TRIANGLE, W_SQUARE, W_SAW };
enum { F_NONE, F_LOW, F_HIGH, F_BAND };
enum { V_TONE, V_NOISE, V_HOWL };

typedef struct {
    double b0, b1, b2, a1, a2, z1, z2;
} biquad_t;

typedef struct {
    int      used, kind, wave, ftype;
    double   f0, f1, dur, vol, attack, fq, q, lp;
    double   pitch;
    int64_t  start; /* the frame it begins on */
    double   phase, phase2;
    biquad_t bq;
} voice_t;

static voice_t  voices[MAX_VOICE];
static int      open_ok;
static int      muted;
static int64_t  written;   /* frames handed to the kernel so far: "now" for new sounds */
static int      stream_cap;
static double   master = 0.8, master_target = 0.8;
static uint32_t nseed = 0x12345678u;

static inline double noise(void)
{
    nseed = nseed * 1664525u + 1013904223u;
    return (double)(int32_t)nseed / 2147483648.0;
}

static void bq_set(biquad_t *f, int type, double freq, double q)
{
    const double nyq = RATE / 2.0;
    freq             = freq < 10 ? 10 : freq > nyq * 0.999 ? nyq * 0.999 : freq;
    const double w0 = 2 * M_PI * freq / RATE, cw = cos(w0), sw = sin(w0);
    double       b0, b1, b2, a0, a1, a2;
    if (type == F_BAND) {
        const double alpha = sw / (2 * (q > 0.0001 ? q : 0.0001));
        b0 = alpha, b1 = 0, b2 = -alpha;
        a0 = 1 + alpha, a1 = -2 * cw, a2 = 1 - alpha;
    } else {
        const double alpha = sw / (2 * pow(10, q / 20));
        if (type == F_LOW) {
            b0 = (1 - cw) / 2, b1 = 1 - cw, b2 = (1 - cw) / 2;
        } else {
            b0 = (1 + cw) / 2, b1 = -(1 + cw), b2 = (1 + cw) / 2;
        }
        a0 = 1 + alpha, a1 = -2 * cw, a2 = 1 - alpha;
    }
    f->b0 = b0 / a0, f->b1 = b1 / a0, f->b2 = b2 / a0, f->a1 = a1 / a0, f->a2 = a2 / a0;
}

static inline double bq_run(biquad_t *f, double x)
{
    const double y = f->b0 * x + f->z1;
    f->z1          = f->b1 * x - f->a1 * y + f->z2;
    f->z2          = f->b2 * x - f->a2 * y;
    return y;
}

/* exponentialRampToValueAtTime, from a to b over [0, len] */
static inline double expo(double a, double b, double t, double len)
{
    if (t >= len) {
        return b;
    }
    if (t <= 0) {
        return a;
    }
    return a * pow(b / a, t / len);
}

/* PolyBLEP: band-limits the jumps of the square and the saw, as the
 * browser's oscillators are band-limited. */
static inline double blep(double t, double dt)
{
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1;
    }
    if (t > 1 - dt) {
        t = (t - 1) / dt;
        return t * t + t + t + 1;
    }
    return 0;
}

static inline double osc(int wave, double ph, double dt)
{
    switch (wave) {
    case W_SINE: return sin(2 * M_PI * ph);
    case W_TRIANGLE: return ph < 0.5 ? 4 * ph - 1 : 3 - 4 * ph;
    case W_SQUARE: {
        double v = ph < 0.5 ? 1 : -1;
        v += blep(ph, dt);
        double p2 = ph + 0.5;
        p2 -= floor(p2);
        v -= blep(p2, dt);
        return v;
    }
    default: return 2 * ph - 1 - blep(ph, dt);
    }
}

static voice_t *voice(void)
{
    for (int i = 0; i < MAX_VOICE; i++) {
        if (!voices[i].used) {
            memset(&voices[i], 0, sizeof(voice_t));
            voices[i].used = 1;
            return &voices[i];
        }
    }
    return NULL;
}

typedef struct {
    int    wave, ft;
    double f0, f1, dur, vol, attack, lp, q, delay;
} rec_t;

static void tone(rec_t o)
{
    voice_t *v = voice();
    if (v == NULL) {
        return;
    }
    v->kind   = V_TONE;
    v->wave   = o.wave;
    v->f0     = o.f0;
    v->f1     = o.f1 > 0 ? (o.f1 > 20 ? o.f1 : 20) : 0;
    v->dur    = o.dur;
    v->vol    = o.vol > 0 ? o.vol : 0.2;
    v->attack = o.attack > 0 ? o.attack : 0.004;
    v->lp     = o.lp;
    v->start  = written + (int64_t)(o.delay * RATE);
    if (o.lp > 0) {
        bq_set(&v->bq, F_LOW, o.lp, 1);
    }
}

static void noise_burst(rec_t o)
{
    voice_t *v = voice();
    if (v == NULL) {
        return;
    }
    v->kind   = V_NOISE;
    v->ftype  = o.ft ? o.ft : F_BAND;
    v->f0     = o.f0;
    v->f1     = o.f1;
    v->dur    = o.dur;
    v->vol    = o.vol > 0 ? o.vol : 0.2;
    v->attack = o.attack > 0 ? o.attack : 0.004;
    v->q      = o.q > 0 ? o.q : 1;
    v->start  = written + (int64_t)(o.delay * RATE);
    bq_set(&v->bq, v->ftype, v->f0, v->q);
}

static void howl(double vol, double pitch, double delay)
{
    voice_t *v = voice();
    if (v == NULL) {
        return;
    }
    v->kind  = V_HOWL;
    v->vol   = vol;
    v->pitch = pitch;
    v->dur   = 2.2;
    v->start = written + (int64_t)(delay * RATE);
    bq_set(&v->bq, F_LOW, 1500, 1);
}

/* A sine by table: 4096 steps and a straight line between them is far
 * closer than the ear can tell, and much cheaper than sin(). */
static float sine_tab[4097];

static inline double fsin(double ph)
{
    const double x = ph * 4096;
    const int    i = (int)x & 4095;
    const double f = x - floor(x);
    return sine_tab[i] + (sine_tab[i + 1] - sine_tab[i]) * f;
}

/* The voice's frequency and gain at time t: the ramps the original
 * scheduled. */
static void voice_at(const voice_t *v, double t, double *fr, double *g)
{
    if (v->kind == V_HOWL) {
        *fr = (t < 0.5 ? expo(300, 560, t, 0.5) : t < 1.1 ? 560 : expo(560, 410, t - 1.1, 0.9)) * v->pitch;
        *g  = t < 0.35 ? expo(0.0001, v->vol, t, 0.35) : t < 1.3 ? v->vol : expo(v->vol, 0.0001, t - 1.3, 0.8);
        return;
    }
    *fr = v->f1 > 0 ? expo(v->f0, v->f1, t, v->dur) : v->f0;
    *g  = t < v->attack ? expo(0.0001, v->vol, t, v->attack) : expo(v->vol, 0.0001, t - v->attack, v->dur - v->attack);
}

/* One voice into the mix, frames [t0, t0 + n) of the audio clock. The
 * ramps are worked out every 32 frames and drawn straight between. */
static void render_voice(voice_t *v, float *mix, int64_t t0, int n)
{
    const double inv = 1.0 / RATE;
    for (int b = 0; b < n; b += 32) {
        const int     bn = n - b < 32 ? n - b : 32;
        const int64_t f0 = t0 + b;
        if (f0 + bn <= v->start) {
            continue;
        }
        const int    skip = f0 < v->start ? (int)(v->start - f0) : 0;
        const double ta   = (f0 + skip - v->start) * inv, tb = ta + (bn - skip) * inv;
        if (ta >= v->dur) {
            v->used = 0;
            return;
        }
        double fa, ga, fb, gb;
        voice_at(v, ta, &fa, &ga);
        voice_at(v, tb, &fb, &gb);
        if (v->kind == V_NOISE && v->f1 > 0) {
            bq_set(&v->bq, v->ftype, fa, v->q);
        }
        const int    m  = bn - skip;
        const double df = (fb - fa) / m, dg = (gb - ga) / m;
        double       fr = fa, g = ga;
        for (int i = skip; i < bn; i++, fr += df, g += dg) {
            const double t = (f0 + i - v->start) * inv;
            if (t >= v->dur) {
                v->used = 0;
                return;
            }
            double s;
            if (v->kind == V_HOWL) {
                const double vib = 7 * v->pitch * fsin(5.5 * t);
                v->phase += (fr + vib) * inv;
                v->phase2 += (fr * 1.004 + vib) * inv;
                v->phase -= floor(v->phase);
                v->phase2 -= floor(v->phase2);
                s = bq_run(&v->bq, fsin(v->phase) + fsin(v->phase2));
            } else if (v->kind == V_TONE) {
                const double dt = fr * inv;
                v->phase += dt;
                v->phase -= floor(v->phase);
                s = v->wave == W_SINE ? fsin(v->phase) : osc(v->wave, v->phase, dt);
                if (v->lp > 0) {
                    s = bq_run(&v->bq, s);
                }
            } else {
                s = bq_run(&v->bq, noise());
            }
            mix[b + i] += (float)(s * g * 0.9); /* 0.9: the bus */
        }
    }
}

/* -- the recipes ----------------------------------------------------------------------------- */

typedef struct {
    const char *name;
    double      last;
} last_t;
static last_t lasts[64];
static int    nlasts;

static double now_s(void)
{
    return (double)written / RATE;
}

#define R(...) ((rec_t){ __VA_ARGS__ })

void sfx_play_gap(const char *name, double vol, double pitch, double gap)
{
    if (!open_ok || muted) {
        return;
    }
    /* each sound at most once in a gap, so swarms do not clip */
    const double now = now_s();
    last_t      *l   = NULL;
    for (int i = 0; i < nlasts; i++) {
        if (strcmp(lasts[i].name, name) == 0) {
            l = &lasts[i];
            break;
        }
    }
    if (l == NULL && nlasts < 64) {
        l       = &lasts[nlasts++];
        l->name = name;
        l->last = -1e9;
    }
    if (l != NULL) {
        if (now - l->last < gap) {
            return;
        }
        l->last = now;
    }
    const double v = vol, p = pitch;
#define IS(s) (strcmp(name, s) == 0)
    if (IS("swing")) {
        noise_burst(R(.f0 = 1400 * p, .f1 = 380, .dur = 0.13, .vol = 0.12 * v, .q = 1.2));
    } else if (IS("chop")) {
        tone(R(.wave = W_TRIANGLE, .f0 = 190 * p, .f1 = 110, .dur = 0.09, .vol = 0.32 * v));
        noise_burst(R(.f0 = 2200, .dur = 0.05, .vol = 0.18 * v, .ft = F_HIGH));
    } else if (IS("stone")) {
        tone(R(.wave = W_SQUARE, .f0 = 1100 * p, .f1 = 700, .dur = 0.05, .vol = 0.06 * v));
        noise_burst(R(.f0 = 3500, .dur = 0.07, .vol = 0.2 * v, .ft = F_HIGH));
    } else if (IS("rustle")) {
        noise_burst(R(.f0 = 900 * p, .f1 = 1800, .dur = 0.18, .vol = 0.12 * v, .q = 0.7));
    } else if (IS("fell")) {
        noise_burst(R(.f0 = 600, .f1 = 120, .dur = 0.6, .vol = 0.25 * v, .ft = F_LOW));
        tone(R(.wave = W_SINE, .f0 = 90, .f1 = 45, .dur = 0.4, .vol = 0.3 * v, .delay = 0.12));
    } else if (IS("crumble")) {
        noise_burst(R(.f0 = 1800, .f1 = 300, .dur = 0.35, .vol = 0.25 * v, .ft = F_LOW));
    } else if (IS("hit")) {
        tone(R(.wave = W_SINE, .f0 = 160 * p, .f1 = 60, .dur = 0.12, .vol = 0.32 * v));
        noise_burst(R(.f0 = 900, .dur = 0.06, .vol = 0.14 * v));
    } else if (IS("kill")) {
        tone(R(.wave = W_TRIANGLE, .f0 = 320 * p, .f1 = 80, .dur = 0.25, .vol = 0.2 * v));
        noise_burst(R(.f0 = 500, .f1 = 150, .dur = 0.25, .vol = 0.15 * v, .ft = F_LOW));
    } else if (IS("hurt")) {
        tone(R(.wave = W_SAW, .f0 = 230, .f1 = 90, .dur = 0.22, .vol = 0.18 * v, .lp = 900));
        noise_burst(R(.f0 = 400, .dur = 0.12, .vol = 0.18 * v, .ft = F_LOW));
    } else if (IS("pickup")) {
        tone(R(.wave = W_SINE, .f0 = 620 * p, .f1 = 980 * p, .dur = 0.07, .vol = 0.07 * v));
    } else if (IS("craft")) {
        tone(R(.wave = W_TRIANGLE, .f0 = 523, .dur = 0.12, .vol = 0.14 * v));
        tone(R(.wave = W_TRIANGLE, .f0 = 784, .dur = 0.2, .vol = 0.14 * v, .delay = 0.08));
    } else if (IS("build")) {
        tone(R(.wave = W_SINE, .f0 = 110, .f1 = 70, .dur = 0.16, .vol = 0.35 * v));
        noise_burst(R(.f0 = 1200, .dur = 0.07, .vol = 0.12 * v));
    } else if (IS("demolish")) {
        noise_burst(R(.f0 = 1400, .f1 = 200, .dur = 0.3, .vol = 0.2 * v, .ft = F_LOW));
    } else if (IS("shoot")) {
        tone(R(.wave = W_TRIANGLE, .f0 = 420, .f1 = 180, .dur = 0.12, .vol = 0.16 * v));
        noise_burst(R(.f0 = 2500, .f1 = 900, .dur = 0.1, .vol = 0.08 * v));
    } else if (IS("thunk")) {
        tone(R(.wave = W_SQUARE, .f0 = 260, .f1 = 140, .dur = 0.05, .vol = 0.06 * v));
    } else if (IS("splash")) {
        noise_burst(R(.f0 = 1200, .f1 = 400, .dur = 0.25, .vol = 0.12 * v));
    } else if (IS("eat")) {
        for (int i = 0; i < 3; i++) {
            noise_burst(R(.f0 = 1500 + i * 300, .dur = 0.05, .vol = 0.12 * v, .delay = i * 0.08, .ft = F_HIGH));
        }
    } else if (IS("heal")) {
        tone(R(.wave = W_SINE, .f0 = 440, .f1 = 660, .dur = 0.25, .vol = 0.1 * v));
        tone(R(.wave = W_SINE, .f0 = 660, .f1 = 880, .dur = 0.3, .vol = 0.08 * v, .delay = 0.1));
    } else if (IS("fuel")) {
        noise_burst(R(.f0 = 300, .f1 = 1400, .dur = 0.3, .vol = 0.14 * v, .ft = F_LOW, .attack = 0.05));
    } else if (IS("sizzle")) {
        noise_burst(R(.f0 = 5000, .dur = 0.4, .vol = 0.06 * v, .ft = F_HIGH, .attack = 0.05));
    } else if (IS("dodge")) {
        noise_burst(R(.f0 = 700, .f1 = 2400, .dur = 0.15, .vol = 0.09 * v));
    } else if (IS("growl")) {
        tone(R(.wave = W_SAW, .f0 = 75 * p, .f1 = 55, .dur = 0.7, .vol = 0.16 * v, .lp = 380, .attack = 0.08));
    } else if (IS("snarl")) {
        tone(R(.wave = W_SAW, .f0 = 150 * p, .f1 = 110, .dur = 0.22, .vol = 0.08 * v, .lp = 700));
    } else if (IS("squeal")) {
        tone(R(.wave = W_SQUARE, .f0 = 900 * p, .f1 = 600, .dur = 0.15, .vol = 0.06 * v, .lp = 2000));
    } else if (IS("howl")) {
        howl(0.07 * v, p, 0);
    } else if (IS("ui")) {
        tone(R(.wave = W_SINE, .f0 = 880, .dur = 0.04, .vol = 0.05 * v));
    } else if (IS("deny")) {
        tone(R(.wave = W_SQUARE, .f0 = 160, .f1 = 130, .dur = 0.1, .vol = 0.06 * v, .lp = 900));
    } else if (IS("night")) {
        tone(R(.wave = W_SINE, .f0 = 110, .dur = 2.4, .vol = 0.12 * v, .attack = 0.6));
        tone(R(.wave = W_SINE, .f0 = 164.8, .dur = 2.4, .vol = 0.08 * v, .attack = 0.8));
        howl(0.07, 1, 0.9);
    } else if (IS("dawn")) {
        static const double f[4] = { 392, 494, 587, 784 };
        for (int i = 0; i < 4; i++) {
            tone(R(.wave = W_TRIANGLE, .f0 = f[i], .dur = 1.4, .vol = 0.06 * v, .delay = i * 0.12, .attack = 0.05));
        }
    } else if (IS("perk")) {
        static const double f[4] = { 523, 659, 784, 1046 };
        for (int i = 0; i < 4; i++) {
            tone(R(.wave = W_TRIANGLE, .f0 = f[i], .dur = 0.4, .vol = 0.08 * v, .delay = i * 0.06));
        }
    } else if (IS("revive")) {
        static const double f[3] = { 262, 330, 392 };
        for (int i = 0; i < 3; i++) {
            tone(R(.wave = W_SINE, .f0 = f[i], .dur = 1.2, .vol = 0.1 * v, .delay = i * 0.1, .attack = 0.1));
        }
    } else if (IS("over")) {
        static const double f[4] = { 392, 330, 262, 196 };
        for (int i = 0; i < 4; i++) {
            tone(R(.wave = W_TRIANGLE, .f0 = f[i], .dur = 0.6, .vol = 0.12 * v, .delay = i * 0.22));
        }
    } else if (IS("trap")) {
        tone(R(.wave = W_TRIANGLE, .f0 = 700, .f1 = 300, .dur = 0.12, .vol = 0.12 * v));
    } else if (IS("cast")) {
        noise_burst(R(.f0 = 2600, .f1 = 500, .dur = 0.24, .vol = 0.08 * v, .q = 0.9));
    } else if (IS("plip")) {
        tone(R(.wave = W_SINE, .f0 = 940 * p, .f1 = 520, .dur = 0.07, .vol = 0.07 * v));
    } else if (IS("bite")) {
        tone(R(.wave = W_TRIANGLE, .f0 = 560, .f1 = 170, .dur = 0.16, .vol = 0.18 * v));
        noise_burst(R(.f0 = 1300, .f1 = 450, .dur = 0.18, .vol = 0.12 * v, .delay = 0.03));
    } else if (IS("catch")) {
        static const double f[3] = { 660, 880, 1175 };
        for (int i = 0; i < 3; i++) {
            tone(R(.wave = W_TRIANGLE, .f0 = f[i], .dur = 0.16, .vol = 0.08 * v, .delay = i * 0.07));
        }
    }
#undef IS
}

void sfx_play(const char *name, double vol, double pitch)
{
    sfx_play_gap(name, vol, pitch, 0.03);
}

/* -- the wind and the fire ------------------------------------------------------------------- */

typedef struct {
    biquad_t bq;
    int      type;
    double   freq, q, gain, gain_target, freq_target, tau_gain, tau_freq;
} amb_t;

static amb_t  wind = { { 0 }, F_LOW, 420, 0.6, 0, 0, 420, 0.5, 0.5 };
static amb_t  fire = { { 0 }, F_BAND, 1800, 0.5, 0, 0, 1800, 0.2, 0.2 };
static double amb_t_, crick_t = 2, bird_t = 3;

/* Called every frame with how dark it is and how near the nearest fire. */
void sfx_ambient(double dt, double night, double fire_near, double snow)
{
    if (!open_ok) {
        return;
    }
    amb_t_ += dt;
    wind.gain_target = 0.035 + night * 0.05 + snow * 0.04 + sin(amb_t_ * 0.23) * 0.015;
    wind.freq_target = 330 + sin(amb_t_ * 0.17) * 120 + snow * 200;
    fire.gain_target = fire_near * 0.05;
    if (muted) {
        return;
    }
    if (fire_near > 0.05 && frand() < dt * 9 * fire_near) {
        noise_burst(R(.f0 = 2500 + frand() * 3000, .dur = 0.03, .vol = 0.05 * fire_near, .ft = F_HIGH));
    }
    if (night > 0.6 && snow == 0) {
        crick_t -= dt;
        if (crick_t <= 0) {
            crick_t        = randf(0.6, 2.4);
            const double f = randf(4000, 4600);
            for (int i = 0; i < 3; i++) {
                tone(R(.wave = W_SINE, .f0 = f, .dur = 0.03, .vol = 0.012, .delay = i * 0.06));
            }
        }
    } else if (night < 0.2) {
        bird_t -= dt;
        if (bird_t <= 0) {
            bird_t         = randf(3, 9);
            const double f = randf(1800, 2600);
            const int    n = randi(2, 4);
            for (int i = 0; i < n; i++) {
                tone(R(.wave = W_SINE, .f0 = f, .f1 = f * 1.4, .dur = 0.08, .vol = 0.018, .delay = i * 0.13));
            }
        }
    }
}

static void render_amb(amb_t *a, float *mix, int n)
{
    const double kg = 1 - exp(-1.0 / (RATE * a->tau_gain)), kf = 1 - exp(-32.0 / (RATE * a->tau_freq));
    for (int i = 0; i < n; i++) {
        if ((i & 31) == 0) {
            a->freq += (a->freq_target - a->freq) * kf;
            bq_set(&a->bq, a->type, a->freq, a->q);
        }
        a->gain += (a->gain_target - a->gain) * kg;
        mix[i] += (float)(bq_run(&a->bq, noise()) * a->gain);
    }
}

/* -- the master and the stream --------------------------------------------------------------- */

static double env, comp_gain = 1;

/* DynamicsCompressorNode as the original set it: -14 dB, 4:1, the
 * default 30 dB knee, 3 ms attack and 250 ms release, with a little
 * make-up. The level is followed every sample; the gain it calls for is
 * worked out every 32. */
static inline void comp_follow(double x)
{
    static const double ka = 0.00692, kr = 0.0000833; /* 1 - exp(-1 / (48000 * 0.003)), and 0.25 s */
    const double        a  = fabs(x);
    env += (a - env) * (a > env ? ka : kr);
}

static void comp_update(void)
{
    const double db = 20 * log10(env > 1e-6 ? env : 1e-6);
    const double th = -14, knee = 30, ratio = 4;
    double       out;
    if (db < th - knee / 2) {
        out = db;
    } else if (db > th + knee / 2) {
        out = th + (db - th) / ratio;
    } else {
        const double d = db - th + knee / 2;
        out            = db + (1 / ratio - 1) * d * d / (2 * knee);
    }
    comp_gain = pow(10, (out - db) / 20) * 1.5;
}

void sfx_init(void)
{
    if (open_ok) {
        return;
    }
    for (int i = 0; i <= 4096; i++) {
        sine_tab[i] = (float)sin(2 * M_PI * i / 4096);
    }
    open_ok = audio_open();
    if (open_ok) {
        stream_cap = audio_space();
        written    = 0;
    }
    muted         = PREFS.muted;
    master        = muted ? 0 : 0.8;
    master_target = master;
}

void sfx_set_muted(int m)
{
    muted         = m;
    master_target = m ? 0 : 0.8;
}

int sfx_muted(void)
{
    return muted;
}

void sfx_pump(void)
{
    if (!open_ok) {
        return;
    }
    const int space  = audio_space();
    const int queued = stream_cap - space;
    int       n      = AHEAD - queued;
    if (n <= 0) {
        return;
    }
    n = n > 4800 ? 4800 : n;
    static float   mix[4800];
    static int16_t lr[4800 * 2];
    memset(mix, 0, sizeof(float) * (size_t)n);
    for (int i = 0; i < MAX_VOICE; i++) {
        if (voices[i].used) {
            render_voice(&voices[i], mix, written, n);
        }
    }
    float amb[4800];
    memset(amb, 0, sizeof(float) * (size_t)n);
    render_amb(&wind, amb, n);
    render_amb(&fire, amb, n);
    const double km = 1 - exp(-1.0 / (RATE * 0.05));
    for (int i = 0; i < n; i++) {
        master += (master_target - master) * km;
        const double x = (mix[i] + amb[i]) * master;
        comp_follow(x);
        if ((i & 31) == 0) {
            comp_update();
        }
        double s = x * comp_gain;
        s        = s > 1 ? 1 : s < -1 ? -1 : s;
        lr[2 * i] = lr[2 * i + 1] = (int16_t)(s * 32000);
    }
    const int took = audio_write(lr, n);
    written += took;
}

void sfx_close(void)
{
    if (open_ok) {
        audio_close();
        open_ok = 0;
    }
}
