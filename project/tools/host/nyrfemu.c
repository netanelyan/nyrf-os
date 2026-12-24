/* nyrfemu: a program made for nyrf, run on Linux x86-64.
 *
 *   nyrfemu [-r ROOT] program [args...]
 *
 * nyrf's programs are static ELF64 executables whose only way out is
 * int 0x80 with the call's number in rax and its arguments in rdi, rsi and
 * rdx (include/kernel/proc.h). This loads one at its own addresses in this
 * process, gives it a stack laid out as nyrf lays it out, and jumps in.
 * Each int 0x80 then comes back here as a signal - SIGSYS, from a seccomp
 * filter that traps the 32-bit calls int 0x80 makes on Linux, or SIGSEGV
 * on a kernel without them - and is answered with the host's calls before
 * the program goes on after the instruction.
 *
 * It is for trying cc and what cc makes without booting nyrf: the test
 * suite runs here in a second, and then on nyrf itself. Paths that start
 * with / are under ROOT (/ if not given); a program spawned by name is
 * ROOT/bin/name. Faults end the program as nyrf ends one: a line saying
 * what happened, and 128 + the signal as the status. */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#define STACK_SIZE (256 * 1024)
#define HEAP_MAX   (256UL * 1024 * 1024)

static char        root[4096];
static const char *self_path;
static const char *prog_name = "program";
static uint64_t    brk_base, brk_now;

static void die(const char *fmt, const char *arg)
{
    fprintf(stderr, "nyrfemu: ");
    fprintf(stderr, fmt, arg);
    fprintf(stderr, "\n");
    exit(127);
}

/* A path the program gave, as the host knows it. */
static void host_path(const char *p, char *out, size_t cap)
{
    if (p[0] == '/' && root[0] != '\0') {
        snprintf(out, cap, "%s%s", root, p);
    } else {
        snprintf(out, cap, "%s", p);
    }
}

static int copy_str(uint64_t at, char *out, size_t cap)
{
    if (at == 0) {
        return 0;
    }
    snprintf(out, cap, "%s", (const char *)at);
    return 1;
}

/* -- the calls ------------------------------------------------------------------------------ */

static long neg(void)
{
    return -(long)errno;
}

static long sys_read(int fd, char *buf, size_t n)
{
    if (fd == 0) {
        /* A line to a read, as nyrf's terminal and pipes give them. */
        size_t k = 0;
        while (k < n) {
            const ssize_t r = read(0, buf + k, 1);
            if (r <= 0) {
                break;
            }
            if (buf[k++] == '\n') {
                break;
            }
        }
        return (long)k;
    }
    const ssize_t r = read(fd, buf, n);
    return r < 0 ? neg() : r;
}

static long sys_open(const char *path, long mode)
{
    char p[4096];
    host_path(path, p, sizeof(p));
    const int flags = mode == 1 ? O_WRONLY | O_CREAT | O_TRUNC : mode == 2 ? O_WRONLY | O_CREAT | O_APPEND : O_RDONLY;
    const int fd    = open(p, flags, 0644);
    if (fd < 0) {
        return errno == ENOENT ? -2 : neg();
    }
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
        close(fd);
        return -21;
    }
    return fd;
}

static long sys_readdir(const char *path, uint64_t index, char *out)
{
    char p[4096];
    host_path(path, p, sizeof(p));
    DIR *d = opendir(p);
    if (d == NULL) {
        return -2;
    }
    struct dirent *e;
    uint64_t       i = 0;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        if (i++ != index) {
            continue;
        }
        memset(out, 0, 80);
        snprintf(out, 64, "%s", e->d_name);
        char        full[8192];
        struct stat st;
        snprintf(full, sizeof(full), "%s/%s", p, e->d_name);
        if (stat(full, &st) == 0) {
            const uint32_t type = S_ISDIR(st.st_mode) ? 2 : 1;
            const uint64_t size = (uint64_t)st.st_size;
            memcpy(out + 64, &type, 4);
            memcpy(out + 72, &size, 8);
        }
        closedir(d);
        return 1;
    }
    closedir(d);
    return 0;
}

