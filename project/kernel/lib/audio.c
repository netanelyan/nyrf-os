/* Sound files, decoded. See include/kernel/audio.h.
 *
 * WAV: the RIFF chunks walked for fmt, data and the INFO list's title and
 * artist; samples read where they lie, any frame first.
 *
 * FLAC (the format's own specification, RFC 9639): the metadata - the
 * STREAMINFO's rate, channels, depth, length and MD5, a Vorbis comment's
 * TITLE and ARTIST - then frame after frame, each a header (sync, block
 * size, channel layout, its number; CRC-8 checked), a subframe a channel
 * (constant, verbatim, a fixed predictor of order 0 to 4, or linear
 * prediction of order 1 to 32 with its quantised coefficients), the
 * residual Rice-coded in partitions, the stereo undone (left and side,
 * side and right, mid and side), and a CRC-16 over it all. A file is read
 * into a window of 512 KiB a piece at a time. Seeking guesses the byte from
 * the fraction, finds the next frame there - a sync whose header's CRC-8
 * holds - and decodes on to the sample wanted. */

#include <kernel/audio.h>
#include <kernel/crypto.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

#define WINDOW (512 * 1024)

typedef struct {
    int      fmt; /* 1 integer, 3 float */
    uint32_t align;
    uint64_t data_off;
} wav_t;

typedef struct {
    uint32_t min_block, max_block, max_frame;
    uint64_t data_off;    /* the first frame's */
    uint8_t  md5[16];
    int      has_md5;
    /* The window: bytes [win_off, win_off + win_len) of the file. */
    uint8_t *win;
    uint64_t win_off;
    size_t   win_len, at; /* at: the next frame, in the window */
    uint64_t next;        /* the first sample of the next frame */
    int32_t *ch[8];       /* a block's samples, a channel each */
} flac_t;

struct audio {
    vfs_node_t  *node;
    audio_info_t info;
    int          is_flac;
    wav_t        wav;
    flac_t       fl;
};

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static int ends_with(const char *name, const char *ext)
{
    const size_t n = strlen(name), e = strlen(ext);
    if (n <= e) {
        return 0;
    }
    for (size_t i = 0; i < e; i++) {
        if ((name[n - e + i] | 32) != ext[i]) {
            return 0;
        }
    }
    return 1;
}

int audio_handles(const char *name)
{
    return ends_with(name, ".wav") || ends_with(name, ".flac");
}

/* -- WAV ------------------------------------------------------------------------------------- */

