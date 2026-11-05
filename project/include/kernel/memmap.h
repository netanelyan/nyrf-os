/* Reading the UEFI memory map from inside the kernel.
 *
 * Moved out of kernel/mm/pmm.c once a second reader appeared: the virtual
 * memory manager walks the same map to decide which physical ranges belong
 * in the direct map.
 *
 * The kernel never includes uefi.h (see bootinfo.h), so the descriptor is
 * declared again here, field for field, from the UEFI 2.10 spec section 7.2.
 */
#ifndef NYRF_MEMMAP_H
#define NYRF_MEMMAP_H

#include <bootinfo.h>
#include <kernel/vmm.h>

#include <stddef.h>
#include <stdint.h>

/* EFI_MEMORY_DESCRIPTOR. Not packed, on purpose: the spec layout has 4 bytes
 * of padding after type, which natural alignment reproduces. The asserts pin
 * that down.
 *
 * Never index an array of these. The firmware's descriptors are desc_size
 * apart (48 on OVMF), and desc_size is allowed to be larger than this struct -
 * memmap_entry() does the walk. */
typedef struct {
    uint32_t type;
    uint32_t pad;
    uint64_t phys_start;
    uint64_t virt_start;
    uint64_t num_pages;
    uint64_t attribute;
} efi_mem_desc_t;

_Static_assert(offsetof(efi_mem_desc_t, phys_start) == 8, "PhysicalStart at 8");
_Static_assert(offsetof(efi_mem_desc_t, num_pages) == 24, "NumberOfPages at 24");
_Static_assert(sizeof(efi_mem_desc_t) == 40, "EFI_MEMORY_DESCRIPTOR is 40 bytes");

/* EFI_MEMORY_TYPE values, fixed by the spec. The full list is in uefi.h. */
#define EFI_RESERVED_MEMORY      0
#define EFI_LOADER_CODE          1
#define EFI_LOADER_DATA          2
#define EFI_BOOT_SERVICES_CODE   3
#define EFI_BOOT_SERVICES_DATA   4
#define EFI_RUNTIME_SERVICES_CODE 5
#define EFI_RUNTIME_SERVICES_DATA 6
#define EFI_CONVENTIONAL_MEMORY  7
#define EFI_UNUSABLE_MEMORY      8
#define EFI_ACPI_RECLAIM_MEMORY  9
#define EFI_ACPI_MEMORY_NVS      10

static inline uint64_t memmap_count(const boot_info_t *bi)
{
    return bi->mmap_size / bi->desc_size;
}

/* bi->mmap_ptr is the physical address the bootloader recorded; the map is
 * read through the direct map like every other physical structure. Byte
 * arithmetic in desc_size steps, never sizeof. */
static inline const efi_mem_desc_t *memmap_entry(const boot_info_t *bi, uint64_t i)
{
    return (const efi_mem_desc_t *)phys_to_virt(bi->mmap_ptr + i * bi->desc_size);
}

#endif /* NYRF_MEMMAP_H */
