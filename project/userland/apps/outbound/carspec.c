/* The eight cars, as the original specified them: the real car's length,
 * width, height and wheelbase wherever the shape allowed, a profile and a
 * section curve, the gearbox and the engine's numbers, and the trim.
 *
 * Profiles are (length, height) with forward positive; the trim is in the
 * car's frame, x right, y up, z backward (the original's: -Z is front). */

#include "car.h"

static double ss(double a, double b, double x)
{
    return smoothstep(a, b, x);
}

#define MIR 1
#define BOX(w, h, d, x, y, z, m) { 0, w, h, d, x, y, z, 0, m, 0 }
#define BOXR(w, h, d, x, y, z, m, r) { 0, w, h, d, x, y, z, r, m, 0 }
#define BOXM(w, h, d, x, y, z, m) { 0, w, h, d, x, y, z, 0, m, MIR }
#define BOXMR(w, h, d, x, y, z, m, r) { 0, w, h, d, x, y, z, r, m, MIR }
#define DISC(r, t, x, y, z, m) { 1, r, t, 0, x, y, z, 0, m, 0 }
#define DISCM(r, t, x, y, z, m) { 1, r, t, 0, x, y, z, 0, m, MIR }
#define N(a) ((int)(sizeof(a) / sizeof((a)[0])))

/* -- Ferrari F40: 4.76 m long, 1.98 wide, 1.14 tall over a 2.62 m wheelbase. A
 *    wedge - flat low nose, cabin shoved right forward, engine deck chopped off
 *    square - with the wing standing over the tail. */
static const p2_t f40_body[] = { { 2.38f, 0.30f }, { 2.42f, 0.50f }, { 2.24f, 0.62f }, { 1.62f, 0.76f },
                                 { 1.02f, 0.82f }, { 0.34f, 1.14f }, { -0.42f, 1.13f }, { -1.18f, 0.99f },
                                 { -1.98f, 0.96f }, { -2.28f, 0.93f }, { -2.34f, 0.56f }, { -2.24f, 0.30f },
                                 { 0.00f, 0.22f } };
static const p2_t f40_g0[] = { { 1.067f, 0.919f }, { 0.387f, 1.239f }, { 0.307f, 1.169f }, { 0.987f, 0.859f } };
static const p2_t f40_g1[] = { { 0.360f, 1.160f }, { -0.420f, 1.150f }, { -0.560f, 0.900f }, { 0.460f, 0.880f } };
static const p2_t f40_g2[] = { { -0.460f, 1.228f }, { -1.220f, 1.088f }, { -1.120f, 0.998f }, { -0.380f, 1.138f } };
/* More tumblehome than almost anything, and a roof barely two thirds the
 * width of its hips; in plan the nose comes to a point while the Kamm tail
 * stays nearly full width. */
static double f40_section(double y, double z)
{
    const double waist = 0.70 + 0.30 * ss(0.26, 0.68, y) - 0.28 * ss(0.86, 1.14, y);
    return waist * (1 - 0.30 * ss(1.45, 2.42, -z)) * (1 - 0.08 * ss(1.80, 2.34, z));
}
static const trim_t f40_trim[] = {
    /* the wing: blade at a few degrees of attack, end plates, two struts */
    BOXR(1.86f, 0.05f, 0.42f, 0.00f, 1.16f, 2.00f, CM_DARK, 0.12f),
    BOXM(0.04f, 0.20f, 0.46f, 0.95f, 1.17f, 2.00f, CM_DARK),
    BOXM(0.07f, 0.20f, 0.24f, 0.50f, 1.06f, 2.04f, CM_DARK),
    /* tail: black panel, two round lamps a side, three pipes, diffuser */
    BOX(1.56f, 0.34f, 0.06f, 0, 0.73f, 2.42f, CM_DARK),
    BOX(1.24f, 0.16f, 0.36f, 0, 0.17f, 2.08f, CM_DARK),
    DISCM(0.085f, 0.05f, 0.29f, 0.73f, 2.46f, CM_RED),
    DISCM(0.085f, 0.05f, 0.51f, 0.73f, 2.46f, CM_RED),
    DISC(0.055f, 0.12f, -0.14f, 0.42f, 2.40f, CM_CHROME),
    DISC(0.055f, 0.12f, 0, 0.42f, 2.40f, CM_CHROME),
    DISC(0.055f, 0.12f, 0.14f, 0.42f, 2.40f, CM_CHROME),
    /* louvres over the engine cover, in its plane */
    BOXR(1.15f, 0.03f, 0.09f, 0, 1.345f - 0.184f * 0.62f, 0.62f, CM_DARK, 0.182f),
    BOXR(1.15f, 0.03f, 0.09f, 0, 1.345f - 0.184f * 0.82f, 0.82f, CM_DARK, 0.182f),
    BOXR(1.15f, 0.03f, 0.09f, 0, 1.345f - 0.184f * 1.02f, 1.02f, CM_DARK, 0.182f),
    BOXM(0.10f, 0.18f, 0.66f, 0.99f, 0.72f, 0.55f, CM_DARK),  /* intercooler scoop */
    BOXM(0.14f, 0.04f, 0.05f, 0.98f, 0.86f, -0.96f, CM_DARK), /* mirror stalk */
    BOXM(0.09f, 0.11f, 0.16f, 1.07f, 0.90f, -0.98f, CM_DARK), /* mirror */
    /* headlamps popped up: hidden lamps at dusk are just a smooth nose */
    BOXM(0.34f, 0.14f, 0.30f, 0.50f, 0.85f, -1.780f, CM_DARK),
    BOXM(0.30f, 0.10f, 0.05f, 0.50f, 0.85f, -1.945f, CM_WHITE),
    BOXM(0.22f, 0.12f, 0.10f, 0.40f, 0.41f, -2.500f, CM_DARK), /* outer nose intake */
    BOX(0.76f, 0.05f, 0.30f, 0, 0.755f, -2.05f, CM_DARK),       /* radiator exit vent */
    BOX(0.52f, 0.14f, 0.10f, 0, 0.420f, -2.500f, CM_DARK),      /* centre nose intake */
    BOX(1.10f, 0.06f, 0.40f, 0, 0.180f, -2.18f, CM_DARK),       /* splitter */
};