static void info_tags(const uint8_t *b, uint32_t n, audio_info_t *in)
{
    for (uint32_t o = 4; o + 8 <= n;) {
        const uint32_t len = le32(b + o + 4);
        if (len > n - o - 8) {
            break;
        }
        char     *dst = memcmp(b + o, "INAM", 4) == 0 ? in->title : memcmp(b + o, "IART", 4) == 0 ? in->artist : NULL;
        const int cap = dst == in->title ? (int)sizeof(in->title) : (int)sizeof(in->artist);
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

static int wav_open(audio_t *a, char *err, size_t errcap)
{
    uint8_t        h[40];
    const uint64_t size = a->node->size;
    if (size < 44 || vfs_read(a->node, 0, h, 12) != 12 || memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0) {
        ksnprintf(err, errcap, "not a WAV file");
        return 0;
    }
    int      have_fmt = 0;
    uint64_t data_len = 0;
    for (uint64_t off = 12; off + 8 <= size;) {
        if (vfs_read(a->node, off, h, 8) != 8) {
            break;
        }
        const uint32_t len = le32(h + 4);
        if (memcmp(h, "fmt ", 4) == 0 && len >= 16) {
            const uint32_t k = len < 40 ? len : 40;
            if (vfs_read(a->node, off + 8, h, k) != (int64_t)k) {
                break;
            }
            a->wav.fmt         = le16(h);
            a->info.channels   = le16(h + 2);
            a->info.rate       = le32(h + 4);
            a->wav.align       = le16(h + 12);
            a->info.bits       = le16(h + 14);
            if (a->wav.fmt == 0xFFFE && k >= 26) {
                a->wav.fmt = le16(h + 24); /* WAVE_FORMAT_EXTENSIBLE: the sub-format's first two bytes */
            }
            have_fmt = 1;
        } else if (memcmp(h, "data", 4) == 0) {
            a->wav.data_off = off + 8;
            data_len        = len < size - a->wav.data_off ? len : size - a->wav.data_off;
        } else if (memcmp(h, "LIST", 4) == 0 && len >= 4 && len <= 8192) {
            uint8_t *b = kmalloc(len);
            if (b != NULL && vfs_read(a->node, off + 8, b, len) == (int64_t)len && memcmp(b, "INFO", 4) == 0) {
                info_tags(b, len, &a->info);
            }
            kfree(b);
        }
        off += 8 + (uint64_t)len + (len & 1);
    }
    const int bits = a->info.bits, ch = a->info.channels;
    const int ok_bits = a->wav.fmt == 1 ? (bits == 8 || bits == 16 || bits == 24 || bits == 32) : a->wav.fmt == 3 && bits == 32;
    if (!have_fmt || !ok_bits || ch < 1 || ch > 8 || a->info.rate < 4000 || a->info.rate > 192000 ||
        a->wav.align != (uint32_t)(ch * bits / 8) || a->wav.data_off == 0) {
        ksnprintf(err, errcap, "a WAV this does not play (only PCM)");
        return 0;
    }
    a->info.frames = data_len / a->wav.align;
    a->info.kind   = "WAV";
    return a->info.frames > 0;
}

/* A float sample's bits, as 16-bit: sign, exponent and mantissa by hand, with no FPU. */
static int16_t float16(uint32_t u)
{
    const int exp = (int)(u >> 23 & 255);
    if (exp < 112) {
        return 0;
    }
    int32_t v = exp >= 127 ? 32767 : (int32_t)(((u & 0x7FFFFF) | 0x800000) >> (135 - exp));
    v         = v > 32767 ? 32767 : v;
    return (int16_t)(u >> 31 ? -v : v);
}

static int16_t wav_sample(const uint8_t *p, const audio_t *a)
{
    switch (a->info.bits) {
    case 8: return (int16_t)((p[0] - 128) << 8);
    case 16: return (int16_t)le16(p);
    case 24: return (int16_t)le16(p + 1);
    default: return a->wav.fmt == 3 ? float16(le32(p)) : (int16_t)le16(p + 2);
    }
}

static uint32_t wav_read(audio_t *a, uint64_t at, int16_t *out, uint32_t cap, uint64_t *first)
{
    *first = at;
    if (at >= a->info.frames) {
        return 0;
    }
    const uint32_t want = a->info.frames - at < cap ? (uint32_t)(a->info.frames - at) : cap;
    const uint32_t chunk = 4096;
    uint8_t       *raw   = kmalloc(chunk * a->wav.align);
    uint32_t       got   = 0;
    if (raw == NULL) {
        return 0;
    }
    while (got < want) {
        const uint32_t n = want - got < chunk ? want - got : chunk;
        const int64_t  r = vfs_read(a->node, a->wav.data_off + (at + got) * a->wav.align, raw, (uint64_t)n * a->wav.align);
        const uint32_t k = r > 0 ? (uint32_t)((uint64_t)r / a->wav.align) : 0;
        for (uint32_t f = 0; f < k; f++) {
            const uint8_t *s = raw + f * a->wav.align;
            out[(got + f) * 2]     = wav_sample(s, a);
            out[(got + f) * 2 + 1] = a->info.channels > 1 ? wav_sample(s + a->info.bits / 8, a) : out[(got + f) * 2];
        }
        got += k;
        if (k < n) {
            break;
        }
    }
    kfree(raw);
    return got;
}

/* -- FLAC: bits ------------------------------------------------------------------------------------ */

typedef struct {
    const uint8_t *p;
    size_t         n;   /* bytes */
    size_t         pos; /* bits */
    int            bad; /* read past the end */
} br_t;

static uint32_t bits(br_t *b, int k)
{
    uint64_t v = 0;
    while (k > 0) {
        const size_t byte = b->pos >> 3;
        if (byte >= b->n) {
            b->bad = 1;
            return 0;
        }
        const int avail = 8 - (int)(b->pos & 7), take = k < avail ? k : avail;
        v = v << take | ((b->p[byte] >> (avail - take)) & ((1u << take) - 1));
        b->pos += (size_t)take;
        k -= take;
    }
    return (uint32_t)v;
}

static int32_t sbits(br_t *b, int k)
{
    if (k == 0) {
        return 0;
    }
    const uint32_t v = bits(b, k);
    return k == 32 ? (int32_t)v : (int32_t)(v << (32 - k)) >> (32 - k);
}

static uint32_t unary(br_t *b)
{
    uint32_t n = 0;
    for (;;) {
        const size_t byte = b->pos >> 3;
        if (byte >= b->n) {
            b->bad = 1;
            return n;
        }
        /* A whole zero byte at once, when the bit is at its start. */
        if ((b->pos & 7) == 0 && b->p[byte] == 0) {
            n += 8, b->pos += 8;
            continue;
        }
        if ((b->p[byte] >> (7 - (b->pos & 7))) & 1) {
            b->pos++;
            return n;
        }
        n++, b->pos++;
    }
}

static uint8_t crc8(const uint8_t *p, size_t n)
{
    uint8_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) {
            c = (uint8_t)(c & 0x80 ? (c << 1) ^ 0x07 : c << 1);
        }
    }
    return c;
}

