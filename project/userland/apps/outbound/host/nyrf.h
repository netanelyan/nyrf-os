/* Outbound off nyrf: the parts of <nyrf.h> the game uses, on a host's C
 * library, so the renderer and the simulation can be built and run on the
 * development machine (host/gui_host.c, host/build.sh). Only for working on
 * the game; nyrf's own build never sees this directory. */
#ifndef NYRF_USER_H
#define NYRF_USER_H

#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OB_HOST 1 /* main.c's profile reads the real clock */

#define O_READ   0
#define O_WRITE  1

#define KEY_UP    0x100
#define KEY_DOWN  0x101
#define KEY_LEFT  0x102
#define KEY_RIGHT 0x103

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_LN2
#define M_LN2 0.69314718055994530942
#endif

uint64_t uptime_ns(void);
void     sleep_ms(uint64_t ms);
int      host_open(const char *path, int mode);
long     host_write(int fd, const void *buf, size_t n);
int      host_close(int fd);
#define open(p, m)     host_open(p, m)
#define write(f, b, n) host_write(f, b, n)
#define close(f)       host_close(f)

#endif