/* -- BMW M2: 4.80 m long, 1.89 wide, 1.40 tall over 2.75 m. Every proportion
 *    the Ferrari's opposite: long bonnet, cabin well back, upright glasshouse,
 *    notchback boot. */
static const p2_t m2_body[] = { { 2.28f, 0.30f }, { 2.32f, 0.56f }, { 2.24f, 0.78f }, { 1.88f, 0.85f },
                                { 1.12f, 0.92f }, { 0.40f, 1.28f }, { -0.62f, 1.31f }, { -1.20f, 1.25f },
                                { -1.72f, 1.02f }, { -1.96f, 0.95f }, { -2.24f, 0.92f }, { -2.30f, 0.62f },
                                { -2.22f, 0.32f }, { 0.00f, 0.26f } };
static const p2_t m2_g0[] = { { 1.169f, 1.018f }, { 0.449f, 1.378f }, { 0.369f, 1.308f }, { 1.089f, 0.948f } };
static const p2_t m2_g1[] = { { 0.420f, 1.260f }, { -0.640f, 1.280f }, { -1.360f, 1.100f }, { -1.220f, 0.990f },
                              { 0.520f, 0.980f } };
static const p2_t m2_g2[] = { { -1.245f, 1.351f }, { -1.765f, 1.121f }, { -1.685f, 1.031f }, { -1.165f, 1.261f } };
static double m2_section(double y, double z)
{
    const double waist = 0.72 + 0.28 * ss(0.30, 0.74, y) - 0.24 * ss(1.00, 1.32, y);
    return waist * (1 - 0.14 * ss(1.70, 2.32, -z)) * (1 - 0.12 * ss(1.72, 2.30, z));
}
static const trim_t m2_trim[] = {
    BOXM(0.42f, 0.46f, 0.10f, 0.245f, 0.72f, -2.39f, CM_DARK), /* kidney grille */
    BOXM(0.40f, 0.16f, 0.06f, 0.66f, 0.80f, -2.33f, CM_DARK),
    BOXM(0.36f, 0.10f, 0.08f, 0.66f, 0.80f, -2.36f, CM_WHITE),
    BOXM(0.40f, 0.16f, 0.10f, 0.56f, 0.40f, -2.40f, CM_DARK),
    BOXM(0.08f, 0.10f, 0.24f, 0.965f, 0.82f, -0.90f, CM_DARK),
    BOXM(0.09f, 0.13f, 2.10f, 0.730f, 0.36f, 0.10f, CM_DARK),
    BOXM(0.14f, 0.04f, 0.05f, 0.970f, 1.00f, -0.72f, CM_DARK),
    BOXM(0.10f, 0.12f, 0.20f, 1.060f, 1.03f, -0.75f, CM_DARK),
    BOXM(0.42f, 0.13f, 0.06f, 0.520f, 0.78f, 2.39f, CM_RED),
    DISCM(0.052f, 0.12f, 0.44f, 0.40f, 2.36f, CM_CHROME), /* quad pipes */
    DISCM(0.052f, 0.12f, 0.60f, 0.40f, 2.36f, CM_CHROME),
    BOX(0.70f, 0.14f, 0.10f, 0, 0.38f, -2.42f, CM_DARK),
    BOX(1.34f, 0.06f, 0.42f, 0, 0.16f, -2.14f, CM_DARK),
    BOX(1.44f, 0.22f, 0.05f, 0, 0.78f, 2.375f, CM_DARK),
    BOX(1.40f, 0.05f, 0.20f, 0, 1.06f, 2.16f, CM_PAINT), /* ducktail lip */
    BOX(1.34f, 0.14f, 0.34f, 0, 0.17f, 2.06f, CM_DARK),
};

/* -- Tesla Model 3: 4.69 m long, 1.85 wide, 1.44 tall over 2.88 m. One arc
 *    from the nose over the roof to the tail, and no grille at all. */