static long sys_stat(const char *path, char *out)
{
    char        p[4096];
    struct stat st;
    host_path(path, p, sizeof(p));
    if (stat(p, &st) != 0) {
        return -2;
    }
    const uint64_t size = (uint64_t)st.st_size, mtime = (uint64_t)st.st_mtime;
    const uint32_t type = S_ISDIR(st.st_mode) ? 2 : 1, pad = 0;
    memcpy(out, &size, 8);
    memcpy(out + 8, &mtime, 8);
    memcpy(out + 16, &type, 4);
    memcpy(out + 20, &pad, 4);
    return 0;
}

static long sys_spawn(const char *path, char **argv)
{
    char p[4096];
    if (strchr(path, '/') == NULL) {
        snprintf(p, sizeof(p), "%s/bin/%s", root, path);
    } else {
        host_path(path, p, sizeof(p));
    }
    if (access(p, R_OK) != 0) {
        return -2;
    }
    fflush(stdout);
    const pid_t pid = fork();
    if (pid < 0) {
        return neg();
    }
    if (pid == 0) {
        int n = 0;
        while (argv != NULL && argv[n] != NULL) {
            n++;
        }
        char **v = calloc((size_t)n + 8, sizeof(char *));
        int    k = 0;
        v[k++]   = (char *)self_path;
        if (root[0] != '\0') {
            v[k++] = "-r";
            v[k++] = root;
        }
        v[k++] = "-a";
        v[k++] = n > 0 ? argv[0] : (char *)path;
        v[k++] = p;
        for (int i = 1; i < n; i++) {
            v[k++] = argv[i];
        }
        execv(self_path, v);
        _exit(127);
    }
    return pid;
}

static long sys_wait(long pid, int *status)
{
    int         st;
    const pid_t r = waitpid(pid == -1 ? -1 : (pid_t)pid, &st, 0);
    if (r < 0) {
        return errno == ECHILD ? -10 : neg();
    }
    if (status != NULL) {
        *status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    }
    return r;
}

static long sys_getkey(uint64_t ms)
{
    struct pollfd p = { 0, POLLIN, 0 };
    unsigned char c;
    if (poll(&p, 1, (int)ms) > 0 && read(0, &c, 1) == 1) {
        return c == '\n' ? '\n' : c;
    }
    return 0;
}