static uint16_t crc16(const uint8_t *p, size_t n)
{
    uint16_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (int k = 0; k < 8; k++) {
            c = (uint16_t)(c & 0x8000 ? (c << 1) ^ 0x8005 : c << 1);
        }
    }
    return c;
}

/* -- FLAC: a frame ---------------------------------------------------------------------------------- */

typedef struct {
    uint32_t block, rate;
    int      channels, layout, bps; /* layout: 0 independent, 8 left/side, 9 side/right, 10 mid/side */
    uint64_t first;                 /* its first sample */
    size_t   header_len;
} fhead_t;

/* The header at p - n bytes there - if it is one: sync, the fields, the CRC-8. */
static int frame_header(const flac_t *f, const audio_info_t *in, const uint8_t *p, size_t n, fhead_t *h)
{
    if (n < 6 || p[0] != 0xFF || (p[1] & 0xFE) != 0xF8) {
        return 0;
    }
    const int variable = p[1] & 1;
    const int bs = p[2] >> 4, sr = p[2] & 15, ch = p[3] >> 4, ss = (p[3] >> 1) & 7;
    if (bs == 0 || sr == 15 || ch > 10 || ss == 3 || (p[3] & 1)) {
        return 0;
    }
    /* The number, UTF-8 style: one to seven bytes. */
    size_t   i = 4;
    uint64_t num;
    int      extra = 0;
    if (p[i] < 0x80) {
        num = p[i];
    } else if ((p[i] & 0xE0) == 0xC0) {
        num = p[i] & 0x1F, extra = 1;
    } else if ((p[i] & 0xF0) == 0xE0) {
        num = p[i] & 0x0F, extra = 2;
    } else if ((p[i] & 0xF8) == 0xF0) {
        num = p[i] & 0x07, extra = 3;
    } else if ((p[i] & 0xFC) == 0xF8) {
        num = p[i] & 0x03, extra = 4;
    } else if ((p[i] & 0xFE) == 0xFC) {
        num = p[i] & 0x01, extra = 5;
    } else if (p[i] == 0xFE) {
        num = 0, extra = 6;
    } else {
        return 0;
    }
    i++;
    if (i + (size_t)extra + 6 > n) {
        return 0;
    }
    for (int k = 0; k < extra; k++, i++) {
        if ((p[i] & 0xC0) != 0x80) {
            return 0;
        }
        num = num << 6 | (p[i] & 0x3F);
    }
    uint32_t block;
    if (bs == 1) {
        block = 192;
    } else if (bs <= 5) {
        block = 576u << (bs - 2);
    } else if (bs == 6) {
        block = (uint32_t)p[i++] + 1;
    } else if (bs == 7) {
        block = ((uint32_t)p[i] << 8 | p[i + 1]) + 1, i += 2;
    } else {
        block = 256u << (bs - 8);
    }
    static const uint32_t rates[12] = { 0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000 };
    uint32_t              rate;
    if (sr == 0) {
        rate = in->rate;
    } else if (sr < 12) {
        rate = rates[sr];
    } else if (sr == 12) {
        rate = (uint32_t)p[i++] * 1000;
    } else {
        rate = ((uint32_t)p[i] << 8 | p[i + 1]) * (sr == 14 ? 10 : 1), i += 2;
    }
    if (i >= n || crc8(p, i) != p[i]) {
        return 0;
    }
    static const int sizes[8] = { 0, 8, 12, 0, 16, 20, 24, 32 };
    h->block      = block;
    h->rate       = rate;
    h->channels   = ch < 8 ? ch + 1 : 2;
    h->layout     = ch < 8 ? 0 : ch;
    h->bps        = ss == 0 ? in->bits : sizes[ss];
    h->first      = variable ? num : num * f->min_block;
    h->header_len = i + 1;
    return h->bps > 0 && block <= AUDIO_BLOCK_MAX && h->channels <= 8;
}

