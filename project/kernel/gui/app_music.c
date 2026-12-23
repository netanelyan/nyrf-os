/* Music: the WAV files in ~/Music and ~/Downloads, played.
 *
 * The library is every .wav under those two folders (and any file opened
 * from Files or with `open`), by title; a file's own INFO tags name it if
 * it has them, its file name and folder if not. A song is played by a task
 * of its own: it reads the file a piece at a time where it lies, turns any
 * PCM - 8, 16, 24 or 32 bits, integer or float, one channel or several, at
 * any rate - into 48 kHz stereo, linearly interpolated, and keeps the sound
 * card's stream two seconds ahead. Seeking is a frame number: the stream is
 * flushed and the reading starts again there.
 *
 * What is heard is drawn as it is mixed, a line across the top. The record
 * turns while it plays; its label is the song's colours. Space plays and
 * pauses, Left and Right seek, N and P skip, S shuffles, R repeats; double
 * click a song, or Enter, to play it. Closing the window stops the music. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/input.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/sound.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#define TRACKS   256
#define TOP_H    252
#define HEAD_H   44
#define ROW_H    36
#define STEP     4800 /* frames made at a time: 100 ms */
#define CACHE    4096 /* source frames read at a time */

/* -- WAV ---------------------------------------------------------------------------------------- */

typedef struct {
    vfs_node_t *node;
    uint32_t    rate;
    int         channels, bits, fmt; /* fmt 1 integer PCM, 3 float */
    uint32_t    align;
    uint64_t    data_off, frames;
    char        title[96], artist[64];
} wav_t;

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

/* The INFO list's title and artist, if it has them. */
static void info_tags(const uint8_t *b, uint32_t n, wav_t *w)
{
    for (uint32_t o = 4; o + 8 <= n;) {
        const uint32_t len = le32(b + o + 4);
        if (len > n - o - 8) {
            break;
        }
        char     *dst = memcmp(b + o, "INAM", 4) == 0 ? w->title : memcmp(b + o, "IART", 4) == 0 ? w->artist : NULL;
        const int cap = dst == w->title ? (int)sizeof(w->title) : (int)sizeof(w->artist);
        if (dst != NULL && len > 0) {
            int k = 0;
            while (k < (int)len && k < cap - 1 && b[o + 8 + k] != 0) {
                dst[k] = (char)b[o + 8 + k];
                k++;
            }
            dst[k] = '\0';
        }
        o += 8 + len + (len & 1);
    }
}

static int wav_open(const char *path, wav_t *w)
{
    memset(w, 0, sizeof(*w));
    if (vfs_lookup(path, NULL, &w->node) != VFS_OK || w->node->type != VFS_FILE) {
        return 0;
    }
    uint8_t        h[40];
    const uint64_t size = w->node->size;
    if (size < 44 || vfs_read(w->node, 0, h, 12) != 12 || memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0) {
        return 0;
    }
    int      have_fmt = 0;
    uint64_t data_len = 0;
    for (uint64_t off = 12; off + 8 <= size;) {
        if (vfs_read(w->node, off, h, 8) != 8) {
            break;
        }
        const uint32_t len = le32(h + 4);
        if (memcmp(h, "fmt ", 4) == 0 && len >= 16) {
            const uint32_t k = len < 40 ? len : 40;
            if (vfs_read(w->node, off + 8, h, k) != (int64_t)k) {
                return 0;
            }
            w->fmt      = le16(h);
            w->channels = le16(h + 2);
            w->rate     = le32(h + 4);
            w->align    = le16(h + 12);
            w->bits     = le16(h + 14);
            if (w->fmt == 0xFFFE && k >= 26) {
                w->fmt = le16(h + 24); /* WAVE_FORMAT_EXTENSIBLE: the sub-format's first two bytes */
            }
            have_fmt = 1;
        } else if (memcmp(h, "data", 4) == 0) {
            w->data_off = off + 8;
            data_len    = len < size - w->data_off ? len : size - w->data_off;
        } else if (memcmp(h, "LIST", 4) == 0 && len >= 4 && len <= 8192) {
            uint8_t *b = kmalloc(len);
            if (b != NULL && vfs_read(w->node, off + 8, b, len) == (int64_t)len && memcmp(b, "INFO", 4) == 0) {
                info_tags(b, len, w);
            }
            kfree(b);
        }
        off += 8 + (uint64_t)len + (len & 1);
    }
    const int bits_ok = w->fmt == 1 ? (w->bits == 8 || w->bits == 16 || w->bits == 24 || w->bits == 32)
                                    : w->fmt == 3 && w->bits == 32;
    if (!have_fmt || !bits_ok || w->channels < 1 || w->channels > 8 || w->rate < 4000 || w->rate > 192000 ||
        w->align != (uint32_t)(w->channels * w->bits / 8) || w->data_off == 0) {
        return 0;
    }
    w->frames = data_len / w->align;
    return w->frames > 0;
}

/* A float sample's bits, as 16-bit: sign, exponent and mantissa by hand, with no FPU. */
static int16_t float16(uint32_t u)
{
    const int exp = (int)(u >> 23 & 255);
    if (exp < 112) {
        return 0;
    }
    int32_t v = exp >= 127 ? 32767 : (int32_t)(((u & 0x7FFFFF) | 0x800000) >> (135 - exp + 0));
    v         = v > 32767 ? 32767 : v;
    return (int16_t)(u >> 31 ? -v : v);
}

static int16_t sample16(const uint8_t *p, const wav_t *w)
{
    switch (w->bits) {
    case 8: return (int16_t)((p[0] - 128) << 8);
    case 16: return (int16_t)le16(p);
    case 24: return (int16_t)le16(p + 1);
    default: return w->fmt == 3 ? float16(le32(p)) : (int16_t)le16(p + 2);
    }
}

/* -- the player, a task of its own ------------------------------------------------------------- */

enum { P_IDLE, P_PLAYING, P_ENDED, P_ERROR };

