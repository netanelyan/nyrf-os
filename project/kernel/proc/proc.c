/* Processes: loading, running, ending; and the system calls. See
 * include/kernel/proc.h. */

#include <kernel/gdt.h>
#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/idt.h>
#include <kernel/input.h>
#include <kernel/nysh.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/sound.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>
#include <kernel/userwin.h>
#include <kernel/vfs.h>
#include <kernel/vmm.h>


#define USER_BASE   0x0000000000400000ULL
#define USER_TOP    0x00007FFFFFFFF000ULL
#define STACK_SIZE  (256 * 1024)
#define HEAP_MAX    (256ULL * 1024 * 1024)
#define FD_MAX      16
#define ARGS_MAX    32
#define KIDS_MAX    16

/* The sound card's stream is one program's at a time (or the Music app's):
 * which one has it. */
static int audio_pid;

typedef struct {
    vfs_node_t *node;
    uint64_t    off;
    int         used;
} fd_t;

/* What a pipe or "< file" gave the first program, as fd 0: shared with the
 * ones it starts, and read from where any of them left off. */
typedef struct {
    char  *data;
    size_t len, off;
    int    refs;
} input_t;

/* proc_run_captured(): where the output of a program run for a task that is
 * no shell's goes instead of a terminal - shared with the programs it starts. */
typedef struct {
    char  *buf;
    size_t cap, len;
    int    refs;
} sink_t;

struct proc {
    int          pid, task;
    uint64_t     space;
    uint64_t     entry, sp;
    uint64_t     brk_base, brk, brk_mapped;
    fd_t         fd[FD_MAX];
    volatile int killed, done;
    volatile int *kill; /* the group's flag: the first program's killed, which Ctrl+C sets */
    int          status;
    char         name[32];
    char         cwd[VFS_PATH_MAX];
    waitq_t      wq;
    proc_t      *parent;
    proc_t      *kids[KIDS_MAX]; /* started, not yet waited for */
    int          nkids;
    waitq_t      kids_wq; /* a kid ended */
    input_t     *in;      /* fd 0, if it is not the keyboard */
    sink_t      *sink;    /* fds 1 and 2, if they are not the terminal */
    int          detached; /* the desktop's: no keyboard, no terminal, nobody waiting */
};

/* The shell's piped text as plain text: each line's escapes taken out. */
static input_t *input_from_shell(void)
{
    if (nysh_stdin.data == NULL) {
        return NULL;
    }
    input_t *in = kzalloc(sizeof(input_t));
    char    *t  = in != NULL ? kmalloc(nysh_stdin.len + 1) : NULL;
    if (t == NULL) {
        kfree(in);
        return NULL;
    }
    size_t      pos = 0, o = 0;
    const char *line;
    int         n;
    while ((n = text_next_line(nysh_stdin.data, nysh_stdin.len, &pos, &line)) >= 0) {
        o += (size_t)text_strip(line, n, t + o, (int)(nysh_stdin.len + 1 - o), NULL);
        if (o < nysh_stdin.len) {
            t[o++] = '\n';
        }
    }
    in->data = t;
    in->len  = o;
    in->refs = 1;
    return in;
}

static void input_drop(input_t *in)
{
    if (in != NULL && --in->refs == 0) {
        kfree(in->data);
        kfree(in);
    }
}

static int          next_pid = 1;
static volatile int live;

static proc_t *self(void)
{
    return sched_tls[SCHED_TLS_PROC];
}

/* What a program says on its terminal: there, or into its sink. */
static void say(proc_t *p, const char *s, size_t n)
{
    if (p == NULL || p->sink == NULL) {
        term_write(s, n);
        return;
    }
    sink_t      *k    = p->sink;
    const size_t room = k->len < k->cap ? k->cap - k->len : 0;
    const size_t take = n < room ? n : room;
    memcpy(k->buf + k->len, s, take);
    k->len += take;
}

static void sink_drop(sink_t *k)
{
    if (k != NULL && --k->refs == 0) {
        kfree(k);
    }
}

int proc_count(void)
{
    return live;
}

/* -- the address space ---------------------------------------------------------------------- */

static int copy_in(uint64_t space, void *dst, uint64_t src, size_t n)
{
    uint8_t *d = dst;
    while (n > 0) {
        const uint64_t phys = vmm_space_translate(space, src, 0);
        if (phys == 0) {
            return 0;
        }
        const size_t k = 4096 - (src & 4095) < n ? 4096 - (src & 4095) : n;
        memcpy(d, phys_to_virt(phys), k);
        d += k, src += k, n -= k;
    }
    return 1;
}

static int copy_out(uint64_t space, uint64_t dst, const void *src, size_t n)
{
    const uint8_t *s = src;
    while (n > 0) {
        const uint64_t phys = vmm_space_translate(space, dst, 1);
        if (phys == 0) {
            return 0;
        }
        const size_t k = 4096 - (dst & 4095) < n ? 4096 - (dst & 4095) : n;
        memcpy(phys_to_virt(phys), s, k);
        s += k, dst += k, n -= k;
    }
    return 1;
}

/* A string of the process's, at most cap - 1 bytes, into dst. */
static int copy_str(uint64_t space, char *dst, uint64_t src, size_t cap)
{
    for (size_t i = 0; i + 1 < cap; i++) {
        const uint64_t phys = vmm_space_translate(space, src + i, 0);
        if (phys == 0) {
            return 0;
        }
        dst[i] = *(const char *)phys_to_virt(phys);
        if (dst[i] == '\0') {
            return 1;
        }
    }
    dst[cap - 1] = '\0';
    return 1;
}