static int residual(br_t *b, int32_t *s, uint32_t block, int order)
{
    const int method = (int)bits(b, 2);
    if (method > 1) {
        return 0;
    }
    const int      pbits = method == 0 ? 4 : 5, escape = method == 0 ? 15 : 31;
    const int      porder = (int)bits(b, 4);
    const uint32_t parts  = 1u << porder;
    if ((block >> porder) < (uint32_t)order && porder > 0) {
        return 0;
    }
    uint32_t i = (uint32_t)order;
    for (uint32_t part = 0; part < parts && !b->bad; part++) {
        const uint32_t n     = (porder == 0 ? block : block >> porder) - (part == 0 ? (uint32_t)order : 0);
        const int      param = (int)bits(b, pbits);
        if (i + n > block) {
            return 0;
        }
        if (param == escape) {
            const int raw = (int)bits(b, 5);
            for (uint32_t k = 0; k < n; k++) {
                s[i++] = sbits(b, raw);
            }
        } else {
            for (uint32_t k = 0; k < n; k++) {
                const uint32_t q = unary(b), v = q << param | bits(b, param);
                s[i++]           = (int32_t)(v >> 1) ^ -(int32_t)(v & 1);
            }
        }
    }
    return !b->bad;
}

static int subframe(br_t *b, int32_t *s, uint32_t block, int bps)
{
    if (bits(b, 1) != 0) {
        return 0;
    }
    const int type   = (int)bits(b, 6);
    int       wasted = 0;
    if (bits(b, 1)) {
        wasted = (int)unary(b) + 1;
        bps -= wasted;
    }
    if (bps <= 0 || bps > 32) {
        return 0;
    }
    if (type == 0) { /* constant */
        const int32_t v = sbits(b, bps);
        for (uint32_t i = 0; i < block; i++) {
            s[i] = v;
        }
    } else if (type == 1) { /* verbatim */
        for (uint32_t i = 0; i < block; i++) {
            s[i] = sbits(b, bps);
        }
    } else if (type >= 8 && type <= 12) { /* a fixed predictor */
        const int order = type - 8;
        if ((uint32_t)order > block) {
            return 0;
        }
        for (int i = 0; i < order; i++) {
            s[i] = sbits(b, bps);
        }
        if (!residual(b, s, block, order)) {
            return 0;
        }
        for (uint32_t i = (uint32_t)order; i < block; i++) {
            switch (order) {
            case 1: s[i] += s[i - 1]; break;
            case 2: s[i] += 2 * s[i - 1] - s[i - 2]; break;
            case 3: s[i] += 3 * s[i - 1] - 3 * s[i - 2] + s[i - 3]; break;
            case 4: s[i] += 4 * s[i - 1] - 6 * s[i - 2] + 4 * s[i - 3] - s[i - 4]; break;
            default: break;
            }
        }
    } else if (type >= 32) { /* linear prediction */
        const int order = type - 31;
        if ((uint32_t)order > block) {
            return 0;
        }
        for (int i = 0; i < order; i++) {
            s[i] = sbits(b, bps);
        }
        const int precision = (int)bits(b, 4) + 1;
        const int shift     = sbits(b, 5);
        if (precision == 16 || shift < 0) {
            return 0;
        }
        int32_t coef[32];
        for (int i = 0; i < order; i++) {
            coef[i] = sbits(b, precision);
        }
        if (!residual(b, s, block, order)) {
            return 0;
        }
        for (uint32_t i = (uint32_t)order; i < block; i++) {
            int64_t sum = 0;
            for (int j = 0; j < order; j++) {
                sum += (int64_t)coef[j] * s[i - 1 - (uint32_t)j];
            }
            s[i] += (int32_t)(sum >> shift);
        }
    } else {
        return 0;
    }
    if (wasted > 0) {
        for (uint32_t i = 0; i < block; i++) {
            s[i] = (int32_t)((uint32_t)s[i] << wasted);
        }
    }
    return !b->bad;
}

