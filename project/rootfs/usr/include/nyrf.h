#ifndef _NYRF_H
#define _NYRF_H
/* nyrf's system calls, and the C library with them - for programs that cc
 * compiles on nyrf. The same calls as the /bin programs' header has
 * (userland/include/nyrf.h); the numbers are the kernel's (proc.h). */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

#define O_READ   0
#define O_WRITE  1 /* created, emptied */
#define O_APPEND 2

#define KEY_UP     0x100
#define KEY_DOWN   0x101
#define KEY_LEFT   0x102
#define KEY_RIGHT  0x103
#define KEY_HOME   0x104
#define KEY_END    0x105
#define KEY_DELETE 0x106
#define KEY_PGUP   0x107
#define KEY_PGDN   0x108

typedef struct {
    char     name[64];
    uint32_t type; /* 1 a file, 2 a directory */
    uint32_t pad;
    uint64_t size;
} dirent_t;

/* What stat() says of a path. */
typedef struct {
    uint64_t size;
    uint64_t mtime; /* seconds since 1970, UTC */
    uint32_t type;  /* 1 a file, 2 a directory */
    uint32_t pad;
} stat_t;

#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif

typedef struct {
    uint64_t uptime_ns, mem_total, mem_free;
    uint32_t tasks, procs;
    char     os[32];
} sysinfo_t;

long     write(int fd, const void *buf, size_t n);
long     read(int fd, void *buf, size_t n);
int      open(const char *path, int mode);
int      close(int fd);
int      getpid(void);
void     sleep_ms(uint64_t ms);
uint64_t uptime_ns(void);
void    *sbrk(long increment);
int      readdir(const char *path, uint64_t index, dirent_t *out);
int      getcwd(char *buf, size_t n);
void     yield(void);
int      getkey(uint64_t timeout_ms); /* a key, or 0 if none came in time */
int      sysinfo(sysinfo_t *out);
int      spawn(const char *path, char **argv);
int      wait(int pid, int *status);
void     termsize(int *cols, int *rows);
int      isatty(int fd);
/* time() is C's - time(NULL) or time(&t) - and nyrf's own programs call it as time() */
long     __time_ptr(long *t, ...);
#ifndef _NYRF_TIME
#define _NYRF_TIME
#define time(...) __time_ptr(__VA_ARGS__ __VA_OPT__(,) 0)
#endif

/* -- files and directories: 0 (lseek: the new offset), or negative -- */
int      stat(const char *path, stat_t *out);
int      unlink(const char *path); /* a file, or an empty directory */
int      mkdir(const char *path);
#ifndef _NYRF_RENAME
#define _NYRF_RENAME
int      rename(const char *from, const char *to);
#endif
long     lseek(int fd, long offset, int whence);
int      chdir(const char *path);
/* A line from the terminal, without its newline: its length; -1 at the end. */
int      readline(char *buf, size_t cap);
#endif
