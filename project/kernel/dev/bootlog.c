/* The boot log. See include/kernel/bootlog.h.
 *
 * serial.c hands every byte it is given to a tap before it goes to the
 * wire or the writer task's ring, and this is the tap. It runs in whatever
 * context printed - a task, an interrupt handler - so each byte goes in
 * with interrupts closed, a few at a time, as serial_tx.c's ring does.
 * Escape sequences are dropped by a small state machine (CSI up to its
 * final byte, OSC up to BEL or ST), and a backspace takes back the
 * character before it, so a line typed with a correction reads as it was
 * meant. A carriage return that is not the first half of a CRLF means the
 * line is about to be drawn again - a REPL's prompt redrawn at every key,
 * a count going up - so the line so far is taken back and only the line
 * as it was last drawn is kept, when its newline comes.
 *
 * The memory is static, 256 KiB of .bss: the tap is set before the heap
 * exists. The writer appends what is new to the file while the first part
 * is filling; once the tail has wrapped, the file is written again whole,
 * at most every thirty seconds. */

#include <kernel/bootlog.h>
#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#include <stdarg.h>

#define HEAD_SIZE (160 * 1024)
#define TAIL_SIZE (96 * 1024)
#define DIR       "/home/root/.log"
#define KEEP      5

static char              head[HEAD_SIZE];
static char              tail[TAIL_SIZE];
static volatile uint32_t head_len;
static volatile uint64_t tail_total; /* bytes ever put in the tail ring */
static int               esc;        /* the escape-sequence state */
static int               cr;         /* a carriage return came: the line may be drawn again */
static uint64_t          line_at;    /* where the line being written began: head_len + tail_total then */
static char              path[48];
static uint32_t          written_head;
static uint64_t          written_tail;
static int               wrapped_written; /* the file was rewritten after the tail wrapped */
static uint64_t          last_rewrite;
static int               writer = -1;
static volatile int      writing; /* the writer task and a flush before a reboot take turns */
static char             *whole;   /* the whole log, to write it again once the tail has wrapped */

static void put(char c)
{
    if (head_len < HEAD_SIZE) {
        head[head_len++] = c;
    } else {
        tail[tail_total % TAIL_SIZE] = c;
        tail_total++;
    }
    if (c == '\n') {
        line_at = head_len + tail_total;
    }
}

/* The line being written, taken back to where it began - as far as what
 * is not in the file yet allows, and in one step, not a character at a
 * time: interrupts are closed. */
static void unline(void)
{
    if (tail_total > 0) {
        uint64_t to = line_at > HEAD_SIZE ? line_at - HEAD_SIZE : 0;
        to          = to > written_tail ? to : written_tail;
        if (to < tail_total && tail_total - to <= TAIL_SIZE) {
            tail_total = to;
        }
    } else {
        const uint64_t to = line_at > written_head ? line_at : written_head;
        if (to < head_len) {
            head_len = (uint32_t)to;
        }
    }
}

/* A backspace: the last character taken back, unless it ended a line or
 * is in the file already. A UTF-8 character goes whole. */
static void unput(void)
{
    for (int guard = 0; guard < 4; guard++) {
        char c;
        if (tail_total > 0 && tail_total > written_tail) {
            c = tail[(tail_total - 1) % TAIL_SIZE];
            if (c == '\n') {
                return;
            }
            tail_total--;
        } else if (tail_total == 0 && head_len > written_head) {
            c = head[head_len - 1];
            if (c == '\n') {
                return;
            }
            head_len--;
        } else {
            return;
        }
        if (((uint8_t)c & 0xC0) != 0x80) {
            return; /* not a continuation byte: the character is gone */
        }
    }
}

static void take(char c)
{
    const uint8_t b = (uint8_t)c;
    if (esc == 0 && cr && b != '\r') {
        cr = 0;
        if (b != '\n') {
            unline();
        }
    }
    switch (esc) {
    case 0:
        if (b == '\r') {
            cr = 1;
        } else if (b == 0x1B) {
            esc = 1;
        } else if (b == 0x08) {
            unput();
        } else if (b == '\n' || b == '\t' || b >= 0x20) {
            put(c);
        }
        break;
    case 1: /* after ESC */
        esc = b == '[' ? 2 : b == ']' ? 3 : 0;
        break;
    case 2: /* CSI: parameters and intermediates, then a final byte */
        if (b >= 0x40 && b <= 0x7E) {
            esc = 0;
        }
        break;
    case 3: /* OSC: up to BEL, or ESC \ */
        esc = b == 0x07 ? 0 : b == 0x1B ? 4 : 3;
        break;
    default:
        esc = 0;
        break;
    }
}

/* Eight bytes per interrupts-off section: each goes through the escape
 * state machine, a few dozen instructions, and a section of 64 was the
 * longest in the kernel (2.2 us under make check's one instruction per
 * nanosecond, against 0.2 us before the log; 0.3 us with eight). */
static void tap(const char *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        const uint64_t flags = irq_save();
        for (size_t k = 0; k < 8 && i < n; k++, i++) {
            take(s[i]);
        }
        irq_restore(flags);
    }
}

void bootlog_init(void)
{
    serial_set_tap(tap);
}

void klog(const char *fmt, ...)
{
    char    line[320];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    serial_puts(line);
}

const char *bootlog_path(void)
{
    return path;
}

