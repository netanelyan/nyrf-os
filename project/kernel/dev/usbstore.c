/* USB storage: sticks and drives that speak the Bulk-Only Transport, as
 * disks like any other (include/kernel/disk.h).
 *
 * Bulk-Only is three steps a command: a 31-byte wrapper says what to do
 * (a SCSI command and how much data comes with it), the data goes one way
 * or the other, and a 13-byte status comes back. The wrapper and the data
 * are queued together; the status is asked for once the data is in, as
 * Linux does it - a device whose data exactly filled its last packet may
 * not send its status into a transfer that was already waiting. Data goes
 * in one transfer of up to 64 KiB, in sixteen pages that are physically
 * one run (pmm_alloc_run): a device that sends less than was asked - a
 * short INQUIRY - ends that one transfer, and nothing else is waiting on
 * bulk-in to take what comes next.
 *
 * Commands come from any task that reads or writes the disk - one at a
 * time per device, under a lock that sleeps - and their transfers finish
 * on the USB task, whose done() marks them and wakes the waiter. Nothing
 * here waits on the USB task itself: the first commands a device needs
 * (TEST UNIT READY until it is ready, INQUIRY, READ CAPACITY) are sent from
 * a task of its own, started at attach, which then adds the disk and reads
 * its partitions. A device that fails a command is asked why (REQUEST
 * SENSE); one that does not answer, or answers out of turn, is given up
 * on: its disk then fails every read and write, as an unplugged one does.
 *
 * The disk layer counts 512-byte sectors, so a device with any other block
 * size is reported and left alone. */

#include <kernel/bootlog.h>
#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/usb.h>
#include <kernel/vmm.h>

#define DEVS        4
#define RUN_PAGES   16
#define RUN_BYTES   (RUN_PAGES * 4096)
#define RUN_SECTORS (RUN_BYTES / 512)
#define CMD_MS      10000

#define CBW_SIG 0x43425355u /* "USBC" */
#define CSW_SIG 0x53425355u /* "USBS" */

/* The tags of one command's transfers. */
#define TAG_CBW  1
#define TAG_DATA 2
#define TAG_CSW  3

typedef struct {
    usb_dev_t   *dev;
    int          iface;
    int          ep_in, ep_out; /* 0 and 1, as usb_open numbers them */
    int          disk;          /* its index in the disk list, once added; -1 before */
    volatile int gone, broken;
    /* One command at a time. */
    volatile int busy;
    waitq_t      lockq;
    /* The command in flight: what has finished. */
    volatile int got_cbw, got_data, got_csw;
    volatile int ok_cbw, ok_data, ok_csw;
    volatile uint32_t data_bytes;
    waitq_t      doneq;
    uint32_t     tag;
    /* DMA: the wrapper and status in one page, the data in a run of sixteen. */
    uint8_t     *small;
    uint64_t     small_phys;
    uint8_t     *data;
    uint64_t     data_phys;
    char         model[41];
} store_t;

static store_t stores[DEVS];

