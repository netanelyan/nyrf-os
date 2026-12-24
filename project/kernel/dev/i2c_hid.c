/* HID over I2C: a laptop's touchpad. See include/kernel/i2c.h and hid.h.
 *
 * Finding it. Windows reads the touchpad's bus and address from its ACPI
 * device's _CRS, an I2cSerialBus resource; this kernel runs no AML, so the
 * DSDT and SSDTs are searched for the resource by its bytes (large item
 * 0x8E, serial bus type 1), each found with the nearest _HID before it and
 * the GpioInt after it, if one is near. Those named as touchpads (an ELAN,
 * Synaptics or ALPS _HID, or the HID-over-I2C compatible ID PNP0C50) are
 * tried first; then every LPSS I2C bus at the addresses touchpads use -
 * 0x15 (ELAN), 0x2C, 0x10, 0x20, 0x2A, 0x38 - except where ACPI puts
 * another kind of device. An address is tried with a one-byte read first,
 * which changes nothing on any device; only one that answers is asked for
 * a HID descriptor - register 0x0001 on ELAN's, 0x0020 on others - and
 * taken if the 30 bytes say they are one: wHIDDescLength 30, bcdVersion
 * 1.00.
 *
 * Starting it, as Linux's i2c-hid does: power on, reset, the reset's empty
 * report read, the report descriptor fetched, parsed and logged in full
 * once, with where each field of the touch pad's report lies - so a boot
 * log carries what it takes to understand a pad away from it. A precision
 * touchpad reports as a mouse until its Input Mode feature is set to 3;
 * that is set when its descriptor has one, and the switches for its
 * surface and button on, so it reports contacts, which give tapping,
 * clicking and scrolling (touchpad.c). Without one, its mouse reports are
 * used as they are.
 *
 * Polling. The device's interrupt line is a GPIO pin of the chipset, and
 * without the GPIO controller's driver it cannot be read, so the input
 * register is read 125 times a second instead (50 when nobody has touched
 * it for two seconds), and after a report at once again, as a hybrid pad
 * has a report a finger waiting. A device with nothing to say answers a
 * length of 0 (or 0xFFFF, ELAN's); one that answers its last report again
 * is caught by touchpad.c, since two real reports differ in their scan
 * time. How the device answers is counted and logged for the first minute
 * - polls, empty answers, repeats, reports and the frames they made - and
 * the first few clicks, so a boot log says which kind this one is. All of it runs in a task of its own that
 * starts after boot, so a bus that hangs costs nothing else. */

#include <kernel/acpi.h>
#include <kernel/bootlog.h>
#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/hid.h>
#include <kernel/i2c.h>
#include <kernel/input.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>

#define HINTS_MAX 16
#define POLL_MS      8  /* 125 times a second while it is touched */
#define POLL_IDLE_MS 20 /* 50 when it has not been for two seconds */

typedef struct {
    char     hid[40];   /* the names its _HID is given: "ELAN0794" */
    int      hid_i2c;   /* a _CID of PNP0C50: HID over I2C */
    uint8_t  addr[4];   /* the template's address, and those stored into it */
    int      naddr;
    uint32_t speed;
    int      desc_reg;  /* the HID descriptor's register, if stored (HID2); -1 */
    char     bus[32];   /* the controller, as the firmware names it */
    int      bus_index; /* n of ...I2Cn, -1 if the name does not end so */
    int      gpio_pin;  /* its GpioInt's pin as written, -1 if none */
    char     gpio[24];
} hint_t;

static hint_t    hints[HINTS_MAX];
static int       nhints;
static i2c_bus_t buses[I2C_BUSES_MAX];
static int       nbuses;

static struct {
    int         present;
    i2c_bus_t  *bus;
    uint8_t     addr;
    uint16_t    desc_reg, rdesc_len, rdesc_reg, input_reg, max_input, cmd_reg, data_reg;
    uint16_t    vendor, product, version;
    hid_desc_t *hid;
    touchpad_t  tp;
    uint8_t     in[256];
    int         ptp_mode;
    uint64_t    polls, empty, errors;
} th;

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void nap_ms(uint64_t ms)
{
    const uint64_t t = timer_ms_to_ticks(ms);
    sched_sleep(t > 0 ? t : 1);
}

