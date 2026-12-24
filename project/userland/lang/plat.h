/* The ground nyrf's interpreters stand on: python and lua are written over
 * this small layer and nothing else of the system, so the same sources
 * build into /bin on nyrf and into an ordinary program on another system,
 * where their test suites run in seconds beside the real CPython and Lua.
 *
 * Which system it is comes from the compiler: /bin's programs are built
 * freestanding (__STDC_HOSTED__ is 0), against userland/include/nyrf.h; a
 * hosted build gets the C library and POSIX. Either way the names below
 * mean the same thing, and the C library's own memcpy, strlen, snprintf,
 * strtod and the functions of <math.h> are there under their usual names.
 *
 * Also here, because both interpreters need them and C has no portable
 * form of them: a non-local jump (plat_setjmp), and the switch between
 * stacks that Lua's coroutines run on (plat_ctx_*). */
#ifndef LANG_PLAT_H
#define LANG_PLAT_H

#if defined(__STDC_HOSTED__) && __STDC_HOSTED__ == 1
#define PLAT_HOST 1
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef M_PI
#define M_PI  3.14159265358979323846
#define M_E   2.71828182845904523536
#define M_LN2 0.69314718055994530942
#endif
#else
#define PLAT_NYRF 1
#include <nyrf.h>
#endif

/* -- output and input: file descriptors, as the system has them -- */
long plat_write(int fd, const void *buf, size_t n);
long plat_read(int fd, void *buf, size_t n);
int  plat_isatty(int fd);

/* A line from the terminal, editable and with history on nyrf (libc's
 * readline), without its newline: its length; -1 at the end. */
int plat_readline(const char *prompt, char *buf, size_t cap);

/* -- files: negative answers are -errno (2 not there, 17 exists, 20 not a
 * directory, 21 a directory, 39 not empty ...), as nyrf's calls give them -- */
#define PLAT_READ   0
#define PLAT_WRITE  1 /* created, emptied */
#define PLAT_APPEND 2

int  plat_open(const char *path, int mode); /* a descriptor, or negative */
int  plat_close(int fd);
long plat_seek(int fd, long off, int whence); /* whence 0 set, 1 here, 2 end */

typedef struct {
    uint64_t size;
    uint64_t mtime; /* seconds since 1970 */
    int      isdir;
} plat_stat_t;

int  plat_stat(const char *path, plat_stat_t *st);   /* 0, or negative if not there */
int  plat_remove(const char *path);                  /* a file or an empty directory */
int  plat_rename(const char *from, const char *to);
int  plat_mkdir(const char *path);
int  plat_chdir(const char *path);
int  plat_getcwd(char *buf, size_t cap);
/* The i-th name in a directory (i from 0) into name: 1, or 0 past the last,
 * negative if it is not a directory. "." and ".." are not given. */
int  plat_listdir(const char *path, int i, char *name, size_t cap, int *isdir);

/* -- time and the terminal -- */
double   plat_time(void);      /* seconds since 1970, with a fraction */
uint64_t plat_clock_ns(void);  /* nanoseconds since some start, never going back */
void     plat_sleep_ms(uint64_t ms);
int      plat_getkey(int timeout_ms); /* a key (nyrf.h's codes), 0 if none came */
void     plat_termsize(int *cols, int *rows);

void plat_exit(int status) __attribute__((noreturn));
const char *plat_getenv(const char *name); /* NULL on nyrf, which has none */

/* -- a jump out of a computation, as setjmp/longjmp -- */
#ifdef PLAT_HOST
typedef jmp_buf plat_jmp_t;
#define plat_setjmp(b)     setjmp(b)
#define plat_longjmp(b, v) longjmp(b, v)
#else
typedef uint64_t plat_jmp_t[8];
int  plat_setjmp(plat_jmp_t b) __attribute__((returns_twice));
void plat_longjmp(plat_jmp_t b, int v) __attribute__((noreturn));
#endif

/* -- stacks of our own: a coroutine runs fn(arg) on [stack, stack + size).
 * plat_ctx_switch saves where this one is into *from and goes to *to. A
 * context made by plat_ctx_make must not return from fn: it switches away
 * for the last time instead. -- */
typedef struct {
    void *sp;
} plat_ctx_t;

void plat_ctx_make(plat_ctx_t *c, void *stack, size_t size, void (*fn)(void *), void *arg);
void plat_ctx_switch(plat_ctx_t *from, plat_ctx_t *to);

/* -- memory the C library does not have, fast: these run in every loop -- */
void plat_copy(void *d, const void *s, size_t n);
void plat_zero(void *d, size_t n);
void *plat_memchr(const void *s, int c, size_t n); /* nyrf's C library has no memchr */

#endif /* LANG_PLAT_H */