/* Fresh zeroed pages for [from, to), mapped with flags - or the pages
 * already there, where two segments share one. */
static int map_zeroed(uint64_t space, uint64_t from, uint64_t to, uint64_t flags)
{
    for (uint64_t va = from & ~4095ULL; va < to; va += 4096) {
        if (vmm_space_translate(space, va, 0) != 0) {
            continue;
        }
        const uint64_t page = pmm_alloc_page();
        if (page == 0) {
            return 0;
        }
        memset(phys_to_virt(page), 0, 4096);
        if (vmm_space_map(space, va, page, flags) != 0) {
            pmm_free_page(page);
            return 0;
        }
    }
    return 1;
}

/* Writes into the space regardless of the pages' own write bit: loading
 * a read-only segment. */
static int poke(uint64_t space, uint64_t dst, const void *src, size_t n)
{
    const uint8_t *s = src;
    while (n > 0) {
        const uint64_t phys = vmm_space_translate(space, dst, 0);
        if (phys == 0) {
            return 0;
        }
        const size_t k = 4096 - (dst & 4095) < n ? 4096 - (dst & 4095) : n;
        memcpy(phys_to_virt(phys), s, k);
        s += k, dst += k, n -= k;
    }
    return 1;
}

/* -- ELF ------------------------------------------------------------------------------------ */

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

static int elf_ok(const uint8_t *d, size_t n)
{
    if (n < sizeof(ehdr_t)) {
        return 0;
    }
    const ehdr_t *h = (const ehdr_t *)d;
    return memcmp(h->ident, "\x7f" "ELF", 4) == 0 && h->ident[4] == 2 && h->ident[5] == 1 && h->type == 2 &&
           h->machine == 0x3E && h->phentsize == sizeof(phdr_t) && h->phoff + (uint64_t)h->phnum * sizeof(phdr_t) <= n;
}

static char path_dirs[256] = PROC_PATH_DEFAULT;

const char *proc_path(void)
{
    return path_dirs;
}

void proc_set_path(const char *path)
{
    ksnprintf(path_dirs, sizeof(path_dirs), "%s", path != NULL && path[0] != '\0' ? path : PROC_PATH_DEFAULT);
}

int proc_find_program(const char *name, char *out, size_t cap)
{
    if (name[0] == '\0' || strchr(name, '/') != NULL) {
        return 0;
    }
    for (const char *d = path_dirs; *d != '\0';) {
        const char *end = strchr(d, ':');
        const int   n   = end != NULL ? (int)(end - d) : (int)strlen(d);
        if (n > 0) {
            ksnprintf(out, cap, "%.*s/%s", n, d, name);
            if (proc_is_program(out)) {
                return 1;
            }
        }
        if (end == NULL) {
            break;
        }
        d = end + 1;
    }
    return 0;
}

int proc_is_program(const char *path)
{
    vfs_node_t *n;
    uint8_t     head[64];
    if (vfs_lookup(path, NULL, &n) != VFS_OK || n->type != VFS_FILE) {
        return 0;
    }
    const int64_t got = vfs_read(n, 0, head, sizeof(head));
    if (got >= 2 && head[0] == '#' && head[1] == '!') {
        return 1; /* a script: its interpreter is found when it is started */
    }
    if (got != 64) {
        return 0;
    }
    const ehdr_t *h = (const ehdr_t *)head;
    return memcmp(h->ident, "\x7f" "ELF", 4) == 0 && h->machine == 0x3E && h->type == 2;
}

static int load(proc_t *p, const uint8_t *d, size_t n, char *err, size_t errcap)
{
    const ehdr_t *h   = (const ehdr_t *)d;
    uint64_t      end = 0;
    for (int i = 0; i < h->phnum; i++) {
        const phdr_t *ph = (const phdr_t *)(d + h->phoff + (uint64_t)i * sizeof(phdr_t));
        if (ph->type != 1) { /* PT_LOAD */
            continue;
        }
        if (ph->vaddr < USER_BASE || ph->vaddr + ph->memsz > USER_TOP - STACK_SIZE - 0x100000 || ph->memsz < ph->filesz ||
            ph->offset + ph->filesz > n) {
            ksnprintf(err, errcap, "a segment outside the space a program may have");
            return 0;
        }
        const int w = (ph->flags & 2) != 0, x = (ph->flags & 1) != 0;
        if (w && x) {
            ksnprintf(err, errcap, "a segment both writable and executable");
            return 0;
        }
        const uint64_t flags = (w ? VMM_WRITE : 0) | (x ? VMM_EXEC : 0) | VMM_USER;
        if (!map_zeroed(p->space, ph->vaddr, ph->vaddr + ph->memsz, flags) ||
            !poke(p->space, ph->vaddr, d + ph->offset, ph->filesz)) {
            ksnprintf(err, errcap, "out of memory");
            return 0;
        }
        end = ph->vaddr + ph->memsz > end ? ph->vaddr + ph->memsz : end;
    }
    if (end == 0) {
        ksnprintf(err, errcap, "no segment to load");
        return 0;
    }
    p->entry      = h->entry;
    p->brk_base   = (end + 4095) & ~4095ULL;
    p->brk        = p->brk_base;
    p->brk_mapped = p->brk_base;
    return 1;
}

/* argc, argv and the strings, at the top of the stack, as the ABI has them:
 * rsp at argc, then argv[0..argc), NULL, then an empty environment. */
