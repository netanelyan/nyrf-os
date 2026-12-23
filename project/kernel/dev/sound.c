/* Sound: Intel HD Audio, and the mixer. See include/kernel/sound.h.
 *
 * Codec commands go through the controller's immediate command registers
 * (ICOI/ICII) rather than the CORB and RIRB rings: a few dozen commands at
 * start, none after, so a polled register is all it takes. */

#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/gfx.h>
#include <kernel/heap.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/sound.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vmm.h>

#define RATE      48000
#define PAGES     16
#define RING      (PAGES * 4096)          /* bytes */
#define FRAMES    (RING / 4)              /* stereo 16-bit */
#define LEAD      (RATE * 40 / 1000)      /* frames mixed ahead of the card */
#define VOICES    8

static volatile uint8_t *mmio;
static volatile uint8_t *sd;              /* the output stream's registers */
static int16_t          *ring_page[PAGES];
static int               present;
static char              describe_text[96] = "no sound card";
static int               volume = 70;

static uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(mmio + o); }
static uint16_t r16(uint32_t o) { return *(volatile uint16_t *)(mmio + o); }
static void     w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(mmio + o) = v; }
static void     w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(mmio + o) = v; }
static void     w8(uint32_t o, uint8_t v) { *(volatile uint8_t *)(mmio + o) = v; }

static int wait_us(int (*done)(void), uint64_t us)
{
    const uint64_t until = timer_now_ns() + us * 1000;
    while (!done()) {
        if (timer_now_ns() > until) {
            return 0;
        }
    }
    return 1;
}

static int reset_done(void) { return (r32(0x08) & 1) != 0; }
static int reset_entered(void) { return (r32(0x08) & 1) == 0; }
static int cmd_free(void) { return (r16(0x68) & 1) == 0; }
static int cmd_answered(void) { return (r16(0x68) & 2) != 0; }

/* One codec command, its answer. */
static uint32_t verb(int codec, int nid, uint32_t v, uint32_t payload, int four_bit)
{
    const uint32_t c = (uint32_t)codec << 28 | (uint32_t)nid << 20 | (four_bit ? v << 16 | payload : v << 8 | payload);
    if (!wait_us(cmd_free, 1000)) {
        return 0;
    }
    w16(0x68, 2); /* clear "valid" */
    w32(0x60, c);
    w16(0x68, 1); /* go */
    if (!wait_us(cmd_answered, 1000)) {
        return 0;
    }
    return r32(0x64);
}

static uint32_t param(int codec, int nid, int p)
{
    return verb(codec, nid, 0xF00, (uint32_t)p, 0);
}

/* The first DAC reachable from nid through its connections, two steps deep. */
static int find_dac(int codec, int nid, int depth, int *via)
{
    const uint32_t len = param(codec, nid, 0x0E) & 0x7F;
    for (uint32_t i = 0; i < len && i < 16; i++) {
        const uint32_t list = verb(codec, nid, 0xF02, i & ~3u, 0);
        const int      e    = (int)((list >> ((i & 3) * 8)) & 0xFF);
        const uint32_t type = (param(codec, e, 0x09) >> 20) & 0xF;
        if (type == 0) {
            *via = (int)i;
            return e;
        }
        if (depth < 2 && (type == 2 || type == 3)) {
            int inner;
            const int d = find_dac(codec, e, depth + 1, &inner);
            if (d > 0) {
                verb(codec, e, 0x701, (uint32_t)inner, 0);
                verb(codec, e, 0x705, 0, 0);
                verb(codec, e, 0x3, 0xB000 | 0x7F, 1); /* through a mixer: unmuted, loud */
                *via = (int)i;
                return d;
            }
        }
    }
    return -1;
}