static void put32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32le(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t get32be(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

static store_t *of(usb_dev_t *d)
{
    for (int i = 0; i < DEVS; i++) {
        if (stores[i].dev == d && d != NULL) {
            return &stores[i];
        }
    }
    return NULL;
}

/* -- the configuration -------------------------------------------------------------------- */

typedef struct {
    int            iface;
    usb_endpoint_t in, out;
    int            have_in, have_out;
} layout_t;

/* An interface of class 8 (mass storage), SCSI commands (subclass 6) over
 * Bulk-Only (protocol 0x50), in its first setting, and its two bulk
 * endpoints. UAS, protocol 0x62, is a second setting on most USB 3 sticks:
 * the first is Bulk-Only on all of them. */
static int parse(const uint8_t *cfg, int len, layout_t *l)
{
    memset(l, 0, sizeof(*l));
    int here = 0;
    l->iface = -1;
    for (int at = 0; at + 2 <= len && cfg[at] >= 2 && at + cfg[at] <= len; at += cfg[at]) {
        const uint8_t *x = cfg + at;
        if (x[1] == 4 && x[0] >= 9) {
            here = l->iface < 0 && x[3] == 0 && x[5] == 0x08 && x[6] == 0x06 && x[7] == 0x50;
            if (here) {
                l->iface = x[2];
            }
        } else if (x[1] == 5 && x[0] >= 7 && here && (x[3] & 3) == 2) {
            usb_endpoint_t *e = (x[2] & 0x80) ? &l->in : &l->out;
            int            *h = (x[2] & 0x80) ? &l->have_in : &l->have_out;
            if (!*h) {
                e->address  = x[2];
                e->type     = 2;
                e->mps      = (uint16_t)((x[4] | x[5] << 8) & 0x7FF);
                e->interval = x[6];
                /* A SuperSpeed companion, if one follows: its burst. */
                const int next = at + x[0];
                e->burst = next + 6 <= len && cfg[next + 1] == 0x30 ? cfg[next + 2] : 0;
                *h       = 1;
            }
        }
    }
    return l->iface >= 0 && l->have_in && l->have_out && l->in.mps >= 8 && l->out.mps >= 8;
}

static int match(const uint8_t *cfg, int len)
{
    layout_t l;
    return parse(cfg, len, &l) ? 10 : 0;
}

/* -- one command -------------------------------------------------------------------------- */

static void lock(store_t *s)
{
    const uint64_t f = irq_save();
    while (s->busy) {
        sched_wait(&s->lockq, timer_ms_to_ticks(50) + 1);
    }
    s->busy = 1;
    irq_restore(f);
}

static void unlock(store_t *s)
{
    s->busy = 0;
    sched_wake_all(&s->lockq);
}

/* cdb (len bytes) with n bytes of data in (dir_in) or out of s->data:
 * 0 when the device says it did it, 1 when it says it failed (ask it why),
 * -1 when it is gone or out of step. *moved: the data that moved. */
static int command(store_t *s, const uint8_t *cdb, int len, uint32_t n, int dir_in, uint32_t *moved)
{
    if (s->gone || s->broken) {
        return -1;
    }
    uint8_t *cbw = s->small;
    memset(cbw, 0, 31);
    put32le(cbw, CBW_SIG);
    put32le(cbw + 4, ++s->tag);
    put32le(cbw + 8, n);
    cbw[12] = dir_in ? 0x80 : 0x00;
    cbw[13] = 0; /* LUN 0: a stick has one */
    cbw[14] = (uint8_t)len;
    memcpy(cbw + 15, cdb, (size_t)len);
    uint8_t *csw = s->small + 64;
    memset(csw, 0, 13);

    s->got_cbw = s->got_data = s->got_csw = 0;
    s->ok_cbw = s->ok_data = s->ok_csw = 0;
    s->data_bytes = 0;
    int queued = usb_queue(s->dev, s->ep_out, s->small_phys, 31, TAG_CBW);
    if (queued && n > 0) {
        queued = usb_queue(s->dev, dir_in ? s->ep_in : s->ep_out, s->data_phys, n, TAG_DATA);
    } else if (n == 0) {
        s->got_data = s->ok_data = 1;
    }
    if (!queued) {
        s->broken = 1;
        return -1;
    }
    /* The status is asked for once the data has come, not queued behind
     * it: a device whose data exactly filled its last packet may never
     * send the status into a transfer that was waiting before it - QEMU's
     * does not. Linux's usb-storage goes step by step too. */
    const uint64_t until = timer_ticks() + timer_ms_to_ticks(CMD_MS);
    uint64_t       f     = irq_save();
    while ((!s->got_cbw || !s->got_data) && !s->gone && timer_ticks() < until) {
        sched_wait(&s->doneq, timer_ms_to_ticks(50) + 1);
    }
    irq_restore(f);
    if (!s->gone && s->got_cbw && s->got_data && !usb_queue(s->dev, s->ep_in, s->small_phys + 64, 13, TAG_CSW)) {
        s->broken = 1;
        return -1;
    }
    f = irq_save();
    while (!s->got_csw && !s->gone && timer_ticks() < until) {
        sched_wait(&s->doneq, timer_ms_to_ticks(50) + 1);
    }
    irq_restore(f);
    if (s->gone) {
        return -1;
    }
    if (!s->got_csw || !s->ok_csw || get32le(csw) != CSW_SIG || get32le(csw + 4) != s->tag) {
        /* No status, or not this command's: the device and we disagree on
         * where we are, and putting that right takes a reset only the USB
         * task may ask for. It is given up on rather than guessed at. */
        serial_printf("[usbstore] %s: %s; the device is given up on\n", s->model,
                      !s->got_csw ? "no answer" : "an answer out of step");
        s->broken = 1;
        return -1;
    }
    if (moved != NULL) {
        *moved = s->ok_data ? s->data_bytes : 0;
    }
    const uint8_t status = csw[12];
    if (status == 2) {
        serial_printf("[usbstore] %s: phase error; given up on\n", s->model);
        s->broken = 1;
        return -1;
    }
    return status == 0 && s->ok_data ? 0 : 1;
}

/* After a failure: the sense key, ASC and ASCQ, as one number; 0 if none. */
static uint32_t sense(store_t *s)
{
    const uint8_t cdb[6] = { 0x03, 0, 0, 0, 18, 0 };
    uint32_t      got    = 0;
    if (command(s, cdb, 6, 18, 1, &got) != 0 || got < 14) {
        return 0;
    }
    return (uint32_t)(s->data[2] & 0x0F) << 16 | (uint32_t)s->data[12] << 8 | s->data[13];
}

/* count sectors at lba, to or from buf: 0, or -1. */
static int rw(store_t *s, uint64_t lba, uint32_t count, void *buf, int write)
{
    uint8_t *p = buf;
    while (count > 0) {
        const uint32_t n = count < RUN_SECTORS ? count : RUN_SECTORS;
        uint8_t        cdb[16];
        int            len;
        memset(cdb, 0, sizeof(cdb));
        if (lba + n > 0xFFFFFFFFull) {
            cdb[0] = write ? 0x8A : 0x88; /* WRITE(16), READ(16) */
            for (int i = 0; i < 8; i++) {
                cdb[2 + i] = (uint8_t)(lba >> (56 - 8 * i));
            }
            cdb[10] = (uint8_t)(n >> 24), cdb[11] = (uint8_t)(n >> 16), cdb[12] = (uint8_t)(n >> 8), cdb[13] = (uint8_t)n;
            len = 16;
        } else {
            cdb[0] = write ? 0x2A : 0x28; /* WRITE(10), READ(10) */
            cdb[2] = (uint8_t)(lba >> 24), cdb[3] = (uint8_t)(lba >> 16), cdb[4] = (uint8_t)(lba >> 8), cdb[5] = (uint8_t)lba;
            cdb[7] = (uint8_t)(n >> 8), cdb[8] = (uint8_t)n;
            len = 10;
        }
        if (write) {
            memcpy(s->data, p, (size_t)n * 512);
        }
        int r = -1;
        for (int attempt = 0; attempt < 3; attempt++) {
            uint32_t moved = 0;
            r = command(s, cdb, len, n * 512, !write, &moved);
            if (r == 0 && moved == n * 512) {
                break;
            }
            if (r < 0) {
                return -1;
            }
            const uint32_t why = sense(s);
            serial_printf("[usbstore] %s: %s of %u sectors at %u failed (sense %06x); again\n", s->model,
                          write ? "a write" : "a read", (uint64_t)n, lba, (uint64_t)why);
            r = -1;
        }
        if (r != 0) {
            return -1;
        }
        if (!write) {
            memcpy(p, s->data, (size_t)n * 512);
        }
        p += (size_t)n * 512;
        lba += n;
        count -= n;
    }
    return 0;
}

int usbstore_rw(int unit, uint64_t lba, uint32_t count, void *buf, int write)
{
    if (unit < 0 || unit >= DEVS || stores[unit].dev == NULL) {
        return -1;
    }
    store_t *s = &stores[unit];
    lock(s);
    const int r = rw(s, lba, count, buf, write);
    unlock(s);
    return r;
}

/* -- bringing one up ---------------------------------------------------------------------- */

static volatile int arrived; /* disks added, ever: what usbstore_wait() watches */
static waitq_t      arrivals;

static void setup_main(void *arg)
{
    store_t *s = arg;
    lock(s);
    /* Ready: a device just plugged in answers "not ready" or "unit
     * attention" for a while, and says so in its sense data each time. */
    const uint8_t tur[6] = { 0 };
    int           ready  = 0;
    for (int i = 0; i < 40 && !ready && !s->gone && !s->broken; i++) {
        const int r = command(s, tur, 6, 0, 0, NULL);
        if (r == 0) {
            ready = 1;
        } else if (r > 0) {
            sense(s);
            sched_sleep(timer_ms_to_ticks(100));
        }
    }
    const uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };
    uint32_t      got        = 0;
    if (ready && command(s, inquiry, 6, 36, 1, &got) == 0 && got >= 32) {
        char v[9], p[17];
        memcpy(v, s->data + 8, 8);
        memcpy(p, s->data + 16, 16);
        v[8] = p[16] = '\0';
        for (int k = 7; k >= 0 && v[k] == ' '; k--) {
            v[k] = '\0';
        }
        for (int k = 15; k >= 0 && p[k] == ' '; k--) {
            p[k] = '\0';
        }
        ksnprintf(s->model, sizeof(s->model), "%s %s", v, p);
    }
    uint64_t       sectors = 0;
    uint32_t       block   = 0;
    const uint8_t  cap10[10] = { 0x25 };
    if (ready && command(s, cap10, 10, 8, 1, &got) == 0 && got >= 8) {
        const uint32_t last = get32be(s->data);
        block               = get32be(s->data + 4);
        sectors             = (uint64_t)last + 1;
        if (last == 0xFFFFFFFFu) {
            uint8_t cap16[16] = { 0x9E, 0x10 };
            cap16[13]         = 32;
            if (command(s, cap16, 16, 32, 1, &got) == 0 && got >= 12) {
                sectors = ((uint64_t)get32be(s->data) << 32 | get32be(s->data + 4)) + 1;
                block   = get32be(s->data + 8);
            }
        }
    }
    unlock(s);
    if (!ready || sectors == 0) {
        serial_printf("[usbstore] %s: %s\n", s->model, !ready ? "never became ready" : "no capacity read");
        return;
    }
    if (block != 512) {
        serial_printf("[usbstore] %s: blocks of %u bytes; only 512 are used here, so it is left alone\n", s->model,
                      (uint64_t)block);
        return;
    }
    s->disk = disk_add(s->model, sectors, DISK_USB, (int)(s - stores));
    if (s->disk < 0) {
        serial_printf("[usbstore] %s: no room in the disk list\n", s->model);
        return;
    }
    klog("[usbstore] disk %d: %s, %lu MiB over USB\n", s->disk, s->model, sectors / 2048);
    char what[48];
    ksnprintf(what, sizeof(what), "storage, disk %d", s->disk);
    usb_describe(s->dev, what);
    part_scan_new();
    arrived++;
    sched_wake_all(&arrivals);
}

static int attach(usb_dev_t *d, const uint8_t *cfg, int len)
{
    layout_t l;
    if (!parse(cfg, len, &l)) {
        return 0;
    }
    store_t *s = NULL;
    for (int i = 0; i < DEVS && s == NULL; i++) {
        if (stores[i].dev == NULL) {
            s = &stores[i];
        }
    }
    if (s == NULL) {
        serial_puts("[usbstore] four storage devices already: this one is left alone\n");
        return 0;
    }
    /* Buffers kept from a device unplugged before: a stick comes and goes. */
    if (s->small == NULL) {
        s->small_phys = pmm_alloc_page();
        s->data_phys  = pmm_alloc_run(RUN_PAGES);
        if (s->small_phys == 0 || s->data_phys == 0) {
            if (s->small_phys != 0) {
                pmm_free_page(s->small_phys);
            }
            s->small_phys = s->data_phys = 0;
            serial_puts("[usbstore] no memory for its buffers\n");
            return 0;
        }
        s->small = phys_to_virt(s->small_phys);
        s->data  = phys_to_virt(s->data_phys);
    }
    s->dev    = d;
    s->iface  = l.iface;
    s->disk   = -1;
    s->gone   = s->broken = 0;
    s->busy   = 0;
    s->tag    = 0;
    const char *name = usb_product_name(d);
    ksnprintf(s->model, sizeof(s->model), "%s", name[0] ? name : "USB storage");
    usb_endpoint_t eps[2] = { l.in, l.out };
    s->ep_in  = 0;
    s->ep_out = 1;
    if (!usb_open(d, eps, 2)) {
        serial_puts("[usbstore] the controller would not open the endpoints\n");
        s->dev = NULL;
        return 0;
    }
    usb_describe(d, "storage");
    klog("[usbstore] %s: interface %u, bulk 0x%02x in, 0x%02x out of %u bytes\n", s->model, (unsigned)l.iface,
         (unsigned)l.in.address, (unsigned)l.out.address, (unsigned)l.out.mps);
    /* Its first commands wait for answers, which come on this task: on one of their own. */
    if (sched_create("usbstore", setup_main, s, SCHED_PRIO_BACKGROUND) < 0) {
        s->dev = NULL;
        return 0;
    }
    return 1;
}

static void done(usb_dev_t *d, int ep, uint32_t tag, int ok, uint32_t bytes)
{
    store_t *s = of(d);
    if (s == NULL) {
        return;
    }
    (void)ep;
    if (tag == TAG_CBW) {
        s->ok_cbw  = ok;
        s->got_cbw = 1;
    } else if (tag == TAG_DATA) {
        s->ok_data    = ok;
        s->data_bytes = bytes;
        s->got_data   = 1;
    } else if (tag == TAG_CSW) {
        s->ok_csw  = ok;
        s->got_csw = 1;
    }
    sched_wake_all(&s->doneq);
}

static void detach(usb_dev_t *d)
{
    store_t *s = of(d);
    if (s == NULL) {
        return;
    }
    s->gone = 1;
    sched_wake_all(&s->doneq);
    sched_wake_all(&s->lockq);
    if (s->disk >= 0) {
        klog("[usbstore] disk %d (%s) unplugged: it fails from now on\n", s->disk, s->model);
    }
    s->dev = NULL;
}

const usb_class_t usbstore_class = {
    .name = "usbstore", .match = match, .attach = attach, .done = done, .detach = detach,
};

int usbstore_wait(int had, uint64_t timeout_ms)
{
    const uint64_t until = timer_ticks() + timer_ms_to_ticks(timeout_ms);
    const uint64_t f     = irq_save();
    while (arrived <= had && timer_ticks() < until) {
        sched_wait(&arrivals, timer_ms_to_ticks(50) + 1);
    }
    irq_restore(f);
    return arrived;
}

int usbstore_arrived(void)
{
    return arrived;
}
