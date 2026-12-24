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
#define SYS_SPAWN    15 /* path, argv (NULL-ended): the child's pid; a name without '/' is in /bin */
#define SYS_WAIT     16 /* pid or -1 for any, int *status: the pid that ended */
#define SYS_TERMSIZE 17 /* the terminal's columns, and its rows << 16 */
#define SYS_ISATTY   18 /* fd: 1 if it is the terminal, 0 if a file or a pipe */
#define SYS_COUNT    19

#define O_READ   0
#define O_WRITE  1 /* created, emptied */
#define O_APPEND 2

typedef struct proc proc_t;

/* Starts path with argv (argc of them) in the directory cwd: the process,
 * running, or NULL and why into err. */
proc_t     *proc_spawn(const char *path, int argc, char **argv, const char *cwd, char *err, size_t errcap);
/* Waits for it to end - letting the shell lock go meanwhile - and frees it:
 * its exit status (128 + n for a fault, 130 for Ctrl+C). */
int         proc_wait(proc_t *p);
int         proc_is_program(const char *path); /* an ELF executable for this machine */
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
