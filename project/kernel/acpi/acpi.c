/* ACPI table discovery and MADT parsing. See include/kernel/acpi.h. */

#include <kernel/acpi.h>
#include <kernel/cpu.h>
#include <kernel/vmm.h>
#include <kernel/serial.h>

#include <stddef.h>

/* Root System Description Pointer. The first 20 bytes are ACPI 1.0; revision
 * 2 and later append the 64-bit XSDT address and a checksum over the whole
 * 36 bytes. Packed, because the firmware lays it out without padding and the
 * 64-bit field sits at offset 24 only by luck. */
typedef struct {
    char     signature[8];   /* "RSD PTR " - with the trailing space        */
    uint8_t  checksum;       /* the first 20 bytes sum to 0                 */
    char     oem_id[6];
    uint8_t  revision;       /* 0 for ACPI 1.0, 2 for 2.0 and later         */
    uint32_t rsdt_address;
    uint32_t length;         /* 2.0+: of this structure                     */
    uint64_t xsdt_address;   /* 2.0+                                        */
    uint8_t  ext_checksum;   /* 2.0+: all 36 bytes sum to 0                 */
    uint8_t  reserved[3];
} __attribute__((packed)) rsdp_t;

_Static_assert(sizeof(rsdp_t) == 36, "the ACPI 2.0 RSDP is 36 bytes");

/* The header every other table starts with. */
typedef struct {
    char     signature[4];
    uint32_t length;         /* of the whole table, header included         */
    uint8_t  revision;
    uint8_t  checksum;       /* all 'length' bytes sum to 0                 */
    char     oem_id[6];
    char     oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed)) sdt_header_t;

_Static_assert(sizeof(sdt_header_t) == 36, "the ACPI table header is 36 bytes");

/* The MADT: the header, two fields, then variable-length entries to the end
 * of the table. Each entry starts with a type byte and its own length. */
typedef struct {
    sdt_header_t header;
    uint32_t     lapic_address;
    uint32_t     flags;      /* bit 0: PCAT_COMPAT, dual 8259s present      */
} __attribute__((packed)) madt_t;

typedef struct {
    uint8_t type;
    uint8_t length;
} __attribute__((packed)) madt_entry_t;

#define MADT_LOCAL_APIC          0
#define MADT_IO_APIC             1
#define MADT_INTERRUPT_OVERRIDE  2
#define MADT_LOCAL_APIC_NMI      4
#define MADT_LAPIC_ADDR_OVERRIDE 5

typedef struct {
    madt_entry_t h;
    uint8_t      acpi_processor_id;
    uint8_t      apic_id;
    uint32_t     flags;      /* bit 0 enabled, bit 1 online capable         */
} __attribute__((packed)) madt_lapic_t;

typedef struct {
    madt_entry_t h;
    uint8_t      id;
    uint8_t      reserved;
    uint32_t     address;
    uint32_t     gsi_base;
} __attribute__((packed)) madt_ioapic_t;

typedef struct {
    madt_entry_t h;
    uint8_t      bus;        /* always 0, ISA                               */
    uint8_t      source;
    uint32_t     gsi;
    uint16_t     flags;
} __attribute__((packed)) madt_override_t;

typedef struct {
    madt_entry_t h;
    uint16_t     reserved;
    uint64_t     address;
} __attribute__((packed)) madt_lapic_override_t;

acpi_madt_t acpi_madt;

/* The root table and the width of its entries: 8 bytes for the XSDT, 4 for
 * the ACPI 1.0 RSDT. Kept for acpi_find_table(). */
static const sdt_header_t *root;
static uint32_t            root_entry_size;

static int checksum_ok(const void *p, uint64_t len)
{
    const uint8_t *b   = p;
    uint8_t        sum = 0;

    for (uint64_t i = 0; i < len; i++) {
        sum += b[i];
    }
    return sum == 0;
}

