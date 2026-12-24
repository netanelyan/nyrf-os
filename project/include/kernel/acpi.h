/* ACPI table discovery - just enough to find the interrupt controllers.
 *
 * The bootloader collected the RSDP from the firmware's configuration table
 * (section 1.1, stage 2); from it the kernel follows RSDP -> XSDT -> each
 * table, looking for the MADT, whose signature is "APIC". The MADT is the
 * firmware's list of interrupt controllers: one Local APIC per CPU, the IO
 * APICs, and the overrides that say which legacy IRQ is wired to which IO
 * APIC input.
 *
 * Nothing here programs any hardware. acpi_init() reads and validates the
 * tables and copies what it found into acpi_madt, so that later layers - the
 * Local APIC now, the IO APIC and SMP later - never parse ACPI themselves.
 *
 * The tables live in EfiACPIReclaimMemory or EfiACPIMemoryNVS and are read
 * through the direct map. They are never written.
 */
#ifndef NYRF_ACPI_H
#define NYRF_ACPI_H

#include <stdint.h>

/* Fixed sizes rather than allocation: acpi_init() runs before anything
 * depends on the heap, and these are generous for the machines this kernel
 * targets. Entries beyond them are counted but not stored. */
#define ACPI_MAX_CPUS      32
#define ACPI_MAX_IOAPICS   4
#define ACPI_MAX_OVERRIDES 16

typedef struct {
    uint8_t  id;        /* the IO APIC's own ID                             */
    uint32_t address;   /* physical base of its MMIO registers              */
    uint32_t gsi_base;  /* first global system interrupt it handles         */
} acpi_ioapic_t;

/* "Legacy IRQ source is actually wired to global interrupt gsi." The classic
 * one is the PIT: IRQ 0 arrives on IO APIC input 2. */
typedef struct {
    uint8_t  source;    /* ISA IRQ number                                    */
    uint32_t gsi;
    uint16_t flags;     /* polarity bits 0-1, trigger mode bits 2-3          */
} acpi_override_t;

typedef struct {
    uint64_t        lapic_address;  /* physical; type 5 entry wins if present */
    int             has_8259;       /* MADT flag PCAT_COMPAT: legacy PICs exist */

    uint32_t        cpu_count;      /* enabled or online-capable Local APICs  */
    uint8_t         cpu_apic_id[ACPI_MAX_CPUS];

    uint32_t        ioapic_count;
    acpi_ioapic_t   ioapic[ACPI_MAX_IOAPICS];

    uint32_t        override_count;
    acpi_override_t override[ACPI_MAX_OVERRIDES];
} acpi_madt_t;

/* Filled by acpi_init(). Zeroed if there was no usable MADT. */
extern acpi_madt_t acpi_madt;

/* Validates the RSDP and the root table, then parses the MADT. rsdp_phys is
 * boot_info_t.rsdp. Returns 0 on success; on failure the reason is in the log
 * and acpi_madt stays zero. Not fatal by itself - it is the caller that
 * decides whether a missing MADT is survivable. */
int acpi_init(uint64_t rsdp_phys);

/* A table by its four-character signature, already checksum-validated, or
 * NULL. For the HPET table the timer step will need. Valid after acpi_init(). */
const void *acpi_find_table(const char *signature);
const void *acpi_find_table_nth(const char *signature, int nth);
/* The DSDT, through the FADT; NULL without one. Its AML is not run here -
 * only searched, by the drivers that need a name or a resource from it. */
const void *acpi_dsdt(void);

/* ACPI S5, soft off. Returns only if it did not work. */
int acpi_poweroff(void);

#endif /* NYRF_ACPI_H */
