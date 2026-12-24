/* PCI enumeration, claims and names. See include/kernel/pci.h.
 *
 * The walk starts at bus 0 and follows every bridge to the bus behind it,
 * the way the firmware numbered them, rather than trying all 256 buses:
 * each read of an absent function is a port access, and under a hypervisor
 * a trip out of the virtual machine, so a blind sweep would cost tens of
 * milliseconds at boot where this costs well under one.
 *
 * Nothing is written while walking. BARs are read, never sized - sizing
 * means writing all ones to a BAR, which turns its decoding off for a
 * moment under a driver that may be using it. */

#include <kernel/bootlog.h>
#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/pci.h>
#include <kernel/timer.h>

static pci_dev_t devs[PCI_MAX];
static int       count = -1;

static void scan_bus(int bus, int depth);

static void add(int bus, int dev, int fn, int depth)
{
    const uint32_t id = pci_read(bus, dev, fn, 0x00);
    if ((id & 0xFFFF) == 0xFFFF || (id & 0xFFFF) == 0 || count >= PCI_MAX) {
        return;
    }
    pci_dev_t     *d   = &devs[count++];
    const uint32_t cls = pci_read(bus, dev, fn, 0x08);
    d->bus             = (uint8_t)bus;
    d->dev             = (uint8_t)dev;
    d->fn              = (uint8_t)fn;
    d->vendor          = (uint16_t)id;
    d->device          = (uint16_t)(id >> 16);
    d->revision        = (uint8_t)cls;
    d->class_code      = cls >> 8;
    d->header          = (uint8_t)((pci_read(bus, dev, fn, 0x0C) >> 16) & 0x7F);
    d->driver          = NULL;
    const int bars     = d->header == 0 ? 6 : d->header == 1 ? 2 : 0;
    for (int i = 0; i < bars; i++) {
        d->bar[i] = pci_read(bus, dev, fn, 0x10 + 4 * i);
    }
    if (d->header == 0) {
        const uint32_t sub = pci_read(bus, dev, fn, 0x2C);
        d->sub_vendor      = (uint16_t)sub;
        d->sub_device      = (uint16_t)(sub >> 16);
    } else if (d->header == 1) {
        const uint32_t buses = pci_read(bus, dev, fn, 0x18);
        d->secondary         = (uint8_t)(buses >> 8);
        /* A secondary bus above this one, as firmware numbers them; a bus
         * number not above it would be a loop. */
        if (d->secondary > bus && depth < 8) {
            scan_bus(d->secondary, depth + 1);
        }
    }
}

static void scan_bus(int bus, int depth)
{
    for (int dev = 0; dev < 32; dev++) {
        const uint32_t id = pci_read(bus, dev, 0, 0x00);
        if ((id & 0xFFFF) == 0xFFFF) {
            continue;
        }
        const int multi = (pci_read(bus, dev, 0, 0x0C) >> 16) & 0x80;
        for (int fn = 0; fn < (multi ? 8 : 1); fn++) {
            add(bus, dev, fn, depth);
        }
    }
}

/* Every function, once, into the boot log: on a machine nobody here can
 * see, the log is how a driver that found nothing is told from a device
 * that is not there. */
static void log_all(void)
{
    for (int i = 0; i < count; i++) {
        const pci_dev_t *d = &devs[i];
        char             bars[96];
        size_t           at = 0;
        bars[0]             = 0;
        for (int b = 0; b < (d->header == 0 ? 6 : d->header == 1 ? 2 : 0) && at + 24 < sizeof(bars); b++) {
            const uint64_t a = pci_bar_address(d, b);
            if (a != 0) {
                at += (size_t)ksnprintf(bars + at, sizeof(bars) - at, " %d:%lx", b, (unsigned long)a);
            }
            if (!(d->bar[b] & 1) && ((d->bar[b] >> 1) & 3) == 2) {
                b++;
            }
        }
        klog("[pci]   %02x:%02x.%u %04x:%04x %06x%s%s\n", d->bus, d->dev, d->fn, d->vendor, d->device,
             (unsigned)d->class_code, d->header == 1 ? " bridge" : "", bars);
    }
}