static long syscall_nyrf(uint64_t n, uint64_t a, uint64_t b, uint64_t c)
{
    char p[4096], q[4096], s1[4096], s2[4096];
    switch (n) {
    case 0: fflush(stdout); _exit((int)(a & 0xFF));
    case 1: {
        const ssize_t w = write((int)a, (const void *)b, (size_t)c);
        return w < 0 ? neg() : w;
    }
    case 2: return sys_read((int)a, (char *)b, (size_t)c);
    case 3: return copy_str(a, s1, sizeof(s1)) ? sys_open(s1, (long)b) : -14;
    case 4: return a < 3 ? -9 : close((int)a) == 0 ? 0 : -9;
    case 5: return getpid();
    case 6: return (long)time(NULL);
    case 7: usleep((useconds_t)(a * 1000)); return 0;
    case 8: {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return (long)((uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec);
    }
    case 9: {
        const uint64_t old = brk_now;
        if ((long)a < 0 || brk_now + a > brk_base + HEAP_MAX) {
            return -12;
        }
        brk_now += a;
        return (long)old;
    }
    case 10: return copy_str(a, s1, sizeof(s1)) ? sys_readdir(s1, b, (char *)c) : -14;
    case 11: {
        if (getcwd(p, sizeof(p)) == NULL) {
            return neg();
        }
        const size_t rl = strlen(root);
        const char  *shown = rl > 0 && strncmp(p, root, rl) == 0 ? (p[rl] == '\0' ? "/" : p + rl) : p;
        const size_t l     = strlen(shown) + 1;
        if (b < l) {
            return -34;
        }
        memcpy((void *)a, shown, l);
        return (long)l;
    }
    case 12: sched_yield(); return 0;
    case 13: return sys_getkey(a);
    case 14: {
        char *o = (char *)a;
        memset(o, 0, 64);
        snprintf(o + 32, 32, "nyrfemu");
        return 0;
    }
    case 15: return copy_str(a, s1, sizeof(s1)) ? sys_spawn(s1, (char **)b) : -14;
    case 16: return sys_wait((long)a, (int *)b);
    case 17: return 80 | 24 << 16;
    case 18: return isatty((int)a) ? 1 : 0;
    case 19: return copy_str(a, s1, sizeof(s1)) ? sys_stat(s1, (char *)b) : -14;
    case 20: {
        struct stat st;
        if (!copy_str(a, s1, sizeof(s1))) {
            return -14;
        }
        host_path(s1, p, sizeof(p));
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
            return rmdir(p) == 0 ? 0 : neg();
        }
        return unlink(p) == 0 ? 0 : -2;
    }
    case 21:
        if (!copy_str(a, s1, sizeof(s1))) {
            return -14;
        }
        host_path(s1, p, sizeof(p));
        return mkdir(p, 0755) == 0 ? 0 : neg();
    case 22:
        if (!copy_str(a, s1, sizeof(s1)) || !copy_str(b, s2, sizeof(s2))) {
            return -14;
        }
        host_path(s1, p, sizeof(p));
        host_path(s2, q, sizeof(q));
        return rename(p, q) == 0 ? 0 : neg();
    case 23: {
        if (a < 3) {
            return -29;
        }
        const off_t o = lseek((int)a, (off_t)b, (int)c);
        return o < 0 ? neg() : (long)o;
    }
    case 24:
        if (!copy_str(a, s1, sizeof(s1))) {
            return -14;
        }
        host_path(s1, p, sizeof(p));
        return chdir(p) == 0 ? 0 : -2;
    default: return -38;
    }
}

/* -- the traps -------------------------------------------------------------------------------- */

static void on_sigsys(int sig, siginfo_t *si, void *ctx)
{
    (void)sig, (void)si;
    greg_t *r = ((ucontext_t *)ctx)->uc_mcontext.gregs;
    r[REG_RAX] = syscall_nyrf((uint64_t)r[REG_RAX], (uint64_t)r[REG_RDI], (uint64_t)r[REG_RSI], (uint64_t)r[REG_RDX]);
}

static void say_fault(const char *what, uint64_t at)
{
    char msg[200];
    const int n = snprintf(msg, sizeof(msg), "\n%s: %s at 0x%lx (pid %d)\n", prog_name, what, (unsigned long)at, getpid());
    if (write(1, msg, (size_t)n) < 0) {
    }
}

static void on_fault(int sig, siginfo_t *si, void *ctx)
{
    greg_t        *r  = ((ucontext_t *)ctx)->uc_mcontext.gregs;
    const uint8_t *ip = (const uint8_t *)r[REG_RIP];
    if (sig == SIGSEGV && si->si_code == SI_KERNEL && ip[0] == 0xCD && ip[1] == 0x80) {
        /* int 0x80 on a kernel without the 32-bit calls: the same, by hand. */
        r[REG_RAX] = syscall_nyrf((uint64_t)r[REG_RAX], (uint64_t)r[REG_RDI], (uint64_t)r[REG_RSI], (uint64_t)r[REG_RDX]);
        r[REG_RIP] += 2;
        return;
    }
    fflush(stdout);
    if (sig == SIGFPE) {
        say_fault("division by zero", (uint64_t)r[REG_RIP]);
        _exit(128 + 8);
    }
    if (sig == SIGILL) {
        say_fault("an instruction that does not exist", (uint64_t)r[REG_RIP]);
        _exit(128 + 4);
    }
    say_fault(si->si_code == SI_KERNEL ? "a protection fault" : "a segmentation fault",
              si->si_code == SI_KERNEL ? (uint64_t)r[REG_RIP] : (uint64_t)si->si_addr);
    _exit(128 + 11);
}