static int setup_codec(int codec)
{
    const uint32_t root = param(codec, 0, 0x04);
    const int      fg0 = (int)((root >> 16) & 0xFF), nfg = (int)(root & 0xFF);
    for (int fg = fg0; fg < fg0 + nfg; fg++) {
        if ((param(codec, fg, 0x05) & 0xFF) != 1) {
            continue; /* not the audio function group */
        }
        verb(codec, fg, 0x705, 0, 0); /* awake */
        const uint32_t sub = param(codec, fg, 0x04);
        const int      w0 = (int)((sub >> 16) & 0xFF), nw = (int)(sub & 0xFF);
        /* Output pins, best first: speaker, headphones, line out. */
        int best = -1, best_rank = 99;
        for (int n = w0; n < w0 + nw; n++) {
            const uint32_t caps = param(codec, n, 0x09);
            if (((caps >> 20) & 0xF) != 4 || !(param(codec, n, 0x0C) & (1u << 4))) {
                continue;
            }
            const uint32_t cfg = verb(codec, n, 0xF1C, 0, 0);
            if ((cfg >> 30) == 1) {
                continue; /* nothing plugged into it, ever */
            }
            const int dev  = (int)((cfg >> 20) & 0xF);
            const int rank = dev == 1 ? 0 : dev == 2 ? 1 : dev == 0 ? 2 : 5;
            if (rank < best_rank) {
                best = n, best_rank = rank;
            }
        }
        if (best < 0) {
            continue;
        }
        int       via;
        const int dac = find_dac(codec, best, 0, &via);
        if (dac < 0) {
            continue;
        }
        verb(codec, best, 0x701, (uint32_t)via, 0);
        verb(codec, best, 0x705, 0, 0);
        verb(codec, best, 0x707, 0xC0, 0); /* out, and the headphone amplifier */
        verb(codec, best, 0x70C, 0x02, 0); /* external amplifier on */
        verb(codec, best, 0x3, 0xB000 | 0x7F, 1);
        verb(codec, dac, 0x705, 0, 0);
        verb(codec, dac, 0x706, 1 << 4, 0); /* stream 1, channel 0 */
        verb(codec, dac, 0x2, 0x0011, 1);   /* 48 kHz, 16 bits, two channels */
        const uint32_t amp  = param(codec, dac, 0x12);
        const uint32_t gain = amp & 0x7F;  /* 0 dB */
        verb(codec, dac, 0x3, 0xB000 | gain, 1);
        ksnprintf(describe_text, sizeof(describe_text), "HD Audio, codec %x, pin %u to converter %u",
                  (unsigned)(param(codec, 0, 0x00) >> 16), (unsigned)best, (unsigned)dac);
        return 1;
    }
    return 0;
}

/* -- the sounds -------------------------------------------------------------------------------- */

typedef struct {
    int16_t *pcm;
    int      frames;
} clip_t;

static clip_t clips[SFX_COUNT];

static struct {
    const int16_t *pcm;
    int            frames, at;
    int16_t       *owned; /* a tone's buffer, freed when it ends */
} voice[VOICES];

/* The stream: frames numbered from 0 as written (head) and taken (tail); the
 * ring holds the ones between. One writer, the mixer the one reader. */
#define STREAM 96000
static int16_t          *stream_buf;
static volatile uint32_t stream_head, stream_tail;
static volatile int      stream_taken, stream_paused;
static volatile uint64_t stream_played;

#define SCOPE 2048
static int16_t  scope[SCOPE];
static uint32_t scope_at;

static uint32_t lcg = 2463534242u;

static int noise(void)
{
    lcg = lcg * 1664525u + 1013904223u;
    return (int)(lcg >> 16) - 32768;
}

static int sine(int phase) /* phase in 1/65536 of a turn; out in +-16384 */
{
    return gfx_sin((phase >> 6) & 1023);
}

/* Notes, one after another, each a sine with a little of its octave and a
 * quick decay. */