static const p2_t t3_body[] = { { 2.28f, 0.42f }, { 2.34f, 0.62f }, { 2.20f, 0.78f }, { 1.72f, 0.88f },
                                { 1.05f, 0.98f }, { 0.30f, 1.36f }, { -0.46f, 1.44f }, { -1.30f, 1.30f },
                                { -1.94f, 1.02f }, { -2.20f, 0.90f }, { -2.28f, 0.60f }, { -2.20f, 0.34f },
                                { 0.00f, 0.28f } };
static const p2_t t3_g0[] = { { 1.099f, 1.079f }, { 0.349f, 1.459f }, { 0.269f, 1.389f }, { 1.019f, 1.009f } };
static const p2_t t3_g1[] = { { 0.320f, 1.380f }, { -0.480f, 1.440f }, { -1.320f, 1.290f }, { -1.500f, 1.080f },
                              { 0.420f, 1.020f } };
static const p2_t t3_g2[] = { { -1.360f, 1.376f }, { -2.000f, 1.106f }, { -1.920f, 1.026f }, { -1.280f, 1.286f } };
static double t3_section(double y, double z)
{
    const double waist = 0.74 + 0.26 * ss(0.32, 0.78, y) - 0.22 * ss(1.06, 1.44, y);
    return waist * (1 - 0.20 * ss(1.60, 2.34, -z)) * (1 - 0.14 * ss(1.70, 2.28, z));
}
static const trim_t t3_trim[] = {
    BOXM(0.42f, 0.10f, 0.07f, 0.52f, 0.80f, -2.31f, CM_WHITE),
    BOXM(0.46f, 0.15f, 0.05f, 0.52f, 0.80f, -2.27f, CM_DARK),
    BOXM(0.34f, 0.14f, 0.10f, 0.54f, 0.50f, -2.30f, CM_DARK),
    BOXM(0.07f, 0.10f, 0.16f, 0.94f, 0.92f, -1.06f, CM_DARK),
    BOXM(0.12f, 0.04f, 0.05f, 0.94f, 1.06f, -0.58f, CM_DARK),
    BOXM(0.09f, 0.11f, 0.18f, 1.02f, 1.09f, -0.60f, CM_DARK),
    BOXM(0.09f, 0.12f, 2.00f, 0.760f, 0.40f, 0.10f, CM_DARK),
    BOXM(0.40f, 0.11f, 0.06f, 0.50f, 0.88f, 2.31f, CM_RED),
    BOX(1.06f, 0.07f, 0.05f, 0, 0.88f, 2.32f, CM_RED), /* the light bar, which is the back of the car */
    BOX(1.44f, 0.20f, 0.04f, 0, 0.86f, 2.29f, CM_DARK),
    BOX(0.74f, 0.10f, 0.08f, 0, 0.52f, -2.30f, CM_DARK),
    BOX(1.24f, 0.06f, 0.36f, 0, 0.24f, -2.06f, CM_DARK),
    BOX(1.30f, 0.14f, 0.30f, 0, 0.22f, 1.96f, CM_DARK),
};

/* -- a boxy 4x4: 4.58 m long, 2.00 wide and 1.97 tall over 2.59 m. Flat
 *    panels, vertical glass, a roof you could stand a drink on. */
static const p2_t lr_body[] = { { 2.20f, 0.44f }, { 2.26f, 0.72f }, { 2.24f, 1.06f }, { 1.52f, 1.12f },
                                { 1.04f, 1.14f }, { 0.86f, 1.86f }, { -1.66f, 1.90f }, { -1.90f, 1.72f },
                                { -2.06f, 1.00f }, { -2.10f, 0.60f }, { -2.02f, 0.34f }, { 0.00f, 0.34f } };
static const p2_t lr_g0[] = { { 0.960f, 1.246f }, { 0.790f, 1.966f }, { 0.700f, 1.950f }, { 0.870f, 1.230f } };
static const p2_t lr_g1[] = { { 0.760f, 1.840f }, { -1.640f, 1.880f }, { -1.700f, 1.320f }, { 0.780f, 1.290f } };
static const p2_t lr_g2[] = { { -1.760f, 1.900f }, { -2.060f, 1.640f }, { -1.980f, 1.560f }, { -1.690f, 1.820f } };
static double lr_section(double y, double z)
{
    const double waist = 0.86 + 0.14 * ss(0.34, 0.80, y) - 0.10 * ss(1.60, 1.92, y);
    return waist * (1 - 0.06 * ss(1.70, 2.26, -z)) * (1 - 0.05 * ss(1.70, 2.10, z));
}
static const trim_t lr_trim[] = {
    DISCM(0.115f, 0.06f, 0.62f, 1.02f, -2.30f, CM_WHITE), /* round headlamps */
    BOXM(0.16f, 0.16f, 0.06f, 0.88f, 0.98f, -2.28f, CM_DARK),
    BOXM(0.20f, 0.16f, 0.05f, 0.72f, 0.86f, 2.14f, CM_RED),
    BOXM(0.12f, 0.05f, 0.06f, 1.00f, 1.30f, -0.82f, CM_DARK),
    BOXM(0.10f, 0.16f, 0.16f, 1.12f, 1.34f, -0.84f, CM_DARK),
    BOXM(0.10f, 0.14f, 2.40f, 0.900f, 0.52f, 0.00f, CM_DARK), /* side step */
    BOXM(0.09f, 0.09f, 0.44f, 0.94f, 1.90f, 0.60f, CM_DARK),  /* roof rack rails */
    BOXM(0.09f, 0.09f, 0.44f, 0.94f, 1.90f, -0.40f, CM_DARK),
    BOX(0.90f, 0.42f, 0.06f, 0, 1.00f, -2.30f, CM_DARK), /* grille */
    BOX(1.44f, 0.16f, 0.10f, 0, 0.56f, -2.26f, CM_DARK),
    BOX(1.44f, 0.16f, 0.10f, 0, 0.52f, 2.14f, CM_DARK),
    BOX(1.30f, 0.06f, 0.90f, 0, 1.94f, 0.10f, CM_DARK), /* roof rack */
    DISC(0.30f, 0.16f, 0, 1.05f, 2.20f, CM_DARK),        /* spare wheel on the door */
};

