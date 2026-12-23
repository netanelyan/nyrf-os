/* Local APIC bring-up. See include/kernel/lapic.h. */

#include <kernel/lapic.h>
#include <kernel/idt.h>
#include <kernel/vmm.h>
#include <kernel/cpu.h>
#include <kernel/serial.h>

/* Register offsets into the 4 KiB MMIO page. Every register is 32 bits wide
 * and sits on a 16-byte boundary; the gaps are reserved. */
#define LAPIC_ID        0x020
#define LAPIC_VERSION   0x030
#define LAPIC_TPR       0x080 /* task priority: vectors at or below are held */
#define LAPIC_EOI       0x0B0
#define LAPIC_SVR       0x0F0 /* spurious vector + the software enable bit   */
#define LAPIC_ISR       0x100 /* in service, eight registers of 32 bits      */
#define LAPIC_ESR       0x280 /* error status                                */
#define LAPIC_ICR_LOW   0x300 /* interrupt command: sending IPIs             */
#define LAPIC_ICR_HIGH  0x310
#define LAPIC_LVT_TIMER 0x320
#define LAPIC_LVT_LINT0 0x350
#define LAPIC_LVT_ERROR 0x370
#define LAPIC_TIMER_INITIAL 0x380 /* writing it starts the count           */
#define LAPIC_TIMER_CURRENT 0x390
#define LAPIC_TIMER_DIVIDE  0x3E0

#define SVR_ENABLE        (1u << 8)
#define LVT_MASKED        (1u << 16)
#define LVT_PERIODIC      (1u << 17) /* timer only: reload at zero        */
#define TIMER_DIVIDE_BY_1 0xB        /* the encoding is not the divisor   */
#define ICR_PENDING       (1u << 12) /* delivery status: not yet accepted */
#define ICR_DEST_SELF     (1u << 18) /* shorthand 01: this CPU only       */

#define APIC_BASE_ENABLE  (1ULL << 11)
#define APIC_BASE_X2APIC  (1ULL << 10)
#define APIC_BASE_ADDR    0x000FFFFFFFFFF000ULL

static volatile uint8_t *regs;

static uint32_t lapic_read(uint32_t reg)
{
    return *(volatile uint32_t *)(regs + reg);
}

static void lapic_write(uint32_t reg, uint32_t value)
{
    *(volatile uint32_t *)(regs + reg) = value;
}

void lapic_eoi(void)
{
    /* Any value works; the write is the signal. */
    lapic_write(LAPIC_EOI, 0);
}

uint32_t lapic_id(void)
{
    return lapic_read(LAPIC_ID) >> 24;
}

/* Delivered when the APIC raised an interrupt and then found nothing left to
 * deliver - the APIC's version of the PIC's glitch. It never sets an
 * in-service bit, so there is nothing to EOI, and sending one would retire a
 * real interrupt instead. */
static volatile uint32_t spurious;

static void spurious_handler(interrupt_frame_t *frame)
{
    (void)frame;
    spurious++;
}

uint32_t lapic_spurious_count(void)
{
    return spurious;
}

/* The APIC records what went wrong - an illegal vector, a send that was not
 * accepted - in the error status register. Writing it first latches the
 * current errors into it for reading; that write-then-read is the documented
 * protocol, not a mistake. */
static void error_handler(interrupt_frame_t *frame)
{
    (void)frame;
    lapic_write(LAPIC_ESR, 0);
    serial_printf("[apic]  error interrupt, ESR=%x\n", (uint64_t)lapic_read(LAPIC_ESR));
    lapic_eoi();
}

void lapic_init(uint64_t madt_address)
{
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    if (!(d & (1u << 9))) {
        serial_puts("[apic]  FATAL: this CPU has no Local APIC\n");
        cpu_halt_forever();
    }

    uint64_t msr = rdmsr(MSR_APIC_BASE);

    /* In x2APIC mode the MMIO page is switched off and the registers are
     * MSRs instead. Firmware does not normally hand over in that mode, and
     * leaving it requires disabling the APIC entirely, so this kernel simply
     * refuses rather than writing to a page that ignores it. */
    if (msr & APIC_BASE_X2APIC) {
        serial_puts("[apic]  FATAL: firmware left the APIC in x2APIC mode\n");
        cpu_halt_forever();
    }

    /* The global enable. Usually already on - firmware uses the APIC too -
     * but if it is off, the software enable below does nothing. */
    if (!(msr & APIC_BASE_ENABLE)) {
        msr |= APIC_BASE_ENABLE;
        wrmsr(MSR_APIC_BASE, msr);
    }

    const uint64_t base = msr & APIC_BASE_ADDR;
    if (madt_address != 0 && madt_address != base) {
        serial_printf("[apic]  note: MADT says %x, MSR says %x - using the MSR\n",
                      madt_address, base);
    }

    regs = vmm_map_phys(base, 4096, VMM_WRITE | VMM_NOCACHE);

    idt_register_handler(LAPIC_VECTOR_SPURIOUS, spurious_handler);
    idt_register_handler(LAPIC_VECTOR_ERROR, error_handler);

    /* Accept every priority. */
    lapic_write(LAPIC_TPR, 0);

    /* The timer stays masked until the calibration step configures it.
     * LINT0 is where the 8259s would arrive in virtual-wire mode; they are
     * masked at the source as well, so this is belt and braces. LINT1 is left
     * as the firmware set it - it is the NMI line. */
    lapic_write(LAPIC_LVT_TIMER, LVT_MASKED);
    lapic_write(LAPIC_LVT_LINT0, LVT_MASKED);
    lapic_write(LAPIC_LVT_ERROR, LAPIC_VECTOR_ERROR);

    /* Clear any error latched before now - twice, because the first write
     * latches and the second clears what was latched. */
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_ESR, 0);

    /* The software enable, and the vector for spurious interrupts, in one
     * register. From this write on the APIC delivers interrupts. */
    lapic_write(LAPIC_SVR, SVR_ENABLE | LAPIC_VECTOR_SPURIOUS);

    /* Retire anything the firmware left in service. */
    lapic_eoi();

    const uint32_t version = lapic_read(LAPIC_VERSION);
    serial_printf("[apic]  Local APIC id=%u at %x (uncached), version %x, %u LVT entries\n",
                  (uint64_t)lapic_id(), base, (uint64_t)(version & 0xFF),
                  (uint64_t)(((version >> 16) & 0xFF) + 1));
    serial_printf("[apic]  enabled, spurious vector %x, timer masked\n",
                  (uint64_t)LAPIC_VECTOR_SPURIOUS);
}

