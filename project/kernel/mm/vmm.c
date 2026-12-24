/* Virtual memory manager - building, loading and editing our own page
 * tables. See include/kernel/vmm.h for the address space this produces.
 *
 * The x86_64 translation, for reading the code below. A virtual address is
 * cut into four 9-bit indices and a 12-bit offset:
 *
 *   bits 47-39  index into the PML4  (512 entries, each covers 512 GiB)
 *   bits 38-30  index into a PDPT    (each entry covers 1 GiB)
 *   bits 29-21  index into a PD      (each entry covers 2 MiB)
 *   bits 20-12  index into a PT      (each entry covers one 4 KiB page)
 *   bits 11-0   offset inside the page
 *
 * Every table is one 4 KiB page of 512 eight-byte entries, and every entry
 * holds the physical address of the next level plus flag bits. A PD entry
 * with PS set is itself the leaf: a 2 MiB page, one level early.
 *
 * Tables hold physical addresses, but the CPU running this code needs
 * pointers. Every table is therefore reached through the direct map,
 * phys_to_virt() - which works before the switch too, because the boot tables
 * in entry.asm already map the first 4 GiB at VMM_HHDM_BASE.
 */

#include <kernel/vmm.h>
#include <kernel/memmap.h>
#include <kernel/pmm.h>
#include <kernel/cpu.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/serial.h>

/* -- page table entry bits -------------------------------------------------- */
#define PTE_PRESENT  (1ULL << 0)
#define PTE_WRITE    (1ULL << 1)
#define PTE_USER     (1ULL << 2)
#define PTE_PWT      (1ULL << 3) /* write-through                           */
#define PTE_PCD      (1ULL << 4) /* cache disable                           */
#define PTE_HUGE     (1ULL << 7) /* PS: in a PD entry, this is a 2 MiB page */
#define PTE_NX       (1ULL << 63)

/* Bits 12-51 of an entry are the physical address; the rest are flags. A
 * 2 MiB leaf's address starts at bit 21, and bit 12 there means PAT instead -
 * we never set it, so masking it away loses nothing. */
#define PTE_ADDR_MASK  0x000FFFFFFFFFF000ULL
#define PTE_HUGE_MASK  0x000FFFFFFFE00000ULL

#define PAGE_SIZE      4096ULL
#define HUGE_SIZE      0x200000ULL
#define ENTRIES        512

/* From kernel/link.ld. Virtual addresses: the kernel image as it is linked.
 * The phys pair is the same image as the bootloader placed it. */
extern char __text_start[], __text_end[];
extern char __rodata_start[], __rodata_end[];
extern char __data_start[], __kernel_end[];
extern char __kernel_phys_start[], __kernel_phys_end[];

static uint64_t  pml4_phys;
static uint64_t *pml4;

/* Set once CR3 holds our tables. Before that, edits need no TLB flush: the
 * CPU is not walking these tables yet. */
static int active;

/* Whether the CPU implements NX. On one that does not, bit 63 is reserved and
 * setting it makes every access a page fault, so it is left out entirely. */
static int nx_supported;

/* Statistics for the log line - and evidence that 2 MiB pages are used where
 * they can be. */
static uint64_t tables_allocated;
static uint64_t huge_pages;
static uint64_t small_pages;

static void vmm_fatal(const char *why, uint64_t value)
{
    serial_printf("[vmm]   FATAL: %s (%x)\n", why, value);
    cpu_halt_forever();
}

static uint64_t *table_at(uint64_t entry)
{
    return (uint64_t *)phys_to_virt(entry & PTE_ADDR_MASK);
}

/* A table page has to be zeroed before it is linked in: an entry that is not
 * explicitly cleared is whatever the last owner of the page left there, and
 * a stale present bit is a mapping nobody asked for. */
static uint64_t alloc_table(void)
{
    uint64_t phys = pmm_alloc_page();
    if (phys == 0) {
        vmm_fatal("out of memory for a page table", 0);
    }
    memset(phys_to_virt(phys), 0, PAGE_SIZE);
    tables_allocated++;
    return phys;
}