typedef struct {
    /* Asked by the window. */
    volatile int      quit;
    volatile uint32_t gen; /* one more for each new song: path is it */
    char              path[VFS_PATH_MAX];
    volatile int64_t  seek; /* a source frame to go to, or -1 */
    /* Told by the player. */
    volatile uint32_t at_gen;
    volatile int      state;
    volatile uint64_t base; /* the source frame the stream started from */
    volatile uint32_t rate;
    volatile uint64_t frames;
    volatile int      done;
} player_t;

static void nap(int ms)
{
    const uint64_t t = timer_ms_to_ticks((uint64_t)ms);
    sched_sleep(t > 0 ? t : 1);
}

static void player_main(void *arg)
{
    player_t *p     = arg;
    int16_t  *out   = kmalloc(STEP * 4);
    int16_t  *cache = kmalloc(CACHE * 4);
    uint8_t  *raw   = kmalloc(CACHE * 32);
    wav_t     wav;
    int       open = 0;
    uint32_t  gen = 0, cn = 0;
    uint64_t  pos16 = 0, written = 0, cbase = 0, step = 65536;
    char      path[VFS_PATH_MAX];
    if (out == NULL || cache == NULL || raw == NULL) {
        p->state = P_ERROR;
    }
    while (!p->quit && out != NULL && cache != NULL && raw != NULL) {
        if (p->gen != gen) {
            sched_preempt_disable();
            gen = p->gen;
            memcpy(path, p->path, sizeof(path));
            sched_preempt_enable();
            open = wav_open(path, &wav);
            cn   = 0;
            sched_preempt_disable();
            sound_stream_flush();
            written   = 0;
            pos16     = 0;
            p->base   = 0;
            p->rate   = open ? wav.rate : 0;
            p->frames = open ? wav.frames : 0;
            p->seek   = -1;
            p->state  = open ? P_PLAYING : P_ERROR;
            p->at_gen = gen;
            sched_preempt_enable();
            step = open ? ((uint64_t)wav.rate << 16) / SOUND_RATE : 65536;
        }
        if (open && p->seek >= 0) {
            int64_t s = p->seek;
            s         = s < 0 ? 0 : (uint64_t)s >= wav.frames ? (int64_t)wav.frames - 1 : s;
            sched_preempt_disable();
            p->seek = -1;
            sound_stream_flush();
            written  = 0;
            pos16    = (uint64_t)s << 16;
            p->base  = (uint64_t)s;
            p->state = P_PLAYING;
            sched_preempt_enable();
        }
        if (!open || p->state != P_PLAYING) {
            nap(20);
            continue;
        }
        if ((pos16 >> 16) >= wav.frames) {
            if (sound_stream_played() >= written) {
                p->state = P_ENDED; /* every frame heard */
            }
            nap(10);
            continue;
        }
        const uint32_t space = sound_stream_space();
        if (space < STEP / 2) {
            nap(10);
            continue;
        }
        const uint32_t n = space < STEP ? space : STEP;
        uint32_t       k = 0;
        for (; k < n; k++) {
            const uint64_t i = pos16 >> 16;
            if (i >= wav.frames) {
                break;
            }
            if (i < cbase || i >= cbase + cn || (i + 1 < wav.frames && i + 1 >= cbase + cn)) {
                /* The next piece of the file, from frame i. */
                const uint64_t want = wav.frames - i < CACHE ? wav.frames - i : CACHE;
                const int64_t  got  = vfs_read(wav.node, wav.data_off + i * wav.align, raw, want * wav.align);
                cbase               = i;
                cn                  = got > 0 ? (uint32_t)((uint64_t)got / wav.align) : 0;
                if (cn == 0) {
                    pos16 = wav.frames << 16; /* the file ended early: the song does */
                    break;
                }
                for (uint32_t f = 0; f < cn; f++) {
                    const uint8_t *s = raw + f * wav.align;
                    cache[f * 2]     = sample16(s, &wav);
                    cache[f * 2 + 1] = wav.channels > 1 ? sample16(s + wav.bits / 8, &wav) : cache[f * 2];
                }
            }
            const uint32_t a    = (uint32_t)(i - cbase);
            const uint32_t b    = i + 1 < cbase + cn ? a + 1 : a;
            const int32_t  frac = (int32_t)(pos16 & 0xFFFF);
            for (int c = 0; c < 2; c++) {
                const int32_t x = cache[a * 2 + c], y = cache[b * 2 + c];
                out[k * 2 + c]  = (int16_t)(x + (((y - x) * frac) >> 16));
            }
            pos16 += step;
        }
        written += sound_stream_write(out, k);
    }
    kfree(out);
    kfree(cache);
    kfree(raw);
    sound_stream_close();
    p->done = 1;
    sched_exit();
}

/* -- the library ---------------------------------------------------------------------------------- */

typedef struct {
    char     path[VFS_PATH_MAX];
    char     title[96], artist[64];
    uint32_t secs;
} track_t;

typedef struct {
    track_t  *t;
    int       n;
    int       cur, sel, scroll; /* cur: the one playing, -1 if none */
    player_t *pl;
    int       stream, paused, shuffle, repeat;
    uint32_t  gen;
    int       drag;     /* 1 the progress bar, 2 the volume */
    int       drag_val; /* where the drag is, in 1/1000 */
    int       hover;
    uint64_t  vfs_gen, scanned_ms;
    uint32_t  lcg;
    char      extra[8][VFS_PATH_MAX]; /* opened from elsewhere: kept in the library too */
    int       nextra;
} mu_t;

static mu_t *M(const window_t *w)
{
    return (mu_t *)w->priv;
}

static window_t *music_win; /* the one window, while it is open: the top bar asks it */

int music_handles(const char *name)
{
    const size_t n = strlen(name);
    if (n < 5) {
        return 0;
    }
    const char *e = name + n - 4;
    return e[0] == '.' && (e[1] | 32) == 'w' && (e[2] | 32) == 'a' && (e[3] | 32) == 'v';
}

