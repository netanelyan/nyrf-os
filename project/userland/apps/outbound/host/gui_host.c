/* <gui.h> off nyrf, for working on the game on the development machine: a
 * window that is only a buffer, time that moves on by a sixtieth of a second
 * at each present (so a run is the same every time, however long a frame
 * takes to draw), no text, and sound written to a WAV file if OB_WAV names
 * one. Keys can be held for a whole run with OB_HOLD (letters, ^ v < > for
 * the arrows, _ for Shift), so a run can be driven without the autopilot. */

#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>

#include <gui.h>

static uint64_t vclock = 1;
static uint32_t *buffer;
static FILE    *wav;
static long     wav_frames;

uint64_t uptime_ns(void)
{
    return vclock;
}

void sleep_ms(uint64_t ms)
{
    (void)ms;
}

/* the machine's own clock, for the profile */
__declspec(dllimport) int __stdcall QueryPerformanceCounter(long long *c);
__declspec(dllimport) int __stdcall QueryPerformanceFrequency(long long *f);

uint64_t host_real_ns(void)
{
    long long c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (uint64_t)((double)c / (double)f * 1e9);
}

int host_open(const char *path, int mode)
{
    return _open(path, mode == O_WRITE ? (_O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY) : (_O_RDONLY | _O_BINARY),
                 _S_IREAD | _S_IWRITE);
}

long host_write(int fd, const void *buf, size_t n)
{
    return _write(fd, buf, (unsigned)n);
}

int host_close(int fd)
{
    return _close(fd);
}

gwin_t *win_open(const char *title, int w, int h, int flags, const char *icon)
{
    (void)title, (void)flags, (void)icon;
    gwin_t *g = calloc(1, sizeof(gwin_t));
    buffer    = calloc((size_t)w * h, 4);
    g->px     = buffer;
    g->stride = w;
    g->w = g->max_w = w;
    g->h = g->max_h = h;
    g->handle       = 1;
    return g;
}

void win_close(gwin_t *w)
{
    free(w);
}

void win_present(gwin_t *w)
{
    (void)w;
    vclock += 16666667ull;
}

void win_present_rect(gwin_t *w, int x, int y, int rw, int rh)
{
    (void)x, (void)y, (void)rw, (void)rh;
    win_present(w);
}

int win_event(gwin_t *w, gevent_t *e, int timeout_ms)
{
    (void)w, (void)e, (void)timeout_ms;
    return 0;
}

void win_title(gwin_t *w, const char *title)
{
    (void)w, (void)title;
}

int win_focused(gwin_t *w)
{
    (void)w;
    return 1;
}

int win_mods(void)
{
    const char *h = getenv("OB_HOLD");
    return h != NULL && strchr(h, '_') ? MOD_SHIFT : 0;
}

/* OB_HOLD's keys are held all the way; OB_LATER's from OB_LATER_T seconds on */
int key_held(int key)
{
    const char  c = key == KEY_UP ? '^' : key == KEY_DOWN ? 'v' : key == KEY_LEFT ? '<' : key == KEY_RIGHT ? '>' : (char)key;
    const char *h = getenv("OB_HOLD"), *l = getenv("OB_LATER"), *lt = getenv("OB_LATER_T");
    if (h != NULL && strchr(h, c) != NULL) {
        return 1;
    }
    return l != NULL && lt != NULL && vclock / 1e9 > atof(lt) && strchr(l, c) != NULL;
}