/* Makes a table reachable and returns it. Two steps, because the length is
 * inside the table: map the header, read the length, map the rest. ACPI
 * memory is normally in the direct map already and vmm_map_phys() leaves
 * those pages alone; it matters on firmware that puts a table in a reserved
 * range instead. Read only - nothing here writes firmware memory. */
static const sdt_header_t *map_table(uint64_t phys)
{
    const sdt_header_t *h = vmm_map_phys(phys, sizeof(sdt_header_t), 0);
    vmm_map_phys(phys, h->length, 0);
    return h;
}

static int sig_is(const char *a, const char *b)
{
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

/* Entry i of the root table. Read a byte at a time: XSDT entries are 8 bytes
 * wide but start at offset 36, so they are not 8-byte aligned. */
static uint64_t root_entry(uint32_t i)
{
    const uint8_t *p = (const uint8_t *)root + sizeof(sdt_header_t) + i * root_entry_size;
    uint64_t       v = 0;

    for (uint32_t b = 0; b < root_entry_size; b++) {
        v |= (uint64_t)p[b] << (8 * b);
    }
    return v;
}

static uint32_t root_entries(void)
{
    return (root->length - (uint32_t)sizeof(sdt_header_t)) / root_entry_size;
}

const void *acpi_find_table(const char *signature)
{
    if (root == NULL) {
        return NULL;
    }
    for (uint32_t i = 0; i < root_entries(); i++) {
        const sdt_header_t *h = map_table(root_entry(i));
        if (sig_is(h->signature, signature) && checksum_ok(h, h->length)) {
            return h;
        }
    }
    return NULL;
}

/* The nth table with a signature, from 0: for the SSDTs, of which there
 * are many. */
const void *acpi_find_table_nth(const char *signature, int nth)
{
    if (root == NULL) {
        return NULL;
    }
    for (uint32_t i = 0; i < root_entries(); i++) {
        const sdt_header_t *h = map_table(root_entry(i));
        if (sig_is(h->signature, signature) && checksum_ok(h, h->length) && nth-- == 0) {
            return h;
        }
    }
    return NULL;
}

/* The DSDT is named by the FADT, not the root table: its 64-bit address
 * if the FADT is long enough to have one, else the 32-bit one. */
const void *acpi_dsdt(void)
{
    const uint8_t *fadt = acpi_find_table("FACP");
    if (fadt == NULL) {
        return NULL;
    }
    const sdt_header_t *fh   = (const sdt_header_t *)(const void *)fadt;
    uint64_t            dsdt = *(const uint32_t *)(const void *)(fadt + 40);
    if (fh->length >= 148) {
        uint64_t x = 0;
        for (int b = 0; b < 8; b++) {
            x |= (uint64_t)fadt[140 + b] << (8 * b);
        }
        dsdt = x != 0 ? x : dsdt;
    }
    if (dsdt == 0) {
        return NULL;
    }
    const sdt_header_t *d = map_table(dsdt);
    return sig_is(d->signature, "DSDT") ? d : NULL;
}

static void parse_madt(const madt_t *madt)
{
    acpi_madt.lapic_address = madt->lapic_address;
    acpi_madt.has_8259      = madt->flags & 1;

    const uint8_t *p   = (const uint8_t *)madt + sizeof(madt_t);
    const uint8_t *end = (const uint8_t *)madt + madt->header.length;

    while (p + sizeof(madt_entry_t) <= end) {
        const madt_entry_t *e = (const madt_entry_t *)p;

        /* A zero length would loop forever on a corrupt table, and one that
         * runs past the end would read beyond it. */
        if (e->length < sizeof(madt_entry_t) || p + e->length > end) {
            serial_printf("[acpi]  MADT entry at offset %u is malformed, stopping\n",
                          (uint64_t)(p - (const uint8_t *)madt));
            break;
        }

        switch (e->type) {
        case MADT_LOCAL_APIC: {
            const madt_lapic_t *l = (const madt_lapic_t *)e;
            /* Disabled and not online-capable means the firmware listed a
             * socket with nothing in it. */
            if (l->flags & 3) {
                if (acpi_madt.cpu_count < ACPI_MAX_CPUS) {
                    acpi_madt.cpu_apic_id[acpi_madt.cpu_count] = l->apic_id;
                }
                acpi_madt.cpu_count++;
            }
            break;
        }
        case MADT_IO_APIC: {
            const madt_ioapic_t *io = (const madt_ioapic_t *)e;
            if (acpi_madt.ioapic_count < ACPI_MAX_IOAPICS) {
                acpi_ioapic_t *dst = &acpi_madt.ioapic[acpi_madt.ioapic_count];
                dst->id       = io->id;
                dst->address  = io->address;
                dst->gsi_base = io->gsi_base;
            }
            acpi_madt.ioapic_count++;
            break;
        }
        case MADT_INTERRUPT_OVERRIDE: {
            const madt_override_t *o = (const madt_override_t *)e;
            if (acpi_madt.override_count < ACPI_MAX_OVERRIDES) {
                acpi_override_t *dst = &acpi_madt.override[acpi_madt.override_count];
                dst->source = o->source;
                dst->gsi    = o->gsi;
                dst->flags  = o->flags;
            }
            acpi_madt.override_count++;
            break;
        }
        case MADT_LAPIC_ADDR_OVERRIDE:
            /* The 32-bit field in the header cannot express a Local APIC above
             * 4 GiB; this entry can, and takes precedence when present. */
            acpi_madt.lapic_address = ((const madt_lapic_override_t *)e)->address;
            break;
        default:
            /* NMI wiring (type 4), x2APIC entries and the rest matter for
             * SMP and are skipped until then. */
            break;
        }
        p += e->length;
    }
}

int acpi_init(uint64_t rsdp_phys)
{
    if (rsdp_phys == 0) {
        serial_puts("[acpi]  no RSDP from the bootloader\n");
        return -1;
    }

    const rsdp_t *rsdp = vmm_map_phys(rsdp_phys, sizeof(rsdp_t), 0);
    const char   *want = "RSD PTR ";
    for (int i = 0; i < 8; i++) {
        if (rsdp->signature[i] != want[i]) {
            serial_puts("[acpi]  RSDP signature mismatch\n");
            return -1;
        }
    }
    if (!checksum_ok(rsdp, 20)) {
        serial_puts("[acpi]  RSDP checksum bad\n");
        return -1;
    }

    /* Prefer the XSDT: 64-bit pointers, and the RSDT of a 2.0 firmware may
     * point at stale 1.0 copies of the tables. */
    if (rsdp->revision >= 2 && rsdp->xsdt_address != 0 && checksum_ok(rsdp, sizeof(rsdp_t))) {
        root            = map_table(rsdp->xsdt_address);
        root_entry_size = 8;
    } else {
        root            = map_table(rsdp->rsdt_address);
        root_entry_size = 4;
    }
    if (!checksum_ok(root, root->length)) {
        serial_printf("[acpi]  %c%c%c%c checksum bad\n", (int)root->signature[0],
                      (int)root->signature[1], (int)root->signature[2],
                      (int)root->signature[3]);
        root = NULL;
        return -1;
    }

    serial_printf("[acpi]  RSDP rev %u, %s at %x, %u tables:",
                  (uint64_t)rsdp->revision, root_entry_size == 8 ? "XSDT" : "RSDT",
                  root_entry_size == 8 ? rsdp->xsdt_address : (uint64_t)rsdp->rsdt_address,
                  (uint64_t)root_entries());
    for (uint32_t i = 0; i < root_entries(); i++) {
        const sdt_header_t *h = map_table(root_entry(i));
        serial_printf(" %c%c%c%c", (int)h->signature[0], (int)h->signature[1],
                      (int)h->signature[2], (int)h->signature[3]);
    }
    serial_puts("\n");

    const madt_t *madt = acpi_find_table("APIC");
    if (madt == NULL) {
        serial_puts("[acpi]  no valid MADT\n");
        return -1;
    }
    parse_madt(madt);

    serial_printf("[acpi]  MADT: LAPIC at %x, %u CPU(s), %u IO APIC(s), %u override(s), 8259 %s\n",
                  acpi_madt.lapic_address, (uint64_t)acpi_madt.cpu_count,
                  (uint64_t)acpi_madt.ioapic_count, (uint64_t)acpi_madt.override_count,
                  acpi_madt.has_8259 ? "present" : "absent");
    for (uint32_t i = 0; i < acpi_madt.ioapic_count && i < ACPI_MAX_IOAPICS; i++) {
        serial_printf("[acpi]    IO APIC id=%u at %x, GSI base %u\n",
                      (uint64_t)acpi_madt.ioapic[i].id, (uint64_t)acpi_madt.ioapic[i].address,
                      (uint64_t)acpi_madt.ioapic[i].gsi_base);
    }
    for (uint32_t i = 0; i < acpi_madt.override_count && i < ACPI_MAX_OVERRIDES; i++) {
        serial_printf("[acpi]    IRQ %u -> GSI %u, flags=%x\n",
                      (uint64_t)acpi_madt.override[i].source, (uint64_t)acpi_madt.override[i].gsi,
                      (uint64_t)acpi_madt.override[i].flags);
    }
    return 0;
}

/* -- switching off ---------------------------------------------------------- *
 *
 * ACPI's S5: the sleep type for "soft off" is in the DSDT, as AML - a name,
 * _S5_, with a package of values - and is written, with the enable bit, to
 * the PM1 control registers the FADT names. Finding _S5_ by its bytes is the
 * usual shortcut for an OS without an AML interpreter, and works on QEMU,
 * Bochs and most firmware. */
int acpi_poweroff(void)
{
    const uint8_t *fadt = acpi_find_table("FACP");
    if (fadt == NULL) {
        return -1;
    }
    const sdt_header_t *fh   = (const sdt_header_t *)(const void *)fadt;
    const uint32_t      pm1a = *(const uint32_t *)(const void *)(fadt + 64);
    const uint32_t      pm1b = *(const uint32_t *)(const void *)(fadt + 68);
    uint64_t            dsdt = *(const uint32_t *)(const void *)(fadt + 40);
    if (fh->length >= 148) {
        uint64_t x = 0;
        for (int b = 0; b < 8; b++) {
            x |= (uint64_t)fadt[140 + b] << (8 * b);
        }
        dsdt = x != 0 ? x : dsdt;
    }
    uint16_t slp_a = 0, slp_b = 0;
    if (dsdt != 0) {
        const sdt_header_t *d = map_table(dsdt);
        const uint8_t      *p = (const uint8_t *)(const void *)d;
        for (uint32_t i = sizeof(sdt_header_t); i + 8 < d->length; i++) {
            if (p[i] == '_' && p[i + 1] == 'S' && p[i + 2] == '5' && p[i + 3] == '_' &&
                (p[i - 1] == 0x08 || (p[i - 2] == 0x08 && p[i - 1] == 0x5C)) && p[i + 4] == 0x12) {
                const uint8_t *q = p + i + 5;
                q += ((*q & 0xC0) >> 6) + 2; /* the package's length, then its count */
                q += *q == 0x0A;              /* a byte prefix, if there is one */
                slp_a = (uint16_t)((*q++ & 7) << 10);
                q += *q == 0x0A;
                slp_b = (uint16_t)((*q & 7) << 10);
                break;
            }
        }
    }
    if (pm1a != 0) {
        outw((uint16_t)pm1a, (uint16_t)(slp_a | (1u << 13)));
    }
    if (pm1b != 0) {
        outw((uint16_t)pm1b, (uint16_t)(slp_b | (1u << 13)));
    }
    return -1; /* still here */
}
