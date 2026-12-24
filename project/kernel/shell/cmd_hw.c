/* The hardware, from the shell: lspci, hwinfo, netinfo, usbnet, wifihw, dmesg.
 *
 * These are for a machine nobody here can see - a laptop booted once, its
 * log brought back. Everything they print goes into that log too
 * (bootlog.h), so running hwinfo before rebooting into another system puts
 * the whole picture in ~/.log/boot-N.log: what is on PCI and which driver
 * took it, the network cards and their links, the USB devices, the
 * touchpad, the sound codec. */

#include <kernel/bootlog.h>
#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/i2c.h>
#include <kernel/net.h>
#include <kernel/nysh.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/smp.h>
#include <kernel/sound.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/usb.h>

#include "../dev/rtw89/rtw89.h"

/* -- lspci ------------------------------------------------------------------------- */

/* The drivers that do not claim their functions, known by what they take. */
static const char *driver_of(const pci_dev_t *d)
{
    if (d->driver != NULL) {
        return d->driver;
    }
    if (d->class_code == 0x010601 && disk_count() > 0) {
        return "ahci";
    }
    if (d->class_code == 0x010802) {
        for (int i = 0; i < disk_count(); i++) {
            if (disk_get(i)->kind == DISK_NVME) {
                return "nvme";
            }
        }
    }
    if ((d->class_code >> 8) == 0x0403 && sound_available()) {
        return "hda";
    }
    return NULL;
}

static int cmd_lspci(int argc, char **argv)
{
    const int verbose = argc > 1 && strcmp(argv[1], "-v") == 0;
    const int n       = pci_count();
    for (int i = 0; i < n; i++) {
        const pci_dev_t *d    = pci_get(i);
        const char      *name = pci_device_name(d->vendor, d->device);
        const char      *drv  = driver_of(d);
        term_printf(C_BOLD "%02x:%02x.%u" C_RESET " %04x:%04x  %-24s " C_CYAN "%s%s%s" C_RESET, d->bus, d->dev,
                    d->fn, d->vendor, d->device, pci_class_name(d->class_code), pci_vendor_name(d->vendor),
                    pci_vendor_name(d->vendor)[0] ? " " : "", name != NULL ? name : "");
        if (drv != NULL) {
            term_printf("  " C_GREEN "[%s]" C_RESET, drv);
        }
        term_puts("\n");
        if (verbose) {
            term_printf(C_GREY "        class %06x, revision %02x", d->class_code, d->revision);
            if (d->header == 0) {
                term_printf(", subsystem %04x:%04x", d->sub_vendor, d->sub_device);
            } else if (d->header == 1) {
                term_printf(", bridge to bus %02x", d->secondary);
            }
            for (int b = 0; b < (d->header == 0 ? 6 : 2); b++) {
                if (d->bar[b] == 0) {
                    continue;
                }
                if (d->bar[b] & 1) {
                    term_printf(", BAR%d I/O %x", b, d->bar[b] & ~3u);
                } else {
                    const uint64_t a = pci_bar_address(d, b);
                    if (a != 0) {
                        term_printf(", BAR%d %lx", b, (unsigned long)a);
                    }
                    if (((d->bar[b] >> 1) & 3) == 2) {
                        b++;
                    }
                }
            }
            term_puts(C_RESET "\n");
        }
    }
    term_printf(C_GREY "%d functions%s" C_RESET "\n", n, verbose ? "" : "; lspci -v for revisions, subsystems and BARs");
    return 0;
}

/* -- netinfo and usbnet ---------------------------------------------------------------- */

static const char *bus_speed_name(int s)
{
    return s == 1 ? "12 Mb/s" : s == 2 ? "1.5 Mb/s" : s == 3 ? "480 Mb/s" : s >= 4 ? "5 Gb/s" : "?";
}

static void net_cards_list(const char *indent)
{
    nic_t    *cards[4];
    int       in_use = -1;
    const int n      = net_cards(cards, 4, &in_use);
    if (n == 0) {
        term_printf("%s" C_GREY "no network card: plug in an Ethernet cable on a supported port, or tether a phone over "
                    "USB" C_RESET "\n",
                    indent);
        return;
    }
    for (int i = 0; i < n; i++) {
        nic_t    *c     = cards[i];
        const int link  = c->link(c);
        const int speed = link && c->speed != NULL ? c->speed(c) : 0;
        char      sp[16] = "";
        if (speed > 0) {
            ksnprintf(sp, sizeof(sp), ", %d Mb/s", speed);
        }
        term_printf("%s%s %-10s" C_RESET " %-46s " C_GREY "%02x:%02x:%02x:%02x:%02x:%02x" C_RESET "  %s%s%s" C_RESET
                    "%s\n",
                    indent, i == in_use ? C_GREEN "\xE2\x97\x8F" : " ", c->driver, c->model, c->mac[0], c->mac[1],
                    c->mac[2], c->mac[3], c->mac[4], c->mac[5], link ? C_GREEN : C_RED, link ? "link up" : "no link",
                    sp, i == in_use ? C_GREY "  in use" C_RESET : "");
    }
}