static int build_stack(proc_t *p, int argc, char **argv)
{
    const uint64_t bottom = USER_TOP - STACK_SIZE;
    if (!map_zeroed(p->space, bottom, USER_TOP, VMM_WRITE | VMM_USER)) {
        return 0;
    }
    uint64_t sp = USER_TOP;
    uint64_t ptrs[ARGS_MAX];
    for (int i = argc - 1; i >= 0; i--) {
        const size_t l = strlen(argv[i]) + 1;
        sp -= l;
        if (!copy_out(p->space, sp, argv[i], l)) {
            return 0;
        }
        ptrs[i] = sp;
    }
    sp &= ~15ULL;
    const int words = argc + 3; /* argc, argv..., NULL, NULL (envp) */
    if (words % 2) {
        sp -= 8;
    }
    uint64_t zero = 0, count = (uint64_t)argc;
    sp -= 8, copy_out(p->space, sp, &zero, 8);
    sp -= 8, copy_out(p->space, sp, &zero, 8);
    for (int i = argc - 1; i >= 0; i--) {
        sp -= 8;
        copy_out(p->space, sp, &ptrs[i], 8);
    }
    sp -= 8;
    copy_out(p->space, sp, &count, 8);
    p->sp = sp;
    return 1;
}

/* -- running and ending ----------------------------------------------------------------------- */

static void proc_exit(proc_t *p, int status) __attribute__((noreturn));

static void proc_main(void *arg)
{
    proc_t *p                 = arg;
    sched_tls[SCHED_TLS_PROC] = p;
    sched_set_space(p->space);
    sched_set_stop(p->kill);
    if (!sched_fpu_init()) {
        proc_exit(p, 127); /* no memory for its registers */
    }
    /* Into ring 3 as every return to it goes: a frame, which the scheduler
     * may hand to another CPU (smp.h). */
    interrupt_frame_t f __attribute__((aligned(16)));
    memset(&f, 0, sizeof(f));
    f.rip    = p->entry;
    f.cs     = GDT_SEL_USER_CODE;
    f.rflags = 0x202;
    f.rsp    = p->sp;
    f.ss     = GDT_SEL_USER_DATA;
    sched_enter_user(&f);
}

static void proc_exit(proc_t *p, int status) __attribute__((noreturn));
static void proc_exit(proc_t *p, int status)
{
    p->status = status;
    /* The programs it started and did not wait for end first: they share
     * its group's flag, so a Ctrl+C that ended it ends them too. */
    for (int i = 0; i < p->nkids; i++) {
        proc_t        *k = p->kids[i];
        const uint64_t f = irq_save();
        while (!k->done) {
            sched_wait(&k->wq, timer_ms_to_ticks(100) + 1);
        }
        irq_restore(f);
        kfree(k);
    }
    p->nkids = 0;
    input_drop(p->in);
    p->in = NULL;
    if (p->parent == NULL && !p->detached && p->sink == NULL) {
        input_set_foreground(NULL);
    }
    sink_drop(p->sink);
    p->sink = NULL;
    uwin_exit(p->pid, p->space); /* its windows' pixels out of its tables, before they are freed */
    if (audio_pid == p->pid) {
        sound_stream_close();
        audio_pid = 0;
    }
    sched_set_space(0);
    vmm_space_free(p->space);
    p->space = 0;
    sched_tls[SCHED_TLS_PROC] = NULL;
    const uint64_t flags = irq_save();
    p->done              = 1;
    live--;
    sched_wake_all(&p->wq);
    if (p->parent != NULL) {
        sched_wake_all(&p->parent->kids_wq);
    }
    irq_restore(flags);
    if (p->detached && p->parent == NULL) {
        /* Nobody waits for the desktop's programs: each frees itself. Its
         * task's stop flag is in it, so that goes first. */
        sched_set_stop(NULL);
        kfree(p);
    }
    sched_exit();
    for (;;) {
    }
}

static proc_t *spawn(proc_t *parent, const char *path, int argc, char **argv, const char *cwd, char *err, size_t errcap,
                     int detached, int depth, sink_t *sink);

/* A file that starts "#!interpreter [argument]" is run as the interpreter,
 * with the argument if there is one, then the script's own path, then the
 * arguments it was given: #!/bin/cc -run makes a C file a program. An
 * interpreter without a '/' is in /bin; one that is itself a script is
 * followed, a few deep. */
