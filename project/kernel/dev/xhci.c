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
 * A keyboard's media keys are not in its boot reports but on a second HID
 * interface of the same device, in the consumer page (0x0C): its report
 * descriptor is read and parsed (hid.c), its endpoint added to the slot,
 * and mute, the volume, play or pause, stop, previous, next and the
 * brightness become the input queue's media keys (input.h). A boot
 * report's own volume keys (usages 0x7F to 0x81, which few send) become
 * the 0xE0 scancodes the PS/2 decoder knows them by.
 *
 * Devices may come and go: a port's change event sets one up, or lets it
 * go, while the system runs. Polled, like the disk and the network card -
 * a task looks at the event ring every 2 ms. One command ring, one event
 * ring, one interrupter; hubs are not followed, so a keyboard behind one is
 * not seen.
 *
 * A device that is none of those is offered to the class drivers (usb.h):
 * each of its configurations is read, every driver says how well it serves
 * each, and the best gets the device. That is how a phone's RNDIS or NCM
 * function, or an Ethernet dongle's CDC configuration - often its second,
 * after a vendor's own - is found. A class driver's endpoints are bulk or
 * interrupt ones, each with a ring of its own, and the tag each transfer
 * was queued with comes back with its completion. When a transfer fails
 * and its endpoint halts, the task resets the endpoint and moves its ring
 * past that transfer, so the rest still go. */

#include <kernel/bootlog.h>
#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/hid.h>
#include <kernel/input.h>
#include <kernel/pci.h>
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

enum { HID_NONE, HID_KEYBOARD, HID_MOUSE, HID_TABLET, CLASS_DEVICE };

#define EPS_MAX 3

/* A class driver's endpoint: its ring, and what each TRB on it was for. */
typedef struct {
    ring_t            ring;
    int               dci, mps, in;
    volatile int      pending; /* TRBs queued and not yet done */
    volatile int      halted;  /* a transfer failed and the endpoint stopped: halt_next is where to go on */
    int               halt_next;
    uint32_t          tag[RING_TRBS];
} usb_ep_t;

struct usb_dev {
    int      slot; /* 0: this entry is free */
    int      port, speed, kind, dci, mps;
    uint16_t vendor, product;
    char     name[48];
    ring_t   ep0, ep;
    uint64_t in_phys, out_phys, buf_phys; /* kept when the device goes, for the next */
    uint8_t *buf;                         /* control data below 2048; reports above */
    uint8_t  last[8];
    /* A device a class driver has. */
    const usb_class_t *cls;
    usb_ep_t           eps[EPS_MAX];
    int                neps;
    char               what[32];
    int                fails; /* transfers that failed: logged at first, then rarely */
    /* A keyboard's media keys, on an interface of their own: its endpoint,
     * the consumer page's fields, and the usages held. */
    int                cdci, cmps, cuses_ids, ncons, nheld;
    ring_t             cep;
    hid_field_t        cons[4];
    uint16_t           held[8];
    uint8_t            held_id[8];
};

/* The class drivers, in the order they are asked. */
static const usb_class_t *const classes[] = { &usbnet_class, &usbstore_class };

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
static void consumer_report(usb_dev_t *d, const trb_t *e);

static volatile uint32_t *ctx(uint64_t phys, int index);

/* A class driver's transfer, finished: its tag and length back to the
 * driver. The TRB the event names gives both - the tag kept beside the
 * ring, and the length asked for still in the TRB, from which the event's
 * residue is taken. A failure that halted the endpoint is noted for the
 * USB task to recover from, outside this. */
