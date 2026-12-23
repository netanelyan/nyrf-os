/* ACPI table discovery. See include/kernel/acpi.h for what is looked up and
 * why. */

#include <kernel/acpi.h>
#include <kernel/serial.h>

#include <stddef.h>

/* The Root System Description Pointer (ACPI 6.5, section 5.2.5).
 *
 * Version 1 is the first 20 bytes, with its own checksum. ACPI 2.0 appended
 * the rest - including a 64-bit pointer to the XSDT - and a second checksum
 * over the whole structure. Both are checked, because a firmware that gets
 * one right and the other wrong is exactly the kind of thing that exists. */
typedef struct {
    char     signature[8];      /* "RSD PTR ", trailing space included */
    uint8_t  checksum;          /* over the first 20 bytes */
    char     oem_id[6];
    uint8_t  revision;          /* 0 = ACPI 1.0, 2 = ACPI 2.0 or later */
    uint32_t rsdt_address;
    uint32_t length;            /* 2.0+: of this structure */
    uint64_t xsdt_address;      /* 2.0+ */
    uint8_t  extended_checksum; /* 2.0+: over `length` bytes */
    uint8_t  reserved[3];
} __attribute__((packed)) rsdp_t;

_Static_assert(sizeof(rsdp_t) == 36, "the ACPI 2.0 RSDP is 36 bytes");
_Static_assert(offsetof(rsdp_t, length) == 20, "the 1.0 part of the RSDP is 20 bytes");

/* The root table: an XSDT (64-bit entries) when the firmware offers one, the
 * RSDT (32-bit entries) otherwise. Both are a header followed by an array of
 * physical addresses, and differ only in the width of each element. */
static const acpi_header_t *root;
static int                  root_is_xsdt;
static uint32_t             root_entries;

static int checksum_ok(const void *table, uint64_t length)
{
    const uint8_t *p   = table;
    uint8_t        sum = 0;

    for (uint64_t i = 0; i < length; i++) {
        sum = (uint8_t)(sum + p[i]);
    }
    return sum == 0;
}

static int signature_is(const char *have, const char *want, int n)
{
    for (int i = 0; i < n; i++) {
        if (have[i] != want[i]) {
            return 0;
        }
    }
    return 1;
}

/* Unaligned little-endian reads. ACPI structures are packed with no regard
 * for alignment - the XSDT's 8-byte entries start at offset 36, for example -
 * and __builtin_memcpy of a fixed size compiles to a single mov, which x86
 * performs unaligned without complaint. Going through a byte pointer keeps
 * the compiler from assuming an alignment the data does not have. */
static uint16_t read16(const uint8_t *p) { uint16_t v; __builtin_memcpy(&v, p, 2); return v; }
static uint32_t read32(const uint8_t *p) { uint32_t v; __builtin_memcpy(&v, p, 4); return v; }
static uint64_t read64(const uint8_t *p) { uint64_t v; __builtin_memcpy(&v, p, 8); return v; }

static uint64_t root_entry(uint32_t i)
{
    const uint8_t *entries = (const uint8_t *)root + sizeof(acpi_header_t);
    return root_is_xsdt ? read64(entries + (uint64_t)i * 8)
                        : read32(entries + (uint64_t)i * 4);
}

int acpi_init(uint64_t rsdp_phys)
{
    if (rsdp_phys == 0) {
        serial_puts("[acpi]  no RSDP in boot_info\n");
        return 0;
    }

    const rsdp_t *rsdp = (const rsdp_t *)(uintptr_t)rsdp_phys;

    if (!signature_is(rsdp->signature, "RSD PTR ", 8) || !checksum_ok(rsdp, 20)) {
        serial_printf("[acpi]  RSDP at %x is not valid\n", rsdp_phys);
        return 0;
    }

    if (rsdp->revision >= 2 && rsdp->xsdt_address != 0 &&
        checksum_ok(rsdp, rsdp->length)) {
        root         = (const acpi_header_t *)(uintptr_t)rsdp->xsdt_address;
        root_is_xsdt = 1;
    } else {
        root         = (const acpi_header_t *)(uintptr_t)rsdp->rsdt_address;
        root_is_xsdt = 0;
    }

    if (!checksum_ok(root, root->length)) {
        serial_printf("[acpi]  root table at %x fails its checksum\n",
                      (uint64_t)(uintptr_t)root);
        root = NULL;
        return 0;
    }

    root_entries = (root->length - (uint32_t)sizeof(acpi_header_t)) /
                   (root_is_xsdt ? 8u : 4u);

    serial_printf("[acpi]  RSDP rev %u, %s at %x, %u tables:",
                  (uint64_t)rsdp->revision, root_is_xsdt ? "XSDT" : "RSDT",
                  (uint64_t)(uintptr_t)root, (uint64_t)root_entries);
    for (uint32_t i = 0; i < root_entries; i++) {
        const acpi_header_t *h = (const acpi_header_t *)(uintptr_t)root_entry(i);
        serial_printf(" %c%c%c%c", h->signature[0], h->signature[1],
                      h->signature[2], h->signature[3]);
    }
    serial_puts("\n");
    return 1;
}

