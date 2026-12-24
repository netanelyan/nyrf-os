/* windemo: a program's own window - the window calls, tried together.
 *
 * Moving colour drawn a pixel at a time, text from the kernel, a dot that
 * follows the pointer, the keys held shown as they are, a chirp on every
 * click, and a resizable frame that keeps up. Esc, or the close button,
 * ends it. */

#include <gui.h>

#define FRAME_NS 16666667ULL

static int16_t chirp[AUDIO_RATE / 8 * 2];

static void make_chirp(void)
{
    const int n = AUDIO_RATE / 8;
    double    phase = 0;
    for (int i = 0; i < n; i++) {
        const double t = (double)i / n;
        phase += 2 * M_PI * (660 + 660 * t) / AUDIO_RATE;
        const double v = sin(phase) * (1 - t) * 0.25;
        chirp[2 * i] = chirp[2 * i + 1] = (int16_t)(v * 32767);
    }
}

int main(void)
{
    gwin_t *w = win_open("Window demo", 640, 420, WIN_RESIZABLE, NULL);
    if (w == NULL) {
        printf("windemo: no window - is the desktop running?\n");
        return 1;
    }
    make_chirp();
    const int sound = audio_open();
    int       mx = w->w / 2, my = w->h / 2, clicks = 0, frames = 0;
    uint64_t  next = uptime_ns();
    char      line[96];

    for (;;) {
        gevent_t e;
        while (win_event(w, &e, 0)) {
            if (e.type == EV_CLOSE || (e.type == EV_KEY_DOWN && e.key == KEY_ESC)) {
                if (sound) {
                    audio_close();
                }
                win_close(w);
                printf("windemo: %d frames, %d clicks\n", frames, clicks);
                return 0;
            }
            if (e.type == EV_MOUSE_MOVE || e.type == EV_MOUSE_DOWN) {
                mx = e.x, my = e.y;
            }
            if (e.type == EV_MOUSE_DOWN) {
                clicks++;
                if (sound) {
                    audio_write(chirp, AUDIO_RATE / 8);
                }
            }
        }

        /* A plasma, coarse: a value every fourth pixel, filled in blocks. */
        const double t = frames / 60.0;
        for (int y = 0; y < w->h; y += 4) {
            for (int x = 0; x < w->w; x += 4) {
                const double v = sin(x * 0.02 + t) + sin(y * 0.03 - t * 1.3) + sin((x + y) * 0.015 + t * 0.7);
                const int    c = (int)((v + 3) * 42);
                draw_fill(w, x, y, 4, 4, rgb(30 + c / 3, 40 + c / 4, 90 + c / 2));
            }
        }
        draw_round(w, 20, 20, 360, 132, 14, 0x101114, 200);
        draw_text(w, 40, 60, "A window of a program's own", 22, 0xffffff, FACE_SEMIBOLD);
        snprintf(line, sizeof(line), "%dx%d, frame %d, %d clicks%s", w->w, w->h, frames, clicks,
                 sound ? "" : " (no sound)");
        draw_text(w, 40, 90, line, 15, 0xb8c0d0, FACE_REGULAR);
        snprintf(line, sizeof(line), "held: %s%s%s%s%s", key_held('w') ? "W " : "", key_held('a') ? "A " : "",
                 key_held('s') ? "S " : "", key_held('d') ? "D " : "", (win_mods() & MOD_SHIFT) ? "Shift" : "");
        draw_text(w, 40, 120, line, 15, 0x7ee2a8, FACE_REGULAR);
        draw_circle(w, mx, my, 18, 0xffb454, 230);
        draw_line(w, 0, w->h - 1, w->w - 1, 0, 0xffffff);
        win_present(w);
        frames++;

        next += FRAME_NS;
        const uint64_t now = uptime_ns();
        if (next > now) {
            sleep_ms((next - now) / 1000000);
        } else {
            next = now;
        }
    }
}