/* The page attribute table: eight memory types that a leaf entry's PAT,
 * PCD and PWT bits pick between. Out of reset entry 1 (PWT alone) is
 * write-through, which nothing here uses; it becomes write-combining, for
 * the framebuffer. Entries 0, 2 and 3 - write-back, and the two uncached
 * ones VMM_NOCACHE picks - stay as they are. Set on the boot CPU before its
 * new tables are loaded, so no entry yet points through it; the other CPUs
 * copy it as they start (smp.c), as the PAT must be the same on every CPU. */
#define MSR_PAT 0x277
#define PAT_WC  0x01ULL

static void pat_init(void)
{
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    if (!(d & (1u << 16))) {
        return; /* no PAT: PWT stays write-through, which is still better than uncached */
    }
    const uint64_t pat = rdmsr(MSR_PAT);
    wrmsr(MSR_PAT, (pat & ~(0xFFULL << 8)) | (PAT_WC << 8));
}

/* What a leaf entry carries for a given set of VMM_ flags. */
static uint64_t leaf_bits(uint64_t flags)
{
    uint64_t bits = PTE_PRESENT;

    if (flags & VMM_WRITE)   bits |= PTE_WRITE;
    if (flags & VMM_USER)    bits |= PTE_USER;
    if (flags & VMM_NOCACHE) bits |= PTE_PCD | PTE_PWT;
    else if (flags & VMM_WC) bits |= PTE_PWT; /* PAT entry 1, write-combining (pat_init) */
    if (!(flags & VMM_EXEC) && nx_supported) bits |= PTE_NX;
    return bits;
}

static void flush_all(void)
{
    if (active) {
        write_cr3(read_cr3());
    }
}

/* Replaces the 2 MiB leaf in *pde with a page table of 512 4 KiB entries
 * carrying the same flags, so that one page inside it can then be changed on
 * its own. The translation of every address is unchanged by the split, but
 * the CPU may hold the old large-page entry in its TLB, so the whole TLB is
 * flushed rather than trusting invlpg to drop a 2 MiB entry. */
static void split_huge(uint64_t *pde)
{
    const uint64_t base  = *pde & PTE_HUGE_MASK;
    /* ~PTE_ADDR_MASK rather than ~PTE_HUGE_MASK: bit 12 is PAT in a large
     * page but an address bit in a small one, so it must not carry over. */
    const uint64_t flags = *pde & ~PTE_ADDR_MASK & ~PTE_HUGE;
    const uint64_t pt    = alloc_table();
    uint64_t      *t     = table_at(pt);

    for (uint64_t i = 0; i < ENTRIES; i++) {
        t[i] = (base + i * PAGE_SIZE) | flags;
    }
    /* Intermediate entries are permissive - writable, executable - because the
     * CPU ANDs the permissions of every level. Only leaves restrict. */
    *pde = pt | PTE_PRESENT | PTE_WRITE | (flags & PTE_USER);
    huge_pages--;
    small_pages += ENTRIES;
    flush_all();
}

/* Descends from the PML4 to the entry that maps virt at the given depth:
 * depth 1 stops at the PD entry (a 2 MiB slot), depth 0 at the PT entry.
 * Missing tables are created if create is set, otherwise NULL comes back.
 * A 2 MiB page in the way of a depth-0 walk is split. */
static uint64_t *walk(uint64_t virt, int depth, int create, int user)
{
    uint64_t *table = pml4;

    /* level 3 = PML4, 2 = PDPT, 1 = PD; each step consumes one 9-bit index. */
    for (int level = 3; level > depth; level--) {
        uint64_t *e = &table[(virt >> (12 + 9 * level)) & (ENTRIES - 1)];

        if (!(*e & PTE_PRESENT)) {
            if (!create) {
                return NULL;
            }
            *e = alloc_table() | PTE_PRESENT | PTE_WRITE;
        } else if (*e & PTE_HUGE) {
            if (level != 1) {
                vmm_fatal("1 GiB page in our own tables", virt);
            }
            split_huge(e);
        }
        if (user) {
            *e |= PTE_USER;
        }
        table = table_at(*e);
    }
    return &table[(virt >> (12 + 9 * depth)) & (ENTRIES - 1)];
}

