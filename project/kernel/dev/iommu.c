/* Intel VT-d, the IOMMU: found through ACPI's DMAR table, and turned off
 * if the firmware left it on.
 *
 * Every driver here hands devices physical addresses to read and write -
 * the disks, USB, the network cards, sound - and assumes a device's
 * address is the memory's. With VT-d's translation on, a device's address
 * goes through page tables instead: the firmware's, which this kernel
 * neither knows nor keeps, and which may sit in boot services memory that
 * is reused once the firmware is gone. A laptop that protects itself from
 * DMA before the OS (Windows' "Kernel DMA Protection", the DMAR's
 * platform opt-in flag) may also leave a protected memory region on,
 * which blocks devices from part of memory outright. Linux, when it does
 * not use the IOMMU, turns both off, and so does this: translation and
 * interrupt remapping off through the global command register, and the
 * protected memory regions disabled.
 *
 * It runs once, early, before any device is given an address. Without a
 * DMAR table - QEMU, unless given an intel-iommu - it does nothing. */

#include <kernel/acpi.h>
#include <kernel/bootlog.h>
#include <kernel/iommu.h>
#ifdef NYRF_TEST_IOMMU
#include <kernel/pmm.h>
#include <kernel/string.h>
#endif
#include <kernel/timer.h>
#include <kernel/vmm.h>

#define VTD_VER   0x00
#define VTD_CAP   0x08
#define VTD_GCMD  0x18
#define VTD_GSTS  0x1C
#define VTD_PMEN  0x64

#define GSTS_TES  (1u << 31) /* translation enabled */
#define GSTS_QIES (1u << 26) /* queued invalidation */
#define GSTS_IRES (1u << 25) /* interrupt remapping */
#define GCMD_QIE  (1u << 26)
#define PMEN_EPM  (1u << 31) /* enable protected memory */
#define PMEN_PRS  (1u << 0)  /* ... and its status */
#define CAP_PLMR  (1ull << 5)
#define CAP_PHMR  (1ull << 6)

static int units;

static uint32_t rd32(volatile uint8_t *r, uint32_t o) { return *(volatile uint32_t *)(r + o); }
static void     wr32(volatile uint8_t *r, uint32_t o, uint32_t v) { *(volatile uint32_t *)(r + o) = v; }

/* Up to 10 ms for (reg & mask) to become 0. */
static int wait_clear(volatile uint8_t *r, uint32_t reg, uint32_t mask)
{
    const uint64_t until = timer_now_ns() + 10000000;
    while ((rd32(r, reg) & mask) && timer_now_ns() < until) {
        __asm__ __volatile__("pause");
    }
    return !(rd32(r, reg) & mask);
}

static void unit(uint64_t base)
{
    volatile uint8_t *r = vmm_map_phys(base, 4096, VMM_WRITE | VMM_NOCACHE);
    if (r == NULL) {
        klog("[iommu] VT-d unit at %lx could not be mapped\n", (unsigned long)base);
        return;
    }
    units++;
#ifdef NYRF_TEST_IOMMU
    /* The firmware that leaves translation on, played: an empty root table
     * set and translation enabled, for the code below to turn off again
     * (make ... KERNEL_CFLAGS_EXTRA=-DNYRF_TEST_IOMMU, QEMU -device intel-iommu). */
    {
        const uint64_t root = pmm_alloc_page();
        memset(phys_to_virt(root), 0, 4096);
        wr32(r, 0x20, (uint32_t)root);
        wr32(r, 0x24, (uint32_t)(root >> 32));
        wr32(r, VTD_GCMD, 1u << 30); /* set the root table pointer */
        while (!(rd32(r, VTD_GSTS) & (1u << 30))) {
        }
        wr32(r, VTD_GCMD, GSTS_TES);
        while (!(rd32(r, VTD_GSTS) & GSTS_TES)) {
        }
        klog("[iommu] (test) translation turned on, with an empty root table\n");
    }
#endif
    const uint32_t ver  = rd32(r, VTD_VER), gsts = rd32(r, VTD_GSTS);
    const uint64_t cap  = (uint64_t)rd32(r, VTD_CAP) | (uint64_t)rd32(r, VTD_CAP + 4) << 32;
    const uint32_t pmen = (cap & (CAP_PLMR | CAP_PHMR)) ? rd32(r, VTD_PMEN) : 0;
    klog("[iommu] VT-d %u.%u at %lx: translation %s, interrupt remapping %s, protected memory %s\n",
         (ver >> 4) & 0xF, ver & 0xF, (unsigned long)base, (gsts & GSTS_TES) ? "ON" : "off",
         (gsts & GSTS_IRES) ? "ON" : "off", (pmen & PMEN_PRS) ? "ON" : "off");
    if (gsts & (GSTS_TES | GSTS_IRES)) {
        /* The command register's persistent bits, as the status shows
         * them, without translation and interrupt remapping. */
        wr32(r, VTD_GCMD, (gsts & GSTS_QIES) ? GCMD_QIE : 0);
        const int ok = wait_clear(r, VTD_GSTS, GSTS_TES | GSTS_IRES);
        klog("[iommu]   translation and interrupt remapping turned off%s\n", ok ? "" : ": NOT confirmed by the unit");

    }
    if (pmen & (PMEN_EPM | PMEN_PRS)) {
        wr32(r, VTD_PMEN, pmen & ~PMEN_EPM);
        const int ok = wait_clear(r, VTD_PMEN, PMEN_PRS);
        klog("[iommu]   protected memory regions turned off%s\n", ok ? "" : ": NOT confirmed by the unit");

    }
}

void iommu_init(void)
{
    const uint8_t *t = acpi_find_table("DMAR");
    if (t == NULL) {
        return;
    }
    const uint32_t len = (uint32_t)t[4] | (uint32_t)t[5] << 8 | (uint32_t)t[6] << 16 | (uint32_t)t[7] << 24;
    klog("[iommu] DMAR: %u-bit addresses, flags %02x%s\n", t[36] + 1u, t[37],
         (t[37] & 4) ? " (the firmware protected memory from DMA before boot)" : "");
    for (uint32_t at = 48; at + 4 <= len;) {
        const uint16_t type = (uint16_t)(t[at] | t[at + 1] << 8), l = (uint16_t)(t[at + 2] | t[at + 3] << 8);
        if (l < 4 || at + l > len) {
            break;
        }
        if (type == 0 && l >= 16) { /* a remapping hardware unit: its registers */
            uint64_t base = 0;
            for (int b = 0; b < 8; b++) {
                base |= (uint64_t)t[at + 8 + b] << (8 * b);
            }
            unit(base);
        }
        at += l;
    }
}

int iommu_units(void)
{
    return units;
}
