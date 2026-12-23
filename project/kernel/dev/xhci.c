/* USB: an xHCI host controller, and the keyboards and mice on it.
 *
 * What a PC without PS/2 needs: the controller found on PCI (class
 * 0x0C0330) and taken from the firmware (the legacy hand-off), its ports
 * reset, each device given a slot and an address, its descriptors read,
 * and every HID interface that is a keyboard, a mouse or a tablet set up
 * with an interrupt endpoint whose reports become input:
 *
 *   keyboard  boot protocol, eight bytes; each key that goes down or up
 *             becomes the PS/2 set-1 scancode it would have been, fed to
 *             the PS/2 decoder - one keymap, one caps lock, for both - and
 *             a held key repeats, as a PS/2 keyboard does by itself
 *   mouse     boot protocol: buttons and movement, added up into a position
 *   tablet    absolute (QEMU's usb-tablet): buttons, x and y of 32767, wheel
 *
 * Devices may come and go: a port's change event sets one up, or lets it
 * go, while the system runs. Polled, like the disk and the network card -
 * a task looks at the event ring every 2 ms. One command ring, one event
 * ring, one interrupter; hubs are not followed, so a keyboard behind one is
 * not seen. */

#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/input.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>
#include <kernel/usb.h>
#include <kernel/vmm.h>

#define RING_TRBS 256 /* one page of 16-byte TRBs, the last a link back */
#define DEVS_MAX  8
#define PORTS_MAX 256

enum {
    TRB_NORMAL = 1, TRB_SETUP = 2, TRB_DATA = 3, TRB_STATUS = 4, TRB_LINK = 6,
    TRB_ENABLE_SLOT = 9, TRB_DISABLE_SLOT = 10, TRB_ADDRESS = 11, TRB_CONFIGURE = 12, TRB_EVALUATE = 13,
    TRB_RESET_EP = 14, TRB_SET_DEQUEUE = 16,
    TRB_TRANSFER_EVENT = 32, TRB_COMMAND_DONE = 33, TRB_PORT_CHANGE = 34,
};
enum { CC_SUCCESS = 1, CC_STALL = 6, CC_SHORT = 13 };

/* PORTSC: connected, enabled, in reset, powered; the change bits, which a
 * 1 clears. Writing 1 to "enabled" disables the port, so it is never
 * written back. */
#define PORT_CCS     (1u << 0)
#define PORT_PED     (1u << 1)
#define PORT_PR      (1u << 4)
#define PORT_PP      (1u << 9)
#define PORT_PRC     (1u << 21)
#define PORT_CHANGES 0x00FE0000u

typedef struct {
    uint64_t param;
    uint32_t status;
    uint32_t control;
} trb_t;

typedef struct {
    volatile trb_t *trb;
    uint64_t        phys;
    int             enq, cycle;
} ring_t;

enum { HID_NONE, HID_KEYBOARD, HID_MOUSE, HID_TABLET };

typedef struct {
    int      slot; /* 0: this entry is free */
    int      port, speed, kind, dci, mps;
    uint16_t vendor, product;
    char     name[48];
    ring_t   ep0, ep;
    uint64_t in_phys, out_phys, buf_phys; /* kept when the device goes, for the next */
    uint8_t *buf;                         /* control data below 2048; reports above */
    uint8_t  last[8];
} usb_dev_t;

static volatile uint8_t  *cap, *op, *rt, *db;
static int                csz; /* context size: 32 or 64 bytes */
static int                max_ports, present;
static volatile uint64_t *dcbaa;
static ring_t             cmd;
static volatile trb_t    *evt;
static uint64_t           evt_phys;
static int                evt_deq, evt_cycle = 1;
static usb_dev_t          devs[DEVS_MAX];
static uint8_t            port_changed[PORTS_MAX], port_tried[PORTS_MAX];
static int                mouse_x, mouse_y;

static uint32_t rd32(volatile uint8_t *b, uint32_t o) { return *(volatile uint32_t *)(b + o); }
static void     wr32(volatile uint8_t *b, uint32_t o, uint32_t v) { *(volatile uint32_t *)(b + o) = v; }
static void     wr64(volatile uint8_t *b, uint32_t o, uint64_t v)
{
    *(volatile uint32_t *)(b + o)     = (uint32_t)v;
    *(volatile uint32_t *)(b + o + 4) = (uint32_t)(v >> 32);
}
static uint32_t portsc(int port) { return 0x400 + (uint32_t)(port - 1) * 0x10; }
static int      trb_type(const trb_t *t) { return (int)((t->control >> 10) & 0x3F); }

/* At boot, before the scheduler hands out time: a spin. */
static void spin_ms(uint64_t ms)
{
    const uint64_t until = timer_now_ns() + ms * 1000000;
    while (timer_now_ns() < until) {
        __asm__ __volatile__("pause");
    }
}