/* -- a muscle coupe: 4.79 m long, 1.92 wide, 1.38 tall over 2.72 m. Long
 *    bonnet, cabin pushed back over the rear axle, fastback into a short deck. */
static const p2_t mc_body[] = { { 2.34f, 0.40f }, { 2.40f, 0.62f }, { 2.30f, 0.80f }, { 1.60f, 0.86f },
                                { 0.62f, 0.90f }, { -0.10f, 1.30f }, { -0.86f, 1.38f }, { -1.66f, 1.16f },
                                { -2.06f, 1.04f }, { -2.30f, 0.98f }, { -2.36f, 0.62f }, { -2.26f, 0.34f },
                                { 0.00f, 0.30f } };
static const p2_t mc_g0[] = { { 0.669f, 0.982f }, { -0.051f, 1.382f }, { -0.131f, 1.312f }, { 0.589f, 0.912f } };
static const p2_t mc_g1[] = { { -0.060f, 1.300f }, { -0.900f, 1.360f }, { -1.560f, 1.150f }, { -1.420f, 0.990f },
                              { 0.020f, 0.940f } };
static const p2_t mc_g2[] = { { -0.900f, 1.470f }, { -1.700f, 1.250f }, { -1.620f, 1.170f }, { -0.820f, 1.390f } };
/* wide hips over the rear axle and a narrow roof: shoulders */
static double mc_section(double y, double z)
{
    const double waist = 0.72 + 0.28 * ss(0.30, 0.74, y) - 0.26 * ss(0.98, 1.36, y);
    return waist * (1 - 0.22 * ss(1.55, 2.40, -z)) * (1 - 0.06 * ss(1.80, 2.36, z)) * (1 + 0.05 * ss(0.4, 1.5, z));
}
static const trim_t mc_trim[] = {
    DISCM(0.105f, 0.06f, 0.44f, 0.74f, -2.44f, CM_WHITE), /* quad round lamps */
    DISCM(0.105f, 0.06f, 0.66f, 0.74f, -2.42f, CM_WHITE),
    BOXM(0.30f, 0.16f, 0.05f, 0.46f, 0.86f, 2.42f, CM_RED),
    BOXM(0.13f, 0.04f, 0.05f, 0.99f, 0.98f, -0.30f, CM_CHROME), /* chrome mirror */
    BOXM(0.09f, 0.10f, 0.15f, 1.07f, 1.00f, -0.32f, CM_CHROME),
    BOXM(0.08f, 0.10f, 2.20f, 0.870f, 0.44f, 0.10f, CM_DARK),
    DISCM(0.075f, 0.14f, 0.52f, 0.42f, 2.36f, CM_CHROME),
    BOXM(0.34f, 0.05f, 0.60f, 0.44f, 0.93f, -1.30f, CM_DARK), /* bonnet stripes */
    BOX(1.28f, 0.20f, 0.08f, 0, 0.74f, -2.44f, CM_DARK),
    BOX(1.52f, 0.22f, 0.05f, 0, 0.86f, 2.41f, CM_DARK),
    BOX(1.46f, 0.05f, 0.22f, 0, 1.06f, 2.20f, CM_DARK), /* ducktail */
    BOX(1.30f, 0.12f, 0.30f, 0, 0.34f, 2.16f, CM_DARK),
};

/* -- Subaru Impreza WRX STI: 4.60 m long, 1.80 wide, 1.48 tall over 2.65 m.
 *    A four-door saloon with a bonnet scoop and a race car's wing. */
static const p2_t sb_body[] = { { 2.26f, 0.40f }, { 2.32f, 0.62f }, { 2.22f, 0.82f }, { 1.70f, 0.92f },
                                { 1.06f, 0.99f }, { 0.36f, 1.36f }, { -0.56f, 1.44f }, { -1.20f, 1.38f },
                                { -1.74f, 1.10f }, { -1.98f, 1.02f }, { -2.24f, 0.98f }, { -2.30f, 0.64f },
                                { -2.22f, 0.34f }, { 0.00f, 0.30f } };
