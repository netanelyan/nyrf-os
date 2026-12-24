/* The screen's backlight, on a laptop with Intel graphics
 * (kernel/dev/backlight.c): the display engine's PWM, read as the
 * firmware left it and turned up or down from there. */
#ifndef NYRF_BACKLIGHT_H
#define NYRF_BACKLIGHT_H

int  backlight_init(void);      /* once: the registers read and logged; 1 if it can be driven */
int  backlight_available(void);
int  backlight_level(void);     /* 5..100 */
void backlight_set(int percent); /* never below 5: a dark screen could not be seen to be fixed */

#endif /* NYRF_BACKLIGHT_H */