static void class_event(usb_dev_t *d, usb_ep_t *ep, int index, const trb_t *e)
{
    const int      cc  = (int)(e->status >> 24);
    const uint64_t at  = e->param;
    const uint32_t len = ep->ring.trb[(at - ep->ring.phys) / sizeof(trb_t)].status & 0x1FFFF;
    const uint32_t res = e->status & 0xFFFFFF;
    const int      ok  = cc == CC_SUCCESS || cc == CC_SHORT;
    if (ep->pending > 0) {
        ep->pending--;
    }
    if (!ok && (ctx(d->out_phys, ep->dci)[0] & 7) == 2) { /* the endpoint is halted */
        ep->halt_next = (int)((at - ep->ring.phys) / sizeof(trb_t)) + 1;
        ep->halted    = 1;
    }
    if (!ok && (d->fails++ < 8 || d->fails % 256 == 0)) { /* the first few, then now and then */
        klog("[usb]   port %u: endpoint %u: transfer failed, completion code %u%s\n", (unsigned)d->port,
             (unsigned)ep->dci, (unsigned)cc, ep->halted ? ", endpoint halted" : "");
    }
    d->cls->done(d, index, ep->tag[(at - ep->ring.phys) / sizeof(trb_t)], ok, ok ? (res <= len ? len - res : 0) : 0);
}

