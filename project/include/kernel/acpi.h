/* ACPI table discovery - how the kernel finds out which interrupt controllers
 * and timers this machine has, and where they are.
 *
 * The firmware describes the hardware in a tree of tables rooted at the RSDP,
 * whose address the bootloader collected from the UEFI configuration table and
 * passed in boot_info_t. POC 2 needs two of them:
 *
 *   MADT ("APIC")   the local APIC address, the IO APIC address, and the
 *                   overrides that say which IO APIC pin each ISA IRQ is
 *                   actually wired to
 *   HPET ("HPET")   where the High Precision Event Timer lives - the
 *                   reference the LAPIC timer and the TSC are calibrated
 *                   against
 *
 * Path: RSDP -> XSDT (or RSDT on ACPI 1.0) -> an array of table pointers ->
 * match the 4-byte signature. Every table starts with the same 36-byte header
 * and carries a checksum, which is verified before the table is trusted.
 *
 * The tables sit in ACPI reclaim/NVS memory below 4 GiB on every machine this
 * runs on, and the firmware's identity map is still live, so their physical
 * addresses are dereferenced directly.
 */
#ifndef NYRF_ACPI_H
#define NYRF_ACPI_H

#include <stdint.h>

/* The header every ACPI table begins with (ACPI 6.5, section 5.2.6). */
typedef struct {
    char     signature[4];
    uint32_t length;        /* of the whole table, header included */
    uint8_t  revision;
    uint8_t  checksum;      /* all `length` bytes sum to zero mod 256 */
    char     oem_id[6];
    char     oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed)) acpi_header_t;

_Static_assert(sizeof(acpi_header_t) == 36, "the ACPI table header is 36 bytes");

/* What POC 2 needs out of the MADT, flattened. One IO APIC is supported -
 * every machine this targets has one, and a second would carry only PCI
 * interrupts this kernel does not use. */
typedef struct {
    uint64_t lapic_phys;       /* local APIC MMIO base, after any override */
    uint32_t flags;            /* bit 0: PC-AT compatible, i.e. 8259s present */
    uint32_t cpu_count;        /* enabled processors; informational for now */
    uint64_t ioapic_phys;      /* 0 if the table listed none */
    uint32_t ioapic_gsi_base;  /* first global system interrupt it handles */
    uint8_t  ioapic_id;

    /* ISA IRQ n is wired to global system interrupt isa_gsi[n], with the
     * MPS polarity/trigger flags in isa_flags[n]. Identity and 0 ("bus
     * default": active high, edge) unless an override entry says otherwise.
     * On QEMU, for example, IRQ 0 is on GSI 2. */
    uint32_t isa_gsi[16];
    uint16_t isa_flags[16];
} acpi_madt_info_t;

#define ACPI_MADT_PCAT_COMPAT 0x1

/* Validates the RSDP and the root table it points to, and logs every table
 * found. Returns 0 if there is no usable root; the kernel cannot bring up
 * interrupts without one. */
int acpi_init(uint64_t rsdp_phys);

/* The first table whose signature matches and whose checksum is valid, or
 * NULL. Only meaningful after a successful acpi_init(). */
const acpi_header_t *acpi_find_table(const char signature[4]);

/* Fills *out from the MADT. Returns 0 if there is no MADT. */
int acpi_parse_madt(acpi_madt_info_t *out);

#endif /* NYRF_ACPI_H */