static int lower_cmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        const int x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a, y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (x != y || x == 0) {
            return x - y;
        }
    }
}

static void add_track(mu_t *m, const char *path)
{
    for (int i = 0; i < m->n; i++) {
        if (strcmp(m->t[i].path, path) == 0) {
            return;
        }
    }
    wav_t w;
    if (m->n == TRACKS || !wav_open(path, &w)) {
        return;
    }
    track_t *t = &m->t[m->n++];
    ksnprintf(t->path, sizeof(t->path), "%s", path);
    t->secs = (uint32_t)(w.frames / w.rate);
    if (w.title[0] != '\0') {
        ksnprintf(t->title, sizeof(t->title), "%s", w.title);
    } else {
        /* The file's name, without .wav, and with _ as spaces. */
        const char *base = strrchr(path, '/') != NULL ? strrchr(path, '/') + 1 : path;
        ksnprintf(t->title, sizeof(t->title), "%.*s", (int)(strlen(base) - 4), base);
        for (char *c = t->title; *c != '\0'; c++) {
            *c = *c == '_' ? ' ' : *c;
        }
    }
    if (w.artist[0] != '\0') {
        ksnprintf(t->artist, sizeof(t->artist), "%s", w.artist);
    } else {
        /* The folder it is in, unless that is Music or Downloads itself. */
        char dir[VFS_PATH_MAX];
        ksnprintf(dir, sizeof(dir), "%s", path);
        char *slash = strrchr(dir, '/');
        if (slash != NULL) {
            *slash            = '\0';
            const char *folder = strrchr(dir, '/') != NULL ? strrchr(dir, '/') + 1 : dir;
            ksnprintf(t->artist, sizeof(t->artist), "%s",
                      strcmp(folder, "Music") == 0 || strcmp(folder, "Downloads") == 0 ? "" : folder);
        }
    }
}

static void scan_dir(mu_t *m, const char *dir, int depth)
{
    vfs_node_t  *d;
    vfs_dirent_t e;
    if (vfs_lookup(dir, NULL, &d) != VFS_OK || d->type != VFS_DIR) {
        return;
    }
    for (uint64_t i = 0; m->n < TRACKS && vfs_readdir(d, i, &e) > 0; i++) {
        if (e.name[0] == '.') {
            continue;
        }
        char path[VFS_PATH_MAX];
        ksnprintf(path, sizeof(path), "%s/%s", dir, e.name);
        if (e.type == VFS_DIR && depth < 2) {
            scan_dir(m, path, depth + 1);
        } else if (e.type == VFS_FILE && music_handles(e.name)) {
            add_track(m, path);
        }
    }
}

static void rescan(mu_t *m)
{
    char playing[VFS_PATH_MAX] = "", selected[VFS_PATH_MAX] = "";
    if (m->cur >= 0) {
        ksnprintf(playing, sizeof(playing), "%s", m->t[m->cur].path);
    }
    if (m->sel >= 0 && m->sel < m->n) {
        ksnprintf(selected, sizeof(selected), "%s", m->t[m->sel].path);
    }
    m->n = 0;
    scan_dir(m, NYSH_HOME "/Music", 0);
    scan_dir(m, NYSH_HOME "/Downloads", 0);
    for (int i = 0; i < m->nextra; i++) {
        add_track(m, m->extra[i]);
    }
    /* By title; a few hundred at most, so insertion will do. */
    for (int i = 1; i < m->n; i++) {
        track_t t = m->t[i];
        int     j = i - 1;
        while (j >= 0 && lower_cmp(m->t[j].title, t.title) > 0) {
            m->t[j + 1] = m->t[j];
            j--;
        }
        m->t[j + 1] = t;
    }
    m->cur = -1;
    m->sel = m->n > 0 ? 0 : -1;
    for (int i = 0; i < m->n; i++) {
        if (strcmp(m->t[i].path, playing) == 0) {
            m->cur = i;
        }
        if (strcmp(m->t[i].path, selected) == 0) {
            m->sel = i;
        }
    }
    m->vfs_gen = vfs_generation();
}

/* -- playing ---------------------------------------------------------------------------------------- */

static void play(window_t *w, int i)
{
    mu_t *m = M(w);
    if (i < 0 || i >= m->n) {
        return;
    }
    if (!m->stream) {
        m->stream = sound_stream_open();
        if (!m->stream) {
            gui_notify("Music", sound_available() ? "Something else is playing." : "There is no sound card to play through.");
            return;
        }
    }
    if (m->pl == NULL) {
        player_t *p = kzalloc(sizeof(player_t));
        if (p == NULL) {
            return;
        }
        p->seek = -1;
        if (sched_create("music", player_main, p, SCHED_PRIO_HIGH) < 0) {
            kfree(p);
            return;
        }
        m->pl = p;
    }
    sched_preempt_disable();
    ksnprintf(m->pl->path, sizeof(m->pl->path), "%s", m->t[i].path);
    m->pl->gen = ++m->gen;
    sched_preempt_enable();
    m->cur    = i;
    m->sel    = i;
    m->paused = 0;
    sound_stream_pause(0);
    gui_set_title(w, m->t[i].title);
    gui_redraw(w);
}

static void toggle(window_t *w)
{
    mu_t *m = M(w);
    if (m->cur < 0) {
        play(w, m->sel >= 0 ? m->sel : 0);
        return;
    }
    if (m->pl != NULL && m->pl->state == P_ENDED) {
        play(w, m->cur);
        return;
    }
    m->paused = !m->paused;
    sound_stream_pause(m->paused);
    gui_redraw(w);
}

