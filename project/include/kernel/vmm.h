/* Virtual memory manager - our own four-level page tables.
 *
 * Roadmap step 4, the second half of feature 3 in the research document. Up
 * to here the kernel lived on page tables somebody else built: first the
 * firmware's identity map, then the minimal boot tables in entry.asm. This
 * layer builds the real ones from pages the PMM hands out, loads them into
 * CR3, and from then on the kernel decides what every address means.
 *
 * The address space it builds:
 *
 *   0x0000000000000000 ...         nothing. No identity map survives, so a
 *                                  null pointer faults instead of reading
 *                                  physical page 0.
 *   VMM_HHDM_BASE + phys           the higher-half direct map: all RAM the
 *                                  memory map describes, read/write, never
 *                                  executable. This is how the kernel reaches
 *                                  a physical address - page tables, the PMM
 *                                  bitmap, BootInfo, ACPI tables. MMIO is
 *                                  added here too, page by page, uncached.
 *   VMM_HEAP_BASE ...              large kmalloc() blocks, virtually
 *                                  contiguous over scattered physical pages.
 *   KERNEL_VMA_OFFSET + phys       the kernel image, 4 KiB pages with per-
 *                                  section permissions: .text read+execute,
 *                                  .rodata read only, .data/.bss read+write.
 *
 * The rule every mapping obeys: a page is writable or executable, never
 * both. vmm_map_page() halts on a request for both.
 */
#ifndef NYRF_VMM_H
#define NYRF_VMM_H

#include <bootinfo.h>

#include <stdint.h>

/* The first address of the upper canonical half, and PML4 slot 256. Every
 * physical address p is reachable at VMM_HHDM_BASE + p, provided it is RAM or
 * has been mapped with vmm_map_phys(). */
#define VMM_HHDM_BASE     0xFFFF800000000000ULL

/* Where large kernel heap blocks are placed: PML4 slot 384, far from both the
 * direct map and the kernel image. */
#define VMM_HEAP_BASE     0xFFFFC00000000000ULL

/* The kernel is linked at this offset above its load address: phys 0x100000
 * becomes 0xFFFFFFFF80100000. The top 2 GiB, which is what -mcmodel=kernel
 * requires - every symbol is reachable through a sign-extended 32-bit
 * immediate. Must match kernel/link.ld and entry.asm. */
#define KERNEL_VMA_OFFSET 0xFFFFFFFF80000000ULL

/* Mapping flags. Absent flags mean the restrictive default: present, read
 * only, not executable, cached, kernel only. */
#define VMM_WRITE   (1ULL << 0)
#define VMM_EXEC    (1ULL << 1)
#define VMM_USER    (1ULL << 2)
#define VMM_NOCACHE (1ULL << 3) /* PCD|PWT - device registers, never cached */
#define VMM_WC      (1ULL << 4) /* write-combining, through PAT entry 1: the framebuffer */

static inline void *phys_to_virt(uint64_t phys)
{
    return (void *)(uintptr_t)(phys + VMM_HHDM_BASE);
}

/* Only for pointers into the direct map. A kernel-image address is converted
 * by subtracting KERNEL_VMA_OFFSET instead; vmm_translate() works for both. */
static inline uint64_t virt_to_phys(const void *virt)
{
    return (uint64_t)(uintptr_t)virt - VMM_HHDM_BASE;
}

/* Builds the kernel's page tables, loads them into CR3, and enables NX and
 * write protection. Must run after pmm_init(), whose pages the tables are
 * made of. bi is the direct-map pointer kernel_main already uses. */
void vmm_init(const boot_info_t *bi);

/* One 4 KiB page. A 2 MiB page already covering virt is split first. Both
 * addresses must be page aligned. Halts on WRITE|EXEC, and on running out of
 * memory for a table page - neither is something a caller could recover
 * from. */
void vmm_map_page(uint64_t virt, uint64_t phys, uint64_t flags);

/* Removes the mapping for virt, if any, and flushes it from the TLB. Does not
 * free the physical page: the mapping does not own it. */
void vmm_unmap_page(uint64_t virt);

/* The physical address virt translates to, offset included, through 4 KiB
 * and 2 MiB pages alike. Returns 0 if virt is not mapped - 0 is unambiguous
 * because physical page 0 is never mapped anywhere. */
uint64_t vmm_translate(uint64_t virt);

/* Makes [phys, phys + size) reachable through the direct map and returns the
 * pointer for phys. Pages already mapped are left as they are. For MMIO pass
 * VMM_WRITE | VMM_NOCACHE; for firmware tables 0 (read only) is enough. */
void *vmm_map_phys(uint64_t phys, uint64_t size, uint64_t flags);

/* Maps a fresh page, writes through it, reads the write back through the
 * direct map, unmaps and checks the translation is gone. Halts on any
 * mismatch. */
void vmm_self_test(void);

/* -- address spaces, for processes ------------------------------------------------
 *
 * A process's PML4: its own lower half, the kernel's upper half - the same
 * tables, so a change the kernel makes there is seen in every space (every
 * upper-half PML4 entry is made at boot for that reason). Spaces are named
 * by their PML4's physical address; 0 is the kernel's own. */
uint64_t vmm_space_new(void);
void     vmm_space_free(uint64_t space);   /* its pages and tables */
void     vmm_space_activate(uint64_t space);
uint64_t vmm_kernel_space(void); /* the kernel's PML4, physical */
/* A user page, mapped in space; 0 on success. */
int      vmm_space_map(uint64_t space, uint64_t virt, uint64_t phys, uint64_t flags);
/* The physical address behind a user address: 0 if it is not mapped for the
 * user, or not writable and write is asked. */
uint64_t vmm_space_translate(uint64_t space, uint64_t virt, int write);
/* A user page taken out of space, not freed: its physical address, or 0 if
 * none was mapped there. For pages the kernel lent the program, which
 * vmm_space_free() must not give back as the program's. Other CPUs may
 * still hold the old translation: only for a space no CPU runs in ring 3,
 * or pages that stay valid while they might. */
uint64_t vmm_space_unmap(uint64_t space, uint64_t virt);

#endif /* NYRF_VMM_H */
