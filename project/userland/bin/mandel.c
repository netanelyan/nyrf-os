/* mandel: the Mandelbrot set in the terminal, in colour.
 *
 * Each character is two pixels, one over the other: the upper half block in
 * the top one's colour on the bottom one's. A point's colour is how fast it
 * escapes, smoothed with log log |z| so the bands blend, through a palette
 * of cosines. Doubles throughout.
 *
 *   mandel [x y zoom [iterations]]     the whole set if not said
 *   mandel -0.7436 0.1318 300          a spiral, closer */

#include <nyrf.h>

static void colour(double t, int *r, int *g, int *b)
{
    /* a + b cos(2 pi (c t + d)), each channel its own phase. */
    *r = (int)(255 * (0.5 + 0.5 * cos(2 * M_PI * (t + 0.00))));
    *g = (int)(255 * (0.5 + 0.5 * cos(2 * M_PI * (t + 0.15))));
    *b = (int)(255 * (0.5 + 0.5 * cos(2 * M_PI * (t + 0.30))));
}

static double escape(double cx, double cy, int max)
{
    double x = 0, y = 0;
    for (int i = 0; i < max; i++) {
        const double x2 = x * x, y2 = y * y;
        if (x2 + y2 > 256) {
            return i + 1 - log(log(sqrt(x2 + y2))) / M_LN2;
        }
        y = 2 * x * y + cy;
        x = x2 - y2 + cx;
    }
    return -1; /* inside */
}

int main(int argc, char **argv)
{
    int COLS, ROWS;
    termsize(&COLS, &ROWS);
    COLS = COLS > 240 ? 240 : COLS - 1; /* a column spare: a line exactly as wide wraps on some terminals */
    ROWS = ROWS - 3;                    /* room for the line under it and the prompt */
    const double cx   = argc > 3 ? atof(argv[1]) : -0.6;
    const double cy   = argc > 3 ? atof(argv[2]) : 0.0;
    const double zoom = argc > 3 ? atof(argv[3]) : 1.0;
    const int    max  = argc > 4 ? atoi(argv[4]) : 200 + (int)(60 * log(zoom > 1 ? zoom : 1));
    /* A character is about twice as tall as it is wide: two pixels down make it square. */
    const double w = 3.2 / zoom, h = w * (2.0 * ROWS) / (COLS * 2.0) * 2.0;
    const uint64_t t0 = uptime_ns();
    static char line[240 * 48 + 64];
    for (int row = 0; row < ROWS; row++) {
        size_t n = 0;
        for (int col = 0; col < COLS; col++) {
            int rgb[2][3];
            for (int half = 0; half < 2; half++) {
                const double px = cx + (col - COLS / 2.0) * w / COLS;
                const double py = cy + (row * 2 + half - ROWS) * h / (2.0 * ROWS);
                const double e  = escape(px, py, max);
                if (e < 0) {
                    rgb[half][0] = rgb[half][1] = rgb[half][2] = 0;
                } else {
                    colour(0.65 + 0.025 * e, &rgb[half][0], &rgb[half][1], &rgb[half][2]);
                }
            }
            n += (size_t)snprintf(line + n, sizeof(line) - n, "\x1b[38;2;%d;%d;%dm\x1b[48;2;%d;%d;%dm\xE2\x96\x80", rgb[0][0],
                                  rgb[0][1], rgb[0][2], rgb[1][0], rgb[1][1], rgb[1][2]);
        }
        n += (size_t)snprintf(line + n, sizeof(line) - n, "\x1b[0m\n");
        write(1, line, n);
    }
    printf("centre %g %+gi, zoom %g, %d iterations: %.1f ms\n", cx, cy, zoom, max, (uptime_ns() - t0) / 1e6);
    return 0;
}