static int next_index(mu_t *m, int dir)
{
    if (m->n == 0) {
        return -1;
    }
    if (m->shuffle && m->n > 1) {
        m->lcg   = m->lcg * 1103515245u + 12345u;
        int pick = (int)((m->lcg >> 8) % (uint32_t)(m->n - 1));
        return pick >= m->cur ? pick + 1 : pick;
    }
    return ((m->cur < 0 ? 0 : m->cur) + dir + m->n) % m->n;
}

/* Where the song is, in source frames: where the stream began, and what has been heard since. */
static uint64_t position(const mu_t *m)
{
    const player_t *p = m->pl;
    if (p == NULL || p->at_gen != m->gen || p->rate == 0) {
        return 0;
    }
    const uint64_t at = p->base + sound_stream_played() * p->rate / SOUND_RATE;
    return at < p->frames ? at : p->frames;
}

/* -- drawing -------------------------------------------------------------------------------------- */

static int32_t segs[1024][4];
static int32_t scope_segs[8192][4]; /* a stroke is a dozen edges or more: the line is 128 of them */

static const uint32_t hues[8][2] = { { 0xff6b6b, 0x8e2de2 }, { 0xf7971e, 0xffd200 }, { 0x00c6ff, 0x0072ff },
                                     { 0x43e97b, 0x38f9d7 }, { 0xfa709a, 0xfee140 }, { 0x667eea, 0x764ba2 },
                                     { 0xff9a9e, 0xf6416c }, { 0x30cfd0, 0x330867 } };

static const uint32_t *hue_of(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s != '\0'; s++) {
        h = (h ^ (uint8_t)*s) * 16777619u;
    }
    return hues[h % 8];
}

static uint32_t mix(uint32_t a, uint32_t b, int t) /* t/256 of b */
{
    uint32_t out = 0;
    for (int sh = 0; sh < 24; sh += 8) {
        const int x = (int)(a >> sh & 255), y = (int)(b >> sh & 255);
        out |= (uint32_t)(x + (y - x) * t / 256) << sh;
    }
    return out;
}

static uint32_t top_color(const mu_t *m)
{
    const uint32_t *h = hue_of(m->cur >= 0 ? m->t[m->cur].title : "nyrf");
    return mix(h[0], 0x0e0f14, 196);
}

static void hole(path_t *p, int32_t cx, int32_t cy, int32_t r)
{
    const int32_t k = (int32_t)((int64_t)r * 1131 / 2048);
    path_move(p, cx + r, cy);
    path_cubic(p, cx + r, cy - k, cx + k, cy - r, cx, cy - r);
    path_cubic(p, cx - k, cy - r, cx - r, cy - k, cx - r, cy);
    path_cubic(p, cx - r, cy + k, cx - k, cy + r, cx, cy + r);
    path_cubic(p, cx + k, cy + r, cx + r, cy + k, cx + r, cy);
    path_close(p);
}

static const int8_t cos16[16] = { 100, 92, 71, 38, 0, -38, -71, -92, -100, -92, -71, -38, 0, 38, 71, 92 };

/* A record: grooves, a label in the song's colours, its first letter, and a
 * mark on the label that goes round while it plays. */
static void record(canvas_t *c, int cx, int cy, int r, const char *title, int turn)
{
    const uint32_t *h = hue_of(title);
    path_t          p;
    gfx_circle(c, FX(cx), FX(cy + 6), FX(r + 3), gfx_rgba(0x000000, 80));
    gfx_circle(c, FX(cx), FX(cy), FX(r), GFX_RGB(0x121318));
    for (int g = r - 5, i = 0; g > r * 40 / 100; g -= 4, i++) {
        path_init(&p, segs, 1024);
        path_circle(&p, FX(cx), FX(cy), FX(g));
        hole(&p, FX(cx), FX(cy), FX(g) - 200);
        path_fill(c, &p, gfx_rgba(0xFFFFFF, i % 3 == 0 ? 22 : 11));
    }
    const int lr = r * 36 / 100;
    path_init(&p, segs, 1024);
    path_circle(&p, FX(cx), FX(cy), FX(lr));
    path_fill_gradient(c, &p, GFX_RGB(h[0]), GFX_RGB(h[1]));
    /* A ring printed on the label, and a mark that goes round with it. */
    path_init(&p, segs, 1024);
    path_circle(&p, FX(cx), FX(cy), FX(lr * 62 / 100));
    hole(&p, FX(cx), FX(cy), FX(lr * 62 / 100) - 300);
    path_fill(c, &p, gfx_rgba(0xFFFFFF, 70));
    const int k = turn & 15, mr = lr * 80 / 100;
    const int mx = cx + cos16[k] * mr / 100, my = cy + cos16[(k + 12) & 15] * mr / 100;
    gfx_circle(c, FX(mx), FX(my), FX(4), gfx_rgba(0xFFFFFF, 200));
    gfx_circle(c, FX(cx), FX(cy), FX(9), gfx_rgba(0x000000, 60));
    gfx_circle(c, FX(cx), FX(cy), FX(5), GFX_RGB(0x121318));
}

enum { H_NONE, H_SHUFFLE, H_PREV, H_PLAY, H_NEXT, H_REPEAT, H_BAR, H_VOL };

static int ctl_x(const window_t *w)
{
    (void)w;
    return 252;
}

static rect_t hit_rect(const window_t *w, int k)
{
    const int x0 = ctl_x(w), cw = w->content->w, cy = 218;
    switch (k) {
    case H_SHUFFLE: return rect_make(x0 - 4, cy - 16, 32, 32);
    case H_PREV: return rect_make(x0 + 42, cy - 18, 36, 36);
    case H_PLAY: return rect_make(x0 + 90, cy - 24, 48, 48);
    case H_NEXT: return rect_make(x0 + 150, cy - 18, 36, 36);
    case H_REPEAT: return rect_make(x0 + 198, cy - 16, 32, 32);
    case H_BAR: return rect_make(x0, 166, cw - 28 - x0, 20);
    case H_VOL: return rect_make(cw - 28 - 120, cy - 10, 120, 20);
    default: return rect_make(0, 0, 0, 0);
    }
}