void vmm_map_page(uint64_t virt, uint64_t phys, uint64_t flags)
{
    if ((virt | phys) & (PAGE_SIZE - 1)) {
        vmm_fatal("unaligned mapping", virt);
    }
    if ((flags & VMM_WRITE) && (flags & VMM_EXEC)) {
        vmm_fatal("writable and executable page refused", virt);
    }

    /* Two tasks adding the same missing table at once would each link their
     * own, and one of them would lose the mappings it put there. */
    sched_preempt_disable();
    uint64_t *pte = walk(virt, 0, 1, (flags & VMM_USER) != 0);
    const uint64_t old = *pte;

    *pte = phys | leaf_bits(flags);
    if (!(old & PTE_PRESENT)) {
        small_pages++;
    } else if (active) {
        /* A not-present entry is never cached, so only a replaced mapping
         * has a stale TLB entry to drop. */
        invlpg(virt);
    }
    sched_preempt_enable();
}

void vmm_unmap_page(uint64_t virt)
{
    sched_preempt_disable();
    uint64_t *pte = walk(virt, 0, 0, 0);

    if (pte != NULL && (*pte & PTE_PRESENT)) {
        *pte = 0;
        small_pages--;
        if (active) {
            invlpg(virt);
        }
    }
    sched_preempt_enable();
}

uint64_t vmm_translate(uint64_t virt)
{
    uint64_t *table = pml4;

    for (int level = 3; level >= 0; level--) {
        const uint64_t e = table[(virt >> (12 + 9 * level)) & (ENTRIES - 1)];

        if (!(e & PTE_PRESENT)) {
            return 0;
        }
        if (level == 0) {
            return (e & PTE_ADDR_MASK) | (virt & (PAGE_SIZE - 1));
        }
        if (e & PTE_HUGE) {
            /* level 1 = 2 MiB, level 2 = 1 GiB; the offset is everything
             * below the level's own index bits. */
            const uint64_t span = 1ULL << (12 + 9 * level);
            return (e & PTE_ADDR_MASK & ~(span - 1)) | (virt & (span - 1));
        }
        table = table_at(e);
    }
    return 0;
}

/* Maps [virt, virt + size) onto [phys, ...) with 2 MiB pages wherever both
 * addresses are 2 MiB aligned and a whole large page fits, 4 KiB pages
 * otherwise. This is the answer to the open question in section 1.6 for the
 * direct map and the framebuffer: one TLB entry per 2 MiB instead of 512, and
 * fewer TLB misses means fewer unpredictable page walks. The kernel image is
 * left on 4 KiB pages, because its sections need different permissions. */
static void map_range(uint64_t virt, uint64_t phys, uint64_t size, uint64_t flags)
{
    uint64_t done = 0;

    while (done < size) {
        const uint64_t v = virt + done;
        const uint64_t p = phys + done;

        if (((v | p) & (HUGE_SIZE - 1)) == 0 && size - done >= HUGE_SIZE) {
            uint64_t *pde = walk(v, 1, 1, (flags & VMM_USER) != 0);
            /* A slot that already holds a page table keeps it: some of its
             * 4 KiB pages may have been mapped differently on purpose. */
            if (!(*pde & PTE_PRESENT)) {
                *pde = p | leaf_bits(flags) | PTE_HUGE;
                huge_pages++;
                done += HUGE_SIZE;
                continue;
            }
        }
        vmm_map_page(v, p, flags);
        done += PAGE_SIZE;
    }
}

