/* Processes (kernel/proc/): programs in ring 3, each in an address space of
 * its own.
 *
 * A program is a static ELF64 executable - /bin has the ones userland/
 * builds - loaded at the addresses its PT_LOAD segments name, below 128 TiB;
 * the kernel's upper half is in every address space and closed to ring 3.
 * Its stack is 256 KiB under 0x7FFFFFFFF000, with argc, argv and the
 * strings at the top as the System V ABI lays them out; its heap grows by
 * sbrk from the end of its data.
 *
 * A process is a task (sched.h) with an address space and a file table; it
 * inherits its parent's terminal and input queue. It talks to the kernel
 * through int 0x80: the call's number in rax, arguments in rdi, rsi, rdx,
 * r10, r8, r9, the answer in rax (negative: an error). Pointers it passes
 * are checked page by page against its own page tables before anything is
 * read or written through them. A fault in ring 3 - a bad pointer, a
 * division by zero - ends the process with a message, not the machine; and
 * Ctrl+C on its terminal ends it at its next system call or interrupt.
 *
 * In a pipe or after "< file", its fd 0 is that text - colours taken out -
 * a line to a read, as the terminal gives it; 0 at the end.
 *
 * A program can start others (SYS_SPAWN) and wait for them (SYS_WAIT). They
 * are its group: Ctrl+C ends every one, and a program's end waits for the
 * ones it started and did not wait for.
 *
 * Programs have the x87 and SSE: each has registers of its own, kept as it
 * moves between CPUs (sched_fpu_init). */
#ifndef NYRF_PROC_H
#define NYRF_PROC_H

#include <kernel/input.h>
#include <stddef.h>
#include <stdint.h>

#define SYS_EXIT     0
#define SYS_WRITE    1
#define SYS_READ     2
#define SYS_OPEN     3
#define SYS_CLOSE    4
#define SYS_GETPID   5
#define SYS_TIME     6
#define SYS_SLEEP    7
#define SYS_UPTIME   8
#define SYS_SBRK     9
#define SYS_READDIR  10
#define SYS_GETCWD   11
#define SYS_YIELD    12
#define SYS_GETKEY   13 /* a key, or 0 if none came within the timeout */
#define SYS_SYSINFO  14
#define SYS_SPAWN    15 /* path, argv (NULL-ended): the child's pid; a name without '/' is looked for along the path */
#define SYS_WAIT     16 /* pid or -1 for any, int *status: the pid that ended */
#define SYS_TERMSIZE 17 /* the terminal's columns, and its rows << 16 */
#define SYS_ISATTY   18 /* fd: 1 if it is the terminal, 0 if a file or a pipe */
#define SYS_STAT     19 /* path, stat_t *: 0, or negative if it is not there */
#define SYS_UNLINK   20 /* path: a file, or an empty directory, removed */
#define SYS_MKDIR    21 /* path: a directory made (its parents must be there) */
#define SYS_RENAME   22 /* from, to: moved or renamed */
#define SYS_LSEEK    23 /* fd, offset, whence (0 set, 1 from here, 2 from the end): the new offset */
#define SYS_CHDIR    24 /* path: the program's directory, for the paths it gives after */
/* Windows and sound (userwin.h has the structures and the operations). */
#define SYS_WIN_OPEN    25 /* uwin_spec_t *: the window's handle, its pixels mapped into the program */
#define SYS_WIN_PRESENT 26 /* handle, x | y << 16, w | h << 16 (0: all): those pixels shown */
#define SYS_WIN_EVENT   27 /* handle, uwin_event_t *, timeout ms: 1, or 0 if none came */
#define SYS_WIN_CTL     28 /* handle, UCTL_*, arg */
#define SYS_WIN_TEXT    29 /* uwin_text_t *: text drawn into the pixels, or measured; its width */
#define SYS_AUDIO       30 /* UAUDIO_*, frames *, count */
#define SYS_COUNT       31

#define O_READ   0
#define O_WRITE  1 /* created, emptied */
#define O_APPEND 2

/* What SYS_STAT fills in. */
typedef struct {
    uint64_t size;
    uint64_t mtime; /* seconds since 1970, UTC */
    uint32_t type;  /* 1 a file, 2 a directory */
    uint32_t pad;
} user_stat_t;

typedef struct proc proc_t;

/* Starts path with argv (argc of them) in the directory cwd: the process,
 * running, or NULL and why into err. */
proc_t     *proc_spawn(const char *path, int argc, char **argv, const char *cwd, char *err, size_t errcap);
/* Waits for it to end - letting the shell lock go meanwhile - and frees it:
 * its exit status (128 + n for a fault, 130 for Ctrl+C). */
int         proc_wait(proc_t *p);
int         proc_is_program(const char *path); /* an ELF executable for this machine */
/* Where a name without '/' is looked for: directories with ':' between,
 * in order - /bin, then the packages' (the shell's $PATH). */
#define PROC_PATH_DEFAULT "/bin:/home/root/.local/bin"
const char *proc_path(void);
void        proc_set_path(const char *path); /* "" for the default */
/* The program called name, along the path, into out: 1, or 0 if none is. */
int         proc_find_program(const char *name, char *out, size_t cap);
/* A program of the desktop's, started from the launcher or the dock: it
 * reads no keyboard (its window has the keys), writes to the serial log,
 * and frees itself when it ends. Its pid, or -1 and why into err. */
int         proc_spawn_detached(const char *path, int argc, char **argv, const char *cwd, char *err, size_t errcap);
/* For a task that is no shell's - the code editor's diagnostics: path run
 * with argv in cwd, and what it writes to its terminal kept in out (up to
 * cap bytes, *len of them) instead. It has nothing to read, isatty says no
 * (so it writes no colours), it is no terminal's foreground, and it is
 * ended after timeout_ms. Its exit status, or -1 and why in err. */
int         proc_run_captured(const char *path, int argc, char **argv, const char *cwd, char *out, size_t cap,
                              size_t *len, uint64_t timeout_ms, char *err, size_t errcap);
void        proc_init(void);
int         proc_count(void);

#endif /* NYRF_PROC_H */