static void scan(void)
{
    if (count >= 0) {
        return;
    }
    count = 0;
    scan_bus(0, 0);
    log_all();
}

int pci_count(void)
{
    scan();
    return count;
}

const pci_dev_t *pci_get(int i)
{
    scan();
    return i >= 0 && i < count ? &devs[i] : NULL;
}

const pci_dev_t *pci_find(uint16_t vendor, uint16_t device, int nth)
{
    scan();
    for (int i = 0; i < count; i++) {
        if (devs[i].vendor == vendor && devs[i].device == device && nth-- == 0) {
            return &devs[i];
        }
    }
    return NULL;
}

void pci_claim(int bus, int dev, int fn, const char *driver)
{
    scan();
    for (int i = 0; i < count; i++) {
        if (devs[i].bus == bus && devs[i].dev == dev && devs[i].fn == fn) {
            devs[i].driver = driver;
        }
    }
}

uint64_t pci_bar_address(const pci_dev_t *d, int i)
{
    if (i < 0 || i >= 6 || (d->bar[i] & 1)) {
        return 0;
    }
    uint64_t a = d->bar[i] & ~0xFull;
    if (((d->bar[i] >> 1) & 3) == 2 && i < 5) {
        a |= (uint64_t)d->bar[i + 1] << 32;
    }
    return a;
}

uint64_t pci_first_memory_bar(const pci_dev_t *d, int *index)
{
    for (int i = 0; i < 6; i++) {
        const uint64_t a = pci_bar_address(d, i);
        if (a != 0) {
            *index = i;
            return a;
        }
        if (!(d->bar[i] & 1) && ((d->bar[i] >> 1) & 3) == 2) {
            i++; /* the upper half of an empty 64-bit BAR */
        }
    }
    return 0;
}

/* -- a BAR the firmware left empty ---------------------------------------------------- *
 *
 * Some firmware leaves functions it does not use itself without an address
 * - on laptops, the I2C controllers the touchpad hangs from - and leaves
 * placing them to the operating system, which reads the root bridge's
 * windows from ACPI. nyrf does not evaluate those, so it places such a BAR
 * the way the firmware's own top-down allocation would have: in the window
 * above 4 GiB that the other functions' BARs show, as high as it can go,
 * clear of everything a function or a bridge on the machine decodes.
 *
 * The window is taken to start at the power of two at or below the lowest
 * 64-bit address in use, and to end at twice that or at the top of the
 * CPU's physical addresses, whichever is lower: on Intel's client platforms
 * that is the firmware's [256 GiB, 512 GiB). A BAR's size is not read for
 * functions that are running - that means writing to the BAR - but a BAR
 * is aligned to its size, so its address bounds it: the lowest set bit,
 * capped at 16 GiB for a display and 1 GiB for anything else on bus 0. A
 * bridge's windows are exact. */

typedef struct {
    uint64_t start, end; /* [start, end) */
} span_t;

#define SPANS_MAX (PCI_MAX * 3)

static int add_span(span_t *s, int n, uint64_t start, uint64_t end)
{
    if (n < SPANS_MAX && end > start) {
        s[n].start = start;
        s[n].end   = end;
        n++;
    }
    return n;
}