static const p2_t sb_g0[] = { { 1.109f, 1.089f }, { 0.409f, 1.459f }, { 0.329f, 1.389f }, { 1.029f, 1.019f } };
static const p2_t sb_g1[] = { { 0.360f, 1.400f }, { -0.580f, 1.470f }, { -1.240f, 1.390f }, { -1.360f, 1.130f },
                              { 0.440f, 1.060f } };
static const p2_t sb_g2[] = { { -1.264f, 1.474f }, { -1.804f, 1.204f }, { -1.724f, 1.124f }, { -1.184f, 1.394f } };
static double sb_section(double y, double z)
{
    const double waist = 0.76 + 0.24 * ss(0.32, 0.78, y) - 0.24 * ss(1.04, 1.42, y);
    return waist * (1 - 0.16 * ss(1.60, 2.32, -z)) * (1 - 0.12 * ss(1.70, 2.30, z));
}
static const trim_t sb_trim[] = {
    BOXM(0.40f, 0.11f, 0.07f, 0.52f, 0.84f, -2.30f, CM_WHITE),
    BOXM(0.44f, 0.17f, 0.05f, 0.52f, 0.84f, -2.26f, CM_DARK),
    BOXM(0.30f, 0.16f, 0.10f, 0.58f, 0.50f, -2.28f, CM_DARK),
    BOXM(0.09f, 0.11f, 0.20f, 0.94f, 0.94f, -1.12f, CM_DARK),
    BOXM(0.12f, 0.04f, 0.05f, 0.95f, 1.06f, -0.66f, CM_DARK),
    BOXM(0.09f, 0.11f, 0.18f, 1.03f, 1.09f, -0.68f, CM_DARK),
    BOXM(0.09f, 0.11f, 2.00f, 0.780f, 0.42f, 0.10f, CM_DARK),
    BOXM(0.34f, 0.13f, 0.06f, 0.52f, 0.88f, 2.33f, CM_RED),
    DISCM(0.062f, 0.13f, 0.46f, 0.42f, 2.30f, CM_CHROME),
    BOXM(0.05f, 0.20f, 0.34f, 0.72f, 1.44f, 2.02f, CM_DARK), /* the wing's uprights */
    BOX(0.54f, 0.09f, 0.44f, 0, 1.03f, -1.62f, CM_DARK),       /* bonnet scoop */
    BOX(0.34f, 0.06f, 0.16f, 0, 1.07f, -1.80f, CM_DARK),
    BOX(0.86f, 0.24f, 0.07f, 0, 0.66f, -2.30f, CM_DARK), /* grille */
    BOX(1.32f, 0.06f, 0.36f, 0, 0.24f, -2.06f, CM_DARK),
    BOXR(1.50f, 0.05f, 0.36f, 0, 1.53f, 2.02f, CM_DARK, 0.10f), /* wing blade */
    BOX(1.40f, 0.18f, 0.05f, 0, 0.86f, 2.30f, CM_DARK),
    BOX(1.28f, 0.14f, 0.30f, 0, 0.28f, 2.02f, CM_DARK),
};

/* -- an open two-seater: 4.06 m long, 1.74 wide, 1.22 tall to the top of a
 *    windscreen you can see over. No roof to model, because there is no roof. */
static const p2_t rd_body[] = { { 2.06f, 0.34f }, { 2.10f, 0.52f }, { 1.96f, 0.66f }, { 1.36f, 0.74f },
                                { 0.74f, 0.80f }, { 0.34f, 0.90f }, { -0.86f, 0.92f }, { -1.42f, 0.88f },
                                { -1.86f, 0.76f }, { -2.00f, 0.50f }, { -1.92f, 0.30f }, { 0.00f, 0.26f } };
static const p2_t rd_g0[] = { { 0.46f, 0.94f }, { 0.10f, 1.22f }, { 0.02f, 1.15f }, { 0.38f, 0.87f } };
static double rd_section(double y, double z)
{
    const double waist = 0.72 + 0.28 * ss(0.22, 0.62, y) - 0.06 * ss(0.84, 1.22, y);
    return waist * (1 - 0.36 * ss(1.20, 2.08, -z)) * (1 - 0.26 * ss(1.25, 2.00, z));
}
static const trim_t rd_trim[] = {
    /* the cockpit, a recess laid into the flat deck */
    BOX(1.02f, 0.08f, 1.18f, 0, 1.00f, 0.26f, CM_DARK),
    BOXM(0.38f, 0.24f, 0.10f, 0.30f, 1.11f, 0.78f, CM_DARK),            /* seat backs */
    BOXM(0.06f, 0.32f, 0.06f, 0.32f, 1.15f, 0.92f, CM_CHROME),          /* roll hoops */
    BOXMR(0.05f, 0.30f, 0.06f, 0.50f, 1.09f, -0.24f, CM_CHROME, -0.6f), /* screen pillars */
    DISCM(0.125f, 0.05f, 0.50f, 0.74f, -1.88f, CM_CHROME),               /* headlamp rims */
    DISCM(0.105f, 0.06f, 0.50f, 0.74f, -1.92f, CM_WHITE),
    BOXM(0.20f, 0.10f, 0.05f, 0.46f, 0.68f, 2.04f, CM_RED),
    BOXM(0.12f, 0.04f, 0.05f, 0.84f, 0.90f, -0.40f, CM_CHROME),
    BOXM(0.08f, 0.09f, 0.14f, 0.91f, 0.92f, -0.42f, CM_CHROME),
    DISCM(0.055f, 0.09f, 0.28f, 0.38f, 2.02f, CM_CHROME), /* twin pipes */
    BOXM(0.07f, 0.09f, 1.30f, 0.78f, 0.42f, 0.20f, CM_CHROME),
    BOX(1.00f, 0.05f, 0.07f, 0, 1.24f, -0.08f, CM_CHROME), /* screen top rail */
    BOX(0.34f, 0.07f, 0.74f, 0, 0.86f, -1.10f, CM_PAINT),  /* bonnet power bulge */
    BOX(0.66f, 0.34f, 0.05f, 0, 0.60f, -2.14f, CM_CHROME), /* grille surround */
    BOX(0.58f, 0.28f, 0.06f, 0, 0.60f, -2.12f, CM_DARK),
    BOX(0.86f, 0.09f, 0.10f, 0, 0.46f, -2.12f, CM_CHROME), /* chrome bumpers */
    BOX(0.86f, 0.09f, 0.10f, 0, 0.46f, 2.06f, CM_CHROME),
    DISC(0.09f, 0.04f, 0, 1.02f, 0.98f, CM_CHROME), /* filler cap */
};