static void tri(path_t *p, int x0, int y0, int x1, int y1, int x2, int y2)
{
    path_move(p, FX(x0), FX(y0));
    path_line(p, FX(x1), FX(y1));
    path_line(p, FX(x2), FX(y2));
    path_close(p);
}

static void controls(window_t *w, canvas_t *c, const mu_t *m)
{
    path_t          p;
    const rect_t    pr = hit_rect(w, H_PLAY);
    const int       pcx = pr.x + pr.w / 2, pcy = pr.y + pr.h / 2;
    const int       playing = m->cur >= 0 && !m->paused && m->pl != NULL && m->pl->state == P_PLAYING;
    const uint32_t  on = GFX_RGB(0xFFFFFF), off = gfx_rgba(0xFFFFFF, 150);
    gfx_circle(c, FX(pcx), FX(pcy), FX(24), GFX_RGB(0xFFFFFF));
    path_init(&p, segs, 1024);
    if (playing) {
        path_rrect(&p, FX(pcx - 8), FX(pcy - 9), FX(5), FX(18), FX(1));
        path_rrect(&p, FX(pcx + 3), FX(pcy - 9), FX(5), FX(18), FX(1));
    } else {
        tri(&p, pcx - 6, pcy - 10, pcx + 11, pcy, pcx - 6, pcy + 10);
    }
    path_fill(c, &p, GFX_RGB(top_color(m)));
    /* Back and on: a bar and a triangle each. */
    const rect_t br = hit_rect(w, H_PREV), nr = hit_rect(w, H_NEXT);
    const int    by = br.y + br.h / 2, bx = br.x + br.w / 2, nx = nr.x + nr.w / 2;
    path_init(&p, segs, 1024);
    path_rrect(&p, FX(bx - 9), FX(by - 8), FX(3), FX(16), FX(1));
    tri(&p, bx + 8, by - 8, bx - 5, by, bx + 8, by + 8);
    path_rrect(&p, FX(nx + 6), FX(by - 8), FX(3), FX(16), FX(1));
    tri(&p, nx - 8, by - 8, nx + 5, by, nx - 8, by + 8);
    path_fill(c, &p, m->hover == H_PREV || m->hover == H_NEXT ? on : gfx_rgba(0xFFFFFF, 225));
    /* Shuffle: two crossing paths; repeat: a loop. Lit when on. */
    const rect_t sr = hit_rect(w, H_SHUFFLE), rr = hit_rect(w, H_REPEAT);
    const int    sx = sr.x + sr.w / 2, sy = sr.y + sr.h / 2, rx = rr.x + rr.w / 2;
    path_init(&p, segs, 1024);
    path_stroke(&p, FX(sx - 8), FX(sy - 5), FX(sx + 6), FX(sy + 5), 400);
    path_stroke(&p, FX(sx - 8), FX(sy + 5), FX(sx + 6), FX(sy - 5), 400);
    tri(&p, sx + 4, sy - 9, sx + 10, sy - 5, sx + 4, sy - 1);
    tri(&p, sx + 4, sy + 1, sx + 10, sy + 5, sx + 4, sy + 9);
    path_fill(c, &p, m->shuffle ? GFX_RGB(ui_accent) : off);
    gfx_rrect_stroke(c, rx - 9, sy - 6, 18, 12, 5, m->repeat ? GFX_RGB(ui_accent) : off);
    gfx_rrect_stroke(c, rx - 8, sy - 5, 16, 10, 4, m->repeat ? GFX_RGB(ui_accent) : off);
    path_init(&p, segs, 1024);
    tri(&p, rx + 1, sy - 10, rx + 6, sy - 6, rx + 1, sy - 2);
    path_fill(c, &p, m->repeat ? GFX_RGB(ui_accent) : off);
    if (m->shuffle) {
        gfx_circle(c, FX(sx), FX(sy + 14), FX(2), GFX_RGB(ui_accent));
    }
    if (m->repeat) {
        gfx_circle(c, FX(rx), FX(sy + 14), FX(2), GFX_RGB(ui_accent));
    }
    /* The volume: a speaker, and how loud on a line. */
    const rect_t vr  = hit_rect(w, H_VOL);
    const int    vol = m->drag == 2 ? m->drag_val / 10 : sound_volume();
    const int    vy  = vr.y + vr.h / 2;
    path_init(&p, segs, 1024);
    path_rrect(&p, FX(vr.x - 26), FX(vy - 3), FX(5), FX(7), FX(1));
    tri(&p, vr.x - 23, vy - 1, vr.x - 15, vy - 8, vr.x - 15, vy + 9);
    path_fill(c, &p, off);
    gfx_rrect(c, vr.x, vy - 2, vr.w, 4, 2, gfx_rgba(0xFFFFFF, 50));
    gfx_rrect(c, vr.x, vy - 2, vr.w * vol / 100, 4, 2, GFX_RGB(0xFFFFFF));
    gfx_circle(c, FX(vr.x + vr.w * vol / 100), FX(vy), FX(m->hover == H_VOL || m->drag == 2 ? 7 : 5), GFX_RGB(0xFFFFFF));
}

static void clock(char *out, size_t cap, uint64_t secs)
{
    ksnprintf(out, cap, "%lu:%02lu", (unsigned long)(secs / 60), (unsigned long)(secs % 60));
}

