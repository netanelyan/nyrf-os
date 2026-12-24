#ifndef NYRF_AUDIO_H
#define NYRF_AUDIO_H

#include <stddef.h>
#include <stdint.h>

/* Sound files, decoded (kernel/lib/audio.c): WAV - PCM of 8 to 32 bits,
 * integer or float - and FLAC, read a piece at a time where they lie.
 * Music plays them, and so does `play` in the shell. */

typedef struct audio audio_t;

typedef struct {
    const char *kind; /* "WAV", "FLAC" */
    uint32_t    rate;
    int         channels, bits;
    uint64_t    frames; /* samples per channel; 0 if the file does not say */
    char        title[96], artist[64];
} audio_info_t;

int      audio_handles(const char *name); /* by its extension */
audio_t *audio_open(const char *path, char *err, size_t errcap);
const audio_info_t *audio_info(const audio_t *a);
/* The frames from `at` - or, for FLAC, the block that holds `at`, from its
 * start - as 16-bit stereo, at most cap of them: how many, and where the
 * first one is in *first. 0 at the end, or on a damaged file. */
uint32_t audio_read(audio_t *a, uint64_t at, int16_t *out, uint32_t cap, uint64_t *first);
/* Every frame decoded, from the start, and FLAC's MD5 of them checked:
 * 1 matches, 0 does not, -1 if the file has none to check against. */
int  audio_verify(audio_t *a, uint64_t *frames);
void audio_close(audio_t *a);

#define AUDIO_BLOCK_MAX 65536 /* the most audio_read() returns at once: FLAC's largest block */

/* For a player: the file read on, block after block, and stepped through
 * at another rate - linear between frames - into 16-bit stereo. */
typedef struct {
    audio_t *a;
    int16_t *buf; /* frames [first, first + n) */
    uint64_t first;
    uint32_t n;
    int      eof;
    uint64_t pos16; /* where it is: a frame number, in 1/65536ths */
    uint64_t step;  /* how far each frame out moves it */
} audio_feed_t;

int  audio_feed_init(audio_feed_t *f, audio_t *a, uint32_t out_rate); /* 0 if out of memory */
void audio_feed_seek(audio_feed_t *f, uint64_t frame);
/* Up to n frames into out: how many - fewer only at the end. */
uint32_t audio_feed(audio_feed_t *f, int16_t *out, uint32_t n);
void     audio_feed_free(audio_feed_t *f);

#endif /* NYRF_AUDIO_H */