/* -- the hypercar: 4.60 m long, 2.04 wide and 1.14 tall over 2.71 m - as wide
 *    as the Land Rover and 0.8 m lower. Geared for 420 km/h. */
static const p2_t hc_body[] = { { 2.28f, 0.24f }, { 2.32f, 0.42f }, { 2.08f, 0.54f }, { 1.52f, 0.64f },
                                { 0.92f, 0.74f }, { 0.30f, 1.10f }, { -0.50f, 1.14f }, { -1.30f, 1.02f },
                                { -2.00f, 0.94f }, { -2.24f, 0.86f }, { -2.28f, 0.48f }, { -2.18f, 0.22f },
                                { 0.00f, 0.18f } };
static const p2_t hc_g0[] = { { 0.950f, 0.850f }, { 0.330f, 1.200f }, { 0.250f, 1.130f }, { 0.870f, 0.780f } };
static const p2_t hc_g1[] = { { 0.300f, 1.130f }, { -0.500f, 1.170f }, { -0.640f, 0.900f }, { 0.380f, 0.860f } };
static const p2_t hc_g2[] = { { -0.540f, 1.220f }, { -1.320f, 1.100f }, { -1.240f, 1.020f }, { -0.500f, 1.140f } };
static double hc_section(double y, double z)
{
    const double waist = 0.64 + 0.36 * ss(0.20, 0.62, y) - 0.34 * ss(0.80, 1.14, y);
    return waist * (1 - 0.36 * ss(1.35, 2.32, -z)) * (1 - 0.04 * ss(1.90, 2.30, z)) * (1 + 0.06 * ss(0.30, 1.40, z));
}
static const trim_t hc_trim[] = {
    BOXR(1.92f, 0.06f, 0.52f, 0.00f, 1.30f, 1.94f, CM_DARK, 0.14f), /* the wing on two swan-necks */
    BOXM(0.05f, 0.24f, 0.56f, 0.96f, 1.31f, 1.94f, CM_DARK),
    BOXM(0.09f, 0.30f, 0.16f, 0.44f, 1.14f, 2.02f, CM_DARK),
    BOXM(0.34f, 0.06f, 0.05f, 0.52f, 0.80f, -2.40f, CM_WHITE),
    BOXM(0.40f, 0.14f, 0.06f, 0.52f, 0.74f, -2.36f, CM_DARK),
    BOXM(0.30f, 0.05f, 0.05f, 0.54f, 0.92f, 2.36f, CM_RED),
    BOXM(0.26f, 0.20f, 0.12f, 0.62f, 0.48f, -2.34f, CM_DARK),
    BOXM(0.13f, 0.26f, 0.86f, 1.02f, 0.78f, 0.46f, CM_DARK), /* the side pods */
    BOXM(0.13f, 0.04f, 0.05f, 1.00f, 0.86f, -0.86f, CM_DARK),
    BOXM(0.08f, 0.10f, 0.15f, 1.08f, 0.90f, -0.88f, CM_DARK),
    BOXM(0.12f, 0.10f, 1.90f, 0.94f, 0.30f, 0.20f, CM_DARK),
    DISCM(0.070f, 0.14f, 0.20f, 0.60f, 2.32f, CM_CHROME),
    DISCM(0.070f, 0.14f, 0.20f, 0.76f, 2.32f, CM_CHROME),
    BOX(0.90f, 0.06f, 0.44f, 0, 1.24f, -0.10f, CM_DARK), /* roof scoop */
    BOX(1.30f, 0.06f, 0.34f, 0, 0.20f, -2.16f, CM_DARK),
    BOX(0.70f, 0.16f, 0.08f, 0, 0.46f, -2.38f, CM_DARK),
    BOX(1.46f, 0.30f, 0.34f, 0, 0.30f, 2.20f, CM_DARK), /* a diffuser to match the wing */
    BOXR(1.10f, 0.03f, 0.10f, 0, 1.44f - 0.20f * 0.60f, 0.60f, CM_DARK, 0.20f),
    BOXR(1.10f, 0.03f, 0.10f, 0, 1.44f - 0.20f * 0.84f, 0.84f, CM_DARK, 0.20f),
    BOXR(1.10f, 0.03f, 0.10f, 0, 1.44f - 0.20f * 1.08f, 1.08f, CM_DARK, 0.20f),
};