uint32_t mix(uint32_t a, uint32_t b, int t)
{
    const uint32_t rb = ((a & 0xFF00FF) * (uint32_t)(256 - t) + (b & 0xFF00FF) * (uint32_t)t) >> 8;
    const uint32_t g  = ((a & 0x00FF00) * (uint32_t)(256 - t) + (b & 0x00FF00) * (uint32_t)t) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

void draw_fill_alpha(gwin_t *w, int x, int y, int rw, int rh, uint32_t color, int alpha)
{
    for (int j = y < 0 ? 0 : y; j < y + rh && j < w->h; j++) {
        for (int i = x < 0 ? 0 : x; i < x + rw && i < w->w; i++) {
            uint32_t *p = w->px + (size_t)j * w->stride + i;
            *p          = alpha >= 255 ? color : mix(*p, color, alpha);
        }
    }
}

void draw_fill(gwin_t *w, int x, int y, int rw, int rh, uint32_t color)
{
    draw_fill_alpha(w, x, y, rw, rh, color, 255);
}

void draw_rect(gwin_t *w, int x, int y, int rw, int rh, uint32_t color)
{
    draw_fill(w, x, y, rw, 1, color);
    draw_fill(w, x, y + rh - 1, rw, 1, color);
}

void draw_round(gwin_t *w, int x, int y, int rw, int rh, int r, uint32_t color, int alpha)
{
    (void)r;
    draw_fill_alpha(w, x, y, rw, rh, color, alpha);
}

void draw_line(gwin_t *w, int x0, int y0, int x1, int y1, uint32_t color)
{
    const int n = abs(x1 - x0) > abs(y1 - y0) ? abs(x1 - x0) : abs(y1 - y0);
    for (int i = 0; i <= n; i++) {
        const int x = x0 + (n ? (x1 - x0) * i / n : 0), y = y0 + (n ? (y1 - y0) * i / n : 0);
        if (x >= 0 && y >= 0 && x < w->w && y < w->h) {
            w->px[(size_t)y * w->stride + x] = color;
        }
    }
}

void draw_circle(gwin_t *w, int cx, int cy, int r, uint32_t color, int alpha)
{
    for (int j = -r; j <= r; j++) {
        for (int i = -r; i <= r; i++) {
            if (i * i + j * j <= r * r) {
                draw_fill_alpha(w, cx + i, cy + j, 1, 1, color, alpha);
            }
        }
    }
}

void draw_triangle(gwin_t *w, int x0, int y0, int x1, int y1, int x2, int y2, uint32_t color)
{
    (void)x1, (void)y1, (void)x2, (void)y2;
    draw_circle(w, x0, y0, 2, color, 255);
}

void draw_blit(gwin_t *w, int x, int y, const uint32_t *src, int sw, int sh, int sstride, int64_t key)
{
    (void)w, (void)x, (void)y, (void)src, (void)sw, (void)sh, (void)sstride, (void)key;
}

int draw_text_max(gwin_t *w, int x, int y, const char *s, int size, uint32_t color, int face, int max_w)
{
    (void)max_w, (void)face;
    /* a bar where the text would be, so a layout can be checked */
    const int n = (int)strlen(s) * size * 11 / 20;
    draw_fill_alpha(w, x, y - size * 7 / 10, n, size * 7 / 10, color, 90);
    return n;
}

int draw_text(gwin_t *w, int x, int y, const char *s, int size, uint32_t color, int face)
{
    return draw_text_max(w, x, y, s, size, color, face, 0);
}

int text_width(gwin_t *w, const char *s, int size, int face)
{
    (void)w, (void)face;
    return (int)strlen(s) * size * 11 / 20;
}

static void le32(FILE *f, uint32_t v)
{
    fputc((int)(v & 255), f), fputc((int)(v >> 8 & 255), f), fputc((int)(v >> 16 & 255), f), fputc((int)(v >> 24), f);
}

static void wav_close(void)
{
    if (wav != NULL) {
        fseek(wav, 4, SEEK_SET);
        le32(wav, (uint32_t)(36 + wav_frames * 4));
        fseek(wav, 40, SEEK_SET);
        le32(wav, (uint32_t)(wav_frames * 4));
        fclose(wav);
        wav = NULL;
    }
}

int audio_open(void)
{
    const char *p = getenv("OB_WAV");
    if (p == NULL || (wav = fopen(p, "wb")) == NULL) {
        return 0;
    }
    fwrite("RIFF\0\0\0\0WAVEfmt ", 1, 16, wav);
    le32(wav, 16);
    fputc(1, wav), fputc(0, wav), fputc(2, wav), fputc(0, wav);
    le32(wav, AUDIO_RATE);
    le32(wav, AUDIO_RATE * 4);
    fputc(4, wav), fputc(0, wav), fputc(16, wav), fputc(0, wav);
    fwrite("data\0\0\0\0", 1, 8, wav);
    atexit(wav_close);
    return 1;
}

static uint64_t played_until;

int audio_write(const int16_t *lr, int frames)
{
    if (wav == NULL) {
        return 0;
    }
    fwrite(lr, 4, (size_t)frames, wav);
    wav_frames += frames;
    return frames;
}

/* the card plays at the virtual clock's pace */
int audio_space(void)
{
    const long played = (long)(vclock / 1000000000.0 * AUDIO_RATE);
    const long queued = wav_frames - played;
    (void)played_until;
    return 96000 - (int)(queued < 0 ? 0 : queued);
}

void audio_close(void)
{
    wav_close();
}