static void w_draw(window_t *w, canvas_t *c)
{
    mu_t     *m  = M(w);
    const int cw = w->content->w, ch = w->content->h;
    if (m == NULL) {
        return;
    }
    const track_t *t   = m->cur >= 0 ? &m->t[m->cur] : NULL;
    const uint32_t top = top_color(m);
    gfx_gradient(c, 0, 0, cw, TOP_H, GFX_RGB(top), GFX_RGB(mix(top, 0x0b0c10, 120)));
    record(c, 28 + 96, 26 + 96, 96, t != NULL ? t->title : "nyrf", (int)(timer_now_ns() / 120000000ull));

    const int x0 = ctl_x(w), x1 = cw - 28;
    const player_t *p = m->pl;
    const int playing = t != NULL && !m->paused && p != NULL && p->state == P_PLAYING;
    text_draw(c, face_bold, 11, x0, 46, gfx_rgba(0xFFFFFF, 160),
              t == NULL ? "NOTHING PLAYING" : p != NULL && p->state == P_ERROR ? "CANNOT PLAY THIS FILE" : m->paused ? "PAUSED" : "NOW PLAYING");
    text_draw_ex(c, face_bold, 24, x0, 78, GFX_RGB(0xFFFFFF), t != NULL ? t->title : "Music", 0, x1 - x0);
    text_draw_ex(c, face_regular, 14, x0, 100, gfx_rgba(0xFFFFFF, 190),
                 t != NULL ? (t->artist[0] != '\0' ? t->artist : "Unknown artist")
                           : (m->n > 0 ? "Double click a song to play it." : "No songs yet."),
                 0, x1 - x0);

    /* What is heard, as a line: the last frames mixed. */
    {
        static int16_t s[512];
        const int      n = playing ? sound_scope(s, 512) : 0;
        int            peak = 1;
        for (int i = 0; i < n; i++) {
            const int a = s[i] < 0 ? -s[i] : s[i];
            peak        = a > peak ? a : peak;
        }
        /* Scaled to what is shown, so quiet music draws as large as loud. */
        const int scale = peak > 1500 ? peak : 1500;
        const int sy = 136, amp = 22, pts = 128;
        path_t    pp;
        path_init(&pp, scope_segs, 8192);
        int32_t px = FX(x0), py = FX(sy);
        for (int i = 1; i <= pts; i++) {
            int v = 0;
            if (n > 0) {
                for (int j = 0; j < 4; j++) {
                    v += s[((i - 1) * 4 + j) % 512];
                }
                v /= 4;
            }
            const int32_t qx = FX(x0) + (int32_t)((int64_t)FX(x1 - x0) * i / pts);
            const int32_t qy = FX(sy) - (int32_t)((int64_t)v * FX(amp) * 9 / (10 * scale));
            path_stroke(&pp, px, py, qx, qy, 420);
            px = qx, py = qy;
        }
        path_fill(c, &pp, playing ? gfx_rgba(0xFFFFFF, 215) : gfx_rgba(0xFFFFFF, 60));
    }

    /* Where in the song, and how long it is. */
    const rect_t   bar   = hit_rect(w, H_BAR);
    const uint64_t total = p != NULL && t != NULL && p->at_gen == m->gen ? p->frames : 0;
    const uint64_t at    = position(m);
    int            frac  = total > 0 ? (int)(at * 1000 / total) : 0;
    frac                 = m->drag == 1 ? m->drag_val : frac;
    const int by         = bar.y + bar.h / 2;
    gfx_rrect(c, bar.x, by - 2, bar.w, 4, 2, gfx_rgba(0xFFFFFF, 50));
    gfx_rrect(c, bar.x, by - 2, bar.w * frac / 1000, 4, 2, GFX_RGB(0xFFFFFF));
    if (m->hover == H_BAR || m->drag == 1) {
        gfx_circle(c, FX(bar.x + bar.w * frac / 1000), FX(by), FX(6), GFX_RGB(0xFFFFFF));
    }
    char a[16], b[16];
    const uint32_t rate = p != NULL && p->rate > 0 ? p->rate : 1;
    clock(a, sizeof(a), total > 0 ? (uint64_t)frac * total / 1000 / rate : 0);
    clock(b, sizeof(b), total > 0 ? total / rate : t != NULL ? t->secs : 0);
    text_draw(c, face_regular, 11, bar.x, by + 20, gfx_rgba(0xFFFFFF, 170), a);
    text_draw_right(c, face_regular, 11, bar.x + bar.w, by + 20, gfx_rgba(0xFFFFFF, 170), b);
    controls(w, c, m);

    /* The library. */
    gfx_fill(c, 0, TOP_H, cw, ch - TOP_H, GFX_RGB(UI_WINDOW));
    text_draw(c, face_bold, 15, 24, TOP_H + 28, GFX_RGB(UI_TEXT), "Library");
    char line[96];
    ksnprintf(line, sizeof(line), "%d song%s  \xC2\xB7  ~/Music and ~/Downloads", m->n, m->n == 1 ? "" : "s");
    text_draw(c, face_regular, 12, 24 + text_width(face_bold, 15, "Library") + 12, TOP_H + 28, GFX_RGB(UI_TEXT3), line);
    gfx_fill(c, 24, TOP_H + HEAD_H - 1, cw - 48, 1, GFX_RGB(UI_LINE));
    if (m->n == 0) {
        text_draw_centered(c, face_bold, 16, cw / 2, TOP_H + (ch - TOP_H) / 2, GFX_RGB(UI_TEXT2), "No music yet");
        text_draw_centered(c, face_regular, 13, cw / 2, TOP_H + (ch - TOP_H) / 2 + 24, GFX_RGB(UI_TEXT3),
                           "Put .wav files in ~/Music or ~/Downloads, or open one from Files.");
        return;
    }
    canvas_t  lc   = canvas_sub(c, 0, TOP_H + HEAD_H, cw, ch - TOP_H - HEAD_H);
    const int rows = (ch - TOP_H - HEAD_H) / ROW_H + 2;
    for (int r = 0; r < rows; r++) {
        const int i = m->scroll / ROW_H + r;
        if (i >= m->n) {
            break;
        }
        const int      y  = i * ROW_H - m->scroll;
        const track_t *tr = &m->t[i];
        if (i == m->sel) {
            gfx_rrect(&lc, 12, y + 2, cw - 24, ROW_H - 4, 8, GFX_RGB(UI_HOVER));
        }
        const int      now = i == m->cur;
        const uint32_t ink = now ? ui_accent : UI_TEXT;
        if (now && playing) {
            /* Three bars, rising and falling. */
            const uint64_t ms = timer_now_ns() / 1000000;
            for (int k = 0; k < 3; k++) {
                const int hgt = 4 + (int)((ms / 90 + (uint64_t)k * 5) % 10);
                gfx_rrect(&lc, 28 + k * 5, y + ROW_H / 2 + 7 - hgt, 3, hgt, 1, GFX_RGB(ui_accent));
            }
        } else {
            ksnprintf(line, sizeof(line), "%d", i + 1);
            text_draw_right(&lc, face_regular, 12, 44, y + ROW_H / 2 + 5, GFX_RGB(now ? ui_accent : UI_TEXT3), line);
        }
        gfx_circle(&lc, FX(72), FX(y + ROW_H / 2), FX(11), GFX_RGB(hue_of(tr->title)[0]));
        const int tw = (cw - 120) / 2;
        text_draw_ex(&lc, now ? face_bold : face_regular, 13, 94, y + ROW_H / 2 + 5, GFX_RGB(ink), tr->title, 0, tw - 12);
        text_draw_ex(&lc, face_regular, 13, 94 + tw, y + ROW_H / 2 + 5, GFX_RGB(UI_TEXT2), tr->artist, 0, tw - 80);
        clock(line, sizeof(line), tr->secs);
        text_draw_right(&lc, face_regular, 12, cw - 32, y + ROW_H / 2 + 5, GFX_RGB(UI_TEXT3), line);
    }
}