static clip_t tones(const int *hz, int n, int note_ms, int decay_ms, int level)
{
    clip_t c;
    c.frames = RATE * (note_ms * (n - 1) + decay_ms) / 1000;
    c.pcm    = kzalloc((size_t)c.frames * 2);
    if (c.pcm == NULL) {
        c.frames = 0;
        return c;
    }
    for (int k = 0; k < n; k++) {
        const int start = RATE * note_ms * k / 1000, len = RATE * decay_ms / 1000;
        uint32_t  ph = 0, ph2 = 0;
        const uint32_t step = (uint32_t)((uint64_t)hz[k] * 65536 / RATE), step2 = step * 2;
        for (int i = 0; i < len && start + i < c.frames; i++) {
            /* Attack of 3 ms, then a fall to nothing, squared. */
            const int a   = i < RATE * 3 / 1000 ? i * 1000 / (RATE * 3 / 1000) : 1000;
            const int rem = (len - i) * 1000 / len;
            const int env = a * rem / 1000 * rem / 1000;
            const int s   = (sine((int)ph) * 3 + sine((int)ph2)) / 4;
            int       v   = c.pcm[start + i] + s * env / 1000 * level / 100;
            c.pcm[start + i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            ph += step, ph2 += step2;
        }
    }
    return c;
}

/* Noise through a one-pole low-pass whose corner falls: a crash. */
static clip_t rumble(int ms, int bright0, int bright1, int level)
{
    clip_t c;
    c.frames = RATE * ms / 1000;
    c.pcm    = kzalloc((size_t)c.frames * 2);
    if (c.pcm == NULL) {
        c.frames = 0;
        return c;
    }
    int y = 0;
    for (int i = 0; i < c.frames; i++) {
        const int alpha = bright0 + (bright1 - bright0) * i / c.frames; /* of 1024 */
        y += (noise() - y) * alpha / 1024;
        const int rem = (c.frames - i) * 1000 / c.frames;
        const int env = rem * rem / 1000;
        int       v   = y * env / 1000 * level / 100;
        c.pcm[i]      = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    return c;
}

static void make_sounds(void)
{
    static const int start[] = { 523, 659, 784, 1047 };
    static const int gem[]   = { 1319, 1976 };
    static const int chime[] = { 784, 1047 };
    static const int click[] = { 2400 };
    clips[SFX_START]   = tones(start, 4, 70, 220, 60);
    clips[SFX_COLLECT] = tones(gem, 2, 55, 160, 55);
    clips[SFX_CRASH]   = rumble(900, 900, 40, 120);
    clips[SFX_CHIME]   = tones(chime, 2, 120, 420, 35);
    clips[SFX_CLICK]   = tones(click, 1, 0, 12, 40);
    clips[SFX_SHUTTER] = rumble(90, 1000, 300, 70);
}

/* -- playing ------------------------------------------------------------------------------------ */

static void start_voice(const int16_t *pcm, int frames, int16_t *owned)
{
    if (!present || pcm == NULL || frames <= 0) {
        kfree(owned);
        return;
    }
    sched_preempt_disable();
    int slot = -1;
    for (int i = 0; i < VOICES && slot < 0; i++) {
        slot = voice[i].pcm == NULL ? i : -1;
    }
    int16_t *drop = NULL;
    if (slot < 0) {
        slot = 0; /* all busy: the oldest makes way */
        drop = voice[0].owned;
    }
    voice[slot].pcm    = pcm;
    voice[slot].frames = frames;
    voice[slot].at     = 0;
    voice[slot].owned  = owned;
    sched_preempt_enable();
    kfree(drop);
}

void sound_play(int sfx)
{
    if (sfx >= 0 && sfx < SFX_COUNT) {
        start_voice(clips[sfx].pcm, clips[sfx].frames, NULL);
    }
}

void sound_tone(int hz, int ms)
{
    if (!present || hz < 20 || hz > 20000 || ms <= 0) {
        return;
    }
    const int f[1] = { hz };
    clip_t    c    = tones(f, 1, 0, ms > 5000 ? 5000 : ms, 60);
    start_voice(c.pcm, c.frames, c.pcm);
}

void sound_set_volume(int percent)
{
    volume = percent < 0 ? 0 : percent > 100 ? 100 : percent;
}

int sound_volume(void)
{
    return volume;
}

int sound_available(void)
{
    return present;
}

const char *sound_describe(void)
{
    return describe_text;
}

int sound_stream_open(void)
{
    if (!present) {
        return 0;
    }
    if (stream_buf == NULL) {
        stream_buf = kmalloc(STREAM * 4);
        if (stream_buf == NULL) {
            return 0;
        }
    }
    sched_preempt_disable();
    const int ok = !stream_taken;
    if (ok) {
        stream_taken  = 1;
        stream_paused = 0;
        stream_tail   = stream_head;
        stream_played = 0;
    }
    sched_preempt_enable();
    return ok;
}

void sound_stream_close(void)
{
    sched_preempt_disable();
    stream_tail  = stream_head;
    stream_taken = 0;
    sched_preempt_enable();
}

uint32_t sound_stream_space(void)
{
    return stream_taken ? STREAM - (stream_head - stream_tail) : 0;
}

uint32_t sound_stream_write(const int16_t *lr, uint32_t frames)
{
    const uint32_t space = sound_stream_space();
    frames               = frames < space ? frames : space;
    uint32_t h           = stream_head;
    for (uint32_t i = 0; i < frames; i++, h++) {
        stream_buf[(h % STREAM) * 2]     = lr[i * 2];
        stream_buf[(h % STREAM) * 2 + 1] = lr[i * 2 + 1];
    }
    __asm__ volatile("" ::: "memory"); /* the frames in place before the mixer may see them */
    stream_head = h;
    return frames;
}

void sound_stream_pause(int paused)
{
    stream_paused = paused;
}

void sound_stream_flush(void)
{
    sched_preempt_disable();
    stream_tail   = stream_head;
    stream_played = 0;
    sched_preempt_enable();
}

uint64_t sound_stream_played(void)
{
    return stream_played;
}

int sound_scope(int16_t *out, int n)
{
    n = n > SCOPE ? SCOPE : n;
    sched_preempt_disable();
    const uint32_t at = scope_at;
    for (int i = 0; i < n; i++) {
        out[i] = scope[(at + SCOPE - (uint32_t)n + (uint32_t)i) % SCOPE];
    }
    sched_preempt_enable();
    return n;
}

static uint32_t lpib(void)
{
    return *(volatile uint32_t *)(sd + 0x04) % RING;
}

/* Frames from `from` (in the ring) up to `to`, mixed. */
static void mix(uint32_t from, uint32_t to)
{
    int16_t *freed[VOICES];
    int      nfreed = 0;
    for (uint32_t f = from; f != to; f = (f + 1) % FRAMES) {
        int32_t s = 0, l, r;
        sched_preempt_disable();
        for (int v = 0; v < VOICES; v++) {
            if (voice[v].pcm == NULL) {
                continue;
            }
            s += voice[v].pcm[voice[v].at++];
            if (voice[v].at >= voice[v].frames) {
                if (voice[v].owned != NULL && nfreed < VOICES) {
                    freed[nfreed++] = voice[v].owned;
                }
                voice[v].pcm   = NULL;
                voice[v].owned = NULL;
            }
        }
        l = r = s;
        if (stream_taken && !stream_paused && stream_tail != stream_head) {
            const uint32_t i = stream_tail % STREAM;
            l += stream_buf[i * 2];
            r += stream_buf[i * 2 + 1];
            stream_tail++;
            stream_played++;
        }
        sched_preempt_enable();
        l = l * volume / 100;
        r = r * volume / 100;
        l = l > 32767 ? 32767 : l < -32768 ? -32768 : l;
        r = r > 32767 ? 32767 : r < -32768 ? -32768 : r;
        int16_t *page = ring_page[f / 1024];
        page[(f % 1024) * 2]     = (int16_t)l;
        page[(f % 1024) * 2 + 1] = (int16_t)r;
        scope[scope_at++ % SCOPE] = (int16_t)((l + r) / 2);
    }
    for (int i = 0; i < nfreed; i++) {
        kfree(freed[i]);
    }
}

static void sound_main(void *arg)
{
    (void)arg;
    uint32_t written = (lpib() / 4 + LEAD) % FRAMES;
    for (;;) {
        sched_sleep(timer_ms_to_ticks(5) > 0 ? timer_ms_to_ticks(5) : 1);
        const uint32_t pos  = lpib() / 4;
        const uint32_t want = (pos + LEAD) % FRAMES;
        /* From what is written to LEAD past the card - unless the card has got ahead of us. */
        const uint32_t ahead = (written + FRAMES - pos) % FRAMES;
        if (ahead > LEAD * 2) {
            written = pos; /* fell behind: start again at the card */
        }
        if (written != want) {
            mix(written, want);
            written = want;
        }
    }
}

int sound_init(void)
{
    uint64_t base = 0;
    for (int bus = 0; bus < 8 && base == 0; bus++) {
        for (int dev = 0; dev < 32 && base == 0; dev++) {
            for (int fn = 0; fn < 8 && base == 0; fn++) {
                const uint32_t id = pci_read(bus, dev, fn, 0);
                if ((id & 0xFFFF) == 0xFFFF || (pci_read(bus, dev, fn, 8) >> 16) != 0x0403) {
                    continue;
                }
                const uint32_t bar = pci_read(bus, dev, fn, 0x10);
                base               = bar & ~0xFull;
                if (((bar >> 1) & 3) == 2) {
                    base |= (uint64_t)pci_read(bus, dev, fn, 0x14) << 32;
                }
                pci_write(bus, dev, fn, 4, pci_read(bus, dev, fn, 4) | 0x6);
            }
        }
    }
    if (base == 0 || (mmio = vmm_map_phys(base, 0x4000, VMM_WRITE | VMM_NOCACHE)) == NULL) {
        return 0;
    }
    /* Out of reset, and the codecs a moment to say they are there. */
    w32(0x08, r32(0x08) & ~1u);
    wait_us(reset_entered, 10000);
    w32(0x08, r32(0x08) | 1u);
    if (!wait_us(reset_done, 10000)) {
        return 0;
    }
    const uint64_t t0 = timer_now_ns();
    while (timer_now_ns() - t0 < 2000000) {
    }
    const uint16_t codecs = r16(0x0E);
    int            ok     = 0;
    for (int c = 0; c < 15 && !ok; c++) {
        if (codecs & (1u << c)) {
            ok = setup_codec(c);
        }
    }
    if (!ok) {
        serial_puts("[sound] HD Audio controller, but no codec with an output\n");
        return 0;
    }

    /* The first output stream: after the input ones. */
    const uint16_t gcap = r16(0x00);
    const int      iss  = (gcap >> 8) & 0xF;
    sd                  = mmio + 0x80 + iss * 0x20;
    const uint64_t bdl_phys = pmm_alloc_page();
    if (bdl_phys == 0) {
        return 0;
    }
    uint32_t *bdl = phys_to_virt(bdl_phys);
    memset(bdl, 0, 4096);
    for (int i = 0; i < PAGES; i++) {
        const uint64_t page = pmm_alloc_page();
        if (page == 0) {
            return 0;
        }
        ring_page[i] = phys_to_virt(page);
        memset(ring_page[i], 0, 4096);
        bdl[i * 4]     = (uint32_t)page;
        bdl[i * 4 + 1] = (uint32_t)(page >> 32);
        bdl[i * 4 + 2] = 4096;
        bdl[i * 4 + 3] = 0;
    }
    volatile uint8_t *ctl = sd;
    ctl[0]                = 1; /* stream reset */
    for (int i = 0; i < 1000 && !(ctl[0] & 1); i++) {
    }
    ctl[0] = 0;
    for (int i = 0; i < 1000 && (ctl[0] & 1); i++) {
    }
    *(volatile uint32_t *)(sd + 0x08) = RING;
    *(volatile uint16_t *)(sd + 0x0C) = PAGES - 1;
    *(volatile uint16_t *)(sd + 0x12) = 0x0011;
    *(volatile uint32_t *)(sd + 0x18) = (uint32_t)bdl_phys;
    *(volatile uint32_t *)(sd + 0x1C) = (uint32_t)(bdl_phys >> 32);
    ctl[2]                            = 1 << 4; /* stream tag 1 */
    ctl[0]                            = 2;      /* run */
    (void)w8;

    make_sounds();
    present = 1;
    sched_create("sound", sound_main, NULL, SCHED_PRIO_HIGH - 2);
    serial_printf("[sound] %s, 48 kHz stereo\n", describe_text);
    return 1;
}
