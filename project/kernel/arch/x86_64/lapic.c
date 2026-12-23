/* Local APIC - enable, acknowledge, and the timer. See include/kernel/apic.h
 * for where it sits in the interrupt path. */

#include <kernel/apic.h>
#include <kernel/cpu.h>
#include <kernel/idt.h>
#include <kernel/serial.h>

/* IA32_APIC_BASE: where the registers are, and two mode bits.
 *
 *   bit 8    this core is the bootstrap processor
 *   bit 10   x2APIC mode: registers are MSRs, the MMIO window is disabled
 *   bit 11   the APIC is globally enabled
 *   12-51    physical base of the 4 KiB register window (xAPIC mode) */
#define IA32_APIC_BASE      0x1B
#define APIC_BASE_BSP       (1ULL << 8)
#define APIC_BASE_X2APIC    (1ULL << 10)
#define APIC_BASE_ENABLE    (1ULL << 11)
#define APIC_BASE_ADDR_MASK 0x000FFFFFFFFFF000ULL

/* In x2APIC mode, register offset R becomes MSR 0x800 + R/16. The layout
 * survives intact; only the access method changes. */
#define X2APIC_MSR_BASE 0x800

/* Register offsets (Intel SDM vol. 3A, table 11-1). Each register is 32 bits
 * in a 16-byte slot. */
#define REG_ID         0x020
#define REG_VERSION    0x030
#define REG_TPR        0x080 /* task priority: block vectors at or below it */
#define REG_EOI        0x0B0
#define REG_SVR        0x0F0 /* spurious vector + the software enable bit */
#define REG_ISR0       0x100 /* in-service bitmap, 8 registers, 0x100-0x170 */
#define REG_LVT_TIMER  0x320
#define REG_LVT_LINT0  0x350
#define REG_LVT_ERROR  0x370
#define REG_TIMER_INIT 0x380
#define REG_TIMER_CUR  0x390
#define REG_TIMER_DIV  0x3E0

#define SVR_SOFTWARE_ENABLE (1u << 8)
#define LVT_MASKED          (1u << 16)
#define LVT_TIMER_PERIODIC  (1u << 17)

/* The divide configuration encoding is not the divisor: bits 0, 1 and 3 hold
 * a code, and 0b0011 means divide by 16. */
#define TIMER_DIV_16 0x3

_Static_assert(LAPIC_TIMER_DIVIDE == 16, "TIMER_DIV_16 encodes the divisor apic.h publishes");

static uint64_t lapic_base;
static int      x2apic_mode;

static uint32_t lapic_read(uint32_t reg)
{
    if (x2apic_mode) {
        return (uint32_t)rdmsr(X2APIC_MSR_BASE + (reg >> 4));
    }
    return mmio_read32(lapic_base + reg);
}

static void lapic_write(uint32_t reg, uint32_t value)
{
    if (x2apic_mode) {
        wrmsr(X2APIC_MSR_BASE + (reg >> 4), value);
    } else {
        mmio_write32(lapic_base + reg, value);
    }
}

static uint32_t spurious_count;

/* A spurious interrupt is the APIC withdrawing an interrupt it had already
 * started to deliver, because its priority was masked in the meantime. The
 * CPU still takes the vector, but nothing is in service - so this handler
 * must not EOI. It only counts. */
static void spurious_handler(interrupt_frame_t *frame)
{
    (void)frame;
    spurious_count++;
}