static proc_t *spawn_script(proc_t *parent, const char *path, const char *data, uint64_t len, int argc, char **argv,
                            const char *cwd, char *err, size_t errcap, int detached, int depth, sink_t *sink)
{
    char line[128];
    int  n = 0;
    for (uint64_t i = 2; i < len && data[i] != '\n' && n + 1 < (int)sizeof(line); i++) {
        line[n++] = data[i] == '\t' || data[i] == '\r' ? ' ' : data[i];
    }
    line[n]     = '\0';
    char *interp = line;
    while (*interp == ' ') {
        interp++;
    }
    char *arg = interp;
    while (*arg != '\0' && *arg != ' ') {
        arg++;
    }
    if (*arg != '\0') {
        *arg++ = '\0';
    }
    while (*arg == ' ') {
        arg++;
    }
    for (char *e = arg + strlen(arg); e > arg && e[-1] == ' '; e--) {
        e[-1] = '\0';
    }
    if (interp[0] == '\0') {
        ksnprintf(err, errcap, "a script that does not say what runs it (#!)");
        return NULL;
    }
    if (depth >= 4) {
        ksnprintf(err, errcap, "scripts that run scripts, too deep");
        return NULL;
    }
    char ipath[VFS_PATH_MAX];
    if (strchr(interp, '/') == NULL) {
        ksnprintf(ipath, sizeof(ipath), "/bin/%s", interp);
    } else if (vfs_absolute(interp, cwd, ipath, sizeof(ipath)) != VFS_OK) {
        ksnprintf(err, errcap, "its interpreter %s cannot be found", interp);
        return NULL;
    }
    char *nargv[ARGS_MAX];
    int   k    = 0;
    nargv[k++] = interp;
    if (arg[0] != '\0') {
        nargv[k++] = arg;
    }
    nargv[k++] = (char *)path;
    for (int i = 1; i < argc && k < ARGS_MAX; i++) {
        nargv[k++] = argv[i];
    }
    proc_t *p = spawn(parent, ipath, k, nargv, cwd, err, errcap, detached, depth + 1, sink);
    if (p == NULL && err[0] != '\0' && strncmp(err, "its interpreter", 15) != 0) {
        char inner[96];
        ksnprintf(inner, sizeof(inner), "%s", err);
        ksnprintf(err, errcap, "its interpreter %s: %s", ipath, inner);
    }
    return p;
}

static proc_t *spawn(proc_t *parent, const char *path, int argc, char **argv, const char *cwd, char *err, size_t errcap,
                     int detached, int depth, sink_t *sink)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        ksnprintf(err, errcap, "cannot be read");
        return NULL;
    }
    if (len >= 2 && data[0] == '#' && data[1] == '!') {
        proc_t *p = spawn_script(parent, path, data, len, argc, argv, cwd, err, errcap, detached, depth, sink);
        kfree(data);
        return p;
    }
    if (!elf_ok((const uint8_t *)data, len)) {
        kfree(data);
        ksnprintf(err, errcap, "not a program for this machine (an x86-64 ELF executable)");
        return NULL;
    }
    proc_t *p = kzalloc(sizeof(proc_t));
    if (p == NULL || (p->space = vmm_space_new()) == 0) {
        kfree(data);
        kfree(p);
        ksnprintf(err, errcap, "out of memory");
        return NULL;
    }
    argc = argc > ARGS_MAX ? ARGS_MAX : argc;
    if (!load(p, (const uint8_t *)data, len, err, errcap) || !build_stack(p, argc, argv)) {
        if (err[0] == '\0') {
            ksnprintf(err, errcap, "out of memory");
        }
        kfree(data);
        vmm_space_free(p->space);
        kfree(p);
        return NULL;
    }
    kfree(data);
    const char *base = strrchr(path, '/');
    ksnprintf(p->name, sizeof(p->name), "%s", base != NULL ? base + 1 : path);
    ksnprintf(p->cwd, sizeof(p->cwd), "%s", cwd);
    for (int i = 0; i < 3; i++) {
        p->fd[i].used = 1; /* the terminal: node NULL */
    }
    p->pid    = next_pid++;
    p->parent = parent;
    p->kill   = parent != NULL ? parent->kill : &p->killed;
    p->sink   = parent != NULL ? parent->sink : sink;
    if (p->sink != NULL) {
        p->sink->refs++;
    }
    if (parent == NULL && sink != NULL) {
        /* Run for a task that is no shell's: no keyboard, nothing to read. */
        p->in = kzalloc(sizeof(input_t));
        if (p->in != NULL) {
            p->in->refs = 1;
        }
    } else {
        p->in = parent != NULL ? parent->in : detached ? NULL : input_from_shell();
        if (parent != NULL && p->in != NULL) {
            p->in->refs++;
        }
    }
    p->detached = parent != NULL ? parent->detached : detached;
    live++;
    if (parent == NULL && !detached && sink == NULL) {
        input_set_foreground(&p->killed);
    }
    p->task = sched_create(p->name, proc_main, p, SCHED_PRIO_SHELL);
    if (p->task < 0) {
        live--;
        if (parent == NULL && !detached && sink == NULL) {
            input_set_foreground(NULL);
        }
        vmm_space_free(p->space);
        input_drop(p->in);
        sink_drop(p->sink);
        kfree(p);
        ksnprintf(err, errcap, "no memory for a task");
        return NULL;
    }
    if (parent != NULL) {
        parent->kids[parent->nkids++] = p;
    }
    return p;
}

proc_t *proc_spawn(const char *path, int argc, char **argv, const char *cwd, char *err, size_t errcap)
{
    return spawn(NULL, path, argc, argv, cwd, err, errcap, 0, 0, NULL);
}

int proc_spawn_detached(const char *path, int argc, char **argv, const char *cwd, char *err, size_t errcap)
{
    const proc_t *p = spawn(NULL, path, argc, argv, cwd, err, errcap, 1, 0, NULL);
    return p != NULL ? p->pid : -1;
}