/* -- input ------------------------------------------------------------------------------------------ */

static int hit(window_t *w, int x, int y)
{
    for (int k = H_SHUFFLE; k <= H_VOL; k++) {
        if (rect_contains(hit_rect(w, k), x, y)) {
            return k;
        }
    }
    return H_NONE;
}

static int along(const rect_t r, int x)
{
    const int v = (x - r.x) * 1000 / (r.w > 0 ? r.w : 1);
    return v < 0 ? 0 : v > 1000 ? 1000 : v;
}

static void seek_frac(window_t *w, int frac)
{
    mu_t *m = M(w);
    if (m->pl != NULL && m->pl->at_gen == m->gen && m->pl->frames > 0) {
        m->pl->seek = (int64_t)(m->pl->frames * (uint64_t)frac / 1000);
    }
}

static void seek_by(window_t *w, int secs)
{
    mu_t *m = M(w);
    if (m->pl == NULL || m->pl->at_gen != m->gen || m->pl->rate == 0) {
        return;
    }
    int64_t to  = (int64_t)position(m) + (int64_t)secs * m->pl->rate;
    m->pl->seek = to < 0 ? 0 : to;
}

static void keep_visible(window_t *w)
{
    mu_t     *m = M(w);
    const int h = w->content->h - TOP_H - HEAD_H;
    if (m->sel * ROW_H < m->scroll) {
        m->scroll = m->sel * ROW_H;
    } else if ((m->sel + 1) * ROW_H > m->scroll + h) {
        m->scroll = (m->sel + 1) * ROW_H - h;
    }
}

static void w_event(window_t *w, const gui_event_t *e)
{
    mu_t *m = M(w);
    if (m == NULL) {
        return;
    }
    switch (e->type) {
    case GUI_MOUSE_DOWN: {
        const int k = hit(w, e->x, e->y);
        switch (k) {
        case H_PLAY: toggle(w); break;
        case H_PREV:
            /* Into the song: back to its start. At its start: the one before. */
            if (m->cur >= 0 && m->pl != NULL && m->pl->rate > 0 && position(m) > 3 * (uint64_t)m->pl->rate) {
                m->pl->seek = 0;
            } else {
                play(w, next_index(m, -1));
            }
            break;
        case H_NEXT: play(w, next_index(m, 1)); break;
        case H_SHUFFLE: m->shuffle = !m->shuffle; break;
        case H_REPEAT: m->repeat = !m->repeat; break;
        case H_BAR:
        case H_VOL:
            m->drag     = k == H_BAR ? 1 : 2;
            m->drag_val = along(hit_rect(w, k), e->x);
            if (m->drag == 2) {
                sound_set_volume(m->drag_val / 10);
            }
            break;
        default:
            if (e->y >= TOP_H + HEAD_H) {
                const int i = (e->y - TOP_H - HEAD_H + m->scroll) / ROW_H;
                if (i >= 0 && i < m->n) {
                    m->sel = i;
                    if (e->clicks >= 2) {
                        play(w, i);
                    }
                }
            }
            break;
        }
        gui_redraw(w);
        break;
    }
    case GUI_MOUSE_MOVE: {
        if (m->drag != 0) {
            m->drag_val = along(hit_rect(w, m->drag == 1 ? H_BAR : H_VOL), e->x);
            if (m->drag == 2) {
                sound_set_volume(m->drag_val / 10);
            }
            gui_redraw(w);
            break;
        }
        const int k = hit(w, e->x, e->y);
        if (k != m->hover) {
            m->hover = k;
            gui_redraw(w);
        }
        break;
    }
    case GUI_MOUSE_UP:
        if (m->drag == 1) {
            seek_frac(w, m->drag_val);
        }
        m->drag = 0;
        gui_redraw(w);
        break;
    case GUI_LEAVE:
        m->hover = H_NONE;
        gui_redraw(w);
        break;
    case GUI_WHEEL: {
        const int max = m->n * ROW_H - (w->content->h - TOP_H - HEAD_H);
        m->scroll += e->wheel * ROW_H;
        m->scroll = m->scroll > max ? max : m->scroll;
        m->scroll = m->scroll < 0 ? 0 : m->scroll;
        gui_redraw(w);
        break;
    }
    case GUI_KEY: {
        const uint16_t k = e->key;
        if (k == ' ') {
            toggle(w);
        } else if (k == '\n') {
            play(w, m->sel);
        } else if (k == KEY_LEFT || k == KEY_RIGHT) {
            seek_by(w, (k == KEY_LEFT ? -1 : 1) * ((e->mods & MOD_SHIFT) ? 30 : 5));
        } else if (k == KEY_UP || k == KEY_DOWN) {
            if (m->n > 0) {
                m->sel = m->sel + (k == KEY_UP ? -1 : 1);
                m->sel = m->sel < 0 ? 0 : m->sel >= m->n ? m->n - 1 : m->sel;
                keep_visible(w);
            }
        } else if (k == 'n' || k == 'N') {
            play(w, next_index(m, 1));
        } else if (k == 'p' || k == 'P') {
            play(w, next_index(m, -1));
        } else if (k == 's' || k == 'S') {
            m->shuffle = !m->shuffle;
        } else if (k == 'r' || k == 'R') {
            m->repeat = !m->repeat;
        } else if (k == '+' || k == '=' || k == '-') {
            sound_set_volume(sound_volume() + (k == '-' ? -10 : 10));
        }
        gui_redraw(w);
        break;
    }
    default: break;
    }
}

