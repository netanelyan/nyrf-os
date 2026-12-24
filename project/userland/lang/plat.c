/* The platform layer of userland/lang/plat.h: nyrf's system calls in one
 * half, POSIX in the other, the same functions on top of both.
 *
 * nyrf's half is thin, because its calls were made for programs like
 * these: open, read and write take the same modes, stat and readdir give
 * a file's size and kind. What it lacks is a clock with a fraction of a
 * second in it, so plat_time starts from the wall clock's whole second and
 * counts on with the monotonic one. The jumps and stack switches are a few
 * instructions of assembly, the same for both halves on x86-64. */

#if defined(__STDC_HOSTED__) && __STDC_HOSTED__ == 1
#define _DEFAULT_SOURCE 1
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#endif

#include "plat.h"

/* -- the jump and the stack switch: x86-64, System V -------------------------------------- */

#ifdef PLAT_NYRF
__asm__(".text\n"
        ".globl plat_setjmp\n"
        "plat_setjmp:\n"
        "    mov %rbx, 0(%rdi)\n"
        "    mov %rbp, 8(%rdi)\n"
        "    mov %r12, 16(%rdi)\n"
        "    mov %r13, 24(%rdi)\n"
        "    mov %r14, 32(%rdi)\n"
        "    mov %r15, 40(%rdi)\n"
        "    lea 8(%rsp), %rdx\n"
        "    mov %rdx, 48(%rdi)\n"
        "    mov (%rsp), %rdx\n"
        "    mov %rdx, 56(%rdi)\n"
        "    xor %eax, %eax\n"
        "    ret\n"
        ".globl plat_longjmp\n"
        "plat_longjmp:\n"
        "    mov %esi, %eax\n"
        "    test %eax, %eax\n"
        "    jnz 1f\n"
        "    inc %eax\n"
        "1:  mov 0(%rdi), %rbx\n"
        "    mov 8(%rdi), %rbp\n"
        "    mov 16(%rdi), %r12\n"
        "    mov 24(%rdi), %r13\n"
        "    mov 32(%rdi), %r14\n"
        "    mov 40(%rdi), %r15\n"
        "    mov 48(%rdi), %rsp\n"
        "    jmp *56(%rdi)\n");
#endif

/* The registers a call must keep are pushed on the stack being left, its
 * stack pointer saved, the other's loaded and its registers popped: the
 * `ret` then carries on wherever that one switched away. */
__asm__(".text\n"
        ".globl plat_ctx_switch\n"
        "plat_ctx_switch:\n"
        "    push %rbp\n"
        "    push %rbx\n"
        "    push %r12\n"
        "    push %r13\n"
        "    push %r14\n"
        "    push %r15\n"
        "    mov %rsp, (%rdi)\n"
        "    mov (%rsi), %rsp\n"
        "    pop %r15\n"
        "    pop %r14\n"
        "    pop %r13\n"
        "    pop %r12\n"
        "    pop %rbx\n"
        "    pop %rbp\n"
        "    ret\n"
        "plat_ctx_start:\n"
        "    mov %r13, %rdi\n"
        "    call *%r12\n"
        "    ud2\n");

void plat_ctx_start(void);

/* A new stack laid out as plat_ctx_switch leaves one: six registers, then
 * where to return to. r12 and r13 carry fn and arg into plat_ctx_start,
 * which then has the stack aligned as a call wants it. */
void plat_ctx_make(plat_ctx_t *c, void *stack, size_t size, void (*fn)(void *), void *arg)
{
    uintptr_t top = ((uintptr_t)stack + size) & ~(uintptr_t)15;
    uint64_t *sp  = (uint64_t *)(top - 16) - 7;
    sp[0]         = 0;                         /* r15 */
    sp[1]         = 0;                         /* r14 */
    sp[2]         = (uint64_t)(uintptr_t)arg;  /* r13 */
    sp[3]         = (uint64_t)(uintptr_t)fn;   /* r12 */
    sp[4]         = 0;                         /* rbx */
    sp[5]         = 0;                         /* rbp */
    sp[6]         = (uint64_t)(uintptr_t)plat_ctx_start;
    c->sp         = sp;
}

/* -- memory ---------------------------------------------------------------------------------- */

