/* HPET driver: find it, start it, read it. See include/kernel/hpet.h. */

#include <kernel/hpet.h>
#include <kernel/acpi.h>
#include <kernel/vmm.h>
#include <kernel/serial.h>

#include <stddef.h>

/* The ACPI "HPET" table. Only the address matters here; everything else about
 * the device is read from its own registers. Packed, because the 64-bit
 * address sits at offset 44. */
typedef struct {
    uint8_t  header[36];       /* the header every ACPI table starts with   */
    uint32_t block_id;
    uint8_t  address_space;    /* 0 = memory mapped, the only kind we drive */
    uint8_t  register_width;
    uint8_t  register_offset;
    uint8_t  reserved;
    uint64_t address;
    uint8_t  number;
    uint16_t min_tick;
    uint8_t  page_protection;
} __attribute__((packed)) hpet_table_t;

_Static_assert(sizeof(hpet_table_t) == 56, "the ACPI HPET table is 56 bytes");
_Static_assert(offsetof(hpet_table_t, address) == 44, "the HPET address sits at offset 44");

/* Register offsets. Each is 64 bits wide and read here as 32-bit halves. */
#define HPET_CAPS    0x000 /* low half of the capabilities */
#define HPET_PERIOD  0x004 /* high half of the capabilities: femtoseconds per count */
#define HPET_CONFIG  0x010
#define HPET_COUNTER 0x0F0

#define CAPS_COUNT_64 (1u << 13) /* the counter has 64 bits, not 32 */

#define CONFIG_ENABLE (1u << 0)
#define CONFIG_LEGACY (1u << 1) /* take over IRQ 0 and IRQ 8 */

/* The specification's limit: 100 ns per count, i.e. at least 10 MHz. */
#define PERIOD_MAX_FS 100000000u

static volatile uint8_t *regs;
static uint64_t          period_fs;
static int               wide;    /* a 64-bit counter */
static int               present; /* hpet_init() succeeded */

static uint32_t reg_read(uint32_t reg)
{
    return *(volatile uint32_t *)(regs + reg);
}

int hpet_init(void)
{
    const hpet_table_t *table = acpi_find_table("HPET");
    if (table == NULL || table->address_space != 0 || table->address == 0) {
        serial_puts("[hpet]  no usable HPET table\n");
        return -1;
    }

    const uint64_t phys = table->address;
    regs      = vmm_map_phys(phys, 1024, VMM_WRITE | VMM_NOCACHE);
    period_fs = reg_read(HPET_PERIOD);
    if (period_fs == 0 || period_fs > PERIOD_MAX_FS) {
        serial_printf("[hpet]  impossible period: %u fs\n", period_fs);
        return -1;
    }

    /* Counter on, legacy routing off. With legacy routing the HPET would raise
     * the old PIT and RTC interrupts, which nothing here handles. */
    const uint32_t config = reg_read(HPET_CONFIG);
    *(volatile uint32_t *)(regs + HPET_CONFIG) = (config & ~CONFIG_LEGACY) | CONFIG_ENABLE;

    /* A counter that does not move would hang the calibration loops, which
     * wait for it. A thousand reads take far longer than one count. */
    const uint32_t start = hpet_read();
    for (int i = 0; i < 1000 && hpet_read() == start; i++) {
    }
    if (hpet_read() == start) {
        serial_puts("[hpet]  the counter is not running\n");
        return -1;
    }

    wide    = (reg_read(HPET_CAPS) & CAPS_COUNT_64) != 0;
    present = 1;
    serial_printf("[hpet]  at %x, %u Hz, %u-bit counter\n", phys, 1000000000000000ULL / period_fs,
                  (uint64_t)(wide ? 64 : 32));
    return 0;
}

int hpet_present(void)
{
    return present;
}

uint64_t hpet_period_fs(void)
{
    return period_fs;
}

uint64_t hpet_read64(void)
{
    if (!wide) {
        return hpet_read();
    }
    /* Two 32-bit halves, which can tear when the low half wraps between the
     * reads: read the high half before and after, and again if it moved. It
     * moves once every 43 seconds, so the loop almost never runs twice. */
    uint32_t hi, lo;
    do {
        hi = reg_read(HPET_COUNTER + 4);
        lo = reg_read(HPET_COUNTER);
    } while (reg_read(HPET_COUNTER + 4) != hi);
    return ((uint64_t)hi << 32) | lo;
}

uint32_t hpet_read(void)
{
    return reg_read(HPET_COUNTER);
}

uint64_t hpet_elapsed_ns(uint32_t start)
{
    /* At most 2^32 * 10^8, which fits in 64 bits. */
    return (uint64_t)(uint32_t)(hpet_read() - start) * period_fs / 1000000;
}