/* In the USB task: a sleep, so that waiting on a device costs nobody else. */
static void nap(uint64_t ms)
{
    const uint64_t t = timer_ms_to_ticks(ms);
    sched_sleep(t > 0 ? t : 1);
}

static int page(uint64_t *phys)
{
    if (*phys == 0 && (*phys = pmm_alloc_page()) == 0) {
        return 0;
    }
    memset(phys_to_virt(*phys), 0, 4096);
    return 1;
}

static int ring_init(ring_t *r)
{
    if (!page(&r->phys)) {
        return 0;
    }
    r->trb = phys_to_virt(r->phys);
    /* The last TRB links back to the first, and toggles the cycle bit. */
    r->trb[RING_TRBS - 1].param   = r->phys;
    r->trb[RING_TRBS - 1].control = ((uint32_t)TRB_LINK << 10) | (1u << 1);
    r->enq                        = 0;
    r->cycle                      = 1;
    return 1;
}

static void ring_push(ring_t *r, uint64_t param, uint32_t status, uint32_t control)
{
    volatile trb_t *t = &r->trb[r->enq];
    t->param          = param;
    t->status         = status;
    __asm__ __volatile__("" ::: "memory"); /* the cycle bit last: it hands the TRB over */
    t->control = (control & ~1u) | (uint32_t)r->cycle;
    if (++r->enq == RING_TRBS - 1) {
        volatile trb_t *link = &r->trb[RING_TRBS - 1];
        link->control        = (link->control & ~1u) | (uint32_t)r->cycle;
        r->enq               = 0;
        r->cycle ^= 1;
    }
}

static void doorbell(int slot, int target)
{
    __asm__ __volatile__("mfence" ::: "memory");
    wr32(db, (uint32_t)slot * 4, (uint32_t)target);
}

/* The next event, if one has come: 1, and a copy of it. */
static int next_event(trb_t *out)
{
    volatile trb_t *e = &evt[evt_deq];
    if ((e->control & 1u) != (uint32_t)evt_cycle) {
        return 0;
    }
    out->param   = e->param;
    out->status  = e->status;
    out->control = e->control;
    if (++evt_deq == RING_TRBS) {
        evt_deq = 0;
        evt_cycle ^= 1;
    }
    wr64(rt, 0x20 + 0x18, (evt_phys + (uint64_t)evt_deq * sizeof(trb_t)) | (1u << 3));
    return 1;
}

static void handle_report(usb_dev_t *d, const trb_t *e);

/* An event nobody is waiting for: a report, or a port that changed. */
static void dispatch(const trb_t *e)
{
    if (trb_type(e) == TRB_TRANSFER_EVENT) {
        const int slot = (int)(e->control >> 24), dci = (int)((e->control >> 16) & 0x1F);
        for (int i = 0; i < DEVS_MAX; i++) {
            if (devs[i].slot == slot && devs[i].kind != HID_NONE && devs[i].dci == dci) {
                handle_report(&devs[i], e);
            }
        }
    } else if (trb_type(e) == TRB_PORT_CHANGE) {
        const int port = (int)((e->param >> 24) & 0xFF);
        if (port >= 1 && port <= max_ports) {
            port_changed[port] = 1;
        }
    }
}

/* Waits for an event of a type - for this slot and endpoint, if they are
 * given - and passes on whatever else comes meanwhile. Its completion code,
 * or -1 on a timeout. */
static int wait_event(int type, int slot, int dci, trb_t *out, uint64_t ms)
{
    const uint64_t start = timer_now_ns(), until = start + ms * 1000000;
    while (timer_now_ns() < until) {
        trb_t e;
        if (!next_event(&e)) {
            if (timer_now_ns() - start > 1000000) {
                nap(1);
            } else {
                __asm__ __volatile__("pause");
            }
            continue;
        }
        if (trb_type(&e) == type && (slot == 0 || (int)(e.control >> 24) == slot) &&
            (dci == 0 || (int)((e.control >> 16) & 0x1F) == dci)) {
            if (out != NULL) {
                *out = e;
            }
            return (int)(e.status >> 24);
        }
        dispatch(&e);
    }
    return -1;
}

static int command(uint64_t param, uint32_t control, trb_t *out)
{
    ring_push(&cmd, param, 0, control);
    doorbell(0, 0);
    return wait_event(TRB_COMMAND_DONE, 0, 0, out, 500);
}

static volatile uint32_t *ctx(uint64_t phys, int index)
{
    return (volatile uint32_t *)((uint8_t *)phys_to_virt(phys) + (size_t)index * (size_t)csz);
}

/* An endpoint that stalled - a request the device turned down - made usable
 * again: reset, and its ring moved past what it refused. */
