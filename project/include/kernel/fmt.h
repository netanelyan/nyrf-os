/* Formatted output into a buffer: a freestanding vsnprintf.
 *
 * serial_printf() in kernel/dev/serial.c is deliberately tiny - fixed 64-bit
 * arguments, no widths - because it has to work in the bootloader too. The
 * terminal needs tables that line up, so this one implements the usual C
 * subset, with standard C argument types:
 *
 *   flags      -  left-justify   +  sign always   0  pad with zeros
 *   width      a number, or * taken from the arguments
 *   precision  .N, for %s only: at most N characters
 *   length     l, ll, z
 *   conversion d i u x X c s p %
 *
 * Because the argument types are the standard ones, the compiler can check
 * every call: kvsnprintf and anything built on it carry
 * __attribute__((format(printf, ...))), so a mismatched argument is a build
 * warning instead of garbage on screen.
 */
#ifndef NYRF_FMT_H
#define NYRF_FMT_H

#include <stdarg.h>
#include <stddef.h>

/* Writes at most size - 1 characters plus a terminator. Returns the length
 * the full result would have had, as C's vsnprintf does, so truncation can
 * be detected by comparing against size. */
int kvsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int ksnprintf(char *buf, size_t size, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#endif /* NYRF_FMT_H */