/* -- the kernel's side of touchpad.c ------------------------------------------------------- */

void touchpad_out(int x, int y, uint8_t buttons, int wheel, int hwheel)
{
    const uint64_t flags = irq_save(); /* the input queue's producers do not interleave */
    input_push_mouse_wheels(x, y, buttons, wheel, hwheel, rdtsc());
    irq_restore(flags);
}

void touchpad_where(int *x, int *y, int *w, int *h)
{
    input_mouse_position(x, y);
    term_display_size(w, h);
}

/* -- ACPI, searched ------------------------------------------------------------------------ */

static int printable(const uint8_t *s, int max)
{
    int n = 0;
    while (n < max && s[n] >= 0x20 && s[n] < 0x7F) {
        n++;
    }
    return n < max && s[n] == 0 ? n : -1;
}

static void add_name(hint_t *h, const char *name, int n)
{
    const size_t l = strlen(h->hid);
    if (strstr(h->hid, name) != NULL && n == 8) {
        return;
    }
    if (l + (size_t)n + 2 < sizeof(h->hid)) {
        const size_t at = l == 0 ? 0 : l + 1;
        if (l != 0) {
            h->hid[l] = '/';
        }
        memcpy(h->hid + at, name, (size_t)n);
        h->hid[at + (size_t)n] = '\0';
    }
}

/* The integer an AML TermArg starts with at p: its length in bytes, or 0
 * if it is not a constant. */
static int aml_integer(const uint8_t *p, const uint8_t *end, uint32_t *v)
{
    if (p >= end) {
        return 0;
    }
    switch (p[0]) {
    case 0x00: *v = 0; return 1;           /* Zero */
    case 0x01: *v = 1; return 1;           /* One */
    case 0xFF: *v = 0xFFFFFFFFu; return 1; /* Ones */
    case 0x0A: if (p + 2 > end) { return 0; } *v = p[1]; return 2;
    case 0x0B: if (p + 3 > end) { return 0; } *v = get16(p + 1); return 3;
    case 0x0C: if (p + 5 > end) { return 0; } *v = get32(p + 1); return 5;
    default: return 0;
    }
}

/* A package's length (PkgLength, from its first byte): the bytes it
 * covers, counted from that byte, or 0. */
static uint32_t aml_pkglen(const uint8_t *p, const uint8_t *end, int *size)
{
    if (p >= end) {
        return 0;
    }
    const int n = p[0] >> 6;
    *size       = 1 + n;
    if (p + 1 + n > end) {
        return 0;
    }
    if (n == 0) {
        return p[0] & 0x3F;
    }
    uint32_t v = p[0] & 0x0F;
    for (int i = 0; i < n; i++) {
        v |= (uint32_t)p[1 + i] << (4 + 8 * i);
    }
    return v;
}

