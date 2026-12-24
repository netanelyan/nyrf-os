/* nyrf's user library: the system calls, and enough of a C library to
 * write programs with. See include/kernel/proc.h for what the calls do.
 *
 * Programs have floating point: the kernel keeps each one's x87 and SSE
 * registers as it moves between CPUs. printf has %f, %e and %g, and
 * userland/lib/math.c the usual functions of doubles. */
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
#define KEY_HOME   0x104
#define KEY_END    0x105
#define KEY_DELETE 0x106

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
/* Another program, running beside this one: its pid, or negative. A name
 * without '/' is looked for in /bin; argv ends with NULL, argv[0] its name.
 * It shares this one's terminal, and Ctrl+C ends both. */
int      spawn(const char *path, char *const argv[]);
/* Until one this program started ends (pid, or -1 for any): its pid, and
 * its exit status into *status if that is not NULL. Negative if there is
 * none to wait for. A program's end waits for the ones it did not. */
int      wait(int pid, int *status);
void     termsize(int *cols, int *rows); /* the terminal's, in characters */
int      isatty(int fd);                 /* 1 if fd is the terminal, 0 if a file or a pipe */

/* -- files and directories: 0 (lseek: the new offset), or negative -- */
int      stat(const char *path, stat_t *out);
int      unlink(const char *path); /* a file, or an empty directory */
int      mkdir(const char *path);
int      rename(const char *from, const char *to);
long     lseek(int fd, long offset, int whence);
int      chdir(const char *path);

/* -- strings and memory -- */
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
char  *strcpy(char *d, const char *s);
char  *strncpy(char *d, const char *s, size_t n);
char  *strchr(const char *s, int c);
char  *strrchr(const char *s, int c);
char  *strstr(const char *s, const char *needle);
char  *strcat(char *d, const char *s);
void  *memcpy(void *d, const void *s, size_t n);
void  *memmove(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
void  *memchr(const void *s, int c, size_t n);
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
/* A line from the terminal, without its newline: its length; -1 at the end.
 * On the terminal itself the line can be edited - Left, Right, Home, End,
 * Backspace, Delete, Ctrl+U/K/W - and Up and Down bring back the lines
 * entered before (userland/lib/readline.c); from a pipe or a file it is
 * the next line as it is. */
int  readline(char *buf, size_t cap);
int  readline_edit(char *buf, size_t cap); /* the terminal's half of readline */

uint32_t rand(void);
void     srand(uint32_t seed);

/* -- math (userland/lib/math.c) -- */
#define M_PI      3.14159265358979323846
#define M_PI_2    1.57079632679489661923
#define M_E       2.71828182845904523536
#define M_LN2     0.69314718055994530942
#define M_LN10    2.30258509299404568402
#define M_SQRT2   1.41421356237309504880
#define M_SQRT1_2 0.70710678118654752440
#define INFINITY  (__builtin_inf())
#define NAN       (__builtin_nan(""))
double fabs(double x);
double sqrt(double x);
double trunc(double x);
double floor(double x);
double ceil(double x);
double round(double x);
double fmod(double x, double y);
double exp(double x);
double log(double x);
double log2(double x);
double log10(double x);
double pow(double x, double y);
double sin(double x);
double cos(double x);
double tan(double x);
double asin(double x);
double acos(double x);
double atan(double x);
double atan2(double y, double x);
double sinh(double x);
double cosh(double x);
double tanh(double x);
double hypot(double x, double y);
int    isnan(double x);
int    isinf(double x);
double strtod(const char *s, char **end);
double atof(const char *s);

#endif /* NYRF_USER_H */
