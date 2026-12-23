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
 * falling filter - for Comet, the shell (beep) and the desktop. */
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
void        sound_set_volume(int percent);
int         sound_volume(void);

#endif /* NYRF_SOUND_H */