/* An event nobody is waiting for: a report, or a port that changed. */
static void dispatch(const trb_t *e)
{
    if (trb_type(e) == TRB_TRANSFER_EVENT) {
        const int slot = (int)(e->control >> 24), dci = (int)((e->control >> 16) & 0x1F);
        for (int i = 0; i < DEVS_MAX; i++) {
            usb_dev_t *d = &devs[i];
            if (d->slot != slot) {
                continue;
            }
            if (d->kind == CLASS_DEVICE && d->cls != NULL) {
                for (int k = 0; k < d->neps; k++) {
                    usb_ep_t *ep = &d->eps[k];
                    if (ep->dci == dci && e->param >= ep->ring.phys &&
                        e->param < ep->ring.phys + (RING_TRBS - 1) * sizeof(trb_t)) {
                        class_event(d, ep, k, e);
                    }
                }
            } else if (d->kind != HID_NONE && d->dci == dci) {
                handle_report(d, e);
            } else if (d->kind == HID_KEYBOARD && d->cdci != 0 && d->cdci == dci) {
                consumer_report(d, e);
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
static const uint16_t usage_to_set1[0x82] = {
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
    [0x7F] = 0x120, [0x80] = 0x130, [0x81] = 0x12E, /* mute, louder, quieter */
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

/* A consumer control usage as the input queue's media key; 0 if none. */
static uint16_t consumer_key(uint16_t usage)
{
    switch (usage) {
    case 0xE2: return KEY_MUTE;
    case 0xE9: return KEY_VOLUME_UP;
    case 0xEA: return KEY_VOLUME_DOWN;
    case 0xCD: case 0xB0: case 0xB1: return KEY_PLAY; /* play or pause; play; pause */
    case 0xB7: return KEY_STOP;
    case 0xB6: return KEY_PREVIOUS;
    case 0xB5: return KEY_NEXT;
    case 0x6F: return KEY_BRIGHTNESS_UP;
    case 0x70: return KEY_BRIGHTNESS_DOWN;
    default: return 0;
    }
}

static void consumer_push(uint16_t usage, int pressed)
{
    const uint16_t key = consumer_key(usage);
    static int     said;
    if (key == 0) {
        if (pressed && said < 8) {
            klog("[usb]   consumer usage %03x: nothing takes it\n", usage);
            said++;
        }
        return;
    }
    const uint64_t flags = irq_save(); /* the input queue's producers do not interleave */
    input_push(key, pressed, INPUT_SOURCE_KEYBOARD, rdtsc());
    irq_restore(flags);
}

static void queue_consumer(usb_dev_t *d)
{
    ring_push(&d->cep, d->buf_phys + 3072, (uint32_t)d->cmps, ((uint32_t)TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
    doorbell(d->slot, d->cdci);
}

/* A report of the media keys' interface: the usages it holds, against
 * those the last report of its ID held. */
static void consumer_report(usb_dev_t *d, const trb_t *e)
{
    const int cc = (int)(e->status >> 24);
    if (cc == CC_STALL) {
        unstall(d, &d->cep, d->cdci);
        queue_consumer(d);
        return;
    }
    if (cc != CC_SUCCESS && cc != CC_SHORT) {
        return;
    }
    const uint8_t *r   = d->buf + 3072;
    const int      len = d->cmps - (int)(e->status & 0xFFFFFF);
    const int      id  = d->cuses_ids && len > 0 ? r[0] : 0;
    const uint8_t *data = d->cuses_ids ? r + 1 : r;
    const size_t   n    = (size_t)(len - (d->cuses_ids ? 1 : 0) > 0 ? len - (d->cuses_ids ? 1 : 0) : 0);
    uint16_t       now[8];
    int            nn = 0, ours = 0;
    for (int i = 0; i < d->ncons; i++) {
        const hid_field_t *f = &d->cons[i];
        if (f->report_id != id) {
            continue;
        }
        ours = 1;
        for (int k = 0; k < f->count && nn < 8; k++) {
            const int32_t v = hid_get(f, data, n, k);
            if (f->flags & HID_VARIABLE) {
                if (v != 0) {
                    now[nn++] = f->usage; /* one usage a bit */
                }
            } else if (v >= f->min && v <= f->max && f->usage + (v - f->min) != 0) {
                now[nn++] = (uint16_t)(f->usage + (v - f->min)); /* an array: each element a usage's index */
            }
        }
    }
    if (ours) {
        for (int i = 0; i < d->nheld;) { /* let go: held under this ID, and not in this report */
            int still = d->held_id[i] != id;
            for (int k = 0; k < nn && !still; k++) {
                still = now[k] == d->held[i];
            }
            if (!still) {
                consumer_push(d->held[i], 0);
                d->held[i] = d->held[d->nheld - 1], d->held_id[i] = d->held_id[d->nheld - 1];
                d->nheld--;
            } else {
                i++;
            }
        }
        for (int k = 0; k < nn; k++) { /* pressed: in this report, not held before */
            int was = 0;
            for (int i = 0; i < d->nheld && !was; i++) {
                was = d->held[i] == now[k] && d->held_id[i] == id;
            }
            if (!was && d->nheld < 8) {
                d->held[d->nheld] = now[k], d->held_id[d->nheld] = (uint8_t)id, d->nheld++;
                consumer_push(now[k], 1);
            }
        }
    }
    queue_consumer(d);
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

static const char *kind_name(const usb_dev_t *d)
{
    return d->kind == CLASS_DEVICE ? d->what : d->kind == HID_KEYBOARD ? "keyboard" : d->kind == HID_MOUSE ? "mouse" : "tablet";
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
    if (d->cls != NULL) {
        d->cls->detach(d); /* the driver stops using it first */
        d->cls = NULL;
    }
    const uint64_t flags = irq_save(); /* usb_queue() sees the slot gone, or not yet */
    const int      slot  = d->slot;
    d->slot              = 0;
    d->neps              = 0;
    d->cdci              = 0;
    irq_restore(flags);
    for (; d->nheld > 0; d->nheld--) {
        consumer_push(d->held[d->nheld - 1], 0); /* whatever media key was held, let go */
    }
    command(0, ((uint32_t)TRB_DISABLE_SLOT << 10) | ((uint32_t)slot << 24), NULL);
    dcbaa[slot] = 0;
    d->kind     = HID_NONE;
}

/* -- for the class drivers (usb.h) ---------------------------------------------------------- */

int usb_control(usb_dev_t *d, uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint16_t len, void *buf)
{
    return len <= 2048 && control(d, type, req, value, index, len, buf);
}

void usb_string(usb_dev_t *d, uint8_t index, char *out, size_t cap_len)
{
    string_descriptor(d, index, out, cap_len);
}

int usb_speed(const usb_dev_t *d)
{
    return d->speed;
}

const char *usb_product_name(const usb_dev_t *d)
{
    return d->name;
}

void usb_describe(usb_dev_t *d, const char *what)
{
    ksnprintf(d->what, sizeof(d->what), "%s", what);
}

/* The polling interval as the endpoint context wants it, 2^n x 125 us:
 * full and low speed give milliseconds, high and super speed the
 * exponent plus one. */
static int interval_exponent(int speed, int interval)
{
    int exp = 3;
    if (speed <= 2) {
        while (exp < 10 && (1 << (exp + 1)) <= interval * 8) {
            exp++;
        }
    } else {
        exp = interval > 0 ? interval - 1 : 0;
    }
    return exp > 15 ? 15 : exp;
}

int usb_open(usb_dev_t *d, const usb_endpoint_t *eps, int n)
{
    if (n < 1 || n > EPS_MAX) {
        return 0;
    }
    memset(phys_to_virt(d->in_phys), 0, 4096);
    uint32_t add     = 1; /* the slot context, for its context entries */
    int      max_dci = 1;
    for (int i = 0; i < n; i++) {
        usb_ep_t     *ep = &d->eps[i];
        const int     in = (eps[i].address & 0x80) != 0;
        const int     type = eps[i].type == 2 ? (in ? 6 : 2) : eps[i].type == 3 ? (in ? 7 : 3) : 0;
        if (type == 0 || !ring_init(&ep->ring)) {
            return 0;
        }
        ep->dci       = (eps[i].address & 0x0F) * 2 + in;
        ep->mps       = eps[i].mps & 0x7FF;
        ep->in        = in;
        ep->pending   = 0;
        ep->halted    = 0;
        ep->halt_next = 0;
        add |= 1u << ep->dci;
        max_dci = ep->dci > max_dci ? ep->dci : max_dci;
        const int          periodic = eps[i].type == 3;
        const uint32_t     esit     = (uint32_t)ep->mps * (uint32_t)(eps[i].burst + 1);
        volatile uint32_t *c        = ctx(d->in_phys, ep->dci + 1);
        c[0] = periodic ? (uint32_t)interval_exponent(d->speed, eps[i].interval) << 16 : 0;
        c[1] = (3u << 1) | ((uint32_t)type << 3) | ((uint32_t)eps[i].burst << 8) | ((uint32_t)ep->mps << 16);
        c[2] = (uint32_t)ep->ring.phys | 1;
        c[3] = (uint32_t)(ep->ring.phys >> 32);
        c[4] = periodic ? (esit << 16) | (uint32_t)ep->mps : 1024; /* an average TRB: bandwidth's guess */
    }
    ctx(d->in_phys, 0)[1]      = add;
    volatile uint32_t *slot_cx = ctx(d->in_phys, 1);
    slot_cx[0]                 = ((uint32_t)max_dci << 27) | ((uint32_t)d->speed << 20);
    slot_cx[1]                 = (uint32_t)d->port << 16;
    if (command(d->in_phys, ((uint32_t)TRB_CONFIGURE << 10) | ((uint32_t)d->slot << 24), NULL) != CC_SUCCESS) {
        return 0;
    }
    d->neps = n;
    return 1;
}

int usb_queue(usb_dev_t *d, int i, uint64_t phys, uint32_t len, uint32_t tag)
{
    const uint64_t flags = irq_save(); /* the ring is shared between the USB task and senders */
    if (d->slot == 0 || i < 0 || i >= d->neps || len > 0x10000 || d->eps[i].pending >= RING_TRBS - 8) {
        irq_restore(flags);
        return 0;
    }
    usb_ep_t *ep          = &d->eps[i];
    ep->tag[ep->ring.enq] = tag;
    /* Interrupt on completion; on a short packet too, for IN - a frame is
     * usually shorter than the buffer. */
    ring_push(&ep->ring, phys, len, ((uint32_t)TRB_NORMAL << 10) | (1u << 5) | (ep->in ? 1u << 2 : 0));
    ep->pending++;
    if (!ep->halted) {
        doorbell(d->slot, ep->dci); /* a halted one is rung once it is recovered */
    }
    irq_restore(flags);
    return 1;
}

/* An endpoint that halted on a failed transfer, made to go again: reset,
 * and its dequeue pointer set to the TRB after the one that failed, with
 * the cycle bit that TRB was (or will be) written with. */
static void recover(usb_dev_t *d, usb_ep_t *ep)
{
    const uint32_t at = ((uint32_t)ep->dci << 16) | ((uint32_t)d->slot << 24);
    const int      rc = command(0, ((uint32_t)TRB_RESET_EP << 10) | at, NULL);
    uint64_t       flags = irq_save();
    const int      p     = ep->halt_next;
    const int      dcs   = p == ep->ring.enq ? ep->ring.cycle : (int)(ep->ring.trb[p].control & 1u);
    const uint64_t ptr   = ep->ring.phys + (uint64_t)p * sizeof(trb_t);
    irq_restore(flags);
    const int sc = command(ptr | (uint64_t)dcs, ((uint32_t)TRB_SET_DEQUEUE << 10) | at, NULL);
    flags        = irq_save();
    ep->halted   = 0;
    if (ep->pending > 0) {
        doorbell(d->slot, ep->dci);
    }
    irq_restore(flags);
    klog("[usb]   port %u: endpoint %u recovered (reset %u, dequeue %u)\n", (unsigned)d->port,
                  (unsigned)ep->dci, (unsigned)(rc < 0 ? 0 : rc), (unsigned)(sc < 0 ? 0 : sc));
}

static uint8_t cfg[1024]; /* a configuration descriptor, in the USB task only */

/* Configuration descriptor i, whole, into cfg: its length, or 0. */
static int read_config(usb_dev_t *d, int i)
{
    if (!control(d, 0x80, 6, (uint16_t)(0x0200 | i), 0, 9, cfg) || cfg[1] != 2) {
        return 0;
    }
    uint16_t total = (uint16_t)(cfg[2] | cfg[3] << 8);
    total          = total > sizeof(cfg) ? (uint16_t)sizeof(cfg) : total;
    if (total < 9 || !control(d, 0x80, 6, (uint16_t)(0x0200 | i), 0, total, cfg)) {
        return 0;
    }
    return total;
}

/* The interfaces of the configuration in cfg, as class/subclass/protocol,
 * appended to out: what a log needs to say why nothing took a device. */
static void list_interfaces(int total, char *out, size_t cap)
{
    size_t n = strlen(out);
    for (int at = 0; at + 9 <= total && cfg[at] >= 2 && n + 12 < cap; at += cfg[at]) {
        if (cfg[at + 1] == 4) {
            n += (size_t)ksnprintf(out + n, cap - n, " %02x/%02x/%02x", cfg[at + 5], cfg[at + 6], cfg[at + 7]);
        }
    }
}

/* Not a keyboard or a pointer: every configuration offered to the class
 * drivers, and the device given to the best. 1 if one took it. */
static int setup_class(usb_dev_t *d, int nconf, int total0)
{
    const usb_class_t *best       = NULL;
    int                best_score = 0, best_conf = 0;
    char               ifaces[96] = "";
    for (int c = 0; c < nconf; c++) {
        const int total = c == 0 ? total0 : read_config(d, c);
        if (total == 0) {
            continue;
        }
        if (c > 0) {
            ksnprintf(ifaces + strlen(ifaces), sizeof(ifaces) - strlen(ifaces), " |");
        }
        list_interfaces(total, ifaces, sizeof(ifaces));
        for (unsigned k = 0; k < sizeof(classes) / sizeof(classes[0]); k++) {
            const int s = classes[k]->match(cfg, total);
            if (s > best_score) {
                best = classes[k], best_score = s, best_conf = c;
            }
        }
    }
    char id[16];
    ksnprintf(id, sizeof(id), "%04x:%04x", d->vendor, d->product);
    if (best == NULL) {
        klog("[usb]   port %u: %s (%s), interfaces%s: nothing here drives it\n", (unsigned)d->port,
                      d->name[0] ? d->name : "a device", id, ifaces);
        release_slot(d);
        return 0;
    }
    const int total = read_config(d, best_conf);
    if (total == 0 || !control(d, 0x00, 9, cfg[5], 0, 0, NULL)) { /* SET_CONFIGURATION */
        klog("[usb]   port %u: %s (%s): configuration %u would not take\n", (unsigned)d->port,
                      d->name[0] ? d->name : "a device", id, (unsigned)cfg[5]);
        release_slot(d);
        return 0;
    }
    klog("[usb]   port %u: %s (%s), configuration %u of %u, to the %s driver\n", (unsigned)d->port,
                  d->name[0] ? d->name : "a device", id, (unsigned)cfg[5], (unsigned)nconf, best->name);
    ksnprintf(d->what, sizeof(d->what), "%s", best->name);
    d->kind = CLASS_DEVICE;
    d->cls  = best;
    if (!best->attach(d, cfg, total)) {
        d->cls = NULL; /* it let go of everything itself */
        klog("[usb]   port %u: the %s driver could not start it\n", (unsigned)d->port, best->name);
        release_slot(d);
        return 0;
    }
    return 1;
}

/* A device that has just appeared on a port, set up: 1 if it is one of ours. */
/* An interrupt IN endpoint's context, in the input context, its ring
 * given. The polling interval, as 2^n x 125 us: full and low speed give
 * milliseconds, high and super speed the exponent plus one. */
static void interrupt_in(usb_dev_t *d, int dci, const ring_t *r, int mps, int interval)
{
    int exp = 3;
    if (d->speed <= 2) {
        while (exp < 10 && (1 << (exp + 1)) <= interval * 8) {
            exp++;
        }
    } else {
        exp = interval > 0 ? interval - 1 : 0;
    }
    volatile uint32_t *ep = ctx(d->in_phys, dci + 1);
    ep[0]                 = (uint32_t)exp << 16;
    ep[1]                 = (3u << 1) | (7u << 3) | ((uint32_t)mps << 16); /* 3 retries, interrupt IN */
    ep[2]                 = (uint32_t)r->phys | 1;
    ep[3]                 = (uint32_t)(r->phys >> 32);
    ep[4]                 = (uint32_t)mps | ((uint32_t)mps << 16);
}

static void media_keys(usb_dev_t *d, int iface, int ep_addr, int mps, int interval, int rlen);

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
    d->fails = 0;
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
    if (!control(d, 0x80, 6, 0x0100, 0, 18, dev)) {
        release_slot(d);
        return 0;
    }
    const int total = read_config(d, 0);
    if (total == 0) {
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
    int c_iface = -1, c_ep = 0, c_mps = 8, c_interval = 10, c_rlen = 0, in_c = 0; /* the media keys' */
    for (int at = 0; at + 2 <= total && cfg[at] >= 2; at += cfg[at]) {
        const uint8_t t = cfg[at + 1];
        if (t == 4 && at + 9 <= total) {
            chosen = 0;
            in_c   = 0;
            if (kind == HID_KEYBOARD && cfg[at + 5] == 3 && cfg[at + 3] == 0 && c_iface < 0) {
                c_iface = cfg[at + 2]; /* another HID interface after the keyboard's */
                in_c    = 1;
            }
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
        } else if (t == 0x21 && at + 9 <= total && in_c && cfg[at + 6] == 0x22) {
            c_rlen = cfg[at + 7] | cfg[at + 8] << 8; /* its report descriptor's length */
        } else if (t == 5 && at + 7 <= total && in_c && c_ep == 0 && (cfg[at + 2] & 0x80) && (cfg[at + 3] & 3) == 3) {
            c_ep       = cfg[at + 2];
            c_mps      = cfg[at + 4] | (cfg[at + 5] & 7) << 8;
            c_interval = cfg[at + 6];
        }
    }
    if (kind == HID_NONE || ep_addr == 0) {
        /* Up to four configurations: a dongle's CDC one often comes after
         * its maker's own. */
        return setup_class(d, dev[17] < 1 ? 1 : dev[17] > 4 ? 4 : dev[17], total);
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
    interrupt_in(d, d->dci, &d->ep, d->mps, interval);
    if (command(d->in_phys, ((uint32_t)TRB_CONFIGURE << 10) | ((uint32_t)slot << 24), NULL) != CC_SUCCESS) {
        release_slot(d);
        return 0;
    }
    d->kind = kind;
    queue_report(d);
    if (kind == HID_KEYBOARD && c_iface >= 0 && c_ep != 0 && c_rlen > 0) {
        media_keys(d, c_iface, c_ep, c_mps, c_interval, c_rlen);
    }
    char id[16];
    ksnprintf(id, sizeof(id), "%04x:%04x", d->vendor, d->product);
    klog("[usb]   port %u: %s, %s (%s)\n", (unsigned)port, kind_name(d), d->name[0] ? d->name : "no name",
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

/* A keyboard's media keys: the interface's report descriptor read and its
 * consumer page found, then its endpoint added to the slot - the keyboard
 * keeps working whatever goes wrong here. */
static void media_keys(usb_dev_t *d, int iface, int ep_addr, int mps, int interval, int rlen)
{
    d->ncons = d->nheld = d->cdci = 0;
    if (rlen > 1024) {
        return;
    }
    uint8_t    *rd = kmalloc((size_t)rlen);
    hid_desc_t *h  = kzalloc(sizeof(hid_desc_t));
    if (rd != NULL && h != NULL && control(d, 0x81, 6, 0x2200, (uint16_t)iface, (uint16_t)rlen, rd)) {
        hid_parse(rd, (size_t)rlen, h);
        for (int i = 0; i < h->nfields && d->ncons < 4; i++) {
            const hid_field_t *f = &h->field[i];
            if (f->type == HID_INPUT && f->page == HID_PAGE_CONSUMER && f->app_page == HID_PAGE_CONSUMER) {
                d->cons[d->ncons++] = *f;
            }
        }
        d->cuses_ids = h->uses_ids;
    }
    kfree(rd);
    kfree(h);
    if (d->ncons == 0) {
        return; /* not media keys: a touchpad's, a vendor's */
    }
    control(d, 0x21, 0x0A, 0, (uint16_t)iface, 0, NULL); /* SET_IDLE */
    const int dci = (ep_addr & 0x0F) * 2 + 1;
    d->cmps       = mps > 64 ? 64 : mps < 8 ? 8 : mps;
    if (dci == d->dci || !ring_init(&d->cep)) {
        return;
    }
    /* The slot, its last endpoint now perhaps this one, and the endpoint. */
    memset(phys_to_virt(d->in_phys), 0, 4096);
    ctx(d->in_phys, 0)[1]       = 1u | (1u << dci);
    volatile uint32_t *slot_cx = ctx(d->in_phys, 1);
    slot_cx[0]                  = ((uint32_t)(dci > d->dci ? dci : d->dci) << 27) | ((uint32_t)d->speed << 20);
    slot_cx[1]                  = (uint32_t)d->port << 16;
    interrupt_in(d, dci, &d->cep, d->cmps, interval);
    if (command(d->in_phys, ((uint32_t)TRB_CONFIGURE << 10) | ((uint32_t)d->slot << 24), NULL) != CC_SUCCESS) {
        klog("[usb]   port %u: its media keys' endpoint was refused\n", (unsigned)d->port);
        return;
    }
    d->cdci = dci;
    queue_consumer(d);
    klog("[usb]   port %u: and its media keys, interface %d (%d consumer field%s)\n", (unsigned)d->port, iface, d->ncons,
         d->ncons == 1 ? "" : "s");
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
            klog("[usb]   port %u: %s gone\n", (unsigned)port, kind_name(d));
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
        /* The class drivers' devices: an endpoint that halted, made to go
         * again; then whatever the driver does on its own time. */
        for (int i = 0; i < DEVS_MAX; i++) {
            usb_dev_t *d = &devs[i];
            for (int k = 0; d->slot != 0 && d->cls != NULL && k < d->neps; k++) {
                if (d->eps[k].halted) {
                    recover(d, &d->eps[k]);
                }
            }
            if (d->slot != 0 && d->cls != NULL && d->cls->poll != NULL) {
                d->cls->poll(d);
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

static int usb_start(void);

int usb_init(void)
{
    /* Started early when the system is on a USB stick (main.c), and then
     * asked again at its usual place. */
    static int started, found;
    if (started) {
        return found;
    }
    started = 1;
    found   = usb_start();
    return found;
}

static int usb_start(void)
{
    /* One controller is driven. A recent Intel laptop may have two: the
     * chipset's, always at 00:14.0, with the USB-A ports, and the
     * processor's Type-C subsystem's, at 00:0D.0, with the Thunderbolt
     * ones. The chipset's is taken when there is one. */
    const pci_dev_t *hc = NULL;
    for (int i = 0; i < pci_count(); i++) {
        const pci_dev_t *p = pci_get(i);
        if (p->class_code != 0x0C0330) {
            continue;
        }
        klog("[usb]   xHCI controller at %02x:%02x.%u (%04x:%04x)\n", (unsigned)p->bus, (unsigned)p->dev,
                      (unsigned)p->fn, (unsigned)p->vendor, (unsigned)p->device);
        if (hc == NULL || (p->vendor == 0x8086 && p->bus == 0 && p->dev == 0x14)) {
            hc = p;
        }
    }
    const uint64_t base = hc != NULL ? pci_bar_address(hc, 0) : 0;
    if (base == 0) {
        return 0;
    }
    const int at_bus = hc->bus, at_dev = hc->dev, at_fn = hc->fn;
    pci_write(at_bus, at_dev, at_fn, 4, pci_read(at_bus, at_dev, at_fn, 4) | 0x6); /* memory, bus master */
    /* Intel's 7, 8 and 9 series chipsets also have EHCI, and start with
     * the ports routed there: every port that can be, routed here. Later
     * chipsets have no EHCI, and those offsets are other registers. */
    static const uint16_t routed[] = { 0x1E31, 0x8C31, 0x9C31, 0x8CB1, 0x9CB1, 0x8D31 };
    for (unsigned i = 0; i < sizeof(routed) / sizeof(routed[0]); i++) {
        if (hc->vendor == 0x8086 && hc->device == routed[i]) {
            pci_write(at_bus, at_dev, at_fn, 0xD8, pci_read(at_bus, at_dev, at_fn, 0xDC));
            pci_write(at_bus, at_dev, at_fn, 0xD0, pci_read(at_bus, at_dev, at_fn, 0xD4));
        }
    }
    pci_claim(at_bus, at_dev, at_fn, "xhci");
    if ((cap = vmm_map_phys(base, 0x10000, VMM_WRITE | VMM_NOCACHE)) == NULL) {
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
    klog("[usb]   xHCI at %u:%u.%u: %u ports, %u slots\n", (unsigned)at_bus, (unsigned)at_dev,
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
        out[n].kind    = kind_name(d);
        out[n].vendor  = d->vendor;
        out[n].product = d->product;
        memcpy(out[n].name, d->name, sizeof(out[n].name));
        n++;
    }
    return n;
}
