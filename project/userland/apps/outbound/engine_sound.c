/* The sound: the original's Web Audio graph, synthesised a sample at a time.
 *
 * Three detuned sawtooths - the third an octave up - through a gain and a
 * low-pass that opens with the revs and the throttle: that is an engine.
 * An electric car gets triangles at a much higher pitch tied to road speed,
 * the whine of a reduction gear, far quieter and kept thin. White noise
 * through a low-pass that opens with speed is the wind, through a band-pass
 * at 1.9 kHz the tyres letting go, and at 320 Hz the gears refusing to mesh.
 *
 * Every parameter moves as setTargetAtTime moved it, an exponential approach
 * with the original's time constant, per sample; the filters are the Web
 * Audio biquads (the low-pass's Q in decibels, the band-pass's not), worked
 * out again every 64 samples as their frequencies move. The sawtooths are
 * band-limited with PolyBLEP, because a naive one at 48 kHz aliases into a
 * whine an octave of engine never had.
 *
 * Only as much is written ahead as the card needs - about 70 ms - so the
 * engine answers the throttle within a frame or two rather than after the
 * two seconds the stream could hold. */

#include "ob.h"

#define FS    48000.0
#define LEAD  4000 /* frames kept queued ahead of the card: 83 ms */
#define BLOCK 64

typedef struct {
    double b0, b1, b2, a1, a2;
    double x1, x2, y1, y2;
} biquad_t;

static void bq_lowpass(biquad_t *f, double hz, double q_db)
{
    hz              = clampd(hz, 10, FS * 0.45);
    const double w  = 2 * M_PI * hz / FS, c = cos(w);
    const double al = sin(w) / (2 * pow(10, q_db / 20));
    const double a0 = 1 + al;
    f->b0           = (1 - c) / 2 / a0;
    f->b1           = (1 - c) / a0;
    f->b2           = (1 - c) / 2 / a0;
    f->a1           = -2 * c / a0;
    f->a2           = (1 - al) / a0;
}

static void bq_bandpass(biquad_t *f, double hz, double q)
{
    const double w  = 2 * M_PI * hz / FS, c = cos(w);
    const double al = sin(w) / (2 * q);
    const double a0 = 1 + al;
    f->b0           = al / a0;
    f->b1           = 0;
    f->b2           = -al / a0;
    f->a1           = -2 * c / a0;
    f->a2           = (1 - al) / a0;
}

static inline double bq(biquad_t *f, double x)
{
    const double y = f->b0 * x + f->b1 * f->x1 + f->b2 * f->x2 - f->a1 * f->y1 - f->a2 * f->y2;
    f->x2 = f->x1, f->x1 = x;
    f->y2 = f->y1, f->y1 = y;
    return y;
}

/* setTargetAtTime: a value and where it is heading */
typedef struct {
    double v, target, k;
} glide_t;

static void glide_set(glide_t *g, double target, double tau)
{
    g->target = target;
    g->k      = 1 - exp(-1 / (tau * FS));
}

static inline double glide(glide_t *g)
{
    g->v += (g->target - g->v) * g->k;
    return g->v;
}

static int      open_ok, ring;
static double   phase[3];
static glide_t  freq[3], eng_gain, wind_gain, wind_freq, skid_gain, grind_gain;
static double   eng_cut;
static biquad_t eng_f, wind_f, skid_f, grind_f;
static uint32_t noise_state = 22222;
static int      ev_voice;

static inline double noise(void)
{
    noise_state = noise_state * 1664525u + 1013904223u;
    return (double)(int32_t)noise_state * (1.0 / 2147483648.0);
}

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

