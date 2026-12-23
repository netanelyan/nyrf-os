/* IO APIC - the programmable wiring between device interrupt lines and
 * vectors. See include/kernel/apic.h. */

#include <kernel/apic.h>
#include <kernel/cpu.h>
#include <kernel/serial.h>

/* The IO APIC exposes only two registers in memory: an index (IOREGSEL) and a
 * data window (IOWIN). Every real register is reached by writing its number
 * to the first and then reading or writing the second.
 *
 * That makes every access two steps, and the pair is not atomic: anything
 * that touched the IO APIC between them would redirect the second step. Here
 * that cannot happen - it is only programmed during boot, with interrupts
 * off, from one core. */
#define IOREGSEL 0x00
#define IOWIN    0x10

#define IOAPIC_REG_VERSION 0x01

/* Redirection entry for pin n: 64 bits, as two registers. */
#define IOAPIC_REDTBL_LO(n) (0x10 + 2 * (n))
#define IOAPIC_REDTBL_HI(n) (0x11 + 2 * (n))

/* Low half of a redirection entry. Delivery mode (bits 8-10) is left 0,
 * "fixed", and destination mode (bit 11) 0, "physical": deliver this exact
 * vector to the one APIC whose ID is in the high half. */
#define RED_ACTIVE_LOW (1u << 13)
#define RED_LEVEL      (1u << 15)
#define RED_MASKED     (1u << 16)

/* MPS INTI flags, as the MADT override carries them: two bits of polarity,
 * two of trigger mode. 0 in either means "whatever the bus does", and the
 * ISA bus is active high and edge triggered. */
#define MPS_POLARITY_MASK   0x3
#define MPS_POLARITY_LOW    0x3
#define MPS_TRIGGER_SHIFT   2
#define MPS_TRIGGER_MASK    0x3
#define MPS_TRIGGER_LEVEL   0x3

static uint64_t         ioapic_base;
static uint32_t         ioapic_pins;
static acpi_madt_info_t madt; /* a copy: the overrides are consulted later */

static uint32_t ioapic_read(uint32_t reg)
{
    mmio_write32(ioapic_base + IOREGSEL, reg);
    return mmio_read32(ioapic_base + IOWIN);
}

static void ioapic_write(uint32_t reg, uint32_t value)
{
    mmio_write32(ioapic_base + IOREGSEL, reg);
    mmio_write32(ioapic_base + IOWIN, value);
}

void ioapic_init(const acpi_madt_info_t *info)
{
    madt        = *info;
    ioapic_base = madt.ioapic_phys;

    if (ioapic_base == 0) {
        serial_puts("[ioapic] none in the MADT; device interrupts unavailable\n");
        return;
    }

    /* Bits 16-23 of the version register: index of the highest pin. */
    ioapic_pins = ((ioapic_read(IOAPIC_REG_VERSION) >> 16) & 0xFF) + 1;

    /* Mask everything, whatever the firmware left behind. Pins are then
     * opened one at a time, by the driver that owns the device. */
    for (uint32_t pin = 0; pin < ioapic_pins; pin++) {
        ioapic_write(IOAPIC_REDTBL_LO(pin), RED_MASKED);
        ioapic_write(IOAPIC_REDTBL_HI(pin), 0);
    }

    serial_printf("[ioapic] base %x, %u pins (GSI %u-%u), all masked\n",
                  ioapic_base, (uint64_t)ioapic_pins, (uint64_t)madt.ioapic_gsi_base,
                  (uint64_t)(madt.ioapic_gsi_base + ioapic_pins - 1));
}

void ioapic_route_isa(uint8_t irq, uint8_t vector, uint32_t dest)
{
    if (ioapic_base == 0 || irq >= 16) {
        return;
    }

    const uint32_t gsi   = madt.isa_gsi[irq];
    const uint16_t flags = madt.isa_flags[irq];

    if (gsi < madt.ioapic_gsi_base || gsi - madt.ioapic_gsi_base >= ioapic_pins) {
        serial_printf("[ioapic] ISA IRQ %u is GSI %u, outside this IO APIC\n",
                      (uint64_t)irq, (uint64_t)gsi);
        return;
    }
    const uint32_t pin = gsi - madt.ioapic_gsi_base;

    const int active_low = (flags & MPS_POLARITY_MASK) == MPS_POLARITY_LOW;
    const int level      = ((flags >> MPS_TRIGGER_SHIFT) & MPS_TRIGGER_MASK) == MPS_TRIGGER_LEVEL;

    uint32_t low = vector;
    if (active_low) {
        low |= RED_ACTIVE_LOW;
    }
    if (level) {
        low |= RED_LEVEL;
    }

    /* Destination first, then the low half - which carries the mask bit, so
     * the pin goes live only once the whole entry is correct. */
    ioapic_write(IOAPIC_REDTBL_HI(pin), dest << 24);
    ioapic_write(IOAPIC_REDTBL_LO(pin), low);

    serial_printf("[ioapic] ISA IRQ %u -> pin %u -> vector %x on APIC %u (%s, %s)\n",
                  (uint64_t)irq, (uint64_t)pin, (uint64_t)vector, (uint64_t)dest,
                  level ? "level" : "edge", active_low ? "active low" : "active high");
}
