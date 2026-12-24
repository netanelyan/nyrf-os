/* Things the terminal can do because it can: big text and a cellular
 * automaton, both drawn with the same half-block and braille tricks the
 * monitor uses. */

#include <kernel/nysh.h>
#include <kernel/timer.h>
#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/font.h>
#include <kernel/string.h>
#include <kernel/terminal.h>

/* -- banner -------------------------------------------------------------------- */

#define BANNER_MAX 16

static int cmd_banner(int argc, char **argv)
{
    if (argc < 2) {
        term_puts(C_RED "usage: banner text..." C_RESET "\n");
        return 1;
    }
    char   text[BANNER_MAX + 1];
    size_t n = 0;
    for (int i = 1; i < argc && n < BANNER_MAX; i++) {
        for (const char *p = argv[i]; *p != '\0' && n < BANNER_MAX; p++) {
            text[n++] = *p;
        }
        if (i + 1 < argc && n < BANNER_MAX) {
            text[n++] = ' ';
        }
    }
    text[n] = '\0';
    const int max = (term_cols() - 4) / 8;
    if ((int)n > max) {
        n       = (size_t)max;
        text[n] = '\0';
    }

    /* The 8x16 font's own glyphs as the pixels, so banner speaks every
     * character the terminal does. */
    static char        rows[16][BANNER_MAX * 8 + 1];
    static const char *row_ptr[16];
    for (int y = 0; y < 16; y++) {
        for (size_t c = 0; c < n; c++) {
            const uint16_t *g = font_glyph(&font_8_16, (unsigned char)text[c]);
            for (int x = 0; x < 8; x++) {
                rows[y][c * 8 + (size_t)x] = (g && (g[y] & (0x8000u >> x))) ? '#' : '.';
            }
        }
        rows[y][n * 8] = '\0';
        row_ptr[y]     = rows[y];
    }
    const theme_t *t = term_theme();
    ui_pixels(row_ptr, 16, 1, t->ansi[ANSI_YELLOW], t->ansi[ANSI_MAGENTA], 2, NULL, 0);
    return 0;
}

/* -- life ------------------------------------------------------------------------ */

/* Conway's rules on a torus, at braille resolution: each text cell is 2 x 4
 * cells of the world, so a 105 x 31 terminal is a 210 x 124 world. */
#define LIFE_W 320
#define LIFE_H 192

static NYSH_STATE uint8_t world[LIFE_H][LIFE_W];
static NYSH_STATE uint8_t next_world[LIFE_H][LIFE_W];

static uint64_t rng_state;

static uint32_t rng(void)
{
    /* xorshift64, seeded from the TSC: different every run, no library. */
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (uint32_t)rng_state;
}

static int cmd_life(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const int cols = term_cols(), rows = term_rows() - 1;
    const int w = cols * 2 < LIFE_W ? cols * 2 : LIFE_W;
    const int h = rows * 4 < LIFE_H ? rows * 4 : LIFE_H;

    rng_state = rdtsc() | 1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            world[y][x] = (rng() % 100) < 28;
        }
    }

    const theme_t *t = term_theme();
    term_puts("\x1b[?1049h\x1b[?25l");
    uint64_t generation = 0;
    for (;;) {
        /* Draw: one braille character per 2 x 4 block, the row's colour a
         * step along the theme's green-to-cyan gradient. */
        static char frame[64 * 1024];
        size_t      len = 0;
        frame[0]        = '\0';
        len += (size_t)ksnprintf(frame, sizeof(frame), "\x1b[H");
        static const uint8_t bit[4][2] = { { 0x01, 0x08 }, { 0x02, 0x10 }, { 0x04, 0x20 }, { 0x40, 0x80 } };
        for (int r = 0; r < rows; r++) {
            const uint32_t c = color_blend(t->ansi[ANSI_CYAN], t->ansi[ANSI_GREEN], (unsigned)(r * 255 / (rows > 1 ? rows - 1 : 1)));
            len += (size_t)ksnprintf(frame + len, sizeof(frame) - len, "\x1b[38;2;%u;%u;%um",
                                     (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
            for (int col = 0; col < cols; col++) {
                unsigned bits = 0;
                for (int dy = 0; dy < 4; dy++) {
                    for (int dx = 0; dx < 2; dx++) {
                        const int y = r * 4 + dy, x = col * 2 + dx;
                        if (y < h && x < w && world[y][x]) {
                            bits |= bit[dy][dx];
                        }
                    }
                }
                ui_put_cp(frame, sizeof(frame), &len, 0x2800 + bits);
            }
            if (len + 2 < sizeof(frame)) {
                frame[len++] = '\n';
                frame[len]   = '\0';
            }
        }
        len += (size_t)ksnprintf(frame + len, sizeof(frame) - len,
                                 C_RESET C_GREY " generation %lu " G_MIDDOT " %d" G_TIMES "%d " G_MIDDOT
                                 " q quit, r reseed" C_RESET "\x1b[K", generation, w, h);
        term_write(frame, len);

        /* Step. */
        for (int y = 0; y < h; y++) {
            const int up = (y + h - 1) % h, down = (y + 1) % h;
            for (int x = 0; x < w; x++) {
                const int left = (x + w - 1) % w, right = (x + 1) % w;
                const int nb = world[up][left] + world[up][x] + world[up][right] + world[y][left] +
                               world[y][right] + world[down][left] + world[down][x] + world[down][right];
                next_world[y][x] = (uint8_t)(nb == 3 || (nb == 2 && world[y][x]));
            }
        }
        memcpy(world, next_world, sizeof(world));
        generation++;

        const uint16_t key = nysh_getkey(60);
        if (key == 'q' || key == 0x1B || key == 0x03) {
            break;
        }
        if (key == 'r') {
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) {
                    world[y][x] = (rng() % 100) < 28;
                }
            }
            generation = 0;
        }
    }
    term_puts("\x1b[?25h\x1b[?1049l");
    return 0;
}