static int name_char(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* A device's resources, as the firmware wrote them into its scope: the
 * I2cSerialBus template (bus, address, speed); the names _HID is given -
 * by Name, or stored by _INI when the firmware chooses among several
 * makers' parts, as Intel's reference code and HP do; the _CID of HID over
 * I2C; the address, descriptor register and speed stored into the
 * template's fields (BADR, HID2, SPED in that code); and a GpioInt. */
static void device_hint(const uint8_t *a, uint32_t from, uint32_t to, uint32_t i2c_at)
{
    if (nhints == HINTS_MAX) {
        return;
    }
    hint_t *h = &hints[nhints];
    memset(h, 0, sizeof(*h));
    h->gpio_pin  = -1;
    h->bus_index = -1;
    h->desc_reg  = -1;
    /* The template. */
    const uint32_t rlen = get16(a + i2c_at + 1), tdl = get16(a + i2c_at + 10);
    h->speed            = get32(a + i2c_at + 12);
    const uint16_t addr = get16(a + i2c_at + 16);
    const int      n    = printable(a + i2c_at + 12 + tdl, (int)(rlen - 9 - tdl));
    memcpy(h->bus, a + i2c_at + 12 + tdl, (size_t)(n < (int)sizeof(h->bus) - 1 ? n : (int)sizeof(h->bus) - 1));
    const char *i2c = NULL;
    for (const char *p = h->bus; (p = strstr(p, "I2C")) != NULL; p += 3) {
        i2c = p;
    }
    if (i2c != NULL && i2c[3] >= '0' && i2c[3] <= '9' && i2c[4] == '\0') {
        h->bus_index = i2c[3] - '0';
    }
    if (addr != 0 && addr < 0x80) { /* zero: written in at run time */
        h->addr[h->naddr++] = (uint8_t)addr;
    }
    const uint8_t *end = a + to;
    for (uint32_t i = from; i + 8 < to; i++) {
        uint32_t v;
        if (a[i] == 0x08 && memcmp(a + i + 1, "_HID", 4) == 0 && a[i + 5] == 0x0D) {
            const int k = printable(a + i + 6, 12);
            if (k >= 7 && k <= 9 && memcmp(a + i + 6, "XXXX0000", 8) != 0) {
                add_name(h, (const char *)a + i + 6, k);
            }
        } else if (a[i] == 0x70 && a[i + 1] == 0x0D) { /* Store ("...", _HID) */
            const int k = printable(a + i + 2, 12);
            if (k >= 7 && k <= 9 && i + 3 + (uint32_t)k + 4 < to && memcmp(a + i + 3 + k, "_HID", 4) == 0) {
                add_name(h, (const char *)a + i + 2, k);
            }
        } else if (a[i] == 0x70) { /* Store (integer, BADR / HID2 / SPED) */
            const int k = aml_integer(a + i + 1, end, &v);
            if (k > 0 && a + i + 1 + k + 4 <= end) {
                const uint8_t *name = a + i + 1 + k;
                if (memcmp(name, "BADR", 4) == 0 && v != 0 && v < 0x80 && h->naddr < 4) {
                    int dup = 0;
                    for (int j = 0; j < h->naddr; j++) {
                        dup |= h->addr[j] == v;
                    }
                    if (!dup) {
                        h->addr[h->naddr++] = (uint8_t)v;
                    }
                } else if (memcmp(name, "HID2", 4) == 0 && v < 0x10000) {
                    h->desc_reg = (int)v;
                } else if (memcmp(name, "SPED", 4) == 0 && v >= 10000 && v <= 5000000) {
                    h->speed = v;
                }
            }
        } else if (memcmp(a + i, "_CID", 4) == 0) {
            for (uint32_t j = i + 4; j + 8 < to && j < i + 24; j++) {
                if ((a[j] == 0x0C && get32(a + j + 1) == 0x500CD041u) ||
                    (a[j] == 0x0D && memcmp(a + j + 1, "PNP0C50", 8) == 0)) {
                    h->hid_i2c = 1; /* EisaId ("PNP0C50"), or the string */
                }
            }
        } else if (a[i] == 0x8C && a[i + 4] == 0 && h->gpio_pin < 0) { /* GpioInt */
            const uint32_t glen = get16(a + i + 1), pins = get16(a + i + 14), gname = get16(a + i + 17);
            if (glen >= 20 && i + 3 + glen <= to && pins + 2 <= glen + 3 && gname < glen + 3) {
                h->gpio_pin = get16(a + i + pins);
                const int k = printable(a + i + gname, (int)(glen + 3 - gname));
                if (k > 0) {
                    memcpy(h->gpio, a + i + gname, (size_t)(k < 23 ? k : 23));
                }
            }
        }
    }
    if (h->naddr > 0) {
        nhints++; /* a template with no address, and none stored in it, says nothing */
    }
}

#define DEVICES_MAX 1024

static void scan_aml(const uint8_t *a, uint32_t len)
{
    /* Every Device's extent first: its PkgLength says how far it runs. */
    static struct {
        uint32_t from, to;
    } dev[DEVICES_MAX];
    int ndev = 0;
    for (uint32_t i = 36; i + 8 < len && ndev < DEVICES_MAX; i++) {
        if (a[i] != 0x5B || a[i + 1] != 0x82) {
            continue;
        }
        int            size = 0;
        const uint32_t pl   = aml_pkglen(a + i + 2, a + len, &size);
        const uint32_t name = i + 2 + (uint32_t)size;
        if (pl < 8 || i + 2 + pl > len || name + 4 > len || !name_char(a[name]) || !name_char(a[name + 1]) ||
            !name_char(a[name + 2]) || !name_char(a[name + 3])) {
            continue;
        }
        dev[ndev].from = i;
        dev[ndev].to   = i + 2 + pl;
        ndev++;
    }
    /* Then each I2cSerialBus template, given to the innermost device
     * around it: large item 0x8E, revision 1 or 2, serial bus type 1. */
    for (uint32_t i = 36; i + 20 < len; i++) {
        if (a[i] != 0x8E || a[i + 5] != 1 || (a[i + 3] != 1 && a[i + 3] != 2)) {
            continue;
        }
        const uint32_t rlen = get16(a + i + 1), tdl = get16(a + i + 10), speed = get32(a + i + 12);
        if (tdl < 6 || tdl > 64 || rlen < 9 + tdl + 2 || i + 3 + rlen > len || speed < 10000 || speed > 5000000 ||
            get16(a + i + 16) > 0x3FF || printable(a + i + 12 + tdl, (int)(rlen - 9 - tdl)) < 3) {
            continue;
        }
        int best = -1;
        for (int d = 0; d < ndev; d++) {
            if (dev[d].from < i && i < dev[d].to && (best < 0 || dev[d].to - dev[d].from < dev[best].to - dev[best].from)) {
                best = d;
            }
        }
        if (best >= 0) {
            device_hint(a, dev[best].from, dev[best].to, i);
        }
        i += 2 + rlen;
    }
}

static void scan_acpi(void)
{
    const uint8_t *t = acpi_dsdt();
    if (t != NULL) {
        scan_aml(t, get32(t + 4));
    }
    for (int k = 0; k < 32 && (t = acpi_find_table_nth("SSDT", k)) != NULL; k++) {
        scan_aml(t, get32(t + 4));
    }
    for (int i = 0; i < nhints; i++) {
        const hint_t *h = &hints[i];
        char          addrs[24] = "", extra[64] = "";
        for (int k = 0; k < h->naddr; k++) {
            ksnprintf(addrs + strlen(addrs), sizeof(addrs) - strlen(addrs), "%s0x%02x", k ? "/" : "", h->addr[k]);
        }
        if (h->desc_reg >= 0) {
            ksnprintf(extra, sizeof(extra), ", HID descriptor at %04x", h->desc_reg);
        }
        if (h->gpio_pin >= 0) {
            ksnprintf(extra + strlen(extra), sizeof(extra) - strlen(extra), ", GpioInt %d on %s", h->gpio_pin, h->gpio);
        }
        klog("[i2c]   ACPI: %s%s at %s, %u kHz, on %s%s\n", h->hid[0] ? h->hid : "a device", h->hid_i2c ? " (HID over I2C)" : "",
             addrs, (unsigned)(h->speed / 1000), h->bus, extra);
    }
    if (nhints == 0) {
        klog("[i2c]   ACPI: no I2C devices described\n");
    }
}

static int touch_like(const hint_t *h)
{
    static const char *const prefixes[] = { "ELAN", "SYNA", "ALPS", "FTE", "MSFT", "CUST", "ATML", "PIXA", "GXTP" };
    if (h->hid_i2c) {
        return 1;
    }
    for (unsigned i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
        if (strstr(h->hid, prefixes[i]) != NULL) {
            return 1;
        }
    }
    return 0;
}

static i2c_bus_t *bus_by_index(int index)
{
    for (int i = 0; i < nbuses; i++) {
        if (buses[i].index == index) {
            return &buses[i];
        }
    }
    return NULL;
}

/* ACPI puts something else there: not to be written to. */
static int reserved(const i2c_bus_t *b, uint8_t addr)
{
    for (int i = 0; i < nhints; i++) {
        for (int k = 0; k < hints[i].naddr; k++) {
            if (hints[i].addr[k] == addr && hints[i].bus_index == b->index && b->index >= 0 && !touch_like(&hints[i])) {
                return 1;
            }
        }
    }
    return 0;
}

/* -- the protocol ---------------------------------------------------------------------------- */

/* A command on the command register: an opcode, with its low byte (a
 * report type and ID, or a power state). */
static int command(uint8_t opcode, uint8_t low)
{
    const uint8_t c[4] = { (uint8_t)th.cmd_reg, (uint8_t)(th.cmd_reg >> 8), low, opcode };
    return i2c_xfer(th.bus, th.addr, c, 4, NULL, 0);
}

/* SET_REPORT of a feature report: the command, then the data register,
 * the length (its own two bytes, the ID and the data) and the report. */
static int set_feature(uint8_t id, const uint8_t *data, size_t n)
{
    uint8_t b[80];
    size_t  at = 0;
    if (n + 12 > sizeof(b)) {
        return I2C_EABORT;
    }
    b[at++] = (uint8_t)th.cmd_reg, b[at++] = (uint8_t)(th.cmd_reg >> 8);
    if (id < 15) {
        b[at++] = (uint8_t)(0x30 | id), b[at++] = 0x03;
    } else {
        b[at++] = 0x3F, b[at++] = 0x03, b[at++] = id;
    }
    b[at++]          = (uint8_t)th.data_reg, b[at++] = (uint8_t)(th.data_reg >> 8);
    const size_t len = 2 + (id != 0) + n;
    b[at++] = (uint8_t)len, b[at++] = (uint8_t)(len >> 8);
    if (id != 0) {
        b[at++] = id;
    }
    memcpy(b + at, data, n);
    return i2c_xfer(th.bus, th.addr, b, at + n, NULL, 0);
}

/* One field of a feature report set, the rest of the report zero. */
static int set_field(const hid_field_t *f, uint32_t value, const hid_field_t *also, uint32_t also_value)
{
    uint8_t      r[64];
    const size_t n = hid_report_size(th.hid, HID_FEATURE, f->report_id);
    if (n == 0 || n > sizeof(r)) {
        return I2C_EABORT;
    }
    memset(r, 0, n);
    hid_put(f, r, n, value);
    if (also != NULL && also->report_id == f->report_id) {
        hid_put(also, r, n, also_value);
    }
    return set_feature(f->report_id, r, n);
}

/* A HID descriptor at this address and register: 1 if it is one. */
static int descriptor(i2c_bus_t *b, uint8_t addr, uint16_t reg)
{
    const uint8_t w[2] = { (uint8_t)reg, (uint8_t)(reg >> 8) };
    uint8_t       d[30];
    memset(d, 0, sizeof(d));
    const int rc = i2c_xfer(b, addr, w, 2, d, sizeof(d));
    if (rc != 0) {
        klog("[i2c-hid] I2C%d 0x%02x: register %04x: error %d\n", b->index, addr, reg, rc);
        return 0;
    }
    if (get16(d) != 30 || get16(d + 2) != 0x0100) {
        klog("[i2c-hid] I2C%d 0x%02x: register %04x holds no HID descriptor (%02x %02x %02x %02x %02x %02x)\n", b->index, addr,
             reg, d[0], d[1], d[2], d[3], d[4], d[5]);
        return 0;
    }
    th.bus       = b;
    th.addr      = addr;
    th.desc_reg  = reg;
    th.rdesc_len = get16(d + 4);
    th.rdesc_reg = get16(d + 6);
    th.input_reg = get16(d + 8);
    th.max_input = get16(d + 10);
    th.cmd_reg   = get16(d + 16);
    th.data_reg  = get16(d + 18);
    th.vendor    = get16(d + 20);
    th.product   = get16(d + 22);
    th.version   = get16(d + 24);
    klog("[i2c-hid] I2C%d 0x%02x: HID device %04x:%04x version %04x; report descriptor %u bytes at %04x, input %04x (up to "
         "%u bytes), command %04x, data %04x\n",
         b->index, addr, th.vendor, th.product, th.version, th.rdesc_len, th.rdesc_reg, th.input_reg, th.max_input,
         th.cmd_reg, th.data_reg);
    return 1;
}

/* Something at the address, and a HID device there. */
static int try_address(i2c_bus_t *b, uint8_t addr, uint16_t first_reg)
{
    uint8_t   one;
    const int rc = i2c_xfer(b, addr, NULL, 0, &one, 1);
    if (rc == I2C_ENACK) {
        return 0;
    }
    if (rc != 0) {
        klog("[i2c-hid] I2C%d 0x%02x: error %d (abort source %08x)\n", b->index, addr, rc, b->last_abort);
        return 0;
    }
    klog("[i2c-hid] I2C%d 0x%02x answers\n", b->index, addr);
    const uint16_t regs[3] = { first_reg, first_reg == 0x0001 ? 0x0020 : 0x0001, 0x0000 };
    for (int i = 0; i < 3; i++) {
        if (descriptor(b, addr, regs[i])) {
            return 1;
        }
    }
    return 0;
}

static int find(void)
{
    /* What ACPI says is a touchpad, first, at each address it gives. */
    for (int i = 0; i < nhints; i++) {
        i2c_bus_t *b = bus_by_index(hints[i].bus_index);
        if (!touch_like(&hints[i]) || b == NULL) {
            continue;
        }
        const uint16_t reg = hints[i].desc_reg >= 0 ? (uint16_t)hints[i].desc_reg
                             : strstr(hints[i].hid, "ELAN") != NULL ? 0x0001 : 0x0020;
        for (int k = 0; k < hints[i].naddr; k++) {
            if (try_address(b, hints[i].addr[k], reg)) {
                if (hints[i].speed >= 400000) {
                    i2c_dw_setup(b, 1); /* as fast as the firmware says it goes */
                }
                return 1;
            }
        }
    }
    static const uint8_t addrs[] = { 0x15, 0x2C, 0x10, 0x20, 0x2A, 0x38 };
    for (int k = 0; k < nbuses; k++) {
        for (unsigned a = 0; a < sizeof(addrs); a++) {
            if (!reserved(&buses[k], addrs[a]) && try_address(&buses[k], addrs[a], 0x0001)) {
                return 1;
            }
        }
    }
    return 0;
}

/* The whole report descriptor, once, 32 bytes a line: what a boot log
 * needs for the pad to be understood away from it. */
static void dump_descriptor(const uint8_t *rd, int len)
{
    for (int at = 0; at < len; at += 32) {
        char line[3 * 32 + 1];
        int  n = 0;
        for (int i = at; i < at + 32 && i < len; i++) {
            n += ksnprintf(line + n, sizeof(line) - (size_t)n, "%02x%s", rd[i], i + 1 < at + 32 && i + 1 < len ? " " : "");
        }
        klog("[i2c-hid] descriptor %03x: %s\n", at, line);
    }
}

/* Where each field of the touch pad's report is: usage page:usage, bit
 * and size, and f for one in a finger's collection. */
static void report_layout(const touchpad_t *t)
{
    char line[400];
    int  n = 0;
    for (int i = 0; i < th.hid->nfields && n < (int)sizeof(line) - 40; i++) {
        const hid_field_t *f = &th.hid->field[i];
        if (f->type == HID_INPUT && f->report_id == t->tp_id) {
            n += ksnprintf(line + n, sizeof(line) - (size_t)n, " %x:%02x@%u/%u%s", f->page, f->usage, (unsigned)f->bit,
                           (unsigned)f->size, f->finger ? "f" : "");
        }
    }
    klog("[i2c-hid] report %u (%u bytes):%s\n", t->tp_id, (unsigned)hid_report_size(th.hid, HID_INPUT, t->tp_id), line);
}

static int start(void)
{
    if (th.max_input < 3 || th.max_input > sizeof(th.in)) {
        klog("[i2c-hid] an input report of up to %u bytes: not one this driver takes\n", th.max_input);
        return 0;
    }
    int rc = command(0x08, 0x00); /* SET_POWER: on */
    nap_ms(60);
    rc |= command(0x01, 0x00); /* RESET */
    nap_ms(100);
    /* The reset is answered with an empty report, read like any other. */
    int answered = 0;
    for (int i = 0; i < 10 && !answered; i++) {
        if (i2c_xfer(th.bus, th.addr, NULL, 0, th.in, th.max_input) == 0 && get16(th.in) == 0) {
            answered = 1;
        } else {
            nap_ms(10);
        }
    }
    klog("[i2c-hid] power on and reset: %s; the reset %s\n", rc == 0 ? "sent" : "an error", answered ? "answered" : "not answered");
    if (th.rdesc_len == 0 || th.rdesc_len > 4096) {
        klog("[i2c-hid] a report descriptor of %u bytes: not one this driver takes\n", th.rdesc_len);
        return 0;
    }
    uint8_t *rd = kmalloc(th.rdesc_len);
    th.hid      = kzalloc(sizeof(hid_desc_t));
    if (rd == NULL || th.hid == NULL) {
        return 0;
    }
    const uint8_t w[2] = { (uint8_t)th.rdesc_reg, (uint8_t)(th.rdesc_reg >> 8) };
    if ((rc = i2c_xfer(th.bus, th.addr, w, 2, rd, th.rdesc_len)) != 0) {
        klog("[i2c-hid] the report descriptor could not be read: error %d\n", rc);
        return 0;
    }
    const int parsed = hid_parse(rd, th.rdesc_len, th.hid);
    klog("[i2c-hid] report descriptor: %s; %d fields%s, %d fingers a report\n", parsed ? "parsed" : "NOT parsed to its end",
         th.hid->nfields, th.hid->dropped ? " (some dropped)" : "", th.hid->fingers);
    dump_descriptor(rd, th.rdesc_len);
    kfree(rd);
    touchpad_t *t = &th.tp;
    if (!touchpad_setup(t, th.hid)) {
        klog("[i2c-hid] neither a touch pad nor a mouse in it: not used\n");
        return 0;
    }
    if (t->ptp) {
        klog("[i2c-hid] touch pad: report %u, %d finger%s a report, X %d..%d, Y %d..%d, %d x %d mm%s%s%s\n", t->tp_id,
             t->slots, t->slots == 1 ? "" : "s", t->xmin, t->xmax, t->ymin, t->ymax, t->width_mm, t->height_mm,
             t->scan ? ", scan time" : "", t->count ? ", contact count" : "", t->button ? ", a button" : ", NO BUTTON");
        report_layout(t);
    }
    if (t->mx != NULL) {
        klog("[i2c-hid] mouse: report %u, X %s\n", t->mouse_id, (t->mx->flags & HID_RELATIVE) ? "relative" : "absolute");
    }
    th.ptp_mode = 0;
    if (t->ptp && t->input_mode != NULL) {
        /* Input mode 3: contacts, not mouse movement. Then the switches
         * that let the surface and the button report. */
        rc = set_field(t->input_mode, 3, NULL, 0);
        int sw = 0;
        if (rc == 0 && t->surface_switch != NULL) {
            sw = set_field(t->surface_switch, 1, t->button_switch, 1);
        }
        th.ptp_mode = rc == 0;
        klog("[i2c-hid] input mode (feature report %u) set to touchpad: %s%s\n", t->input_mode->report_id,
             rc == 0 ? "done" : "refused", t->surface_switch == NULL ? "" : sw == 0 ? "; surface and button on" : "; switches refused");
    } else if (t->ptp) {
        klog("[i2c-hid] a touch pad with no input mode feature: its mouse reports are used\n");
    }
    th.present = 1;
    return 1;
}

static void task(void *arg)
{
    (void)arg;
    nap_ms(300); /* after the boot, not in it */
    scan_acpi();
    nbuses = i2c_dw_find(buses, I2C_BUSES_MAX);
    if (nbuses == 0) {
        klog("[i2c]   no LPSS I2C controllers\n");
        sched_exit();
    }
    for (int i = 0; i < nbuses; i++) {
        i2c_dw_setup(&buses[i], 0); /* 100 kHz to look: what every device takes */
    }
    if (!find() || !start()) {
        klog("[i2c-hid] no touchpad found on %d I2C buses\n", nbuses);
        sched_exit();
    }
    uint64_t       next_report = timer_now_ns() + 5000000000ULL;
    int            reports     = 0, failing = 0, logged = 0;
    uint64_t       last_touch  = 0; /* when the last report came: idle, it is looked at less often */
    uint8_t        was_pad = 0, was_tap = 0;
    for (;;) {
        /* Reports may wait in a burst - a hybrid pad sends one a finger -
         * so after one the next is read at once, up to a few. */
        for (int burst = 0; burst < 8; burst++) {
            th.polls++;
            const int rc = i2c_xfer(th.bus, th.addr, NULL, 0, th.in, th.max_input);
            if (rc != 0) {
                th.errors++;
                if (++failing == 50) {
                    klog("[i2c-hid] 50 reads in a row failed (error %d): polling once a second\n", rc);
                }
                break;
            }
            failing            = 0;
            const uint16_t len = get16(th.in);
            if (len < 3 || len == 0xFFFF || len > th.max_input) {
                th.empty++;
                break;
            }
            const uint64_t repeated = th.tp.repeated;
            touchpad_report(&th.tp, th.in + 2, len - 2, timer_now_ns());
            last_touch = timer_now_ns();
            if (th.tp.repeated != repeated) {
                break; /* the last one again: nothing new waits */
            }
        }
        touchpad_tick(&th.tp, timer_now_ns());
        /* The first clicks, for the log: the pad pressed, and taps. */
        if (logged < 8 && (th.tp.pad_buttons != was_pad || th.tp.tap_button != was_tap)) {
            if (th.tp.pad_buttons != 0 && was_pad == 0) {
                klog("[i2c-hid] the pad pressed: the %s button\n",
                     th.tp.pad_buttons == 1 ? "left" : th.tp.pad_buttons == 2 ? "right" : "middle");
                logged++;
            }
            if (th.tp.tap_button != 0 && was_tap == 0) {
                klog("[i2c-hid] tapped: the left button\n");
                logged++;
            }
            was_pad = th.tp.pad_buttons, was_tap = th.tp.tap_button;
        }
        if (reports < 6 && timer_now_ns() >= next_report) {
            /* How it answers being polled: for the log, now and then. */
            klog("[i2c-hid] %u polls: %u empty, %u reports in %u frames (%u finishing a hybrid one), %u read again, "
                 "%u errors\n",
                 (unsigned)th.polls, (unsigned)th.empty, (unsigned)th.tp.reports, (unsigned)th.tp.frames,
                 (unsigned)th.tp.hybrid_reports, (unsigned)th.tp.repeated, (unsigned)th.errors);
            next_report = timer_now_ns() + 10000000000ULL;
            reports++;
        }
        const int busy = timer_now_ns() - last_touch < 2000000000ULL || th.tp.coasting || th.tp.tap_button != 0;
        nap_ms(failing >= 50 ? 1000 : busy ? POLL_MS : POLL_IDLE_MS);
    }
}

void i2c_init(void)
{
    sched_create("i2c-hid", task, NULL, SCHED_PRIO_SHELL + 1);
}

void i2c_info_lines(const char *indent)
{
    if (nbuses == 0 && nhints == 0) {
        term_printf("%s\x1b[90mno LPSS I2C controllers\x1b[0m\n", indent);
        return;
    }
    for (int i = 0; i < nbuses; i++) {
        const pci_dev_t *p = buses[i].pci;
        term_printf("%sI2C%d %02x:%02x.%u %04x  %s\n", indent, buses[i].index, p->bus, p->dev, p->fn, p->device,
                    buses[i].fast ? "400 kHz" : "100 kHz");
    }
    for (int i = 0; i < nhints; i++) {
        if (touch_like(&hints[i])) {
            term_printf("%s\x1b[90mACPI: %s at 0x%02x on %s, %u kHz\x1b[0m\n", indent,
                        hints[i].hid[0] ? hints[i].hid : "a device", hints[i].naddr > 0 ? hints[i].addr[0] : 0,
                        hints[i].bus, (unsigned)(hints[i].speed / 1000));
        }
    }
    if (th.present) {
        term_printf("%stouchpad %04x:%04x on I2C%d at 0x%02x, %s; %lu reports, %lu polls (%lu empty, %lu again, %lu errors)\n",
                    indent, th.vendor, th.product, th.bus->index, th.addr,
                    th.ptp_mode ? "precision (contacts)" : "as a mouse", (unsigned long)th.tp.reports,
                    (unsigned long)th.polls, (unsigned long)th.empty, (unsigned long)th.tp.repeated,
                    (unsigned long)th.errors);
        if (th.tp.ptp) {
            term_printf("%s\x1b[90m%d x %d mm, %d finger%s a report%s; tap to click %s, natural scrolling %s, speed %d\x1b[0m\n",
                        indent, th.tp.width_mm, th.tp.height_mm, th.tp.slots, th.tp.slots == 1 ? "" : "s",
                        th.tp.button != NULL ? ", a button" : ", no button found", touchpad_prefs.tap ? "on" : "off",
                        touchpad_prefs.natural ? "on" : "off", touchpad_prefs.speed);
        }
    } else if (nbuses > 0) {
        term_printf("%s\x1b[90mno touchpad found\x1b[0m\n", indent);
    }
}
