/* nyrf.h for building nyrf's programs on Linux, to try them there: cc, c,
 * make and as are plain C over nyrf's library, and with this header in
 * place of userland/include/nyrf.h they build with gcc and run on the
 * host. What they make is still for nyrf; tools/host/nyrfemu.c runs that.
 *
 *   gcc -Itools/host -DCC_ROOT='"rootfs"' userland/bin/cc.c -o cc
 *
 * The calls are nyrf's, done with the host's: open's modes, stat's
 * record, readdir by index, spawn and wait. A program given to spawn by
 * name is looked for in $NYRF_BIN, and a program for nyrf is run through
 * $NYRFEMU when that is set. */
#ifndef NYRF_HOST_H
#define NYRF_HOST_H

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* nyrf's modes for open(), in place of the host's: the host's O_APPEND is
 * kept under another name for nyrf_open(). */
enum { HOST_O_APPEND = O_APPEND };
#undef O_APPEND
#define O_READ   0
#define O_WRITE  1
#define O_APPEND 2

#define KEY_UP     0x100
#define KEY_DOWN   0x101
#define KEY_LEFT   0x102
#define KEY_RIGHT  0x103
#define KEY_HOME   0x104
#define KEY_END    0x105
#define KEY_DELETE 0x106

typedef struct {
    char     name[64];
    uint32_t type; /* 1 a file, 2 a directory */
    uint32_t pad;
    uint64_t size;
} dirent_t;

typedef struct {
    uint64_t size;
    uint64_t mtime;
    uint32_t type;
    uint32_t pad;
} stat_t;

static inline int nyrf_open(const char *path, int mode)
{
    const int flags = mode == O_WRITE ? O_WRONLY | O_CREAT | O_TRUNC : mode == O_APPEND ? O_WRONLY | O_CREAT | HOST_O_APPEND : O_RDONLY;
    const int fd    = open(path, flags, 0644);
    if (fd >= 0 && mode == O_READ) {
        struct stat st;
        if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
            close(fd);
            return -21;
        }
    }
    return fd < 0 ? -errno : fd;
}

static inline int nyrf_stat(const char *path, stat_t *out)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        return -errno;
    }
    out->size  = (uint64_t)st.st_size;
    out->mtime = (uint64_t)st.st_mtime;
    out->type  = S_ISDIR(st.st_mode) ? 2 : 1;
    out->pad   = 0;
    return 0;
}

static inline int nyrf_unlink(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        return rmdir(path) == 0 ? 0 : -errno;
    }
    return unlink(path) == 0 ? 0 : -errno;
}

static inline int nyrf_mkdir(const char *path)
{
    return mkdir(path, 0755) == 0 ? 0 : -errno;
}

static inline int nyrf_readdir(const char *path, uint64_t index, dirent_t *out)
{
    DIR *d = opendir(path);
    if (d == NULL) {
        return -errno;
    }
    struct dirent *e;
    uint64_t       i = 0;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        if (i++ == index) {
            memset(out, 0, sizeof(*out));
            snprintf(out->name, sizeof(out->name), "%s", e->d_name);
            char        full[4096];
            struct stat st;
            snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
            if (stat(full, &st) == 0) {
                out->type = S_ISDIR(st.st_mode) ? 2 : 1;
                out->size = (uint64_t)st.st_size;
            }
            closedir(d);
            return 1;
        }
    }
    closedir(d);
    return 0;
}

static inline uint64_t uptime_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static inline void sleep_ms(uint64_t ms)
{
    usleep((useconds_t)(ms * 1000));
}

static inline int nyrf_getcwd(char *buf, size_t n)
{
    return getcwd(buf, n) != NULL ? (int)strlen(buf) + 1 : -errno;
}

static inline int nyrf_chdir(const char *path)
{
    return chdir(path) == 0 ? 0 : -errno;
}