static int spans_in_use(span_t *s)
{
    int n = 0;
    for (int i = 0; i < count; i++) {
        const pci_dev_t *d   = &devs[i];
        const uint64_t   cap = (d->class_code >> 16) == 0x03 ? (16ull << 30) : (1ull << 30);
        for (int b = 0; b < (d->header == 0 ? 6 : d->header == 1 ? 2 : 0); b++) {
            const uint64_t a = pci_bar_address(d, b);
            if (a != 0) {
                uint64_t len = a & (~a + 1); /* the lowest set bit */
                len          = len > cap ? cap : len < 4096 ? 4096 : len;
                n            = add_span(s, n, a, a + len);
            }
            if (!(d->bar[b] & 1) && ((d->bar[b] >> 1) & 3) == 2) {
                b++;
            }
        }
        if (d->header == 1) {
            const uint32_t mem = pci_read(d->bus, d->dev, d->fn, 0x20);
            n = add_span(s, n, (uint64_t)(mem & 0xFFF0) << 16, (uint64_t)((mem & 0xFFF00000) | 0xFFFFF) + 1);
            const uint32_t pf = pci_read(d->bus, d->dev, d->fn, 0x24);
            uint64_t       lo = (uint64_t)(pf & 0xFFF0) << 16, hi = (uint64_t)((pf & 0xFFF00000) | 0xFFFFF);
            if ((pf & 0xF) == 1) { /* a 64-bit window */
                lo |= (uint64_t)pci_read(d->bus, d->dev, d->fn, 0x28) << 32;
                hi |= (uint64_t)pci_read(d->bus, d->dev, d->fn, 0x2C) << 32;
            }
            n = add_span(s, n, lo, hi + 1);
        }
    }
    return n;
}

uint64_t pci_place_bar(const pci_dev_t *d, int i)
{
    scan();
    if (d < devs || d >= devs + count || i < 0 || i >= 6) {
        return 0;
    }
    pci_dev_t     *r   = &devs[d - devs];
    const int      off = 0x10 + 4 * i;
    const uint32_t lo  = pci_read(r->bus, r->dev, r->fn, off);
    if (lo & 1) {
        return 0; /* I/O ports */
    }
    const int      is64 = ((lo >> 1) & 3) == 2 && i < 5;
    const uint32_t hi   = is64 ? pci_read(r->bus, r->dev, r->fn, off + 4) : 0;
    r->bar[i]           = lo;
    if (is64) {
        r->bar[i + 1] = hi;
    }
    const uint64_t now = pci_bar_address(r, i);
    if (now != 0) {
        return now;
    }
    if (!is64 || r->bus != 0) {
        klog("[pci]   %02x:%02x.%u: BAR%d is empty, and only a 64-bit BAR on bus 0 is placed here\n", r->bus, r->dev,
             r->fn, i);
        return 0;
    }

    /* Its size: all ones written, what sticks read back, with decoding off
     * meanwhile - nothing uses a BAR that has no address. */
    const uint32_t cmd = pci_read(r->bus, r->dev, r->fn, 0x04) & 0xFFFF;
    pci_write(r->bus, r->dev, r->fn, 0x04, cmd & ~0x2u);
    pci_write(r->bus, r->dev, r->fn, off, 0xFFFFFFFFu);
    pci_write(r->bus, r->dev, r->fn, off + 4, 0xFFFFFFFFu);
    const uint64_t mask = ((uint64_t)pci_read(r->bus, r->dev, r->fn, off + 4) << 32) |
                          (pci_read(r->bus, r->dev, r->fn, off) & ~0xFull);
    pci_write(r->bus, r->dev, r->fn, off, lo);
    pci_write(r->bus, r->dev, r->fn, off + 4, hi);
    const uint64_t size = ~mask + 1;
    if (mask == 0 || (size & (size - 1)) != 0 || size > (1ull << 30)) {
        pci_write(r->bus, r->dev, r->fn, 0x04, cmd);
        klog("[pci]   %02x:%02x.%u: BAR%d is empty and does not size (mask %lx)\n", r->bus, r->dev, r->fn, i,
             (unsigned long)mask);
        return 0;
    }
    const uint64_t len = size < 4096 ? 4096 : size;

    static span_t s[SPANS_MAX];
    const int     n    = spans_in_use(s);
    uint64_t      low4 = 0;
    for (int k = 0; k < n; k++) {
        if (s[k].start >= (1ull << 32) && (low4 == 0 || s[k].start < low4)) {
            low4 = s[k].start;
        }
    }
    uint32_t a, b, c, e;
    cpuid(0x80000000u, &a, &b, &c, &e);
    int bits = 36;
    if (a >= 0x80000008u) {
        cpuid(0x80000008u, &a, &b, &c, &e);
        bits = (int)(a & 0xFF);
    }
    uint64_t base = 0;
    if (low4 != 0) {
        base = 1ull << 32;
        while (base * 2 <= low4) {
            base *= 2;
        }
    }
    const uint64_t top  = base * 2 < (1ull << bits) ? base * 2 : (1ull << bits);
    uint64_t       cand = base != 0 && top > len ? (top - len) & ~(len - 1) : 0;
    for (int guard = 0; cand >= base && cand != 0 && guard < 4 * SPANS_MAX; guard++) {
        int clash = -1;
        for (int k = 0; k < n && clash < 0; k++) {
            clash = s[k].start < cand + len && cand < s[k].end ? k : -1;
        }
        if (clash < 0) {
            break;
        }
        cand = s[clash].start > len ? (s[clash].start - len) & ~(len - 1) : 0;
    }
    if (base == 0 || cand < base) {
        pci_write(r->bus, r->dev, r->fn, 0x04, cmd);
        klog("[pci]   %02x:%02x.%u: BAR%d is empty, and no window above 4 GiB to place it in\n", r->bus, r->dev,
             r->fn, i);
        return 0;
    }
    pci_write(r->bus, r->dev, r->fn, off, (uint32_t)cand | (lo & 0xF));
    pci_write(r->bus, r->dev, r->fn, off + 4, (uint32_t)(cand >> 32));
    r->bar[i]     = pci_read(r->bus, r->dev, r->fn, off);
    r->bar[i + 1] = pci_read(r->bus, r->dev, r->fn, off + 4);
    pci_write(r->bus, r->dev, r->fn, 0x04, cmd);
    klog("[pci]   %02x:%02x.%u: BAR%d was empty: its %lu KiB placed at %lx (window %lx-%lx)\n", r->bus, r->dev, r->fn,
         i, (unsigned long)(size >> 10), (unsigned long)pci_bar_address(r, i), (unsigned long)base,
         (unsigned long)(top - 1));
    return pci_bar_address(r, i);
}