static void traps(void)
{
    static char       alt[65536];
    const stack_t     ss = { .ss_sp = alt, .ss_size = sizeof(alt), .ss_flags = 0 };
    struct sigaction  sa;
    sigaltstack(&ss, NULL);
    memset(&sa, 0, sizeof(sa));
    sa.sa_flags     = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sa.sa_sigaction = on_sigsys;
    sigaction(SIGSYS, &sa, NULL);
    sa.sa_sigaction = on_fault;
    sa.sa_flags     = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);

    /* int 0x80 from a 64-bit program is a call for i386: trap those, and
     * let the emulator's own calls through. */
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_I386, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog prog = { .len = (unsigned short)(sizeof(f) / sizeof(f[0])), .filter = f };
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) != 0) {
        die("no seccomp: %s", strerror(errno));
    }
}

/* -- loading -------------------------------------------------------------------------------------- */

typedef struct __attribute__((packed)) {
    uint8_t  ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} ehdr_t;

typedef struct __attribute__((packed)) {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
} phdr_t;

static uint8_t *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc((size_t)n + 1);
    if (fread(d, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(d);
        return NULL;
    }
    fclose(f);
    d[n] = 0;
    *len = (size_t)n;
    return d;
}

static uint64_t load(const uint8_t *d, size_t n)
{
    const ehdr_t *h = (const ehdr_t *)d;
    if (n < sizeof(ehdr_t) || memcmp(h->ident, "\x7f" "ELF", 4) != 0 || h->machine != 0x3E || h->type != 2) {
        die("%s: not a program for nyrf (an x86-64 ELF executable)", prog_name);
    }
    uint64_t lo = UINT64_MAX, hi = 0;
    for (int i = 0; i < h->phnum; i++) {
        const phdr_t *ph = (const phdr_t *)(d + h->phoff + (uint64_t)i * sizeof(phdr_t));
        if (ph->type == 1) {
            lo = ph->vaddr < lo ? ph->vaddr : lo;
            hi = ph->vaddr + ph->memsz > hi ? ph->vaddr + ph->memsz : hi;
        }
    }
    lo &= ~4095UL;
    hi = (hi + 4095) & ~4095UL;
    if (mmap((void *)lo, hi - lo, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) !=
        (void *)lo) {
        die("its segments cannot be placed: %s", strerror(errno));
    }
    for (int i = 0; i < h->phnum; i++) {
        const phdr_t *ph = (const phdr_t *)(d + h->phoff + (uint64_t)i * sizeof(phdr_t));
        if (ph->type == 1) {
            memcpy((void *)ph->vaddr, d + ph->offset, ph->filesz);
        }
    }
    for (int i = 0; i < h->phnum; i++) {
        const phdr_t *ph = (const phdr_t *)(d + h->phoff + (uint64_t)i * sizeof(phdr_t));
        if (ph->type == 1) {
            const uint64_t from = ph->vaddr & ~4095UL, to = (ph->vaddr + ph->memsz + 4095) & ~4095UL;
            const int prot = PROT_READ | (ph->flags & 2 ? PROT_WRITE : 0) | (ph->flags & 1 ? PROT_EXEC : 0);
            mprotect((void *)from, to - from, prot);
        }
    }
    brk_base = brk_now = hi;
    if (mmap((void *)brk_base, HEAP_MAX, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE,
             -1, 0) != (void *)brk_base) {
        die("no room for a heap: %s", strerror(errno));
    }
    return h->entry;
}