void lapic_init(uint64_t madt_phys)
{
    uint64_t msr = rdmsr(IA32_APIC_BASE);

    if (!(msr & APIC_BASE_ENABLE)) {
        msr |= APIC_BASE_ENABLE;
        wrmsr(IA32_APIC_BASE, msr);
    }
    x2apic_mode = (msr & APIC_BASE_X2APIC) != 0;
    lapic_base  = msr & APIC_BASE_ADDR_MASK;

    /* Accept every priority class. A TPR left raised by the firmware would
     * silently hold back every vector at or below it. */
    lapic_write(REG_TPR, 0);

    /* Masked until clock.c programs them: the timer, LINT0, and the error
     * interrupt. LINT0 is where the 8259 PIC reaches the CPU in "virtual
     * wire" mode, so masking it is the second, independent wall between the
     * legacy controller and the CPU (pic_disable() is the first). LINT1 is
     * the NMI line and is left as the firmware configured it. */
    lapic_write(REG_LVT_TIMER, LVT_MASKED);
    lapic_write(REG_TIMER_INIT, 0);
    lapic_write(REG_TIMER_DIV, TIMER_DIV_16);
    lapic_write(REG_LVT_LINT0, LVT_MASKED);
    lapic_write(REG_LVT_ERROR, LVT_MASKED);

    /* The software enable bit lives in the spurious-vector register, so
     * enabling the APIC and naming the spurious vector are one write. */
    idt_register(IDT_VECTOR_SPURIOUS, spurious_handler);
    lapic_write(REG_SVR, SVR_SOFTWARE_ENABLE | IDT_VECTOR_SPURIOUS);

    /* If the firmware took an interrupt and never acknowledged it before
     * ExitBootServices, its in-service bit is still set - and blocks every
     * vector of the same or lower priority until it is cleared. Each EOI
     * retires the highest one, so EOI until the in-service bitmap is empty.
     * The bound is the number of vectors; it exits after zero rounds on any
     * well-behaved firmware. */
    uint32_t retired = 0;
    for (int round = 0; round < 256; round++) {
        uint32_t any = 0;
        for (uint32_t i = 0; i < 8; i++) {
            any |= lapic_read(REG_ISR0 + i * 0x10);
        }
        if (any == 0) {
            break;
        }
        lapic_eoi();
        retired++;
    }

    const uint32_t version = lapic_read(REG_VERSION);
    serial_printf("[lapic] %s mode, base %x (MADT says %x), id %u, version %x, %u LVT entries\n",
                  x2apic_mode ? "x2APIC" : "xAPIC", lapic_base, madt_phys,
                  (uint64_t)lapic_id(), (uint64_t)(version & 0xFF),
                  (uint64_t)(((version >> 16) & 0xFF) + 1));
    if (retired != 0) {
        serial_printf("[lapic] retired %u interrupt(s) left in service by the firmware\n",
                      (uint64_t)retired);
    }
}

void lapic_eoi(void)
{
    lapic_write(REG_EOI, 0);
}

uint32_t lapic_spurious_count(void)
{
    return spurious_count;
}

uint32_t lapic_id(void)
{
    /* xAPIC keeps an 8-bit ID in the top byte; x2APIC widened it to the
     * whole register. */
    const uint32_t id = lapic_read(REG_ID);
    return x2apic_mode ? id : (id >> 24);
}

void lapic_timer_oneshot(uint32_t count)
{
    /* Masked: the counter runs and reaches zero, but nothing is delivered.
     * The vector is filled in anyway so the LVT never holds a vector below
     * 16, which the APIC treats as an illegal-vector error. */
    lapic_write(REG_LVT_TIMER, LVT_MASKED | IDT_VECTOR_TIMER);
    lapic_write(REG_TIMER_INIT, count); /* writing the count starts it */
}

uint32_t lapic_timer_current(void)
{
    return lapic_read(REG_TIMER_CUR);
}

void lapic_timer_periodic(uint8_t vector, uint32_t count)
{
    /* Mode and vector first, count last: the write to the initial count is
     * what starts the timer, so everything it depends on must already be in
     * place. */
    lapic_write(REG_LVT_TIMER, LVT_TIMER_PERIODIC | vector);
    lapic_write(REG_TIMER_INIT, count);
}

void lapic_timer_stop(void)
{
    lapic_write(REG_LVT_TIMER, LVT_MASKED | IDT_VECTOR_TIMER);
    lapic_write(REG_TIMER_INIT, 0);
}