/* The window holding at least `need` bytes from the next frame, or to the end of the file. */
static void window_fill(audio_t *a, size_t need)
{
    flac_t *f = &a->fl;
    if (f->win_len - f->at >= need || f->win_off + f->win_len >= a->node->size) {
        return;
    }
    memmove(f->win, f->win + f->at, f->win_len - f->at);
    f->win_off += f->at;
    f->win_len -= f->at;
    f->at = 0;
    const int64_t got = vfs_read(a->node, f->win_off + f->win_len, f->win + f->win_len, WINDOW - f->win_len);
    f->win_len += got > 0 ? (size_t)got : 0;
}

static void window_at(audio_t *a, uint64_t off)
{
    flac_t *f = &a->fl;
    f->win_off = off;
    f->win_len = 0;
    f->at      = 0;
    const int64_t got = vfs_read(a->node, off, f->win, WINDOW);
    f->win_len = got > 0 ? (size_t)got : 0;
}

/* The next frame decoded into f->ch: its header, or 0 at the end or on damage it cannot get past. */
static int next_frame(audio_t *a, fhead_t *h)
{
    flac_t *f = &a->fl;
    for (int tries = 0; tries < 4096; tries++) {
        window_fill(a, f->max_frame > 0 && f->max_frame < WINDOW / 2 ? f->max_frame + 64 : WINDOW / 2);
        if (f->at + 6 > f->win_len) {
            return 0;
        }
        const uint8_t *p = f->win + f->at;
        const size_t   n = f->win_len - f->at;
        if (!frame_header(f, &a->info, p, n, h)) {
            /* Not a frame here: on to the next sync. */
            size_t k = 1;
            while (k + 1 < n && !(p[k] == 0xFF && (p[k + 1] & 0xFE) == 0xF8)) {
                k++;
            }
            f->at += k;
            continue;
        }
        br_t b = { p, n, h->header_len * 8, 0 };
        int  ok = h->channels <= a->info.channels;
        for (int c = 0; c < h->channels && ok; c++) {
            int bps = h->bps;
            if ((h->layout == 8 && c == 1) || (h->layout == 9 && c == 0) || (h->layout == 10 && c == 1)) {
                bps++; /* the side channel: one bit more */
            }
            ok = subframe(&b, f->ch[c], h->block, bps);
        }
        b.pos = (b.pos + 7) & ~(size_t)7;
        const size_t len = b.pos / 8 + 2;
        if (!ok || len > n || crc16(p, len - 2) != (uint16_t)(p[len - 2] << 8 | p[len - 1])) {
            f->at += 2; /* damaged, or a false sync: look further */
            continue;
        }
        f->at += len;
        /* The stereo undone. */
        int32_t *l = f->ch[0], *r = f->ch[1];
        for (uint32_t i = 0; i < h->block && h->layout != 0; i++) {
            if (h->layout == 8) {
                r[i] = l[i] - r[i];
            } else if (h->layout == 9) {
                l[i] = l[i] + r[i];
            } else {
                const int32_t mid = (int32_t)((uint32_t)l[i] << 1) | (r[i] & 1), side = r[i];
                l[i]              = (mid + side) >> 1;
                r[i]              = (mid - side) >> 1;
            }
        }
        f->next = h->first + h->block;
        return 1;
    }
    return 0;
}