static void unstall(usb_dev_t *d, ring_t *r, int dci)
{
    const uint32_t at = ((uint32_t)dci << 16) | ((uint32_t)d->slot << 24);
    command(0, ((uint32_t)TRB_RESET_EP << 10) | at, NULL);
    command((r->phys + (uint64_t)r->enq * sizeof(trb_t)) | (uint64_t)r->cycle, ((uint32_t)TRB_SET_DEQUEUE << 10) | at,
            NULL);
}

/* A control transfer on endpoint 0: 1 if the device did it. */
static int control(usb_dev_t *d, uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint16_t len, void *buf)
{
    const uint64_t setup = (uint64_t)type | (uint64_t)req << 8 | (uint64_t)value << 16 | (uint64_t)index << 32 |
                           (uint64_t)len << 48;
    const int in = (type & 0x80) != 0;
    ring_push(&d->ep0, setup, 8,
              ((uint32_t)TRB_SETUP << 10) | (1u << 6) | ((len == 0 ? 0u : in ? 3u : 2u) << 16));
    if (len > 0) {
        if (!in && buf != NULL) {
            memcpy(d->buf, buf, len);
        }
        ring_push(&d->ep0, d->buf_phys, len, ((uint32_t)TRB_DATA << 10) | (in ? 1u << 16 : 0));
    }
    ring_push(&d->ep0, 0, 0, ((uint32_t)TRB_STATUS << 10) | (1u << 5) | ((len == 0 || !in) ? 1u << 16 : 0));
    doorbell(d->slot, 1);
    const int cc = wait_event(TRB_TRANSFER_EVENT, d->slot, 1, NULL, 500);
    if (cc == CC_STALL) {
        unstall(d, &d->ep0, 1);
    }
    if (cc != CC_SUCCESS && cc != CC_SHORT) {
        return 0;
    }
    if (in && len > 0 && buf != NULL) {
        memcpy(buf, d->buf, len);
    }
    return 1;
}

/* -- keys and pointers ---------------------------------------------------------------------- */

/* HID usage to PS/2 set-1 scancode; 0x1xx means an 0xE0 prefix. */
static const uint16_t usage_to_set1[0x68] = {
    [0x04] = 0x1E, [0x05] = 0x30, [0x06] = 0x2E, [0x07] = 0x20, [0x08] = 0x12, [0x09] = 0x21, [0x0A] = 0x22,
    [0x0B] = 0x23, [0x0C] = 0x17, [0x0D] = 0x24, [0x0E] = 0x25, [0x0F] = 0x26, [0x10] = 0x32, [0x11] = 0x31,
    [0x12] = 0x18, [0x13] = 0x19, [0x14] = 0x10, [0x15] = 0x13, [0x16] = 0x1F, [0x17] = 0x14, [0x18] = 0x16,
    [0x19] = 0x2F, [0x1A] = 0x11, [0x1B] = 0x2D, [0x1C] = 0x15, [0x1D] = 0x2C, [0x1E] = 0x02, [0x1F] = 0x03,
    [0x20] = 0x04, [0x21] = 0x05, [0x22] = 0x06, [0x23] = 0x07, [0x24] = 0x08, [0x25] = 0x09, [0x26] = 0x0A,
    [0x27] = 0x0B, [0x28] = 0x1C, [0x29] = 0x01, [0x2A] = 0x0E, [0x2B] = 0x0F, [0x2C] = 0x39, [0x2D] = 0x0C,
    [0x2E] = 0x0D, [0x2F] = 0x1A, [0x30] = 0x1B, [0x31] = 0x2B, [0x32] = 0x2B, [0x33] = 0x27, [0x34] = 0x28,
    [0x35] = 0x29, [0x36] = 0x33, [0x37] = 0x34, [0x38] = 0x35, [0x39] = 0x3A, [0x3A] = 0x3B, [0x3B] = 0x3C,
    [0x3C] = 0x3D, [0x3D] = 0x3E, [0x3E] = 0x3F, [0x3F] = 0x40, [0x40] = 0x41, [0x41] = 0x42, [0x42] = 0x43,
    [0x43] = 0x44, [0x44] = 0x57, [0x45] = 0x58, [0x46] = 0x137, [0x47] = 0x46, [0x49] = 0x152, [0x4A] = 0x147,
    [0x4B] = 0x149, [0x4C] = 0x153, [0x4D] = 0x14F, [0x4E] = 0x151, [0x4F] = 0x14D, [0x50] = 0x14B,
    [0x51] = 0x150, [0x52] = 0x148, [0x53] = 0x45, [0x54] = 0x135, [0x55] = 0x37, [0x56] = 0x4A, [0x57] = 0x4E,
    [0x58] = 0x11C, [0x59] = 0x4F, [0x5A] = 0x50, [0x5B] = 0x51, [0x5C] = 0x4B, [0x5D] = 0x4C, [0x5E] = 0x4D,
    [0x5F] = 0x47, [0x60] = 0x48, [0x61] = 0x49, [0x62] = 0x52, [0x63] = 0x53, [0x64] = 0x56,
};
/* The modifier byte, bit by bit: left Ctrl, Shift, Alt, GUI, then the right ones. */
static const uint16_t modifier_set1[8] = { 0x1D, 0x2A, 0x38, 0x15B, 0x11D, 0x36, 0x138, 0x15C };