void pci_enable(const pci_dev_t *d)
{
    const uint32_t cmd = pci_read(d->bus, d->dev, d->fn, 0x04);
    pci_write(d->bus, d->dev, d->fn, 0x04, (cmd & 0xFFFF) | 0x6 | (1u << 10));
}

int pci_capability(const pci_dev_t *d, uint8_t id)
{
    if (!(pci_read(d->bus, d->dev, d->fn, 0x04) & (1u << 20))) {
        return 0; /* no capability list */
    }
    int at = (int)(pci_read(d->bus, d->dev, d->fn, 0x34) & 0xFC);
    for (int guard = 0; at >= 0x40 && guard < 48; guard++) {
        const uint32_t c = pci_read(d->bus, d->dev, d->fn, at);
        if ((c & 0xFF) == id) {
            return at;
        }
        at = (int)((c >> 8) & 0xFC);
    }
    return 0;
}

int pci_power_on(const pci_dev_t *d)
{
    const int pm = pci_capability(d, 0x01);
    if (pm == 0) {
        return 1; /* no power management: always on */
    }
    const uint32_t csr = pci_read(d->bus, d->dev, d->fn, pm + 4);
    if ((csr & 3) == 0) {
        return 1;
    }
    pci_write(d->bus, d->dev, d->fn, pm + 4, csr & ~3u); /* D0; the status bit is kept clear */
    /* From D3hot the device needs 10 ms before it may be touched. */
    const uint64_t until = timer_now_ns() + 10000000;
    while (timer_now_ns() < until) {
        __asm__ __volatile__("pause");
    }
    return (pci_read(d->bus, d->dev, d->fn, pm + 4) & 3) == 0;
}

/* -- names -------------------------------------------------------------------------- */