/* -- bigclock ----------------------------------------------------------------------- */

static int weekday(int y, int m, int d)
{
    /* Sakamoto's method: 0 = Sunday. */
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) {
        y--;
    }
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

/* The time in digits a screen tall, drawn from the font's own glyphs like
 * banner, and redrawn on each new second. */
static int cmd_bigclock(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static const char *const days[]   = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday",
                                          "Saturday" };
    static const char *const months[] = { "January", "February", "March",     "April",   "May",      "June",
                                          "July",    "August",   "September", "October", "November", "December" };

    term_puts("\x1b[?1049h\x1b[?25l\x1b[2J");
    int last_second = -1;
    for (;;) {
        rtc_time_t t;
        timer_localtime(&t);
        if ((int)t.second != last_second) {
            last_second = (int)t.second;

            /* The biggest of the fonts whose eight glyphs fit across. */
            const font_t *f = &font_16_32;
            if (8 * f->width + 4 > term_cols()) {
                f = &font_12_24;
            }
            if (8 * f->width + 4 > term_cols()) {
                f = &font_8_16;
            }
            char text[9];
            ksnprintf(text, sizeof(text), "%02u:%02u:%02u", t.hour, t.minute, t.second);

            static char        rows[32][8 * 16 + 1];
            static const char *row_ptr[32];
            for (int y = 0; y < f->height; y++) {
                for (int c = 0; c < 8; c++) {
                    const uint16_t *g = font_glyph(f, (unsigned char)text[c]);
                    for (int x = 0; x < f->width; x++) {
                        rows[y][c * f->width + x] = (g && (g[y] & (0x8000u >> x))) ? '#' : '.';
                    }
                }
                rows[y][8 * f->width] = '\0';
                row_ptr[y]            = rows[y];
            }

            const int height = f->height / 2;
            const int top    = (term_rows() - height - 3) / 2;
            const int indent = (term_cols() - 8 * f->width) / 2;
            term_printf("\x1b[%d;1H", top > 0 ? top + 1 : 1);
            const theme_t *th = term_theme();
            ui_pixels(row_ptr, f->height, 1, th->ansi[ANSI_CYAN], th->ansi[ANSI_MAGENTA], indent, NULL, 0);

            char date[64];
            const int n = ksnprintf(date, sizeof(date), "%s, %u %s %u", days[weekday(t.year, t.month, t.day)],
                                    t.day, months[(t.month + 11) % 12], t.year);
            term_printf("\n\x1b[K\x1b[%dG" C_BOLD "%s" C_RESET, (term_cols() - n) / 2 + 1, date);
            static const char hint[] = "q to quit";
            term_printf("\n\x1b[K\x1b[%dG" C_GREY "%s" C_RESET, (term_cols() - (int)sizeof(hint) + 1) / 2 + 1, hint);
        }

        /* The wall clock's seconds turn over when the RTC's did, which is
         * no particular phase of the TSC: looking every 50 ms catches each
         * new one within a twentieth of a second. */
        const uint16_t k = nysh_getkey(50);
        if (k == 'q' || k == 'Q' || k == 0x1B || k == 0x03) {
            break;
        }
    }
    term_puts("\x1b[?25h\x1b[?1049l");
    return 0;
}

const command_t cmds_fun[] = {
    { "banner",   "text...", "big text, drawn from the font itself", "fun", cmd_banner, NULL, 0 },
    { "life",     "",        "Conway's Game of Life in braille",     "fun", cmd_life, NULL, CMD_FULLSCREEN },
    { "bigclock", "",        "the time, a screen tall",              "fun", cmd_bigclock, NULL, CMD_FULLSCREEN },
};
const int cmds_fun_count = (int)(sizeof(cmds_fun) / sizeof(cmds_fun[0]));
