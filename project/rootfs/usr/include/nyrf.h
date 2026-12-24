#ifndef _NYRF_H
#define _NYRF_H
/* nyrf's system calls, and the C library with them - for programs that cc
 * compiles on nyrf. The same calls as the /bin programs' header has. */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define O_READ   0
#define O_WRITE  1
#define O_APPEND 2

#define KEY_UP    0x100
#define KEY_DOWN  0x101
#define KEY_LEFT  0x102
#define KEY_RIGHT 0x103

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

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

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
uint64_t time(void);
void     sleep_ms(uint64_t ms);
uint64_t uptime_ns(void);
void    *sbrk(long increment);
int      readdir(const char *path, uint64_t index, dirent_t *out);
int      getcwd(char *buf, size_t n);
void     yield(void);
int      getkey(uint64_t timeout_ms);
int      sysinfo(sysinfo_t *out);
int      spawn(const char *path, char **argv);
int      wait(int pid, int *status);
void     termsize(int *cols, int *rows);
int      isatty(int fd);

/* -- files and directories: 0 (lseek: the new offset), or negative -- */
int      stat(const char *path, stat_t *out);
int      unlink(const char *path); /* a file, or an empty directory */
int      mkdir(const char *path);
int      rename(const char *from, const char *to);
long     lseek(int fd, long offset, int whence);
int      chdir(const char *path);
int      readline(char *buf, size_t cap);
#endif
