/* HPET main counter. See include/kernel/hpet.h for why the kernel wants it. */

#include <kernel/hpet.h>
#include <kernel/acpi.h>
#include <kernel/cpu.h>
#include <kernel/serial.h>

#include <stddef.h>

/* The ACPI HPET table (IA-PC HPET specification 1.0a, section 3.2.4): the
 * common header, then the hardware ID, then a Generic Address Structure
 * saying where the registers are. */
typedef struct {
    acpi_header_t header;
    uint32_t      event_timer_block_id;
    uint8_t       address_space;  /* 0 = system memory, the only one supported */
    uint8_t       register_width;
    uint8_t       register_offset;
    uint8_t       reserved;
    uint64_t      address;
    uint8_t       hpet_number;
    uint16_t      minimum_tick;
    uint8_t       page_protection;
} __attribute__((packed)) acpi_hpet_t;

_Static_assert(offsetof(acpi_hpet_t, address) == 44, "the HPET base sits at offset 44");

#define HPET_REG_CAPABILITIES 0x000
#define HPET_REG_CONFIG       0x010
#define HPET_REG_COUNTER      0x0F0

/* Capabilities: the top half is the period; bit 13 says whether the counter
 * is 64 bits wide or only 32. */
#define CAP_COUNT_SIZE_64 (1ULL << 13)

/* Configuration: bit 0 starts the main counter; bit 1 is "legacy
 * replacement", which would steal IRQ 0 and IRQ 8 for HPET timers 0 and 1. It
 * is kept off - nothing here wants those interrupts. */
#define CFG_ENABLE        (1ULL << 0)
#define CFG_LEGACY_ROUTE  (1ULL << 1)

/* The spec caps the period at 100 ns (10 MHz minimum). Anything larger, or
 * zero, means the registers are not what we think they are. */
#define HPET_MAX_PERIOD_FS 100000000ULL

static uint64_t hpet_base;
static uint64_t period_fs;
static int      counter_is_64bit;

int hpet_init(void)
{
    const acpi_hpet_t *table = (const acpi_hpet_t *)acpi_find_table("HPET");
    if (table == NULL) {
        serial_puts("[hpet]  no HPET table\n");
        return 0;
    }
    if (table->address_space != 0 || table->address == 0) {
        serial_puts("[hpet]  HPET is not memory-mapped; not supported\n");
        return 0;
    }

    hpet_base = table->address;

    const uint64_t caps = mmio_read64(hpet_base + HPET_REG_CAPABILITIES);
    period_fs           = caps >> 32;
    counter_is_64bit    = (caps & CAP_COUNT_SIZE_64) != 0;

    if (period_fs == 0 || period_fs > HPET_MAX_PERIOD_FS) {
        serial_printf("[hpet]  implausible period %u fs, ignoring the HPET\n", period_fs);
        return 0;
    }

    uint64_t config = mmio_read64(hpet_base + HPET_REG_CONFIG);
    config &= ~CFG_LEGACY_ROUTE;
    config |= CFG_ENABLE;
    mmio_write64(hpet_base + HPET_REG_CONFIG, config);

    /* 10^15 fs per second, so this is the frequency in Hz. The kHz figure is
     * printed because the log has no decimal point. */
    serial_printf("[hpet]  base %x, period %u fs (%u kHz), %s counter, running\n",
                  hpet_base, period_fs, 1000000000000ULL / period_fs,
                  counter_is_64bit ? "64-bit" : "32-bit");
    return 1;
}

uint64_t hpet_read(void)
{
    return mmio_read64(hpet_base + HPET_REG_COUNTER);
}

uint64_t hpet_elapsed(uint64_t start, uint64_t end)
{
    /* Unsigned subtraction already wraps correctly at 64 bits. A 32-bit
     * counter reads back with a zero top half, so its wrap has to be undone
     * at 32 bits instead. At 100 MHz that wrap is 43 seconds away, far beyond
     * any interval measured with this. */
    const uint64_t delta = end - start;
    return counter_is_64bit ? delta : (delta & 0xFFFFFFFFULL);
}

uint64_t hpet_period_fs(void)
{
    return period_fs;
}