void plat_copy(void *d, const void *s, size_t n)
{
#ifdef PLAT_NYRF
    __asm__ __volatile__("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
#else
    memcpy(d, s, n);
#endif
}

void plat_zero(void *d, size_t n)
{
#ifdef PLAT_NYRF
    __asm__ __volatile__("rep stosb" : "+D"(d), "+c"(n) : "a"(0) : "memory");
#else
    memset(d, 0, n);
#endif
}

void *plat_memchr(const void *s, int c, size_t n)
{
    const unsigned char *p = s;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == (unsigned char)c) {
            return (void *)(p + i);
        }
    }
    return NULL;
}

/* -- nyrf ------------------------------------------------------------------------------------ */

#ifdef PLAT_NYRF

long plat_write(int fd, const void *buf, size_t n) { return write(fd, buf, n); }
long plat_read(int fd, void *buf, size_t n) { return read(fd, buf, n); }
int  plat_isatty(int fd) { return isatty(fd); }

int plat_readline(const char *prompt, char *buf, size_t cap)
{
    if (prompt != NULL && prompt[0] != '\0') {
        write(1, prompt, strlen(prompt));
    }
    return readline(buf, cap);
}

int  plat_open(const char *path, int mode) { return open(path, mode); }
int  plat_close(int fd) { return close(fd); }
long plat_seek(int fd, long off, int whence) { return lseek(fd, off, whence); }

int plat_stat(const char *path, plat_stat_t *st)
{
    stat_t s;
    const int r = stat(path, &s);
    if (r < 0) {
        return r;
    }
    st->size  = s.size;
    st->mtime = s.mtime;
    st->isdir = s.type == 2;
    return 0;
}

int plat_remove(const char *path) { return unlink(path); }
int plat_rename(const char *from, const char *to) { return rename(from, to); }
int plat_mkdir(const char *path) { return mkdir(path); }
int plat_chdir(const char *path) { return chdir(path); }

int plat_getcwd(char *buf, size_t cap)
{
    return getcwd(buf, cap) < 0 ? -1 : 0;
}

int plat_listdir(const char *path, int i, char *name, size_t cap, int *isdir)
{
    stat_t s;
    if (stat(path, &s) < 0 || s.type != 2) {
        return -1;
    }
    dirent_t e;
    for (uint64_t k = 0;; k++) {
        const int r = readdir(path, k, &e);
        if (r <= 0) {
            return 0;
        }
        if (strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0) {
            continue;
        }
        if (i-- == 0) {
            size_t n = strlen(e.name);
            n        = n < cap - 1 ? n : cap - 1;
            memcpy(name, e.name, n);
            name[n] = '\0';
            if (isdir != NULL) {
                *isdir = e.type == 2;
            }
            return 1;
        }
    }
}

double plat_time(void)
{
    static uint64_t t0, u0;
    if (t0 == 0) {
        t0 = time();
        u0 = uptime_ns();
    }
    return (double)t0 + (double)(uptime_ns() - u0) / 1e9;
}

uint64_t plat_clock_ns(void) { return uptime_ns(); }
void     plat_sleep_ms(uint64_t ms) { sleep_ms(ms); }
void     plat_termsize(int *cols, int *rows) { termsize(cols, rows); }
void     plat_exit(int status) { exit(status); }
const char *plat_getenv(const char *name)
{
    (void)name;
    return NULL;
}

int plat_getkey(int timeout_ms)
{
    const int k = getkey(timeout_ms < 1 ? 1 : (uint64_t)timeout_ms);
    return k < 0 ? 0 : k;
}

#else /* -- a hosted system: POSIX ----------------------------------------------------------- */

long plat_write(int fd, const void *buf, size_t n) { return write(fd, buf, n); }
long plat_read(int fd, void *buf, size_t n) { return read(fd, buf, n); }
int  plat_isatty(int fd) { return isatty(fd); }

int plat_readline(const char *prompt, char *buf, size_t cap)
{
    if (prompt != NULL && prompt[0] != '\0') {
        fputs(prompt, stdout);
        fflush(stdout);
    }
    /* A byte at a time from the descriptor, so nothing is read ahead of
     * what the program asked for and fd 0 stays shared with plat_read. */
    size_t n = 0;
    for (;;) {
        char      c;
        const long r = read(0, &c, 1);
        if (r <= 0) {
            if (n == 0) {
                return -1;
            }
            break;
        }
        if (c == '\n') {
            break;
        }
        if (n + 1 < cap) {
            buf[n++] = c;
        }
    }
    buf[n] = '\0';
    return (int)n;
}

