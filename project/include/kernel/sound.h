/* Sound (kernel/dev/sound.c): Intel High Definition Audio, and a mixer.
 *
 * The controller is found on PCI (class 4, subclass 3), its codec walked
 * for an output pin and the converter behind it, and one output stream
 * runs for good: 48 kHz, 16-bit stereo, round a 64 KiB ring of sixteen
 * pages. A task wakes every 5 ms, reads where the card is, and mixes up to
 * 40 ms ahead of it - silence when nothing plays - from up to eight
 * voices, each a buffer of samples made once.
 *
 * The sounds are made, not recorded: tones with envelopes, noise through a
 * falling filter - for Comet, the shell (beep) and the desktop.
 *
 * Music comes as a stream: stereo frames at 48 kHz, written by a player
 * into two seconds of ring and taken by the mixer as the card wants them.
 * One player at a time has it. */
#ifndef NYRF_SOUND_H
#define NYRF_SOUND_H

#include <stddef.h>
#include <stdint.h>

#define SFX_START   0 /* a game begins: an arpeggio up */
#define SFX_COLLECT 1 /* a gem: two bright notes */
#define SFX_CRASH   2 /* the end of a run: noise, falling */
#define SFX_CHIME   3 /* a notification */
#define SFX_CLICK   4
#define SFX_SHUTTER 5 /* a screenshot */
#define SFX_COUNT   6

int         sound_init(void); /* at boot: 1 if there is a card with an output */
int         sound_available(void);
const char *sound_describe(void);
void        sound_play(int sfx);
void        sound_tone(int hz, int ms);   /* a beep, of any pitch */
void        sound_set_volume(int percent); /* 0..100, heard as its square; ends a mute */
int         sound_volume(void);            /* the level heard: 0 while muted */
int         sound_level(void);             /* the level, muted or not */
void        sound_set_muted(int on);       /* the mixer silent, and the codec's converters muted */
int         sound_muted(void);

#define SOUND_RATE 48000
int      sound_stream_open(void);  /* 1 if the stream is now the caller's; 0 if no card, or taken */
void     sound_stream_close(void);
uint32_t sound_stream_space(void); /* frames that fit in the ring now */
uint32_t sound_stream_write(const int16_t *lr, uint32_t frames);
void     sound_stream_pause(int paused);
void     sound_stream_flush(void);  /* what is queued, dropped - for a seek - and the count started again */
uint64_t sound_stream_played(void); /* frames the mixer has taken since open or flush */
int      sound_scope(int16_t *out, int n); /* the last n frames mixed, as one channel */

#endif /* NYRF_SOUND_H */