static int flac_open(audio_t *a, char *err, size_t errcap)
{
    flac_t        *f = &a->fl;
    uint8_t        h[42];
    uint64_t       off = 0;
    const uint64_t size = a->node->size;
    if (vfs_read(a->node, 0, h, 10) != 10) {
        return 0;
    }
    if (memcmp(h, "ID3", 3) == 0) { /* an ID3v2 tag first: its size, seven bits a byte */
        off = 10 + ((uint64_t)(h[6] & 127) << 21 | (uint64_t)(h[7] & 127) << 14 | (uint64_t)(h[8] & 127) << 7 | (h[9] & 127));
        if (vfs_read(a->node, off, h, 4) != 4) {
            return 0;
        }
    }
    if (memcmp(h, "fLaC", 4) != 0) {
        ksnprintf(err, errcap, "not a FLAC file");
        return 0;
    }
    off += 4;
    int have_info = 0, last = 0;
    while (!last && off + 4 <= size) {
        if (vfs_read(a->node, off, h, 4) != 4) {
            return 0;
        }
        last              = h[0] >> 7;
        const int      t  = h[0] & 127;
        const uint32_t ln = (uint32_t)h[1] << 16 | (uint32_t)h[2] << 8 | h[3];
        if (t == 0 && ln >= 34 && vfs_read(a->node, off + 4, h, 34) == 34) {
            f->min_block    = (uint32_t)h[0] << 8 | h[1];
            f->max_block    = (uint32_t)h[2] << 8 | h[3];
            f->max_frame    = (uint32_t)h[7] << 16 | (uint32_t)h[8] << 8 | h[9];
            a->info.rate     = (uint32_t)h[10] << 12 | (uint32_t)h[11] << 4 | h[12] >> 4;
            a->info.channels = ((h[12] >> 1) & 7) + 1;
            a->info.bits     = ((h[12] & 1) << 4 | h[13] >> 4) + 1;
            a->info.frames   = (uint64_t)(h[13] & 15) << 32 | (uint64_t)h[14] << 24 | (uint64_t)h[15] << 16 |
                             (uint64_t)h[16] << 8 | h[17];
            memcpy(f->md5, h + 18, 16);
            for (int i = 0; i < 16; i++) {
                f->has_md5 |= f->md5[i] != 0;
            }
            have_info = 1;
        } else if (t == 4 && ln >= 8 && ln <= 65536) {
            /* A Vorbis comment: little-endian lengths, "KEY=value"s. */
            uint8_t *c = kmalloc(ln);
            if (c != NULL && vfs_read(a->node, off + 4, c, ln) == (int64_t)ln) {
                uint32_t p = 4 + le32(c);
                const uint32_t count = p + 4 <= ln ? le32(c + p) : 0;
                p += 4;
                for (uint32_t i = 0; i < count && p + 4 <= ln; i++) {
                    const uint32_t l = le32(c + p);
                    p += 4;
                    if (l > ln - p) {
                        break;
                    }
                    const char *s = (const char *)c + p;
                    struct {
                        const char *key;
                        char       *dst;
                        size_t      cap;
                    } keys[] = { { "title=", a->info.title, sizeof(a->info.title) }, { "artist=", a->info.artist, sizeof(a->info.artist) } };
                    for (int k = 0; k < 2; k++) {
                        const size_t kl = strlen(keys[k].key);
                        int          match = l > kl;
                        for (size_t j = 0; j < kl && match; j++) {
                            match = (s[j] | 32) == keys[k].key[j] || (s[j] == '=' && keys[k].key[j] == '=');
                        }
                        if (match && keys[k].dst[0] == '\0') {
                            const size_t vl = l - kl < keys[k].cap - 1 ? l - kl : keys[k].cap - 1;
                            memcpy(keys[k].dst, s + kl, vl);
                            keys[k].dst[vl] = '\0';
                        }
                    }
                    p += l;
                }
            }
            kfree(c);
        }
        off += 4 + ln;
    }
    if (!have_info || a->info.rate == 0 || a->info.bits < 4 || a->info.bits > 32 || f->max_block > AUDIO_BLOCK_MAX) {
        ksnprintf(err, errcap, "a FLAC file without its stream information");
        return 0;
    }
    f->data_off  = off;
    f->next      = 0;
    a->info.kind = "FLAC";
    return 1;
}

/* The window and a block's channels, the first time something is decoded:
 * a library opening each file for its tags needs none of them. */