int plat_open(const char *path, int mode)
{
    const int flags = mode == PLAT_WRITE ? O_WRONLY | O_CREAT | O_TRUNC
                      : mode == PLAT_APPEND ? O_WRONLY | O_CREAT | O_APPEND
                                            : O_RDONLY;
    const int fd = open(path, flags, 0644);
    if (fd < 0) {
        return -errno;
    }
    if (mode == PLAT_READ) {
        struct stat s;
        if (fstat(fd, &s) == 0 && S_ISDIR(s.st_mode)) {
            close(fd);
            return -21;
        }
    }
    return fd;
}

int  plat_close(int fd) { return close(fd); }
long plat_seek(int fd, long off, int whence) { return lseek(fd, off, whence); }

int plat_stat(const char *path, plat_stat_t *st)
{
    struct stat s;
    if (stat(path, &s) != 0) {
        return -errno;
    }
    st->size  = (uint64_t)s.st_size;
    st->mtime = (uint64_t)s.st_mtime;
    st->isdir = S_ISDIR(s.st_mode);
    return 0;
}

int plat_remove(const char *path)
{
    if (unlink(path) == 0) {
        return 0;
    }
    const int e = errno;
    if (rmdir(path) == 0) {
        return 0;
    }
    return e == EISDIR || e == EPERM ? -errno : -e;
}

int plat_rename(const char *from, const char *to) { return rename(from, to) == 0 ? 0 : -errno; }
int plat_mkdir(const char *path) { return mkdir(path, 0755) == 0 ? 0 : -errno; }
int plat_chdir(const char *path) { return chdir(path) == 0 ? 0 : -errno; }
int plat_getcwd(char *buf, size_t cap) { return getcwd(buf, cap) != NULL ? 0 : -1; }

int plat_listdir(const char *path, int i, char *name, size_t cap, int *isdir)
{
    DIR *d = opendir(path);
    if (d == NULL) {
        return -1;
    }
    struct dirent *e;
    int            r = 0;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        if (i-- == 0) {
            snprintf(name, cap, "%s", e->d_name);
            if (isdir != NULL) {
                char        full[4096];
                struct stat s;
                snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
                *isdir = stat(full, &s) == 0 && S_ISDIR(s.st_mode);
            }
            r = 1;
            break;
        }
    }
    closedir(d);
    return r;
}

double plat_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

uint64_t plat_clock_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

void plat_sleep_ms(uint64_t ms)
{
    struct timespec t = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000 };
    nanosleep(&t, NULL);
}

void plat_termsize(int *cols, int *rows)
{
    struct winsize w;
    if (ioctl(1, TIOCGWINSZ, &w) == 0 && w.ws_col > 0) {
        *cols = w.ws_col, *rows = w.ws_row;
    } else {
        *cols = 80, *rows = 24;
    }
}

void plat_exit(int status)
{
    exit(status);
}

const char *plat_getenv(const char *name)
{
    return getenv(name);
}

/* Keys as they come, for games: the terminal out of line mode from the
 * first call on, and back in it when the program ends. */
static struct termios saved_tio;
static int            raw_on;

static void raw_off(void)
{
    tcsetattr(0, TCSANOW, &saved_tio);
}

static int byte_within(int ms)
{
    struct pollfd p = { 0, POLLIN, 0 };
    if (poll(&p, 1, ms) <= 0) {
        return -1;
    }
    unsigned char c;
    return read(0, &c, 1) == 1 ? c : -1;
}

int plat_getkey(int timeout_ms)
{
    if (!raw_on && isatty(0)) {
        struct termios t;
        tcgetattr(0, &saved_tio);
        t = saved_tio;
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
        tcsetattr(0, TCSANOW, &t);
        atexit(raw_off);
        raw_on = 1;
    }
    int c = byte_within(timeout_ms);
    if (c < 0) {
        return 0;
    }
    if (c == 0x1b && byte_within(20) == '[') {
        switch (byte_within(20)) {
        case 'A': return 0x100;
        case 'B': return 0x101;
        case 'D': return 0x102;
        case 'C': return 0x103;
        default: return 0x1b;
        }
    }
    return c == '\r' ? '\n' : c;
}

#endif