/* -- the specs -------------------------------------------------------------------- */

static const struct car_spec specs[NCARS] = {
    { "FERRARI F40", "1987 \xc2\xb7 MID ENGINE", "1100 kg \xc2\xb7 twin-turbo V8|violent, light, hates being provoked",
      { 3.21, 2.11, 1.46, 1.09, 0.85 }, 5, 3.90, 7750, 950, 2.62, 0.80, 1.31, 1100, 430, { 2.9, 5.5 }, 0, 0, 0, 0,
      0xcf1622, 0.36f, 0.0f, 1.80f, 2.05f, f40_body, N(f40_body), { f40_g0, f40_g1, f40_g2 }, { 4, 4, 4 }, 3,
      f40_section, { { 0.350f, 0.30f, 0.84f, -1.31f, 0.70f, 1 }, { 0.375f, 0.42f, 0.80f, 1.31f, 0.70f, 0 } },
      { 5, 0x9aa1a8, 0xaeb5bc, 0xe8c53c, 16 }, f40_trim, N(f40_trim) },
    { "BMW M2", "2023 \xc2\xb7 FRONT ENGINE", "1700 kg \xc2\xb7 turbo straight six|heavy, planted, happy sideways",
      { 4.11, 2.32, 1.54, 1.18, 0.98, 0.85 }, 6, 4.79, 7200, 800, 2.75, 0.785, 1.375, 1700, 450, { 2.85, 5.4 }, 0, 0,
      0, 0, 0x1c56b0, 0.30f, 0.12f, 1.71f, 1.95f, m2_body, N(m2_body), { m2_g0, m2_g1, m2_g2 }, { 4, 5, 4 }, 3,
      m2_section, { { 0.355f, 0.28f, 0.795f, -1.375f, 0.76f, 1 }, { 0.365f, 0.32f, 0.785f, 1.375f, 0.76f, 0 } },
      { 10, 0x6f757c, 0x8b9198, 0x1f4494, 7 }, m2_trim, N(m2_trim) },
    { "TESLA MODEL 3", "2023 \xc2\xb7 ELECTRIC", "1850 kg \xc2\xb7 one gear, no clutch|everything it has, from a standstill",
      { 1 }, 1, 4.05, 7600, 0, 2.88, 0.79, 1.44, 1850, 1250, { 2.8, 5.3 }, 1, 0, 0, 0, 0xe8eaec, 0.28f, 0.05f, 1.67f,
      1.91f, t3_body, N(t3_body), { t3_g0, t3_g1, t3_g2 }, { 4, 5, 4 }, 3, t3_section,
      { { 0.345f, 0.26f, 0.790f, -1.440f, 0.74f, 1 }, { 0.350f, 0.29f, 0.785f, 1.440f, 0.74f, 0 } },
      { 5, 0x8d939a, 0xa6acb3, 0x3a3d42, 13 }, t3_trim, N(t3_trim) },
    { "LAND ROVER 90", "1990 \xc2\xb7 FOUR WHEEL DRIVE", "1900 kg \xc2\xb7 3.9 V8 \xc2\xb7 very tall|slow, ponderous, and unstoppable",
      { 3.69, 2.13, 1.40, 1.00, 0.83 }, 5, 5.83, 5000, 700, 2.59, 0.79, 1.295, 1900, 400, { 2.9, 5.0 }, 0, 0, 0, 0,
      0x5c6b4f, 0.55f, 0.0f, 1.80f, 1.96f, lr_body, N(lr_body), { lr_g0, lr_g1, lr_g2 }, { 4, 4, 4 }, 3, lr_section,
      { { 0.395f, 0.30f, 0.800f, -1.295f, 0.62f, 1 }, { 0.395f, 0.30f, 0.800f, 1.295f, 0.62f, 0 } },
      { 5, 0x7d838a, 0x9298a0, 0x4a4d52, 19 }, lr_trim, N(lr_trim) },
    { "MUSCLE COUPE", "1969 \xc2\xb7 FRONT ENGINE V8", "1600 kg \xc2\xb7 enormous torque, no grip|it would rather be sideways",
      { 2.78, 1.93, 1.36, 1.00 }, 4, 3.88, 6200, 750, 2.72, 0.80, 1.36, 1600, 520, { 2.9, 5.4 }, 0, 0, 0, 0, 0x1d5f3a,
      0.30f, 0.10f, 1.74f, 1.99f, mc_body, N(mc_body), { mc_g0, mc_g1, mc_g2 }, { 4, 5, 4 }, 3, mc_section,
      { { 0.360f, 0.28f, 0.805f, -1.360f, 0.60f, 1 }, { 0.375f, 0.38f, 0.795f, 1.360f, 0.60f, 0 } },
      { 5, 0xb9bfc6, 0xcdd3d9, 0x8a2020, 20 }, mc_trim, N(mc_trim) },
    { "SUBARU IMPREZA", "2015 \xc2\xb7 TURBO FLAT FOUR", "1540 kg \xc2\xb7 four wheel drive|grip everywhere, including the wet",
      { 3.64, 2.24, 1.59, 1.14, 0.89, 0.71 }, 6, 5.46, 7000, 850, 2.65, 0.775, 1.325, 1540, 460, { 2.8, 5.2 }, 0, 0,
      0, 0, 0x1b4fa8, 0.30f, 0.08f, 1.62f, 1.88f, sb_body, N(sb_body), { sb_g0, sb_g1, sb_g2 }, { 4, 5, 4 }, 3,
      sb_section, { { 0.350f, 0.27f, 0.780f, -1.325f, 0.70f, 1 }, { 0.350f, 0.27f, 0.780f, 1.325f, 0.70f, 0 } },
      { 10, 0xc8b23a, 0xd6c256, 0x3a3d42, 7 }, sb_trim, N(sb_trim) },
    { "OPEN ROADSTER", "1962 \xc2\xb7 NO ROOF AT ALL", "1050 kg \xc2\xb7 4.2 straight six|light, loud, and completely exposed",
      { 3.24, 2.01, 1.40, 1.00 }, 4, 3.61, 6200, 780, 2.44, 0.755, 1.22, 1050, 380, { 2.7, 4.7 }, 0, 0, 0, 0, 0x9aa9b6,
      0.26f, 0.06f, 1.56f, 1.70f, rd_body, N(rd_body), { rd_g0, NULL, NULL }, { 4, 0, 0 }, 1, rd_section,
      { { 0.335f, 0.22f, 0.755f, -1.22f, 0.72f, 1 }, { 0.335f, 0.26f, 0.750f, 1.22f, 0.72f, 0 } },
      { 16, 0xcdd3d9, 0xe2e7ec, 0x8d9298, 4 }, rd_trim, N(rd_trim) },
    { "HYPERCAR", "2024 \xc2\xb7 QUAD TURBO W16", "1400 kg \xc2\xb7 four wheel drive|the only one here that runs out of road",
      { 2.83, 1.94, 1.49, 1.19, 0.99, 0.85, 0.75 }, 7, 3.66, 8200, 1000, 2.71, 0.84, 1.355, 1400, 1100, { 3.1, 5.4 }, 0,
      5200, 5200, 0.92, 0xd8560e, 0.22f, 0.14f, 1.86f, 2.10f, hc_body, N(hc_body), { hc_g0, hc_g1, hc_g2 },
      { 4, 4, 4 }, 3, hc_section,
      { { 0.360f, 0.32f, 0.870f, -1.355f, 0.68f, 1 }, { 0.390f, 0.46f, 0.830f, 1.355f, 0.68f, 0 } },
      { 7, 0x2e3237, 0x3c4147, 0xd8560e, 21 }, hc_trim, N(hc_trim) },
};