int proc_run_captured(const char *path, int argc, char **argv, const char *cwd, char *out, size_t cap, size_t *len,
                      uint64_t timeout_ms, char *err, size_t errcap)
{
    *len   = 0;
    err[0] = '\0';
    /* The sink is shared with the program and whatever it starts, and goes
     * with the last of them: the text is copied out of it here. */
    sink_t *k = kzalloc(sizeof(sink_t) + cap);
    if (k == NULL) {
        ksnprintf(err, errcap, "out of memory");
        return -1;
    }
    k->buf  = (char *)(k + 1);
    k->cap  = cap;
    k->refs = 1;
    proc_t *p = spawn(NULL, path, argc, argv, cwd, err, errcap, 0, 0, k);
    if (p == NULL) {
        sink_drop(k);
        return -1;
    }
    const uint64_t until = timer_ticks() + timer_ms_to_ticks(timeout_ms);
    const uint64_t flags = irq_save();
    while (!p->done) {
        if (timer_ticks() >= until) {
            p->killed = 1; /* ended at its next system call or interrupt */
        }
        sched_wait(&p->wq, timer_ms_to_ticks(50) + 1);
    }
    irq_restore(flags);
    const int status = p->status;
    kfree(p);
    memcpy(out, k->buf, k->len);
    *len = k->len;
    sink_drop(k);
    return status;
}

int proc_wait(proc_t *p)
{
    nysh_unlock();
    const uint64_t flags = irq_save();
    while (!p->done) {
        sched_wait(&p->wq, timer_ms_to_ticks(100) + 1);
    }
    irq_restore(flags);
    nysh_lock();
    const int status = p->status;
    kfree(p);
    return status;
}

/* -- ring 3's faults, and its returns ------------------------------------------------------------- */

static void user_fault(interrupt_frame_t *frame)
{
    proc_t *p = self();
    if (p == NULL) {
        return;
    }
    __asm__ __volatile__("sti");
    const char *what   = "a fault";
    int         signal = 11;
    switch (frame->vector) {
    case 0: what = "division by zero", signal = 8; break;
    case 6: what = "an instruction that does not exist", signal = 4; break;
    case 13: what = "a protection fault", signal = 11; break;
    case 14: what = "a segmentation fault", signal = 11; break;
    default: break;
    }
    char msg[160];
    if (frame->vector == 14) {
        ksnprintf(msg, sizeof(msg), "\n%s: %s at %p (pid %d)\n", p->name, what, (void *)idt_fault_address, p->pid);
    } else {
        ksnprintf(msg, sizeof(msg), "\n%s: %s at %p (pid %d)\n", p->name, what, (void *)frame->rip, p->pid);
    }
    say(p, msg, strlen(msg));
    proc_exit(p, 128 + signal);
}

static void user_return(interrupt_frame_t *frame)
{
    (void)frame;
    proc_t *p = self();
    if (p != NULL && *p->kill) {
        __asm__ __volatile__("sti");
        say(p, "^C\n", 3);
        proc_exit(p, 130);
    }
}

/* -- system calls --------------------------------------------------------------------------------- */

static int read_line(proc_t *p, char *out, int cap)
{
    int n = 0;
    term_flush(); /* what the program wrote is on the screen before it waits */
    for (;;) {
        input_event_t ev;
        if (!input_read(&ev, timer_ms_to_ticks(50) + 1)) {
            if (*p->kill) {
                return -1;
            }
            continue;
        }
        if (ev.source == INPUT_SOURCE_MOUSE || !ev.pressed || ev.key >= 0x100) {
            continue;
        }
        const uint16_t k = ev.key;
        if (k == 0x03) {
            *p->kill = 1;
            return -1;
        }
        if (k == 0x04 && n == 0) {
            return 0; /* Ctrl+D: the end */
        }
        if (k == '\b' || k == 0x7F) {
            if (n > 0) {
                while (n > 1 && ((uint8_t)out[n - 1] & 0xC0) == 0x80) {
                    n--;
                }
                n--;
                term_write("\b \b", 3);
            }
            continue;
        }
        if (k == '\n' || k == '\r') {
            out[n++] = '\n';
            term_write("\n", 1);
            return n;
        }
        if (k >= 32 && n + 2 < cap) {
            char c[2];
            int  cl = 1;
            if (k < 0x80) {
                c[0] = (char)k;
            } else {
                c[0] = (char)(0xC0 | (k >> 6)), c[1] = (char)(0x80 | (k & 0x3F)), cl = 2;
            }
            memcpy(out + n, c, (size_t)cl);
            n += cl;
            term_write(c, (size_t)cl);
        }
    }
}

typedef struct {
    char     name[64];
    uint32_t type;
    uint32_t pad;
    uint64_t size;
} user_dirent_t;

typedef struct {
    uint64_t uptime_ns, mem_total, mem_free;
    uint32_t tasks, procs;
    char     os[32];
} sysinfo_t;

static int64_t audio(proc_t *p, int op, uint64_t ptr, uint64_t frames)
{
    switch (op) {
    case UAUDIO_OPEN:
        if (audio_pid == p->pid) {
            return 1;
        }
        if (audio_pid != 0 || !sound_stream_open()) {
            return 0;
        }
        audio_pid = p->pid;
        return 1;
    case UAUDIO_CLOSE:
        if (audio_pid == p->pid) {
            sound_stream_close();
            audio_pid = 0;
        }
        return 0;
    case UAUDIO_SPACE: return audio_pid == p->pid ? (int64_t)sound_stream_space() : 0;
    case UAUDIO_WRITE: {
        if (audio_pid != p->pid) {
            return -1;
        }
        int16_t  lr[1024 * 2];
        uint64_t done = 0;
        while (done < frames) {
            const uint64_t n = frames - done < 1024 ? frames - done : 1024;
            if (!copy_in(p->space, lr, ptr + done * 4, (size_t)n * 4)) {
                return -14;
            }
            const uint32_t took = sound_stream_write(lr, (uint32_t)n);
            done += took;
            if (took < n) {
                break;
            }
        }
        return (int64_t)done;
    }
    default: return -22;
    }
}