size_t bootlog_read(char *out, size_t cap)
{
    const uint64_t flags = irq_save(); /* a snapshot of the counts; the bytes behind them stay */
    const uint32_t h     = head_len;
    const uint64_t t     = tail_total;
    irq_restore(flags);
    size_t n = h < cap ? h : cap;
    memcpy(out, head, n);
    if (t > 0 && n < cap) {
        const uint64_t keep = t < TAIL_SIZE ? t : TAIL_SIZE;
        if (t > TAIL_SIZE) {
            n += (size_t)ksnprintf(out + n, cap - n, "\n[log]   ... %lu bytes left out here ...\n", t - TAIL_SIZE);
            n = n < cap ? n : cap;
        }
        for (uint64_t i = t - keep; i < t && n < cap; i++) {
            out[n++] = tail[i % TAIL_SIZE];
        }
    }
    return n;
}

/* -- the file -------------------------------------------------------------------------- */

static int number(const char *name)
{
    if (strncmp(name, "boot-", 5) != 0) {
        return -1;
    }
    int v = 0, digits = 0;
    const char *p = name + 5;
    for (; *p >= '0' && *p <= '9' && digits < 7; p++, digits++) {
        v = v * 10 + (*p - '0');
    }
    return digits > 0 && strcmp(p, ".log") == 0 ? v : -1;
}

/* The next number, and the old logs past the five newest removed. */
static int choose_name(void)
{
    if (vfs_mkdir_p(DIR, NULL) != VFS_OK) {
        return 0;
    }
    vfs_node_t *dir;
    if (vfs_lookup(DIR, NULL, &dir) != VFS_OK) {
        return 0;
    }
    int          last = 0;
    vfs_dirent_t e;
    for (uint64_t i = 0; vfs_readdir(dir, i, &e) == 1; i++) {
        const int k = number(e.name);
        last        = k > last ? k : last;
    }
    const int next = last + 1;
    for (int k = next - KEEP; k > 0 && k > next - KEEP - 50; k--) {
        char old[48];
        ksnprintf(old, sizeof(old), DIR "/boot-%d.log", k);
        vfs_remove(old, NULL); /* most are long gone: not an error */
    }
    ksnprintf(path, sizeof(path), DIR "/boot-%d.log", next);
    return 1;
}

static void write_some(int all);

/* One writer at a time: a flush that finds the task writing leaves it to it. */
static void write_out(int all)
{
    const uint64_t flags = irq_save();
    const int      mine  = !writing;
    writing              = 1;
    irq_restore(flags);
    if (mine) {
        write_some(all);
        writing = 0;
    }
}

/* What is new, into the file: all of it before a reboot, otherwise only
 * finished lines - one still being written may yet be drawn again. */
static void write_some(int all)
{
    if (path[0] == '\0') {
        return;
    }
    const uint64_t flags = irq_save();
    uint32_t       h     = head_len;
    uint64_t       t     = tail_total;
    const uint64_t done  = line_at;
    irq_restore(flags);
    if (!all && t <= TAIL_SIZE) {
        if (done < HEAD_SIZE) {
            h = done < h ? (uint32_t)done : h;
            t = 0;
        } else if (done - HEAD_SIZE < t) {
            t = done - HEAD_SIZE;
        }
    }
    if (t <= TAIL_SIZE) {
        /* Nothing lost yet: what is new, appended. */
        if (h > written_head) {
            if (vfs_write_file(path, NULL, head + written_head, h - written_head, written_head > 0) != VFS_OK) {
                return;
            }
            written_head = h;
        }
        if (t > written_tail && written_head == HEAD_SIZE) {
            for (uint64_t at = written_tail; at < t;) {
                const uint64_t from = at % TAIL_SIZE, run = t - at < TAIL_SIZE - from ? t - at : TAIL_SIZE - from;
                if (vfs_write_file(path, NULL, tail + from, run, 1) != VFS_OK) {
                    return;
                }
                at += run;
            }
            written_tail = t;
        }
        return;
    }
    /* The tail has wrapped: the file again, whole, now and then. */
    if (t == written_tail || (wrapped_written && timer_now_ns() - last_rewrite < 30000000000ULL)) {
        return;
    }
    if (whole == NULL && (whole = kmalloc(HEAD_SIZE + TAIL_SIZE + 128)) == NULL) {
        return;
    }
    const size_t n = bootlog_read(whole, HEAD_SIZE + TAIL_SIZE + 128);
    if (vfs_write_file(path, NULL, whole, n, 0) == VFS_OK) {
        written_tail    = t;
        wrapped_written = 1;
        last_rewrite    = timer_now_ns();
    }
}

static void writer_main(void *arg)
{
    (void)arg;
    if (!choose_name()) {
        serial_puts("[log]   no " DIR " to keep the boot log in\n");
        writer = -1;
        sched_exit();
    }
    klog("[log]   this boot's log is %s\n", path);
    for (int pass = 0;; pass++) {
        write_out(0);
        sched_sleep(timer_ms_to_ticks(pass < 15 ? 2000 : 5000));
    }
}

void bootlog_start(void)
{
    if (!persist_available() || writer >= 0) {
        return;
    }
    /* High priority, though it sleeps nearly always: a driver's task that
     * spins forever must not keep the log of that from the disk. */
    writer = sched_create("bootlog", writer_main, NULL, SCHED_PRIO_HIGH);
}

void bootlog_flush(void)
{
    if (writer >= 0 && path[0] != '\0') {
        write_out(1);
    }
}