const car_spec_t *const CARS[NCARS] = { &specs[0], &specs[1], &specs[2], &specs[3],
                                        &specs[4], &specs[5], &specs[6], &specs[7] };

const char *car_name(int i)
{
    return specs[i].name;
}

const char *car_blurb(int i)
{
    return specs[i].blurb;
}

const char *car_stats(int i)
{
    return specs[i].stats;
}

int car_gears(int i)
{
    return specs[i].ev ? 1 : specs[i].ngears;
}

int car_mass(int i)
{
    return (int)specs[i].mass;
}

int car_is_ev(int i)
{
    return specs[i].ev;
}

/* The car's geared maximum, as the picker card spells it. */
int car_top_kmh(int i)
{
    const struct car_spec *c = &specs[i];
    const double top = (c->redline - 150) * (M_PI / 30) * 0.38 / ((c->ev ? 1.05 : c->gears[c->ngears - 1]) * c->final);
    return (int)round(top * 3.6 / 5) * 5;
}

/* -- the traffic's saloon --------------------------------------------------------- */

const p2_t TRAFFIC_BODY[12] = { { 2.05f, 0.30f }, { 2.10f, 0.60f }, { 1.56f, 0.72f }, { 1.02f, 0.78f },
                                { 0.44f, 1.16f }, { -0.62f, 1.20f }, { -1.28f, 1.10f }, { -1.66f, 0.86f },
                                { -2.02f, 0.78f }, { -2.08f, 0.48f }, { -1.98f, 0.28f }, { 0.00f, 0.24f } };
const p2_t TRAFFIC_GLASS[6] = { { 0.98f, 0.88f }, { 0.46f, 1.28f }, { -0.64f, 1.32f },
                                { -1.32f, 1.16f }, { -1.22f, 1.04f }, { 0.88f, 0.78f } };

double traffic_section(double y, double z)
{
    return (0.74 + 0.26 * ss(0.28, 0.70, y) - 0.24 * ss(0.94, 1.22, y)) * (1 - 0.16 * ss(1.30, 2.10, absd(z)));
}