const acpi_header_t *acpi_find_table(const char signature[4])
{
    if (root == NULL) {
        return NULL;
    }
    for (uint32_t i = 0; i < root_entries; i++) {
        const acpi_header_t *h = (const acpi_header_t *)(uintptr_t)root_entry(i);
        if (signature_is(h->signature, signature, 4)) {
            if (checksum_ok(h, h->length)) {
                return h;
            }
            serial_printf("[acpi]  %c%c%c%c fails its checksum, skipped\n",
                          signature[0], signature[1], signature[2], signature[3]);
        }
    }
    return NULL;
}

/* MADT entry types this kernel reads (ACPI 6.5, section 5.2.12). */
#define MADT_LOCAL_APIC          0
#define MADT_IO_APIC             1
#define MADT_SOURCE_OVERRIDE     2
#define MADT_LOCAL_APIC_OVERRIDE 5
#define MADT_LOCAL_X2APIC        9

/* After the common header the MADT has two fixed fields - the 32-bit local
 * APIC address and the flags - and then a run of variable-length entries,
 * each starting with a type byte and a length byte. */
#define MADT_FIXED_SIZE (sizeof(acpi_header_t) + 8)

int acpi_parse_madt(acpi_madt_info_t *out)
{
    const acpi_header_t *madt = acpi_find_table("APIC");
    if (madt == NULL) {
        return 0;
    }

    const uint8_t *base = (const uint8_t *)madt;

    *out = (acpi_madt_info_t){0};
    out->lapic_phys = read32(base + sizeof(acpi_header_t));
    out->flags      = read32(base + sizeof(acpi_header_t) + 4);
    for (int irq = 0; irq < 16; irq++) {
        out->isa_gsi[irq] = (uint32_t)irq;
    }

    for (uint32_t off = MADT_FIXED_SIZE; off + 2 <= madt->length;) {
        const uint8_t *e    = base + off;
        const uint8_t  type = e[0];
        const uint8_t  len  = e[1];

        /* A zero length would loop forever on the same entry. */
        if (len < 2 || off + len > madt->length) {
            serial_printf("[acpi]  malformed MADT entry at offset %u\n", (uint64_t)off);
            break;
        }

        switch (type) {
        case MADT_LOCAL_APIC:
            /* flags bit 0: enabled; bit 1: can be brought online later. */
            if (read32(e + 4) & 0x3) {
                out->cpu_count++;
            }
            break;
        case MADT_LOCAL_X2APIC:
            if (read32(e + 8) & 0x3) {
                out->cpu_count++;
            }
            break;
        case MADT_IO_APIC:
            if (out->ioapic_phys == 0) {
                out->ioapic_id       = e[2];
                out->ioapic_phys     = read32(e + 4);
                out->ioapic_gsi_base = read32(e + 8);
            }
            break;
        case MADT_SOURCE_OVERRIDE:
            /* bus 0 is ISA, the only bus overrides are defined for. */
            if (e[2] == 0 && e[3] < 16) {
                out->isa_gsi[e[3]]   = read32(e + 4);
                out->isa_flags[e[3]] = read16(e + 8);
            }
            break;
        case MADT_LOCAL_APIC_OVERRIDE:
            out->lapic_phys = read64(e + 4);
            break;
        default:
            break;
        }
        off += len;
    }

    serial_printf("[acpi]  MADT: LAPIC %x, IO APIC %x (id %u, GSI base %u), %u CPU(s)%s\n",
                  out->lapic_phys, out->ioapic_phys, (uint64_t)out->ioapic_id,
                  (uint64_t)out->ioapic_gsi_base, (uint64_t)out->cpu_count,
                  (out->flags & ACPI_MADT_PCAT_COMPAT) ? ", 8259s present" : "");
    for (int irq = 0; irq < 16; irq++) {
        if (out->isa_gsi[irq] != (uint32_t)irq || out->isa_flags[irq] != 0) {
            serial_printf("[acpi]  override: ISA IRQ %u -> GSI %u, flags %x\n",
                          (uint64_t)irq, (uint64_t)out->isa_gsi[irq],
                          (uint64_t)out->isa_flags[irq]);
        }
    }
    return 1;
}