/* A path the program gave, as an absolute one: 0 if it could not be read. */
static int user_path(proc_t *p, uint64_t user, char *abs)
{
    char path[VFS_PATH_MAX];
    return copy_str(p->space, path, user, sizeof(path)) && vfs_absolute(path, p->cwd, abs, VFS_PATH_MAX) == VFS_OK;
}

static int64_t sys(proc_t *p, uint64_t n, uint64_t a, uint64_t b, uint64_t c)
{
    char buf[4096]; /* the call's own: a read may wait, and another process call meanwhile */
    switch (n) {
    case SYS_EXIT: proc_exit(p, (int)(a & 0xFF));
    case SYS_WRITE: {
        if (a >= FD_MAX || !p->fd[a].used) {
            return -9;
        }
        /* A page at a time: on a disk, each piece the filesystem is given
         * writes its table and the file's entry as well as the data, so
         * the bigger the piece, the fewer of those. */
        uint64_t done = 0;
        while (done < c) {
            const size_t kk = c - done < sizeof(buf) ? (size_t)(c - done) : sizeof(buf);
            if (!copy_in(p->space, buf, b + done, kk)) {
                return done > 0 ? (int64_t)done : -14;
            }
            if (p->fd[a].node == NULL && p->detached && p->sink == NULL) {
                serial_write(buf, kk);
            } else if (p->fd[a].node == NULL) {
                say(p, buf, kk); /* the terminal, or a captured run's sink */
            } else {
                const int64_t w = vfs_write(p->fd[a].node, p->fd[a].off, buf, kk);
                if (w < 0) {
                    return done > 0 ? (int64_t)done : w; /* what was written, as write(2) says it */
                }
                p->fd[a].off += (uint64_t)w;
                if ((size_t)w < kk) {
                    return (int64_t)(done + (uint64_t)w); /* the disk is full */
                }
            }
            done += kk;
        }
        return (int64_t)done;
    }
    case SYS_READ: {
        if (a >= FD_MAX || !p->fd[a].used) {
            return -9;
        }
        const size_t want = c < sizeof(buf) ? (size_t)c : sizeof(buf);
        int64_t      got;
        if (a == 0 && p->in != NULL) {
            /* A line at a time, as the terminal gives them. */
            input_t *in = p->in;
            size_t   k  = 0;
            while (in->off + k < in->len && k < want) {
                buf[k] = in->data[in->off + k];
                if (buf[k++] == '\n') {
                    break;
                }
            }
            in->off += k;
            got = (int64_t)k;
        } else if (p->fd[a].node == NULL && p->detached) {
            got = 0; /* no terminal: the end of input */
        } else if (p->fd[a].node == NULL) {
            got = read_line(p, buf, (int)want);
            if (got < 0) {
                return -4;
            }
        } else {
            got = vfs_read(p->fd[a].node, p->fd[a].off, buf, want);
            if (got > 0) {
                p->fd[a].off += (uint64_t)got;
            }
        }
        if (got > 0 && !copy_out(p->space, b, buf, (size_t)got)) {
            return -14;
        }
        return got;
    }
    case SYS_OPEN: {
        char path[VFS_PATH_MAX], abs[VFS_PATH_MAX];
        if (!copy_str(p->space, path, a, sizeof(path)) || vfs_absolute(path, p->cwd, abs, sizeof(abs)) != VFS_OK) {
            return -14;
        }
        int fd = -1;
        for (int i = 3; i < FD_MAX && fd < 0; i++) {
            fd = p->fd[i].used ? -1 : i;
        }
        if (fd < 0) {
            return -24;
        }
        if (b == O_WRITE) {
            const int e = vfs_write_file(abs, NULL, "", 0, 0);
            if (e != VFS_OK) {
                return e;
            }
        } else if (b == O_APPEND) {
            vfs_node_t *t;
            if (vfs_lookup(abs, NULL, &t) != VFS_OK) {
                const int e = vfs_write_file(abs, NULL, "", 0, 0);
                if (e != VFS_OK) {
                    return e;
                }
            }
        }
        vfs_node_t *node;
        const int   e = vfs_lookup(abs, NULL, &node);
        if (e != VFS_OK) {
            return e;
        }
        if (node->type != VFS_FILE) {
            return VFS_EISDIR;
        }
        p->fd[fd].node = node;
        p->fd[fd].off  = b == O_APPEND ? node->size : 0;
        p->fd[fd].used = 1;
        return fd;
    }
    case SYS_CLOSE:
        if (a < 3 || a >= FD_MAX || !p->fd[a].used) {
            return -9;
        }
        p->fd[a].used = 0;
        p->fd[a].node = NULL;
        return 0;
    case SYS_GETPID: return p->pid;
    case SYS_TIME: return (int64_t)timer_unix_time();
    case SYS_SLEEP: {
        term_flush();
        const uint64_t until = timer_ticks() + timer_ms_to_ticks(a);
        while (timer_ticks() < until && !*p->kill) {
            const uint64_t left = until - timer_ticks();
            sched_sleep(left < 20 ? left : 20);
        }
        return 0;
    }
    case SYS_UPTIME: return (int64_t)timer_now_ns();
    case SYS_SBRK: {
        const int64_t  inc = (int64_t)a;
        const uint64_t old = p->brk;
        if (inc < 0 || p->brk + (uint64_t)inc > p->brk_base + HEAP_MAX) {
            return -12;
        }
        const uint64_t want = p->brk + (uint64_t)inc;
        if (want > p->brk_mapped) {
            const uint64_t top = (want + 4095) & ~4095ULL;
            if (!map_zeroed(p->space, p->brk_mapped, top, VMM_WRITE | VMM_USER)) {
                return -12;
            }
            p->brk_mapped = top;
        }
        p->brk = want;
        return (int64_t)old;
    }
    case SYS_READDIR: {
        char path[VFS_PATH_MAX], abs[VFS_PATH_MAX];
        if (!copy_str(p->space, path, a, sizeof(path)) || vfs_absolute(path, p->cwd, abs, sizeof(abs)) != VFS_OK) {
            return -14;
        }
        vfs_node_t  *d;
        vfs_dirent_t e;
        int          r = vfs_lookup(abs, NULL, &d);
        if (r != VFS_OK) {
            return r;
        }
        r = vfs_readdir(d, b, &e);
        if (r <= 0) {
            return r;
        }
        user_dirent_t u;
        memset(&u, 0, sizeof(u));
        memcpy(u.name, e.name, sizeof(u.name));
        u.type = (uint32_t)e.type;
        u.size = e.size;
        return copy_out(p->space, c, &u, sizeof(u)) ? 1 : -14;
    }
    case SYS_GETCWD: {
        const size_t l = strlen(p->cwd) + 1;
        if (b < l) {
            return -34;
        }
        return copy_out(p->space, a, p->cwd, l) ? (int64_t)l : -14;
    }
    case SYS_STAT: {
        char        abs[VFS_PATH_MAX];
        vfs_node_t *node;
        if (!user_path(p, a, abs)) {
            return -14;
        }
        const int e = vfs_lookup(abs, NULL, &node);
        if (e != VFS_OK) {
            return e;
        }
        const user_stat_t st = { .size = node->size, .mtime = node->mtime, .type = (uint32_t)node->type };
        return copy_out(p->space, b, &st, sizeof(st)) ? 0 : -14;
    }
    case SYS_UNLINK:
    case SYS_MKDIR:
    case SYS_CHDIR: {
        char abs[VFS_PATH_MAX];
        if (!user_path(p, a, abs)) {
            return -14;
        }
        if (n == SYS_UNLINK) {
            /* Not a file this program has open: its descriptor would point
             * at a node that is gone. */
            vfs_node_t *node;
            if (vfs_lookup(abs, NULL, &node) == VFS_OK) {
                for (int i = 0; i < FD_MAX; i++) {
                    if (p->fd[i].used && p->fd[i].node == node) {
                        return VFS_EBUSY;
                    }
                }
            }
            return vfs_remove(abs, NULL);
        }
        if (n == SYS_MKDIR) {
            return vfs_create(abs, NULL, VFS_DIR, NULL);
        }
        vfs_node_t *d;
        const int   e = vfs_lookup(abs, NULL, &d);
        if (e != VFS_OK) {
            return e;
        }
        if (d->type != VFS_DIR) {
            return VFS_ENOTDIR;
        }
        ksnprintf(p->cwd, sizeof(p->cwd), "%s", abs);
        return 0;
    }
    case SYS_RENAME: {
        char from[VFS_PATH_MAX], to[VFS_PATH_MAX];
        if (!user_path(p, a, from) || !user_path(p, b, to)) {
            return -14;
        }
        return vfs_rename(from, to, NULL);
    }
    case SYS_LSEEK: {
        if (a < 3 || a >= FD_MAX || !p->fd[a].used || p->fd[a].node == NULL) {
            return -29; /* ESPIPE: the terminal and pipes have no place to seek to */
        }
        const int64_t base = c == 0 ? 0 : c == 1 ? (int64_t)p->fd[a].off : c == 2 ? (int64_t)p->fd[a].node->size : -1;
        if (base < 0 || base + (int64_t)b < 0) {
            return -22;
        }
        p->fd[a].off = (uint64_t)(base + (int64_t)b);
        return (int64_t)p->fd[a].off;
    }
    case SYS_WIN_OPEN: {
        uwin_spec_t spec;
        if (!copy_in(p->space, &spec, a, sizeof(spec))) {
            return -14;
        }
        const int h = uwin_open(p->pid, p->space, &spec);
        if (h > 0 && !copy_out(p->space, a, &spec, sizeof(spec))) {
            uwin_ctl(p->pid, h, UCTL_CLOSE, 0, NULL);
            return -14;
        }
        return h;
    }
    case SYS_WIN_PRESENT: return uwin_present(p->pid, (int)a, (uint32_t)b, (uint32_t)c);
    case SYS_WIN_EVENT: {
        uwin_event_t e;
        const int    r = uwin_event(p->pid, (int)a, &e, c, p->kill);
        if (r > 0 && !copy_out(p->space, b, &e, sizeof(e))) {
            return -14;
        }
        return r;
    }
    case SYS_WIN_CTL: {
        char title[64];
        if (b == UCTL_TITLE && !copy_str(p->space, title, c, sizeof(title))) {
            return -14;
        }
        return uwin_ctl(p->pid, (int)a, (int)b, c, title);
    }
    case SYS_WIN_TEXT: {
        uwin_text_t t;
        if (!copy_in(p->space, &t, a, sizeof(t)) || !copy_str(p->space, buf, t.text, 1024)) {
            return -14;
        }
        return uwin_text(p->pid, &t, buf);
    }
    case SYS_AUDIO: return audio(p, (int)a, b, c);
    case SYS_YIELD: sched_yield(); return 0;
    case SYS_TERMSIZE: return (int64_t)term_cols() | (int64_t)term_rows() << 16;
    case SYS_ISATTY:
        return a < FD_MAX && p->fd[a].used && p->fd[a].node == NULL && !(a == 0 && p->in != NULL) && p->sink == NULL;
    case SYS_SPAWN: {
        /* The program: by name along the path, or a path from where this one is. */
        char path[VFS_PATH_MAX], abs[VFS_PATH_MAX];
        if (!copy_str(p->space, path, a, sizeof(path))) {
            return -14;
        }
        if (strchr(path, '/') == NULL) {
            if (!proc_find_program(path, abs, sizeof(abs))) {
                ksnprintf(abs, sizeof(abs), "/bin/%s", path); /* and fails as not there */
            }
        } else if (vfs_absolute(path, p->cwd, abs, sizeof(abs)) != VFS_OK) {
            return -2;
        }
        if (p->nkids == KIDS_MAX) {
            return -11; /* as EAGAIN: wait for some first */
        }
        char  *argv[ARGS_MAX];
        int    argc = 0;
        size_t used = 0;
        while (b != 0 && argc < ARGS_MAX) {
            uint64_t ptr;
            if (!copy_in(p->space, &ptr, b + (uint64_t)argc * 8, 8)) {
                return -14;
            }
            if (ptr == 0) {
                break;
            }
            if (used + 256 > sizeof(buf) || !copy_str(p->space, buf + used, ptr, 256)) {
                return used + 256 > sizeof(buf) ? -7 : -14;
            }
            argv[argc++] = buf + used;
            used += strlen(buf + used) + 1;
        }
        if (argc == 0) {
            argv[argc++] = path;
        }
        char          err[96] = "";
        const proc_t *k       = spawn(p, abs, argc, argv, p->cwd, err, sizeof(err), 0, 0, NULL);
        return k != NULL ? k->pid : -2;
    }
    case SYS_WAIT: {
        for (;;) {
            int found = 0;
            for (int i = 0; i < p->nkids; i++) {
                proc_t *k = p->kids[i];
                if ((int64_t)a != -1 && k->pid != (int)a) {
                    continue;
                }
                found = 1;
                if (!k->done) {
                    continue;
                }
                const int pid = k->pid, status = k->status;
                if (b != 0 && !copy_out(p->space, b, &status, sizeof(status))) {
                    return -14;
                }
                kfree(k);
                p->kids[i] = p->kids[--p->nkids];
                return pid;
            }
            if (!found) {
                return -10; /* as ECHILD: none such */
            }
            if (*p->kill) {
                return -4;
            }
            const uint64_t f = irq_save();
            sched_wait(&p->kids_wq, timer_ms_to_ticks(100) + 1);
            irq_restore(f);
        }
    }
    case SYS_GETKEY: {
        term_flush(); /* a game's frame drawn before it waits for a key */
        input_event_t  ev;
        const uint64_t until = timer_ticks() + timer_ms_to_ticks(a);
        if (p->detached) {
            while (timer_ticks() < until && !*p->kill) {
                sched_sleep(20);
            }
            return 0;
        }
        for (;;) {
            const uint64_t now = timer_ticks();
            if (*p->kill) {
                return -4;
            }
            if (!input_read(&ev, now < until ? (until - now < 20 ? until - now : 20) : 1)) {
                if (timer_ticks() >= until) {
                    return 0;
                }
                continue;
            }
            if (ev.source == INPUT_SOURCE_MOUSE || !ev.pressed) {
                continue;
            }
            if (ev.key == 0x03) {
                *p->kill = 1;
                return -4;
            }
            return ev.key;
        }
    }
    case SYS_SYSINFO: {
        sysinfo_t s;
        memset(&s, 0, sizeof(s));
        s.uptime_ns = timer_now_ns();
        s.mem_total = pmm_tracked_count() * 4096;
        s.mem_free  = pmm_free_count() * 4096;
        s.tasks     = sched_task_count();
        s.procs     = (uint32_t)live;
        ksnprintf(s.os, sizeof(s.os), "nyrf OS POC 2, x86-64");
        return copy_out(p->space, a, &s, sizeof(s)) ? 0 : -14;
    }
    default: return -38; /* no such call */
    }
}

/* What a worker CPU answers without CPU 0 (smp.h): calls that read only the
 * process's own, or the clock. */
static int worker_syscall(void **tls, interrupt_frame_t *frame)
{
    const proc_t *p = tls[SCHED_TLS_PROC];
    switch (frame->rax) {
    case SYS_GETPID: frame->rax = (uint64_t)p->pid; return 1;
    case SYS_UPTIME: frame->rax = timer_now_ns(); return 1;
    case SYS_TIME: frame->rax = timer_unix_time(); return 1;
    default: return 0;
    }
}

static void syscall_handler(interrupt_frame_t *frame)
{
    proc_t *p = self();
    __asm__ __volatile__("sti"); /* a call may take a while, and may wait: interrupts on meanwhile */
    frame->rax = p != NULL ? (uint64_t)sys(p, frame->rax, frame->rdi, frame->rsi, frame->rdx) : (uint64_t)-1;
    __asm__ __volatile__("cli");
}

void proc_init(void)
{
    idt_syscall_handler  = syscall_handler;
    sched_worker_syscall = worker_syscall;
    idt_user_fault      = user_fault;
    idt_user_return     = user_return;
}