void *vmm_map_phys(uint64_t phys, uint64_t size, uint64_t flags)
{
    const uint64_t first = phys & ~(PAGE_SIZE - 1);
    const uint64_t last  = (phys + size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

    for (uint64_t p = first; p < last; p += PAGE_SIZE) {
        if (vmm_translate(VMM_HHDM_BASE + p) == 0) {
            vmm_map_page(VMM_HHDM_BASE + p, p, flags);
        }
    }
    return phys_to_virt(phys);
}

/* The memory types that are RAM, and so belong in the direct map. MMIO and
 * reserved ranges are left out: mapping a device cached is worse than not
 * mapping it at all, because the CPU may then read it speculatively. They
 * are mapped on demand, uncached, through vmm_map_phys(). */
static int is_ram(uint32_t type)
{
    switch (type) {
    case EFI_LOADER_CODE:
    case EFI_LOADER_DATA:
    case EFI_BOOT_SERVICES_CODE:
    case EFI_BOOT_SERVICES_DATA:
    case EFI_RUNTIME_SERVICES_CODE:
    case EFI_RUNTIME_SERVICES_DATA:
    case EFI_CONVENTIONAL_MEMORY:
    case EFI_ACPI_RECLAIM_MEMORY:
    case EFI_ACPI_MEMORY_NVS:
        return 1;
    default:
        return 0;
    }
}

/* Direct-maps [start, end), cutting out two things.
 *
 * Physical page 0, so that vmm_translate() can use 0 to mean "unmapped" and
 * so that no pointer anywhere can alias it.
 *
 * The kernel image. It is RAM (EfiLoaderData) and would otherwise appear here
 * a second time, writable - an alias of .text that could be written through,
 * which is exactly what the W^X rule forbids. Its only mapping is the one in
 * the upper 2 GiB with the right permissions. */
static uint64_t direct_map_range(uint64_t start, uint64_t end)
{
    const uint64_t kstart = (uint64_t)(uintptr_t)__kernel_phys_start;
    const uint64_t kend   = ((uint64_t)(uintptr_t)__kernel_phys_end + PAGE_SIZE - 1) &
                            ~(PAGE_SIZE - 1);
    uint64_t mapped = 0;

    if (start < PAGE_SIZE) {
        start = PAGE_SIZE;
    }
    if (start >= end) {
        return 0;
    }

    if (end <= kstart || start >= kend) {
        map_range(VMM_HHDM_BASE + start, start, end - start, VMM_WRITE);
        return end - start;
    }
    if (start < kstart) {
        map_range(VMM_HHDM_BASE + start, start, kstart - start, VMM_WRITE);
        mapped += kstart - start;
    }
    if (end > kend) {
        map_range(VMM_HHDM_BASE + kend, kend, end - kend, VMM_WRITE);
        mapped += end - kend;
    }
    return mapped;
}

/* One kernel section, virtual range rounded out to whole pages. link.ld
 * aligns every section to 4 KiB, so the rounding never makes two sections
 * share a page. */
static void map_kernel_section(const char *start, const char *end, uint64_t flags)
{
    const uint64_t first = (uint64_t)(uintptr_t)start & ~(PAGE_SIZE - 1);
    const uint64_t last  = ((uint64_t)(uintptr_t)end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

    for (uint64_t v = first; v < last; v += PAGE_SIZE) {
        vmm_map_page(v, v - KERNEL_VMA_OFFSET, flags);
    }
}

void vmm_init(const boot_info_t *bi)
{
    uint32_t a, b, c, d;

    cpuid(0x80000000, &a, &b, &c, &d);
    if (a >= 0x80000001) {
        cpuid(0x80000001, &a, &b, &c, &d);
        nx_supported = (d >> 20) & 1;
    }

    pml4_phys = alloc_table();
    pml4      = table_at(pml4_phys);

    /* 1. The direct map: every RAM range the firmware described.
     *
     * Adjacent RAM descriptors are merged into one run first. The firmware
     * splits RAM by type at arbitrary 4 KiB boundaries - loader data next to
     * conventional next to boot services - and mapping each piece on its own
     * would put 4 KiB pages at every seam. Merged, a run is cut only where
     * RAM actually ends, and nearly all of it goes on 2 MiB pages. The map
     * is not guaranteed to be sorted, but a run broken by an out-of-order
     * entry is still mapped correctly, just less compactly. */
    uint64_t direct = 0, run_start = 0, run_end = 0;
    for (uint64_t i = 0; i < memmap_count(bi); i++) {
        const efi_mem_desc_t *e = memmap_entry(bi, i);
        if (!is_ram(e->type)) {
            continue;
        }
        const uint64_t end = e->phys_start + e->num_pages * PAGE_SIZE;
        if (e->phys_start == run_end && run_end != 0) {
            run_end = end;
            continue;
        }
        if (run_end != 0) {
            direct += direct_map_range(run_start, run_end);
        }
        run_start = e->phys_start;
        run_end   = end;
    }
    if (run_end != 0) {
        direct += direct_map_range(run_start, run_end);
    }

    /* 2. The framebuffer, which is a PCI BAR and so in none of the RAM
     * ranges above. Writable, never executable, and write-combining: on real
     * hardware the MTRRs make this range uncached, and an uncached store is
     * a trip over the bus for every pixel - a 1080p frame was hundreds of
     * milliseconds. With PAT saying WC the CPU gathers stores into 64-byte
     * bursts, and MTRR UC with PAT WC is WC (pat_init). */
    pat_init();
    const uint64_t fb_size = (bi->fb_size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    map_range(VMM_HHDM_BASE + bi->fb_base, bi->fb_base, fb_size, VMM_WRITE | VMM_WC);

    /* 3. The kernel image, section by section. The stacks - the boot stack in
     * entry.asm and the double-fault IST stack - are in .bss, so they get
     * read/write, no execute, like the rest of the data. */
    map_kernel_section(__text_start, __text_end, VMM_EXEC);
    map_kernel_section(__rodata_start, __rodata_end, 0);
    map_kernel_section(__data_start, __kernel_end, VMM_WRITE);

    /* NX bits are reserved, and fault, until EFER.NXE is set - so it is set
     * before the tables that use them are loaded. CR0.WP makes ring 0 obey
     * read-only pages; without it .text and .rodata would be writable by the
     * kernel no matter what the tables say. */
    if (nx_supported) {
        wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_NXE);
    }
    write_cr0(read_cr0() | CR0_WP);

    /* The switch. Safe because this code - the kernel's .text in the upper
     * 2 GiB - is mapped at the same address in the boot tables and in ours,
     * and so is the stack it is running on. Nothing below this line may touch
     * an identity-mapped address: there are none any more. */
    /* Every PML4 entry of the upper half, made now: a process's space copies
     * them when it is made, and must see what the kernel maps later. */
    for (int i = ENTRIES / 2; i < ENTRIES; i++) {
        if (!(pml4[i] & PTE_PRESENT)) {
            pml4[i] = alloc_table() | PTE_PRESENT | PTE_WRITE;
        }
    }
    write_cr3(pml4_phys);
    active = 1;

    /* mov to CR3 keeps global TLB entries. Firmware is free to have used
     * them, and a stale global entry would let the old identity map survive
     * the switch invisibly. Toggling CR4.PGE flushes them all. */
    const uint64_t cr4 = read_cr4();
    if (cr4 & CR4_PGE) {
        write_cr4(cr4 & ~CR4_PGE);
        write_cr4(cr4);
    }

    serial_printf("[vmm]   PML4 at %x, CR3 loaded; NX %s, WP on\n",
                  pml4_phys, nx_supported ? "on" : "unsupported");
    serial_printf("[vmm]   direct map %u MiB at %x; %u x 2MiB + %u x 4KiB pages, %u tables\n",
                  direct >> 20, VMM_HHDM_BASE, huge_pages, small_pages, tables_allocated);
    serial_printf("[vmm]   kernel .text %x  .rodata %x  .data %x\n",
                  (uint64_t)(uintptr_t)__text_start, (uint64_t)(uintptr_t)__rodata_start,
                  (uint64_t)(uintptr_t)__data_start);
}

/* A slot no other mapping uses, PML4 entry 320. */
#define SELF_TEST_VIRT 0xFFFFA00000000000ULL

void vmm_self_test(void)
{
    const uint64_t phys = pmm_alloc_page();
    if (phys == 0) {
        vmm_fatal("self-test: out of memory", 0);
    }

    vmm_map_page(SELF_TEST_VIRT, phys, VMM_WRITE);

    if (vmm_translate(SELF_TEST_VIRT + 0x123) != phys + 0x123) {
        vmm_fatal("self-test: translation does not match", vmm_translate(SELF_TEST_VIRT));
    }

    /* Written through one mapping, read through the other: proves both point
     * at the same physical page, not merely that both translate. */
    volatile uint64_t *via_new    = (volatile uint64_t *)SELF_TEST_VIRT;
    volatile uint64_t *via_direct = (volatile uint64_t *)phys_to_virt(phys);
    via_new[7] = 0x5A5AC3C3DEADBEEFULL ^ phys;
    if (via_direct[7] != (0x5A5AC3C3DEADBEEFULL ^ phys)) {
        vmm_fatal("self-test: write did not reach the physical page", phys);
    }

    vmm_unmap_page(SELF_TEST_VIRT);
    if (vmm_translate(SELF_TEST_VIRT) != 0) {
        vmm_fatal("self-test: page still mapped after unmap", SELF_TEST_VIRT);
    }
    pmm_free_page(phys);

    /* And the layout itself: the null page and the old identity-mapped kernel
     * are gone, the kernel's own address translates to where it was loaded. */
    if (vmm_translate(0) != 0 || vmm_translate(0x100000) != 0) {
        vmm_fatal("self-test: low memory is still mapped", vmm_translate(0x100000));
    }
    const uint64_t kv = (uint64_t)(uintptr_t)__text_start;
    if (vmm_translate(kv) != kv - KERNEL_VMA_OFFSET) {
        vmm_fatal("self-test: kernel .text is not where it was loaded", vmm_translate(kv));
    }

    serial_puts("[vmm]   self-test passed\n");
}

/* -- address spaces -------------------------------------------------------------------------------- */

uint64_t vmm_space_new(void)
{
    const uint64_t phys = alloc_table();
    uint64_t      *t    = table_at(phys);
    for (int i = ENTRIES / 2; i < ENTRIES; i++) {
        t[i] = pml4[i];
    }
    return phys;
}

static uint64_t *space_walk(uint64_t space, uint64_t virt, int create)
{
    uint64_t *table = table_at(space);
    for (int level = 3; level > 0; level--) {
        uint64_t *e = &table[(virt >> (12 + 9 * level)) & (ENTRIES - 1)];
        if (!(*e & PTE_PRESENT)) {
            if (!create) {
                return NULL;
            }
            *e = alloc_table() | PTE_PRESENT | PTE_WRITE | PTE_USER;
        }
        if (*e & PTE_HUGE) {
            return NULL;
        }
        table = table_at(*e);
    }
    return &table[(virt >> 12) & (ENTRIES - 1)];
}

int vmm_space_map(uint64_t space, uint64_t virt, uint64_t phys, uint64_t flags)
{
    if (virt >= 0x0000800000000000ULL || ((virt | phys) & (PAGE_SIZE - 1)) ||
        ((flags & VMM_WRITE) && (flags & VMM_EXEC))) {
        return -1;
    }
    uint64_t *pte = space_walk(space, virt, 1);
    if (pte == NULL) {
        return -1;
    }
    *pte = phys | leaf_bits(flags | VMM_USER);
    return 0;
}

uint64_t vmm_space_translate(uint64_t space, uint64_t virt, int write)
{
    if (virt >= 0x0000800000000000ULL) {
        return 0;
    }
    const uint64_t *pte = space_walk(space, virt, 0);
    if (pte == NULL || !(*pte & PTE_PRESENT) || !(*pte & PTE_USER) || (write && !(*pte & PTE_WRITE))) {
        return 0;
    }
    return (*pte & PTE_ADDR_MASK) | (virt & (PAGE_SIZE - 1));
}

uint64_t vmm_space_unmap(uint64_t space, uint64_t virt)
{
    if (virt >= 0x0000800000000000ULL) {
        return 0;
    }
    uint64_t *pte = space_walk(space, virt, 0);
    if (pte == NULL || !(*pte & PTE_PRESENT)) {
        return 0;
    }
    const uint64_t phys = *pte & PTE_ADDR_MASK;
    *pte                = 0;
    __asm__ __volatile__("invlpg (%0)" : : "r"(virt) : "memory"); /* harmless if space is not this CPU's */
    return phys;
}

void vmm_space_free(uint64_t space)
{
    uint64_t *l4 = table_at(space);
    for (int a = 0; a < ENTRIES / 2; a++) {
        if (!(l4[a] & PTE_PRESENT)) {
            continue;
        }
        uint64_t *l3 = table_at(l4[a]);
        for (int b = 0; b < ENTRIES; b++) {
            if (!(l3[b] & PTE_PRESENT)) {
                continue;
            }
            uint64_t *l2 = table_at(l3[b]);
            for (int c = 0; c < ENTRIES; c++) {
                if (!(l2[c] & PTE_PRESENT)) {
                    continue;
                }
                uint64_t *l1 = table_at(l2[c]);
                for (int d = 0; d < ENTRIES; d++) {
                    if (l1[d] & PTE_PRESENT) {
                        pmm_free_page(l1[d] & PTE_ADDR_MASK);
                    }
                }
                pmm_free_page(l2[c] & PTE_ADDR_MASK);
            }
            pmm_free_page(l3[b] & PTE_ADDR_MASK);
        }
        pmm_free_page(l4[a] & PTE_ADDR_MASK);
    }
    pmm_free_page(space);
}

uint64_t vmm_kernel_space(void)
{
    return pml4_phys;
}

void vmm_space_activate(uint64_t space)
{
    write_cr3(space != 0 ? space : pml4_phys);
}