const char *pci_class_name(uint32_t c)
{
    static const struct {
        uint32_t    code, mask;
        const char *name;
    } names[] = {
        { 0x010601, 0xFFFFFF, "SATA controller (AHCI)" }, { 0x010802, 0xFFFFFF, "NVMe controller" },
        { 0x010000, 0xFF0000, "storage controller" },     { 0x020000, 0xFFFF00, "Ethernet controller" },
        { 0x028000, 0xFFFF00, "network controller" },     { 0x020000, 0xFF0000, "network controller" },
        { 0x030000, 0xFFFF00, "VGA display" },            { 0x030000, 0xFF0000, "display controller" },
        { 0x040300, 0xFFFF00, "audio device (HD Audio)" }, { 0x040100, 0xFFFF00, "audio device" },
        { 0x040000, 0xFF0000, "multimedia device" },      { 0x050000, 0xFF0000, "memory controller" },
        { 0x060000, 0xFFFF00, "host bridge" },            { 0x060100, 0xFFFF00, "ISA bridge" },
        { 0x060400, 0xFFFF00, "PCI bridge" },             { 0x060000, 0xFF0000, "bridge" },
        { 0x078000, 0xFFFF00, "communication controller" }, { 0x070000, 0xFF0000, "serial controller" },
        { 0x088000, 0xFFFF00, "system peripheral" },      { 0x080000, 0xFF0000, "system peripheral" },
        { 0x0C0330, 0xFFFFFF, "USB controller (xHCI)" },  { 0x0C0320, 0xFFFFFF, "USB controller (EHCI)" },
        { 0x0C0300, 0xFFFF00, "USB controller" },         { 0x0C0500, 0xFFFF00, "SMBus" },
        { 0x0C8000, 0xFFFF00, "serial bus controller" },  { 0x0C0000, 0xFF0000, "serial bus controller" },
        { 0x0D0000, 0xFF0000, "wireless controller" },    { 0x110000, 0xFF0000, "signal processing" },
        { 0x120000, 0xFF0000, "processing accelerator" },
    };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if ((c & names[i].mask) == names[i].code) {
            return names[i].name;
        }
    }
    return "device";
}

const char *pci_vendor_name(uint16_t v)
{
    switch (v) {
    case 0x8086: return "Intel";
    case 0x10EC: return "Realtek";
    case 0x1022: return "AMD";
    case 0x1002: return "AMD/ATI";
    case 0x10DE: return "NVIDIA";
    case 0x14E4: return "Broadcom";
    case 0x168C: return "Qualcomm Atheros";
    case 0x17CB: return "Qualcomm";
    case 0x144D: return "Samsung";
    case 0x1E0F: return "KIOXIA";
    case 0x15B7: return "SanDisk/WD";
    case 0x1C5C: return "SK hynix";
    case 0x126F: return "Silicon Motion";
    case 0x1987: return "Phison";
    case 0x2646: return "Kingston";
    case 0xC0A9: return "Micron";
    case 0x1E49: return "YMTC";
    case 0x1B36: return "QEMU";
    case 0x1234: return "QEMU/Bochs";
    case 0x1AF4: return "virtio";
    case 0x1033: return "NEC";
    case 0x15AD: return "VMware";
    case 0x80EE: return "VirtualBox";
    default: return "";
    }
}