static inline int nyrf_rename(const char *from, const char *to)
{
    return rename(from, to) == 0 ? 0 : -errno;
}

/* A program for nyrf - an ELF that is not the host's, or one cc made - goes
 * through $NYRFEMU; anything else runs as it is. */
static inline int nyrf_spawn(const char *path, char **argv)
{
    char found[4096];
    if (strchr(path, '/') == NULL) {
        const char *bin = getenv("NYRF_BIN");
        snprintf(found, sizeof(found), "%s/%s", bin != NULL ? bin : "/bin", path);
        path = found;
    }
    const pid_t pid = fork();
    if (pid < 0) {
        return -errno;
    }
    if (pid == 0) {
        const char *emu = getenv("NYRFEMU");
        if (emu != NULL && emu[0] != '\0') {
            int n = 0;
            while (argv[n] != NULL) {
                n++;
            }
            char **v = calloc((size_t)n + 4, sizeof(char *));
            v[0]     = (char *)emu;
            v[1]     = (char *)path;
            for (int i = 1; i < n; i++) {
                v[i + 1] = argv[i];
            }
            execv(emu, v);
        }
        execv(path, argv);
        _exit(127);
    }
    return (int)pid;
}

static inline int nyrf_wait(int pid, int *status)
{
    int         st;
    const pid_t r = waitpid(pid, &st, 0);
    if (r < 0) {
        return -errno;
    }
    if (status != NULL) {
        *status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    }
    return (int)r;
}

static inline void termsize(int *cols, int *rows)
{
    struct winsize w;
    if (ioctl(1, TIOCGWINSZ, &w) == 0 && w.ws_col > 0) {
        *cols = w.ws_col, *rows = w.ws_row;
    } else {
        *cols = 80, *rows = 24;
    }
}

/* A key: raw from the terminal, arrows decoded; 0 if none came in time. */
static inline int getkey(uint64_t timeout_ms)
{
    struct termios old, raw;
    const int      tty = tcgetattr(0, &old) == 0;
    if (tty) {
        raw = old;
        raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
        tcsetattr(0, TCSANOW, &raw);
    }
    struct pollfd p = { 0, POLLIN, 0 };
    int           k = 0;
    unsigned char c;
    if (poll(&p, 1, (int)timeout_ms) > 0 && read(0, &c, 1) == 1) {
        k = c;
        if (c == 27 && poll(&p, 1, 20) > 0 && read(0, &c, 1) == 1 && c == '[' && read(0, &c, 1) == 1) {
            k = c == 'A' ? KEY_UP : c == 'B' ? KEY_DOWN : c == 'C' ? KEY_RIGHT : c == 'D' ? KEY_LEFT : c == 'H' ? KEY_HOME
                : c == 'F' ? KEY_END : 27;
            if (c == '3' && read(0, &c, 1) == 1) {
                k = KEY_DELETE;
            }
        }
    }
    if (tty) {
        tcsetattr(0, TCSANOW, &old);
    }
    return k;
}

static inline int readline(char *buf, size_t cap)
{
    if (fgets(buf, (int)cap, stdin) == NULL) {
        return -1;
    }
    size_t n = strlen(buf);
    if (n > 0 && buf[n - 1] == '\n') {
        buf[--n] = '\0';
    }
    return (int)n;
}

#define NYRF_TIME()      ((uint64_t)time(NULL))
#define open(p, m)       nyrf_open(p, m)
#define stat(p, o)       nyrf_stat(p, o)
#define unlink(p)        nyrf_unlink(p)
#define mkdir(p)         nyrf_mkdir(p)
#define readdir(p, i, o) nyrf_readdir(p, i, o)
#define getcwd(b, n)     nyrf_getcwd(b, n)
#define chdir(p)         nyrf_chdir(p)
#define rename(a, b)     nyrf_rename(a, b)
#define spawn(p, a)      nyrf_spawn(p, a)
#define wait(p, s)       nyrf_wait(p, s)

#endif