static uint16_t key_code(uint8_t usage)
{
    return usage < sizeof(usage_to_set1) / sizeof(usage_to_set1[0]) ? usage_to_set1[usage] : 0;
}

static int has_key(const uint8_t *keys, uint8_t usage)
{
    for (int i = 0; i < 6; i++) {
        if (keys[i] == usage) {
            return 1;
        }
    }
    return 0;
}

static void scancode(uint16_t sc, int pressed)
{
    const uint64_t flags = irq_save(); /* the PS/2 decoder's state, shared with its interrupt */
    const uint64_t tsc   = rdtsc();
    if (sc & 0x100) {
        ps2kbd_byte(0xE0, tsc);
    }
    ps2kbd_byte((uint8_t)((sc & 0xFF) | (pressed ? 0 : 0x80)), tsc);
    irq_restore(flags);
}

static uint16_t repeat_sc;
static uint64_t repeat_at;

static void keyboard(usb_dev_t *d, const uint8_t *r)
{
    if (r[2] == 0x01) {
        return; /* "too many keys at once": the report says nothing about any of them */
    }
    const uint8_t mods = r[0], was = d->last[0];
    for (int b = 0; b < 8; b++) {
        if (((mods ^ was) >> b) & 1) {
            scancode(modifier_set1[b], (mods >> b) & 1);
        }
    }
    for (int i = 2; i < 8; i++) { /* released: in the last report, not in this one */
        const uint8_t  k  = d->last[i];
        const uint16_t sc = key_code(k);
        if (sc != 0 && !has_key(r + 2, k)) {
            scancode(sc, 0);
            repeat_sc = repeat_sc == sc ? 0 : repeat_sc;
        }
    }
    for (int i = 2; i < 8; i++) { /* pressed: the other way round */
        const uint8_t  k  = r[i];
        const uint16_t sc = key_code(k);
        if (sc != 0 && !has_key(d->last + 2, k)) {
            scancode(sc, 1);
            repeat_sc = sc;
            repeat_at = timer_now_ns() + 500000000ULL;
        }
    }
    memcpy(d->last, r, 8);
}

static void pointer(int abs, const uint8_t *r, int len)
{
    int sw = 1280, sh = 800;
    term_display_size(&sw, &sh);
    int wheel = 0;
    if (abs) {
        mouse_x = (int)((int64_t)(r[1] | r[2] << 8) * sw / 0x8000);
        mouse_y = (int)((int64_t)(r[3] | r[4] << 8) * sh / 0x8000);
        wheel   = len > 5 ? -(int8_t)r[5] : 0;
    } else {
        mouse_x += (int8_t)r[1];
        mouse_y += (int8_t)r[2];
        mouse_x = mouse_x < 0 ? 0 : mouse_x >= sw ? sw - 1 : mouse_x;
        mouse_y = mouse_y < 0 ? 0 : mouse_y >= sh ? sh - 1 : mouse_y;
        wheel   = len > 3 ? -(int8_t)r[3] : 0;
    }
    /* USB counts the wheel away from you as positive; the input queue, as
     * PS/2 does, the other way. */
    wheel = wheel < -8 ? -8 : wheel > 7 ? 7 : wheel;
    input_push_mouse(mouse_x, mouse_y, r[0] & 7, wheel, rdtsc());
}

static void queue_report(usb_dev_t *d)
{
    ring_push(&d->ep, d->buf_phys + 2048, (uint32_t)d->mps,
              ((uint32_t)TRB_NORMAL << 10) | (1u << 5) | (1u << 2)); /* IOC, ISP */
    doorbell(d->slot, d->dci);
}

static void handle_report(usb_dev_t *d, const trb_t *e)
{
    const int cc = (int)(e->status >> 24);
    if (cc == CC_SUCCESS || cc == CC_SHORT) {
        const uint8_t *r   = d->buf + 2048;
        const int      len = d->mps - (int)(e->status & 0xFFFFFF);
        if (d->kind == HID_KEYBOARD && len >= 8) {
            keyboard(d, r);
        } else if (d->kind == HID_MOUSE && len >= 3) {
            pointer(0, r, len);
        } else if (d->kind == HID_TABLET && len >= 5) {
            pointer(1, r, len);
        }
    } else if (cc == CC_STALL) {
        unstall(d, &d->ep, d->dci);
    } else {
        return; /* gone, or broken: no more reports asked for */
    }
    queue_report(d);
}