static int cmd_netinfo(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    term_puts(C_BOLD "cards" C_RESET "\n");
    net_cards_list("  ");
    net_info_t n;
    net_info(&n);
    if (n.card) {
        char ip[16], gw[16], dns[16];
        net_format_ip(n.ip, ip, sizeof(ip));
        net_format_ip(n.gateway, gw, sizeof(gw));
        net_format_ip(n.dns, dns, sizeof(dns));
        if (n.up) {
            term_printf(C_BOLD "address" C_RESET "  %s, gateway %s, DNS %s " C_GREY "(DHCP, %lu min)" C_RESET "\n", ip,
                        gw, dns, (unsigned long)(n.lease_s / 60));
        } else {
            term_printf(C_BOLD "address" C_RESET "  " C_YELLOW "%s" C_RESET "\n",
                        n.link ? "asking DHCP" : "none: no link");
        }
        term_printf(C_BOLD "traffic" C_RESET "  %lu frames in, %lu out, %lu dropped\n", (unsigned long)n.rx_frames,
                    (unsigned long)n.tx_frames, (unsigned long)n.dropped);
    }
    usbnet_info_t u;
    usbnet_info(&u);
    if (u.present) {
        term_printf(C_BOLD "usb" C_RESET "      %s on a %s port, %lu frames in dropped, %lu sends refused (busy)\n",
                    u.mode, bus_speed_name(u.bus_speed), (unsigned long)u.rx_dropped, (unsigned long)u.tx_full);
    }
    return 0;
}

static int cmd_usbnet(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "prefer") == 0) {
        if (!usbnet_prefer(argv[2])) {
            term_puts(C_RED "usbnet: prefer auto, ecm, ncm or rndis" C_RESET "\n");
            return 2;
        }
        term_printf(C_GREEN G_CHECK C_RESET " %s first, for the next device plugged in\n", argv[2]);
        return 0;
    }
    usbnet_info_t u;
    usbnet_info(&u);
    if (!u.present) {
        term_printf(C_GREY "no USB network device; functions are taken in this order: %s" C_RESET "\n", u.prefer);
        return 1;
    }
    term_printf(C_BOLD "%s" C_RESET "  %s, %s%s" C_RESET "\n", u.name, bus_speed_name(u.bus_speed),
                u.link ? C_GREEN : C_RED, u.link ? "link up" : "no link");
    term_printf(C_GREY "  %lu frames dropped coming in, %lu sends refused while busy; order: %s" C_RESET "\n",
                (unsigned long)u.rx_dropped, (unsigned long)u.tx_full, u.prefer);
    return 0;
}

/* -- dmesg ---------------------------------------------------------------------------- */

static int cmd_dmesg(int argc, char **argv)
{
    const int all = argc > 1 && strcmp(argv[1], "-a") == 0;
    const size_t cap = 300 * 1024;
    char        *log = kmalloc(cap);
    if (log == NULL) {
        term_puts(C_RED "dmesg: out of memory" C_RESET "\n");
        return 1;
    }
    const size_t n = bootlog_read(log, cap);
    /* Not mirrored to the serial line: it is the serial line's own copy,
     * and would go into the log a second time. */
    for (size_t at = 0; at < n;) {
        size_t end = at;
        while (end < n && log[end] != '\n') {
            end++;
        }
        /* A kernel line starts with its tag, "[net]"; one printed while a
         * prompt was on the line has the prompt before it. */
        size_t tag = at;
        while (!all && tag < end && tag < at + 48) {
            size_t k = tag + 1;
            while (k < end && ((log[k] >= 'a' && log[k] <= 'z') || (log[k] >= '0' && log[k] <= '9') || log[k] == '-')) {
                k++;
            }
            if (log[tag] == '[' && k > tag + 1 && k < end && log[k] == ']') {
                break;
            }
            tag++;
        }
        if (all || (tag < end && tag < at + 48)) {
            const size_t from = all ? at : tag;
            term_write_local(log + from, end - from);
            term_write_local("\n", 1);
        }
        at = end + 1;
    }
    kfree(log);
    if (bootlog_path()[0] != '\0') {
        term_printf(C_GREY "kept in %s" C_RESET "\n", bootlog_path());
    }
    return 0;
}

/* -- hwinfo --------------------------------------------------------------------------- */

static void cpu_brand(char brand[49])
{
    uint32_t a, b, c, d;
    brand[0] = '\0';
    cpuid(0x80000000, &a, &b, &c, &d);
    if (a < 0x80000004) {
        return;
    }
    uint32_t words[12];
    for (uint32_t i = 0; i < 3; i++) {
        cpuid(0x80000002 + i, &words[4 * i], &words[4 * i + 1], &words[4 * i + 2], &words[4 * i + 3]);
    }
    memcpy(brand, words, 48);
    brand[48] = '\0';
    int s     = 0;
    while (brand[s] == ' ') {
        s++;
    }
    memmove(brand, brand + s, 49 - (size_t)s);
}

