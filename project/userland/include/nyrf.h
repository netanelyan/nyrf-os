/* nyrf's user library: the system calls, and enough of a C library to
 * write programs with. See include/kernel/proc.h for what the calls do.
 *
 * No floating point: programs are built -mgeneral-regs-only, as the kernel
 * is, because it does not keep a process's FPU state across switches. */
#ifndef NYRF_USER_H
#define NYRF_USER_H

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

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

typedef struct {
    uint64_t uptime_ns, mem_total, mem_free;
    uint32_t tasks, procs;
    char     os[32];
} sysinfo_t;

/* -- system calls -- */
void     exit(int status) __attribute__((noreturn));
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
int      getkey(uint64_t timeout_ms); /* 0 if none came */
int      sysinfo(sysinfo_t *out);

/* -- strings and memory -- */
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
char  *strcpy(char *d, const char *s);
char  *strncpy(char *d, const char *s, size_t n);
char  *strchr(const char *s, int c);
void  *memcpy(void *d, const void *s, size_t n);
void  *memmove(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
long   atol(const char *s);
int    atoi(const char *s);

void *malloc(size_t n);
void *calloc(size_t n, size_t size);
void *realloc(void *p, size_t n);
void  free(void *p);

/* -- output and input -- */
int  vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap);
int  snprintf(char *buf, size_t cap, const char *fmt, ...);
int  printf(const char *fmt, ...);
int  puts(const char *s);
int  putchar(int c);
/* A line from the terminal, without its newline: its length; -1 at the end. */
int  readline(char *buf, size_t cap);

uint32_t rand(void);
void     srand(uint32_t seed);

#endif /* NYRF_USER_H */