/* -- devices -------------------------------------------------------------------------------- */

static const char *kind_name(int kind)
{
    return kind == HID_KEYBOARD ? "keyboard" : kind == HID_MOUSE ? "mouse" : "tablet";
}

static void string_descriptor(usb_dev_t *d, uint8_t index, char *out, size_t cap_len)
{
    uint8_t s[64];
    out[0] = '\0';
    if (index == 0 || !control(d, 0x80, 6, (uint16_t)(0x0300 | index), 0x0409, sizeof(s), s) || s[1] != 3) {
        return;
    }
    size_t n = 0;
    for (int i = 2; i + 1 < s[0] && i + 1 < (int)sizeof(s) && n + 1 < cap_len; i += 2) {
        const uint16_t ch = (uint16_t)(s[i] | s[i + 1] << 8);
        out[n++]          = ch >= 32 && ch < 127 ? (char)ch : '?';
    }
    out[n] = '\0';
}

static void release_slot(usb_dev_t *d)
{
    command(0, ((uint32_t)TRB_DISABLE_SLOT << 10) | ((uint32_t)d->slot << 24), NULL);
    dcbaa[d->slot] = 0;
    d->slot        = 0;
    d->kind        = HID_NONE;
}

/* A device that has just appeared on a port, set up: 1 if it is one of ours. */
static int setup_device(int port)
{
    usb_dev_t *d = NULL;
    for (int i = 0; i < DEVS_MAX && d == NULL; i++) {
        d = devs[i].slot == 0 ? &devs[i] : NULL;
    }
    if (d == NULL) {
        return 0;
    }
    /* A USB 2 port is enabled by a reset; a USB 3 one by itself. */
    uint32_t sc = rd32(op, portsc(port));
    if (!(sc & PORT_PED)) {
        wr32(op, portsc(port), (sc & PORT_PP) | PORT_PR);
        for (int i = 0; i < 100 && !(rd32(op, portsc(port)) & PORT_PRC); i++) {
            nap(1);
        }
        wr32(op, portsc(port), (rd32(op, portsc(port)) & PORT_PP) | PORT_PRC);
        nap(10); /* the device's recovery time, after a reset */
        sc = rd32(op, portsc(port));
        if (!(sc & PORT_PED)) {
            return 0;
        }
    }
    const int speed = (int)((sc >> 10) & 0xF);

    trb_t e;
    if (command(0, (uint32_t)TRB_ENABLE_SLOT << 10, &e) != CC_SUCCESS) {
        return 0;
    }
    const int slot = (int)(e.control >> 24);
    if (slot <= 0 || !page(&d->in_phys) || !page(&d->out_phys) || !page(&d->buf_phys) || !ring_init(&d->ep0)) {
        return 0;
    }
    d->slot  = slot;
    d->port  = port;
    d->speed = speed;
    d->kind  = HID_NONE;
    d->buf   = phys_to_virt(d->buf_phys);
    memset(d->last, 0, sizeof(d->last));
    dcbaa[slot] = d->out_phys;

    /* Endpoint 0 at the largest packet the speed allows - a short answer is
     * fine - then corrected once the device has said its own. */
    int mps0                   = speed >= 4 ? 512 : speed == 2 ? 8 : 64;
    ctx(d->in_phys, 0)[1]      = 3; /* add: the slot, endpoint 0 */
    volatile uint32_t *slot_cx = ctx(d->in_phys, 1), *ep0 = ctx(d->in_phys, 2);
    slot_cx[0]                 = (1u << 27) | ((uint32_t)speed << 20);
    slot_cx[1]                 = (uint32_t)port << 16;
    ep0[1]                     = (3u << 1) | (4u << 3) | ((uint32_t)mps0 << 16); /* 3 retries, control */
    ep0[2]                     = (uint32_t)d->ep0.phys | 1;
    ep0[3]                     = (uint32_t)(d->ep0.phys >> 32);
    ep0[4]                     = 8;
    if (command(d->in_phys, ((uint32_t)TRB_ADDRESS << 10) | ((uint32_t)slot << 24), NULL) != CC_SUCCESS) {
        release_slot(d);
        return 0;
    }
    uint8_t dev[18];
    if (!control(d, 0x80, 6, 0x0100, 0, 8, dev)) {
        release_slot(d);
        return 0;
    }
    if (speed < 4 && dev[7] >= 8 && dev[7] != mps0) {
        mps0                  = dev[7];
        ctx(d->in_phys, 0)[1] = 2; /* evaluate: endpoint 0 */
        ep0[1]                = (3u << 1) | (4u << 3) | ((uint32_t)mps0 << 16);
        command(d->in_phys, ((uint32_t)TRB_EVALUATE << 10) | ((uint32_t)slot << 24), NULL);
    }
    uint8_t cfg[256];
    if (!control(d, 0x80, 6, 0x0100, 0, 18, dev) || !control(d, 0x80, 6, 0x0200, 0, 9, cfg)) {
        release_slot(d);
        return 0;
    }
    uint16_t total = (uint16_t)(cfg[2] | cfg[3] << 8);
    total          = total > sizeof(cfg) ? (uint16_t)sizeof(cfg) : total;
    if (!control(d, 0x80, 6, 0x0200, 0, total, cfg)) {
        release_slot(d);
        return 0;
    }
    d->vendor  = (uint16_t)(dev[8] | dev[9] << 8);
    d->product = (uint16_t)(dev[10] | dev[11] << 8);
    string_descriptor(d, dev[15], d->name, sizeof(d->name));

    /* The first HID interface that is a keyboard or a pointer, and its
     * interrupt IN endpoint. Boot keyboards and mice say so (subclass 1);
     * QEMU's tablet says nothing, and is known by name. */
    int iface = -1, kind = HID_NONE, chosen = 0, ep_addr = 0, interval = 10, mps = 8;
    for (int at = 0; at + 2 <= total && cfg[at] >= 2; at += cfg[at]) {
        const uint8_t t = cfg[at + 1];
        if (t == 4 && at + 9 <= total) {
            chosen = 0;
            if (kind == HID_NONE && cfg[at + 5] == 3) {
                const uint8_t sub = cfg[at + 6], proto = cfg[at + 7];
                kind = strstr(d->name, "Tablet") != NULL || (sub == 0 && d->vendor == 0x0627) ? HID_TABLET
                       : proto == 1                                                           ? HID_KEYBOARD
                       : proto == 2                                                           ? HID_MOUSE
                                                                                              : HID_NONE;
                if (kind != HID_NONE) {
                    iface  = cfg[at + 2];
                    chosen = 1;
                }
            }
        } else if (t == 5 && at + 7 <= total && chosen && ep_addr == 0 && (cfg[at + 2] & 0x80) &&
                   (cfg[at + 3] & 3) == 3) {
            ep_addr  = cfg[at + 2];
            mps      = cfg[at + 4] | (cfg[at + 5] & 7) << 8;
            interval = cfg[at + 6];
        }
    }
    if (kind == HID_NONE || ep_addr == 0) {
        char id[16];
        ksnprintf(id, sizeof(id), "%04x:%04x", d->vendor, d->product);
        serial_printf("[usb]   port %u: %s (%s), not a keyboard or a mouse\n", (unsigned)port,
                      d->name[0] ? d->name : "a device", id);
        release_slot(d);
        return 0;
    }
    control(d, 0x00, 9, cfg[5], 0, 0, NULL); /* SET_CONFIGURATION */
    if (kind != HID_TABLET) {
        control(d, 0x21, 0x0B, 0, (uint16_t)iface, 0, NULL); /* SET_PROTOCOL: boot */
    }
    control(d, 0x21, 0x0A, 0, (uint16_t)iface, 0, NULL); /* SET_IDLE: a report only when something changes */

    /* The interrupt endpoint, added to the slot. */
    d->dci = (ep_addr & 0x0F) * 2 + 1;
    d->mps = mps > 64 ? 64 : mps < 8 ? 8 : mps;
    if (!ring_init(&d->ep)) {
        release_slot(d);
        return 0;
    }
    memset(phys_to_virt(d->in_phys), 0, 4096);
    ctx(d->in_phys, 0)[1] = 1u | (1u << d->dci);
    slot_cx               = ctx(d->in_phys, 1);
    slot_cx[0]            = ((uint32_t)d->dci << 27) | ((uint32_t)speed << 20);
    slot_cx[1]            = (uint32_t)port << 16;
    /* The polling interval, as 2^n x 125 us: full and low speed give
     * milliseconds, high and super speed the exponent plus one. */
    int exp = 3;
    if (speed <= 2) {
        while (exp < 10 && (1 << (exp + 1)) <= interval * 8) {
            exp++;
        }
    } else {
        exp = interval > 0 ? interval - 1 : 0;
    }
    volatile uint32_t *ep = ctx(d->in_phys, d->dci + 1);
    ep[0]                 = (uint32_t)exp << 16;
    ep[1]                 = (3u << 1) | (7u << 3) | ((uint32_t)d->mps << 16); /* 3 retries, interrupt IN */
    ep[2]                 = (uint32_t)d->ep.phys | 1;
    ep[3]                 = (uint32_t)(d->ep.phys >> 32);
    ep[4]                 = (uint32_t)d->mps | ((uint32_t)d->mps << 16);
    if (command(d->in_phys, ((uint32_t)TRB_CONFIGURE << 10) | ((uint32_t)slot << 24), NULL) != CC_SUCCESS) {
        release_slot(d);
        return 0;
    }
    d->kind = kind;
    queue_report(d);
    char id[16];
    ksnprintf(id, sizeof(id), "%04x:%04x", d->vendor, d->product);
    serial_printf("[usb]   port %u: %s, %s (%s)\n", (unsigned)port, kind_name(kind), d->name[0] ? d->name : "no name",
                  id);
    return 1;
}