const char *pci_device_name(uint16_t v, uint16_t d)
{
    static const struct {
        uint16_t    vendor, device;
        const char *name;
    } names[] = {
        /* Realtek: the laptop's Ethernet, and what Realtek Wi-Fi looks like */
        { 0x10EC, 0x8168, "RTL8111/8168/8411 Gigabit Ethernet" }, { 0x10EC, 0x8161, "RTL8111/8168 Gigabit Ethernet" },
        { 0x10EC, 0x8125, "RTL8125 2.5GbE" },                     { 0x10EC, 0x8136, "RTL810xE Fast Ethernet" },
        { 0x10EC, 0xB852, "RTL8852BE Wi-Fi 6 (no driver)" },      { 0x10EC, 0xC852, "RTL8852CE Wi-Fi 6E (no driver)" },
        { 0x10EC, 0xC822, "RTL8822CE Wi-Fi (no driver)" },        { 0x10EC, 0x8852, "RTL8852AE Wi-Fi 6 (no driver)" },
        { 0x10EC, 0x522A, "RTS522A card reader" },                { 0x10EC, 0x5228, "RTS5228 card reader" },
        /* Intel Alder Lake-P (12th generation mobile) */
        { 0x8086, 0x51ED, "Alder Lake-P USB 3.2 xHCI" },          { 0x8086, 0x51EF, "Alder Lake-P shared SRAM" },
        { 0x8086, 0x51E8, "Alder Lake-P LPSS I2C #0" },           { 0x8086, 0x51E9, "Alder Lake-P LPSS I2C #1" },
        { 0x8086, 0x51EA, "Alder Lake-P LPSS I2C #2" },           { 0x8086, 0x51EB, "Alder Lake-P LPSS I2C #3" },
        { 0x8086, 0x51C5, "Alder Lake-P LPSS I2C #4" },           { 0x8086, 0x51C6, "Alder Lake-P LPSS I2C #5" },
        { 0x8086, 0x51C8, "Alder Lake-P Smart Sound (cAVS/HD Audio)" }, { 0x8086, 0x51A3, "Alder Lake-P SMBus" },
        { 0x8086, 0x51A4, "Alder Lake-P SPI flash" },             { 0x8086, 0x51E0, "Alder Lake-P management engine" },
        { 0x8086, 0x5182, "Alder Lake-P eSPI (LPC)" },            { 0x8086, 0x51A8, "Alder Lake-P LPSS UART #0" },
        { 0x8086, 0x51A9, "Alder Lake-P LPSS UART #1" },          { 0x8086, 0x51F0, "Alder Lake-P CNVi Wi-Fi" },
        { 0x8086, 0x461E, "Alder Lake-P Thunderbolt xHCI" },      { 0x8086, 0x46A6, "Alder Lake-P Iris Xe graphics" },
        { 0x8086, 0x46A8, "Alder Lake-P Iris Xe graphics" },      { 0x8086, 0x46B3, "Alder Lake-P UHD graphics" },
        { 0x8086, 0x46A3, "Alder Lake-P UHD graphics" },          { 0x8086, 0x461D, "Alder Lake-P thermal" },
        { 0x8086, 0x464F, "Alder Lake GNA" },                     { 0x8086, 0x467F, "Alder Lake VMD" },
        /* Intel network cards */
        { 0x8086, 0x100E, "82540EM Gigabit Ethernet (e1000)" },   { 0x8086, 0x10D3, "82574L Gigabit Ethernet (e1000e)" },
        { 0x8086, 0x100F, "82545EM Gigabit Ethernet" },           { 0x8086, 0x153A, "Ethernet I217-LM" },
        { 0x8086, 0x15BC, "Ethernet I219-V" },                    { 0x8086, 0x15F3, "Ethernet I225-V" },
        /* QEMU's q35 machine */
        { 0x8086, 0x29C0, "Q35 host bridge" },                    { 0x8086, 0x2918, "ICH9 LPC bridge" },
        { 0x8086, 0x2922, "ICH9 SATA (AHCI)" },                   { 0x8086, 0x2930, "ICH9 SMBus" },
        { 0x8086, 0x293E, "ICH9 HD Audio" },                      { 0x8086, 0x2668, "ICH6 HD Audio" },
        { 0x1234, 0x1111, "Bochs display" },                      { 0x1B36, 0x000D, "xHCI controller" },
        { 0x1B36, 0x0010, "NVMe controller" },                    { 0x1B36, 0x000C, "PCIe root port" },
        { 0x1033, 0x0194, "uPD720200 xHCI" },                     { 0x10EC, 0x8139, "RTL8139 Fast Ethernet (no driver)" },
    };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (names[i].vendor == v && names[i].device == d) {
            return names[i].name;
        }
    }
    return NULL;
}