/* argc, argv and the strings as proc.c's build_stack() lays them out. */
static uint64_t build_stack(int argc, char **argv)
{
    uint8_t *bottom = mmap(NULL, STACK_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (bottom == MAP_FAILED) {
        die("no stack: %s", strerror(errno));
    }
    uint64_t sp = (uint64_t)bottom + STACK_SIZE;
    uint64_t ptrs[64];
    argc = argc > 32 ? 32 : argc;
    for (int i = argc - 1; i >= 0; i--) {
        const size_t l = strlen(argv[i]) + 1;
        sp -= l;
        memcpy((void *)sp, argv[i], l);
        ptrs[i] = sp;
    }
    sp &= ~15UL;
    if ((argc + 3) % 2) {
        sp -= 8;
    }
    sp -= 8, *(uint64_t *)sp = 0;
    sp -= 8, *(uint64_t *)sp = 0;
    for (int i = argc - 1; i >= 0; i--) {
        sp -= 8, *(uint64_t *)sp = ptrs[i];
    }
    sp -= 8, *(uint64_t *)sp = (uint64_t)argc;
    return sp;
}

int main(int argc, char **argv)
{
    self_path      = "/proc/self/exe";
    const char *a0 = NULL;
    int         i  = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (strcmp(argv[i], "-r") == 0 && i + 1 < argc) {
            const char *r = argv[++i];
            if (realpath(r, root) == NULL) {
                die("%s: no such directory", r);
            }
            if (strcmp(root, "/") == 0) {
                root[0] = '\0';
            }
        } else if (strcmp(argv[i], "-a") == 0 && i + 1 < argc) {
            a0 = argv[++i];
        } else {
            die("%s: an option this does not have", argv[i]);
        }
    }
    if (i >= argc) {
        fprintf(stderr, "usage: nyrfemu [-r root] program [args...]\n");
        return 2;
    }
    static char exe[4096];
    if (readlink("/proc/self/exe", exe, sizeof(exe) - 1) > 0) {
        self_path = exe;
    }
    size_t   len;
    uint8_t *d = slurp(argv[i], &len);
    if (d == NULL) {
        die("%s: cannot be read", argv[i]);
    }
    if (len > 2 && d[0] == '#' && d[1] == '!') {
        /* A script: its interpreter, with the script's path after it. */
        char  line[512];
        size_t k = 0;
        for (size_t j = 2; j < len && d[j] != '\n' && k + 1 < sizeof(line); j++) {
            line[k++] = (char)d[j];
        }
        line[k] = '\0';
        char *v[64], *s = line;
        int   n = 0;
        v[n++]  = (char *)self_path;
        if (root[0] != '\0') {
            v[n++] = "-r";
            v[n++] = root;
        }
        while (*s == ' ') {
            s++;
        }
        char *interp = s;
        while (*s && *s != ' ') {
            s++;
        }
        if (*s) {
            *s++ = '\0';
        }
        while (*s == ' ') {
            s++;
        }
        char ip[4096];
        if (strchr(interp, '/') == NULL) {
            snprintf(ip, sizeof(ip), "%s/bin/%s", root, interp);
        } else {
            host_path(interp, ip, sizeof(ip));
        }
        v[n++] = "-a";
        v[n++] = interp;
        v[n++] = ip;
        if (*s) {
            v[n++] = s;
        }
        for (int j = i; j < argc && n < 62; j++) {
            v[n++] = argv[j];
        }
        v[n] = NULL;
        execv(self_path, v);
        die("%s: cannot be run", ip);
    }
    const char *slash = strrchr(argv[i], '/');
    prog_name         = slash != NULL ? slash + 1 : argv[i];
    const uint64_t entry = load(d, len);
    char         **pargv = &argv[i];
    if (a0 != NULL) {
        pargv[0] = (char *)a0;
    }
    const uint64_t sp = build_stack(argc - i, pargv);
    free(d);
    fflush(stdout);
    traps();
    register uint64_t to_sp __asm__("r12") = sp;
    register uint64_t to_ip __asm__("r13") = entry;
    __asm__ volatile("mov %0, %%rsp\n\t"
                     "xor %%eax, %%eax\n\t"
                     "xor %%ebx, %%ebx\n\t"
                     "xor %%ecx, %%ecx\n\t"
                     "xor %%edx, %%edx\n\t"
                     "xor %%esi, %%esi\n\t"
                     "xor %%edi, %%edi\n\t"
                     "xor %%ebp, %%ebp\n\t"
                     "jmp *%1"
                     :
                     : "r"(to_sp), "r"(to_ip)
                     : "memory");
    return 0;
}