static usb_dev_t *on_port(int port)
{
    for (int i = 0; i < DEVS_MAX; i++) {
        if (devs[i].slot != 0 && devs[i].port == port) {
            return &devs[i];
        }
    }
    return NULL;
}

/* A port whose state changed: a device plugged in, or pulled out. */
static void port_change(int port)
{
    const uint32_t sc = rd32(op, portsc(port));
    wr32(op, portsc(port), (sc & PORT_PP) | (sc & PORT_CHANGES));
    usb_dev_t *d = on_port(port);
    if ((sc & PORT_CCS) && d == NULL && !port_tried[port]) {
        port_tried[port] = 1;
        nap(50); /* let the contacts settle */
        setup_device(port);
    } else if (!(sc & PORT_CCS)) {
        port_tried[port] = 0;
        if (d != NULL) {
            if (d->kind == HID_KEYBOARD) {
                const uint8_t none[8] = { 0 };
                keyboard(d, none); /* whatever was held, let go */
            }
            serial_printf("[usb]   port %u: %s gone\n", (unsigned)port, kind_name(d->kind));
            release_slot(d);
        }
    }
}

static void usb_main(void *arg)
{
    (void)arg;
    /* Every port powered - some controllers start with them off - and a
     * moment for what is plugged in to say so. */
    for (int p = 1; p <= max_ports; p++) {
        if (!(rd32(op, portsc(p)) & PORT_PP)) {
            wr32(op, portsc(p), PORT_PP);
        }
    }
    nap(100);
    for (int p = 1; p <= max_ports; p++) {
        port_changed[p] = 1;
    }
    for (;;) {
        trb_t e;
        while (next_event(&e)) {
            dispatch(&e);
        }
        for (int p = 1; p <= max_ports; p++) {
            if (port_changed[p]) {
                port_changed[p] = 0;
                port_change(p);
            }
        }
        /* A key held down repeats: after half a second, thirty times a second. */
        if (repeat_sc != 0 && timer_now_ns() >= repeat_at) {
            scancode(repeat_sc, 1);
            repeat_at = timer_now_ns() + 33000000ULL;
        }
        nap(2);
    }
}