static int flac_ready(audio_t *a)
{
    flac_t *f = &a->fl;
    if (f->win != NULL) {
        return 1;
    }
    f->win = kmalloc(WINDOW);
    for (int c = 0; c < a->info.channels && c < 8; c++) {
        f->ch[c] = kmalloc(sizeof(int32_t) * AUDIO_BLOCK_MAX);
        if (f->ch[c] == NULL) {
            kfree(f->win);
            f->win = NULL;
            return 0;
        }
    }
    if (f->win == NULL) {
        return 0;
    }
    window_at(a, f->data_off);
    return 1;
}

static int16_t to16(int32_t s, int bps)
{
    if (bps > 16) {
        return (int16_t)(s >> (bps - 16));
    }
    return (int16_t)((uint32_t)s << (16 - bps));
}

static uint32_t flac_read(audio_t *a, uint64_t at, int16_t *out, uint32_t cap, uint64_t *first)
{
    flac_t *f = &a->fl;
    fhead_t h;
    if (!flac_ready(a)) {
        return 0;
    }
    /* Behind, or far ahead: a guess at the byte, then on from the frame found there. */
    if (at < f->next || at > f->next + 10ULL * a->info.rate) {
        const uint64_t span = a->node->size - f->data_off;
        /* The byte as far in as the sample is; in 256s, so the product stays in 64 bits. */
        uint64_t off = a->info.frames > 0 ? f->data_off + (((span >> 8) * at / a->info.frames) << 8) : f->data_off;
        for (int back = 0; back < 64; back++) {
            window_at(a, off);
            if (!next_frame(a, &h)) {
                return 0;
            }
            if (h.first <= at || off == f->data_off) {
                break;
            }
            off = off > f->data_off + 65536 ? off - 65536 : f->data_off; /* past it: further back */
        }
        if (h.first <= at && at < h.first + h.block) {
            goto have;
        }
    }
    do {
        if (!next_frame(a, &h)) {
            return 0;
        }
    } while (h.first + h.block <= at);
have:
    *first = h.first;
    const uint32_t n = h.block < cap ? h.block : cap;
    for (uint32_t i = 0; i < n; i++) {
        out[i * 2]     = to16(f->ch[0][i], h.bps);
        out[i * 2 + 1] = to16(f->ch[h.channels > 1 ? 1 : 0][i], h.bps);
    }
    return n;
}

/* -- either ---------------------------------------------------------------------------------- */

audio_t *audio_open(const char *path, char *err, size_t errcap)
{
    audio_t *a = kzalloc(sizeof(audio_t));
    if (a == NULL) {
        ksnprintf(err, errcap, "out of memory");
        return NULL;
    }
    err[0] = '\0';
    if (vfs_lookup(path, NULL, &a->node) != VFS_OK || a->node->type != VFS_FILE) {
        ksnprintf(err, errcap, "no such file");
        kfree(a);
        return NULL;
    }
    a->is_flac = ends_with(path, ".flac");
    const int ok = a->is_flac ? flac_open(a, err, errcap) : wav_open(a, err, errcap);
    if (!ok) {
        if (err[0] == '\0') {
            ksnprintf(err, errcap, "cannot be read");
        }
        audio_close(a);
        return NULL;
    }
    return a;
}

const audio_info_t *audio_info(const audio_t *a)
{
    return &a->info;
}

uint32_t audio_read(audio_t *a, uint64_t at, int16_t *out, uint32_t cap, uint64_t *first)
{
    return a->is_flac ? flac_read(a, at, out, cap, first) : wav_read(a, at, out, cap, first);
}