static volatile uint64_t selftest_hits;

static void selftest_handler(interrupt_frame_t *frame)
{
    (void)frame;
    selftest_hits++;
    lapic_eoi();
}

void lapic_self_test(void)
{
    idt_register_handler(LAPIC_VECTOR_SELFTEST, selftest_handler);
    selftest_hits = 0;

    /* High half first: writing the low half is what sends. With the "self"
     * shorthand the destination field is ignored, but zeroing it costs one
     * write and removes a question. */
    lapic_write(LAPIC_ICR_HIGH, 0);
    lapic_write(LAPIC_ICR_LOW, ICR_DEST_SELF | LAPIC_VECTOR_SELFTEST);

    while (lapic_read(LAPIC_ICR_LOW) & ICR_PENDING) {
        __asm__ __volatile__("pause");
    }

    /* The interrupt is now pending in the APIC, held back only by IF. sti
     * takes effect after the following instruction, so the loop gives it a
     * window; the bound means a lost interrupt fails the test instead of
     * hanging the boot. */
    __asm__ __volatile__("sti");
    for (uint32_t spin = 0; spin < 10000000 && selftest_hits == 0; spin++) {
        __asm__ __volatile__("pause");
    }
    __asm__ __volatile__("cli");

    idt_register_handler(LAPIC_VECTOR_SELFTEST, NULL);

    /* The in-service bit for the vector: register vector / 32, bit vector % 32.
     * Clear means the EOI reached the APIC. */
    const uint32_t isr = lapic_read(LAPIC_ISR + (LAPIC_VECTOR_SELFTEST / 32) * 0x10);
    const int in_service = (isr >> (LAPIC_VECTOR_SELFTEST % 32)) & 1;

    if (selftest_hits != 1 || in_service) {
        serial_printf("[apic]  FATAL: self-IPI test: %u deliveries, in service=%u\n",
                      selftest_hits, (uint64_t)in_service);
        cpu_halt_forever();
    }
    serial_printf("[apic]  self-test: IPI on vector %x delivered, handled, EOI'd, iretq returned\n",
                  (uint64_t)LAPIC_VECTOR_SELFTEST);
}

/* -- the timer ---------------------------------------------------------------
 *
 * A 32-bit counter that runs down from whatever is written to the initial
 * count register. The divisor in front of it is set to 1 everywhere: dividing
 * only throws away resolution, and the undivided clock still fits a 32-bit
 * count for any period this kernel needs. */

void lapic_timer_count_start(void)
{
    lapic_write(LAPIC_TIMER_DIVIDE, TIMER_DIVIDE_BY_1);
    lapic_write(LAPIC_LVT_TIMER, LVT_MASKED);
    lapic_write(LAPIC_TIMER_INITIAL, UINT32_MAX);
}

uint32_t lapic_timer_count(void)
{
    /* The initial count reads back as written. Both registers are inside the
     * core, so these are not bus accesses. */
    return lapic_read(LAPIC_TIMER_INITIAL) - lapic_read(LAPIC_TIMER_CURRENT);
}

/* TSC-deadline mode: the timer fires when the TSC reaches what was written
 * to IA32_TSC_DEADLINE, once. The fence is the SDM's: the LVT write has to be
 * done before the deadline is. */
void lapic_timer_deadline(uint8_t vector)
{
    lapic_write(LAPIC_LVT_TIMER, (2u << 17) | vector);
    __asm__ __volatile__("mfence" ::: "memory");
}

void lapic_timer_start(uint8_t vector, uint32_t count)
{
    /* The vector before the count: the write to the initial count register is
     * what starts the timer, so everything it needs has to be in place. */
    lapic_write(LAPIC_TIMER_DIVIDE, TIMER_DIVIDE_BY_1);
    lapic_write(LAPIC_LVT_TIMER, LVT_PERIODIC | vector);
    lapic_write(LAPIC_TIMER_INITIAL, count);
}

void lapic_init_ap(void)
{
    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_LVT_TIMER, LVT_MASKED);
    lapic_write(LAPIC_LVT_LINT0, LVT_MASKED);
    lapic_write(LAPIC_LVT_ERROR, LAPIC_VECTOR_ERROR);
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_SVR, SVR_ENABLE | LAPIC_VECTOR_SPURIOUS);
    lapic_eoi();
}

void lapic_send_ipi(uint32_t apic_id, uint32_t low)
{
    /* The two halves of the command register in one go: an interrupt between
     * them that sent an IPI of its own would leave this one aimed wrong. */
    const uint64_t flags = irq_save();
    while (lapic_read(LAPIC_ICR_LOW) & ICR_PENDING) {
        cpu_pause();
    }
    lapic_write(LAPIC_ICR_HIGH, apic_id << 24);
    lapic_write(LAPIC_ICR_LOW, low);
    while (lapic_read(LAPIC_ICR_LOW) & ICR_PENDING) {
        cpu_pause();
    }
    irq_restore(flags);
}