int usb_init(void)
{
    uint64_t base = 0;
    int      at_bus = 0, at_dev = 0, at_fn = 0;
    for (int bus = 0; bus < 8 && base == 0; bus++) { /* as the other drivers: where chipsets put them */
        for (int dev = 0; dev < 32 && base == 0; dev++) {
            for (int fn = 0; fn < 8 && base == 0; fn++) {
                const uint32_t id = pci_read(bus, dev, fn, 0);
                if ((id & 0xFFFF) == 0xFFFF || (pci_read(bus, dev, fn, 8) >> 8) != 0x0C0330) {
                    continue;
                }
                const uint32_t bar = pci_read(bus, dev, fn, 0x10);
                base               = bar & ~0xFull;
                if (((bar >> 1) & 3) == 2) {
                    base |= (uint64_t)pci_read(bus, dev, fn, 0x14) << 32;
                }
                pci_write(bus, dev, fn, 4, pci_read(bus, dev, fn, 4) | 0x6); /* memory, bus master */
                if ((id & 0xFFFF) == 0x8086) {
                    /* Intel chipsets that also have EHCI start with the ports
                     * routed there: every port that can be, routed here. */
                    pci_write(bus, dev, fn, 0xD8, pci_read(bus, dev, fn, 0xDC));
                    pci_write(bus, dev, fn, 0xD0, pci_read(bus, dev, fn, 0xD4));
                }
                at_bus = bus, at_dev = dev, at_fn = fn;
            }
        }
    }
    if (base == 0 || (cap = vmm_map_phys(base, 0x10000, VMM_WRITE | VMM_NOCACHE)) == NULL) {
        return 0;
    }
    const uint32_t hcs1 = rd32(cap, 0x04), hcs2 = rd32(cap, 0x08), hcc1 = rd32(cap, 0x10);
    const uint32_t rts = rd32(cap, 0x18) & ~0x1Fu, dbo = rd32(cap, 0x14) & ~0x3u;
    const uint32_t need = rts + 0x40 > dbo + 1024 ? rts + 0x40 : dbo + 1024;
    if (need > 0x10000 && (cap = vmm_map_phys(base, (need + 0xFFF) & ~0xFFFu, VMM_WRITE | VMM_NOCACHE)) == NULL) {
        return 0;
    }
    op              = cap + (cap[0] & 0xFF);
    rt              = cap + rts;
    db              = cap + dbo;
    const int slots = (int)(hcs1 & 0xFF);
    max_ports       = (int)(hcs1 >> 24);
    max_ports       = max_ports >= PORTS_MAX ? PORTS_MAX - 1 : max_ports;
    csz             = (hcc1 & 4) ? 64 : 32;

    /* The firmware's, made ours (USB Legacy Support, extended capability
     * 1), and its system-management interrupts off. */
    for (uint32_t x = (hcc1 >> 16) << 2; x != 0 && x < 0x10000;) {
        const uint32_t v = rd32(cap, x);
        if ((v & 0xFF) == 1) {
            wr32(cap, x, v | (1u << 24));
            for (int i = 0; i < 1000 && (rd32(cap, x) & (1u << 16)); i++) {
                spin_ms(1);
            }
            wr32(cap, x + 4, (rd32(cap, x + 4) & ((7u << 1) | (0xFFu << 5) | (7u << 17))) | (7u << 29));
            break;
        }
        const uint32_t next = (v >> 8) & 0xFF;
        x                   = next != 0 ? x + (next << 2) : 0;
    }

    /* Stopped, reset, ready. */
    wr32(op, 0x00, rd32(op, 0x00) & ~1u);
    for (int i = 0; i < 100 && !(rd32(op, 0x04) & 1); i++) {
        spin_ms(1);
    }
    wr32(op, 0x00, 2);
    for (int i = 0; i < 500 && ((rd32(op, 0x00) & 2) || (rd32(op, 0x04) & (1u << 11))); i++) {
        spin_ms(1);
    }
    if (rd32(op, 0x04) & (1u << 11)) {
        serial_puts("[usb]   the xHCI controller did not come out of reset\n");
        return 0;
    }
    wr32(op, 0x38, (uint32_t)(slots > DEVS_MAX * 2 ? DEVS_MAX * 2 : slots));

    uint64_t dcbaa_phys = 0, erst_phys = 0;
    if (!page(&dcbaa_phys) || !ring_init(&cmd) || !page(&evt_phys) || !page(&erst_phys)) {
        return 0;
    }
    dcbaa              = phys_to_virt(dcbaa_phys);
    const int scratch  = (int)(((hcs2 >> 21) & 0x1F) << 5 | (hcs2 >> 27));
    uint64_t  arr_phys = 0;
    if (scratch > 0 && page(&arr_phys)) {
        uint64_t *arr = phys_to_virt(arr_phys);
        for (int i = 0; i < scratch && i < 512; i++) {
            page(&arr[i]);
        }
        dcbaa[0] = arr_phys;
    }
    wr64(op, 0x30, dcbaa_phys);
    wr64(op, 0x18, cmd.phys | 1);

    /* One event ring, of one segment. */
    evt            = phys_to_virt(evt_phys);
    uint64_t *erst = phys_to_virt(erst_phys);
    erst[0]        = evt_phys;
    erst[1]        = RING_TRBS;
    wr32(rt, 0x20 + 0x08, 1);
    wr64(rt, 0x20 + 0x18, evt_phys);
    wr64(rt, 0x20 + 0x10, erst_phys);

    wr32(op, 0x00, 1); /* run */
    for (int i = 0; i < 100 && (rd32(op, 0x04) & 1); i++) {
        spin_ms(1);
    }
    present = 1;
    serial_printf("[usb]   xHCI at %u:%u.%u: %u ports, %u slots\n", (unsigned)at_bus, (unsigned)at_dev,
                  (unsigned)at_fn, (unsigned)max_ports, (unsigned)slots);
    sched_create("usb", usb_main, NULL, SCHED_PRIO_SHELL + 1);
    return 1;
}

int usb_ports(void)
{
    return present ? max_ports : 0;
}

int usb_list(usb_info_t *out, int max)
{
    if (!present) {
        return -1;
    }
    int n = 0;
    for (int i = 0; i < DEVS_MAX && n < max; i++) {
        const usb_dev_t *d = &devs[i];
        if (d->slot == 0 || d->kind == HID_NONE) {
            continue;
        }
        out[n].port    = d->port;
        out[n].speed   = d->speed;
        out[n].kind    = kind_name(d->kind);
        out[n].vendor  = d->vendor;
        out[n].product = d->product;
        memcpy(out[n].name, d->name, sizeof(out[n].name));
        n++;
    }
    return n;
}