void sound_init(void)
{
    open_ok = audio_open();
    ring    = open_ok ? audio_space() : 0; /* the stream's whole length, while it is empty */
    for (int i = 0; i < 3; i++) {
        const double det[3] = { 0, 3.5, 7 };
        freq[i].v           = 40 + det[i];
        glide_set(&freq[i], freq[i].v, 0.02);
    }
    glide_set(&eng_gain, 0, 0.05);
    glide_set(&wind_gain, 0, 0.1);
    wind_freq.v = 500;
    glide_set(&wind_freq, 500, 0.15);
    glide_set(&skid_gain, 0, 0.05);
    glide_set(&grind_gain, 0, 0.02);
    eng_cut = 900;
    bq_lowpass(&eng_f, eng_cut, 1);
    bq_lowpass(&wind_f, 500, 1);
    bq_bandpass(&skid_f, 1900, 4);
    bq_bandpass(&grind_f, 320, 4);
}

void sound_close(void)
{
    if (open_ok) {
        audio_close();
        open_ok = 0;
    }
}

/* The frame's parameters, exactly the original's mapping. */
static void params(void)
{
    const double v     = absd(G.v_long);
    const int    quiet = G.muted;
    ev_voice           = G.is_ev;
    const double f     = G.is_ev ? 62 + v * 5.2 : 22 + G.rpm * 0.0135;
    for (int i = 0; i < 3; i++) {
        const double mult = i == 2 ? (G.is_ev ? 1.01 : 2) : 1;
        glide_set(&freq[i], f * (1 + i * 0.005) * mult, 0.02);
    }
    eng_cut = G.is_ev ? 240 + v * 6 : 420 + G.rpm * 0.16 + G.gas * 400;
    const double load = G.is_ev ? 0.0022 + G.gas * 0.0035 + v * 0.00012 : 0.012 + G.gas * 0.028 + G.rpm / G.redline * 0.02;
    glide_set(&eng_gain, quiet || !G.engine_on ? 0 : load, 0.05);
    /* wind gets brighter as well as louder: past a hundred it is not how much
     * wind there is but how much of it is hiss */
    const double w = mind(1, v / 60);
    glide_set(&wind_gain, quiet ? 0 : (G.is_ev ? 0.155 : 0.100) * w, 0.1);
    glide_set(&wind_freq, 360 + w * 2600, 0.15);
    glide_set(&skid_gain, quiet ? 0 : (G.sliding ? 0.03 + G.slip_amount * 0.05 : 0), 0.05);
    glide_set(&grind_gain, quiet || G.grind <= 0 ? 0 : 0.075, 0.02);
}

static int16_t out[4800 * 2];

/* How loud the browser's graph is at its destination is full scale here, a
 * shade up, with a soft knee so a money shift does not clip. */
#define MASTER 1.8

void sound_update(double dt)
{
    (void)dt;
    if (!open_ok) {
        return;
    }
    params();
    const int queued = ring - audio_space();
    int       n      = LEAD - queued;
    if (n <= 0) {
        return;
    }
    if (n > 4800) {
        n = 4800;
    }
    bq_lowpass(&eng_f, eng_cut, 1);
    for (int i = 0; i < n; i++) {
        if ((i & (BLOCK - 1)) == 0) {
            bq_lowpass(&wind_f, wind_freq.v, 1);
        }
        double e = 0;
        for (int k = 0; k < 3; k++) {
            const double fr = glide(&freq[k]);
            const double dp = fr / FS;
            phase[k] += dp;
            if (phase[k] >= 1) {
                phase[k] -= 1;
            }
            if (ev_voice) {
                const double t = phase[k];
                e += t < 0.5 ? 4 * t - 1 : 3 - 4 * t;
            } else {
                e += 2 * phase[k] - 1 - blep(phase[k], dp);
            }
        }
        double s = bq(&eng_f, e * glide(&eng_gain));
        glide(&wind_freq);
        s += bq(&wind_f, noise()) * glide(&wind_gain);
        s += bq(&skid_f, noise()) * glide(&skid_gain);
        s += bq(&grind_f, noise()) * glide(&grind_gain);
        s *= MASTER;
        s = s / (1 + absd(s) * 0.35);
        const int16_t q = (int16_t)clampd(s * 32767, -32767, 32767);
        out[i * 2] = out[i * 2 + 1] = q;
    }
    audio_write(out, n);
}