int audio_verify(audio_t *a, uint64_t *frames)
{
    *frames = 0;
    if (!a->is_flac) {
        /* Nothing to check against: every frame read, which is the test. */
        int16_t *buf = kmalloc(4096 * 4);
        uint64_t first;
        uint32_t n;
        while (buf != NULL && (n = wav_read(a, *frames, buf, 4096, &first)) > 0) {
            *frames += n;
        }
        kfree(buf);
        return -1;
    }
    flac_t *f = &a->fl;
    if (!flac_ready(a)) {
        return 0;
    }
    window_at(a, f->data_off);
    f->next = 0;
    md5_t m;
    md5_init(&m);
    fhead_t      h;
    uint8_t     *bytes = kmalloc((size_t)AUDIO_BLOCK_MAX * 8 * 4);
    const int    bw    = (a->info.bits + 7) / 8;
    if (bytes == NULL) {
        return 0;
    }
    /* The MD5 is of the samples as the file had them: every channel, little-endian, (bits + 7) / 8 bytes each. */
    while (next_frame(a, &h)) {
        size_t o = 0;
        for (uint32_t i = 0; i < h.block; i++) {
            for (int c = 0; c < h.channels; c++) {
                const int32_t s = f->ch[c][i];
                for (int k = 0; k < bw; k++) {
                    bytes[o++] = (uint8_t)(s >> (8 * k));
                }
            }
        }
        md5_update(&m, bytes, o);
        *frames += h.block;
    }
    kfree(bytes);
    uint8_t got[16];
    md5_final(&m, got);
    window_at(a, f->data_off);
    f->next = 0;
    return !f->has_md5 ? -1 : memcmp(got, f->md5, 16) == 0;
}

/* -- a player's feed ----------------------------------------------------------------------- */

int audio_feed_init(audio_feed_t *f, audio_t *a, uint32_t out_rate)
{
    memset(f, 0, sizeof(*f));
    f->a    = a;
    f->buf  = kmalloc(sizeof(int16_t) * 2 * (AUDIO_BLOCK_MAX + 1));
    f->step = ((uint64_t)a->info.rate << 16) / out_rate;
    return f->buf != NULL;
}

void audio_feed_seek(audio_feed_t *f, uint64_t frame)
{
    f->pos16 = frame << 16;
    f->eof   = 0;
    f->n     = 0;
}

/* Frame i at hand, and i + 1 after it unless i is the last: 0 past the end. */
static int feed_at(audio_feed_t *f, uint64_t i)
{
    if (i >= f->first && i + 1 < f->first + f->n) {
        return 1;
    }
    if (i >= f->first && i < f->first + f->n) {
        if (f->eof) {
            return 1; /* the very last: its own neighbour */
        }
        /* The block's last frame: kept, the next block read in after it. */
        memmove(f->buf, f->buf + (i - f->first) * 2, sizeof(int16_t) * 2);
        uint64_t       nf;
        const uint32_t nn = audio_read(f->a, i + 1, f->buf + 2, AUDIO_BLOCK_MAX, &nf);
        f->first          = i;
        if (nn == 0 || nf != i + 1) {
            f->eof = 1, f->n = 1;
        } else {
            f->n = nn + 1;
        }
        return 1;
    }
    if (f->eof && i >= f->first + f->n) {
        return 0;
    }
    uint64_t       nf;
    const uint32_t nn = audio_read(f->a, i, f->buf, AUDIO_BLOCK_MAX, &nf);
    if (nn == 0 || i < nf || i >= nf + nn) {
        f->eof = 1, f->n = 0;
        return 0;
    }
    f->first = nf, f->n = nn;
    return feed_at(f, i);
}

uint32_t audio_feed(audio_feed_t *f, int16_t *out, uint32_t n)
{
    uint32_t k = 0;
    for (; k < n; k++) {
        const uint64_t i = f->pos16 >> 16;
        if (!feed_at(f, i)) {
            break;
        }
        const uint32_t at   = (uint32_t)(i - f->first);
        const uint32_t nx   = at + 1 < f->n ? at + 1 : at;
        const int32_t  frac = (int32_t)(f->pos16 & 0xFFFF);
        for (int c = 0; c < 2; c++) {
            const int32_t x = f->buf[at * 2 + c], y = f->buf[nx * 2 + c];
            out[k * 2 + c]  = (int16_t)(x + (((y - x) * frac) >> 16));
        }
        f->pos16 += f->step;
    }
    return k;
}

void audio_feed_free(audio_feed_t *f)
{
    kfree(f->buf);
    f->buf = NULL;
}

void audio_close(audio_t *a)
{
    if (a == NULL) {
        return;
    }
    kfree(a->fl.win);
    for (int c = 0; c < 8; c++) {
        kfree(a->fl.ch[c]);
    }
    kfree(a);
}