static void w_tick(window_t *w)
{
    mu_t *m = M(w);
    if (m == NULL) {
        return;
    }
    const uint32_t top = top_color(m);
    if (w->title_bg != top) {
        w->title_bg = top;
        gui_damage(rect_make(w->frame.x, w->frame.y, w->frame.w, TITLE_H));
    }
    const uint64_t ms = timer_now_ns() / 1000000;
    if (ms - m->scanned_ms > 2000) {
        m->scanned_ms = ms;
        if (vfs_generation() != m->vfs_gen) {
            rescan(m);
            gui_redraw(w);
        }
    }
    player_t *p = m->pl;
    if (p != NULL && p->at_gen == m->gen && p->state == P_ENDED && !m->paused) {
        /* The song is over: the next, this one again, or stop at the end of the list. */
        if (m->repeat && !m->shuffle) {
            play(w, m->cur);
        } else if (m->shuffle || m->cur + 1 < m->n) {
            play(w, next_index(m, 1));
        } else {
            p->state = P_IDLE;
            m->cur   = -1;
            gui_set_title(w, "Music");
        }
        gui_redraw(w);
    }
    if (m->cur >= 0 && !m->paused) {
        gui_redraw(w); /* the line, the record, the time */
    }
}

static void w_open(window_t *w)
{
    mu_t *m = kzalloc(sizeof(mu_t));
    if (m != NULL) {
        m->t = kzalloc(sizeof(track_t) * TRACKS);
        if (m->t == NULL) {
            kfree(m);
            m = NULL;
        }
    }
    w->priv = m;
    if (m == NULL) {
        return;
    }
    m->cur      = -1;
    m->lcg      = (uint32_t)timer_now_ns();
    music_win   = w;
    vfs_mkdir_p(NYSH_HOME "/Music", NULL);
    rescan(m);
}

static void w_close(window_t *w)
{
    mu_t *m = M(w);
    if (m == NULL) {
        return;
    }
    if (m->pl != NULL) {
        /* The player lets the stream go and ends; until it has, its asks stay. */
        m->pl->quit = 1;
        while (!m->pl->done) {
            nap(5);
        }
        kfree(m->pl);
    } else if (m->stream) {
        sound_stream_close();
    }
    sound_stream_pause(0);
    kfree(m->t);
    kfree(m);
    w->priv   = NULL;
    music_win = music_win == w ? NULL : music_win;
}

/* For the top bar: the song there is (0 if none), and whether it plays. */
int music_status(char *title, size_t tcap, char *artist, size_t acap, int *playing, uint32_t *color)
{
    const mu_t *m = music_win != NULL ? M(music_win) : NULL;
    if (m == NULL || m->cur < 0) {
        return 0;
    }
    const track_t *t = &m->t[m->cur];
    if (title != NULL) {
        ksnprintf(title, tcap, "%s", t->title);
    }
    if (artist != NULL) {
        ksnprintf(artist, acap, "%s", t->artist[0] != '\0' ? t->artist : "Unknown artist");
    }
    if (playing != NULL) {
        *playing = !m->paused && m->pl != NULL && m->pl->state == P_PLAYING;
    }
    if (color != NULL) {
        *color = hue_of(t->title)[0];
    }
    return 1;
}

/* And its buttons: 0 plays or pauses, 1 skips on, -1 back. */
void music_command(int what)
{
    mu_t *m = music_win != NULL ? M(music_win) : NULL;
    if (m == NULL) {
        return;
    }
    if (what == 0) {
        toggle(music_win);
    } else {
        play(music_win, next_index(m, what));
    }
}

/* A file from Files or `open`: into the library if it is not, and played. */
void music_open_path(const char *path)
{
    window_t *w = gui_open(&app_music);
    mu_t     *m = w != NULL ? M(w) : NULL;
    if (m == NULL) {
        return;
    }
    int found = -1;
    for (int i = 0; i < m->n && found < 0; i++) {
        found = strcmp(m->t[i].path, path) == 0 ? i : -1;
    }
    if (found < 0 && m->nextra < 8) {
        ksnprintf(m->extra[m->nextra++], VFS_PATH_MAX, "%s", path);
        rescan(m);
        for (int i = 0; i < m->n && found < 0; i++) {
            found = strcmp(m->t[i].path, path) == 0 ? i : -1;
        }
    }
    if (found >= 0) {
        play(w, found);
        keep_visible(w);
    } else {
        gui_notify("Music", "That file is not a WAV that can be played.");
    }
}

const app_t app_music = {
    .name = "Music", .icon = ICON_MUSIC, .w = 860, .h = 620, .min_w = 640, .min_h = 440, .flags = APP_SEAMLESS,
    .open = w_open, .draw = w_draw, .event = w_event, .tick = w_tick, .tick_ms = 50, .close = w_close,
};