static int cmd_hwinfo(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char brand[49];
    cpu_brand(brand);
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    term_printf(C_BOLD "cpu" C_RESET "      %s " C_GREY "(family %u, model %u, stepping %u), %d running" C_RESET "\n",
                brand[0] ? brand : "unnamed", ((a >> 8) & 0xF) + (((a >> 8) & 0xF) == 0xF ? ((a >> 20) & 0xFF) : 0),
                ((a >> 4) & 0xF) | ((a >> 12) & 0xF0), a & 0xF, smp_cpus());
    const uint64_t total = pmm_tracked_count() * 4096, free = pmm_free_count() * 4096;
    term_printf(C_BOLD "memory" C_RESET "   %lu MiB, %lu MiB free\n", (unsigned long)(total >> 20),
                (unsigned long)(free >> 20));
    int w = 0, h = 0;
    term_display_size(&w, &h);
    term_printf(C_BOLD "display" C_RESET "  %dx%d, the firmware's framebuffer\n", w, h);

    term_puts(C_BOLD "disks" C_RESET "\n");
    if (disk_count() == 0) {
        term_puts("  " C_GREY "none found (AHCI, NVMe)" C_RESET "\n");
    }
    for (int i = 0; i < disk_count(); i++) {
        const disk_t *k = disk_get(i);
        term_printf("  %-5s %-40s %lu MiB\n", k->kind == DISK_NVME ? "nvme" : k->kind == DISK_USB ? "usb" : "sata", k->model,
                    (unsigned long)(k->sectors / 2048));
    }
    term_printf("  " C_GREY "home: %s" C_RESET "\n", persist_status());

    term_puts(C_BOLD "network" C_RESET "\n");
    net_cards_list("  ");

    term_puts(C_BOLD "usb" C_RESET "\n");
    usb_info_t u[8];
    const int  nu = usb_list(u, 8);
    if (nu < 0) {
        term_puts("  " C_GREY "no xHCI controller" C_RESET "\n");
    } else if (nu == 0) {
        term_printf("  " C_GREY "%d ports, nothing in use plugged in" C_RESET "\n", usb_ports());
    }
    for (int i = 0; i < nu; i++) {
        term_printf("  port %-3d %-20s %-28s " C_GREY "%04x:%04x %s" C_RESET "\n", u[i].port, u[i].kind,
                    u[i].name[0] ? u[i].name : "-", u[i].vendor, u[i].product, bus_speed_name(u[i].speed));
    }

    term_puts(C_BOLD "i2c" C_RESET "\n");
    i2c_info_lines("  ");

    term_printf(C_BOLD "sound" C_RESET "    %s\n", sound_available() ? sound_describe() : C_GREY "no HD Audio output" C_RESET);

    /* What found no driver: on a laptop, the Wi-Fi card at least. */
    int shown = 0;
    for (int i = 0; i < pci_count(); i++) {
        const pci_dev_t *p   = pci_get(i);
        const uint32_t   cls = p->class_code >> 16;
        if (driver_of(p) != NULL || cls == 0x06 || cls == 0x05 || cls == 0x08 || cls == 0x11 || cls == 0x03 ||
            (p->class_code >> 8) == 0x0C05) {
            continue; /* bridges, memory, peripherals, sensors and SMBus need none; the display is the firmware framebuffer */
        }
        const char *name = pci_device_name(p->vendor, p->device);
        term_printf("%s%02x:%02x.%u %04x:%04x %s%s%s\n", shown++ == 0 ? C_BOLD "no driver" C_RESET "\n  " : "  ",
                    p->bus, p->dev, p->fn, p->vendor, p->device, pci_class_name(p->class_code), name ? ", " : "",
                    name ? name : "");
    }
    if (bootlog_path()[0] != '\0') {
        term_printf(C_GREY "this is in the boot log, %s" C_RESET "\n", bootlog_path());
    }
    return 0;
}

const command_t cmds_hw[] = {
    { "lspci",   "[-v]",               "the PCI devices, and the driver each has", "system", cmd_lspci, NULL, 0 },
    { "hwinfo",  "",                   "the machine: CPU, memory, disks, network, USB, I2C, sound", "system", cmd_hwinfo, NULL, 0 },
    { "netinfo", "",                   "the network cards, which is in use, and their links", "network", cmd_netinfo, NULL, 0 },
    { "usbnet",  "[prefer ecm|ncm|rndis|auto]", "the USB network device: a phone or a dongle", "network", cmd_usbnet, NULL, 0 },
    { "wifihw",  "[debug MASK]",       "the Wi-Fi chip's driver: how far it got, and its counters", "network", rtw89_cmd_wifihw, NULL, 0 },
    { "dmesg",   "[-a]",               "the kernel's log since boot (-a: the whole serial log)", "system", cmd_dmesg, NULL, 0 },
};
const int cmds_hw_count = (int)(sizeof(cmds_hw) / sizeof(cmds_hw[0]));
