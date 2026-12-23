/* nyrf OS kernel - POC 2: clock, scheduler, terminal.
 *
 * POC 1 proved the handoff: our bootloader, our kernel, pixels on the screen.
 * The project tree then added descriptor tables and a physical memory
 * manager. POC 2 builds the layer the whole project is judged on, on top of
 * those:
 *
 *   clock      the HPET as a ruler, the TSC and the LAPIC timer calibrated
 *              against it, and a 1 kHz tick whose every interval is measured
 *   scheduler  preemptive, 32 priority levels, next task chosen in constant
 *              time, switches made by swapping one interrupt frame for another
 *   terminal   a text console in the framebuffer, keyboard and serial input,
 *              and a shell that exposes the other two and measures them
 *
 * The order below is dictated by dependencies, and each step says what it
 * needs. The short version: tables, then memory, then ACPI (to find the
 * hardware), then the interrupt controllers, then the clock (which needs the
 * APIC), then the screen, then the scheduler and its first tasks - and
 * interrupts are enabled exactly once, at the very end.
 *
 * Interrupts stay disabled from _start until sched_start(). Everything before
 * it runs as straight-line polled code, which is what makes calibration
 * honest - nothing can interrupt a measurement window - and means no handler
 * can fire before the thing it touches exists.
 */

#include <bootinfo.h>
#include <kernel/serial.h>

#include <stddef.h>
#include <kernel/acpi.h>
#include <kernel/apic.h>
#include <kernel/clock.h>
#include <kernel/cpu.h>
#include <kernel/gdt.h>
#include <kernel/idt.h>
#include <kernel/input.h>
#include <kernel/pic.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/shell.h>
#include <kernel/terminal.h>

/* Deliberate fault, to prove the exception path actually runs.
 *
 *   0   off - normal boot
 *   1   divide by zero              -> #DE, vector 0,  no error code
 *   2   write to an unmapped address -> #PF, vector 14, error code and CR2
 *
 * Not a vector number, because 0 is a real vector and would collide with
 * "off". The two cases are chosen to exercise both stub shapes - one pushes a
 * dummy error code, the other does not - which is the part most likely to be
 * wrong and the hardest to spot by reading.
 *
 * Case 2 is not the obvious null-pointer write, because that would probably
 * not fault: UEFI leaves paging on with low memory identity-mapped, page zero
 * included, so *(uint32_t *)0 = x quietly succeeds on most firmware and would
 * look like a handler that never ran. An address far above any real mapping is
 * unambiguous.
 *
 * Overridable from the build, so proving it does not mean editing the file:
 *   make run-fat KERNEL_CFLAGS_EXTRA=-DNYRF_TEST_FAULT=2
 */
#ifndef NYRF_TEST_FAULT
#define NYRF_TEST_FAULT 0
#endif

__attribute__((noreturn)) static void boot_fatal(const char *why)
{
    serial_panic(); /* the queued output, then this, straight to the wire */
    serial_printf("[kern]  FATAL: %s\n", why);
    cpu_halt_forever();
}

/* Called from _start with bi already in RDI. Never returns: the code at the
 * bottom of this function becomes the idle task. */
void kernel_main(boot_info_t *bi)
{
    /* The TSC counts from power-on, so this is how long the firmware and the
     * bootloader took - in cycles, since the TSC's rate is not known until
     * clock_init() has measured it. */
    const uint64_t entry_tsc = rdtsc();

    /* Re-initialised rather than inherited: the kernel cannot assume the
     * bootloader left the UART in any particular state, and serial_init is
     * cheap and idempotent. */
    serial_init();
    serial_puts("\n[kern]  nyrf OS kernel reached (POC 2)\n");

    /* Our own GDT and IDT first, so that any fault from here on is a register
     * dump rather than a silent reset. They depend on nothing in bi. */
    gdt_init();
    idt_init();

#if NYRF_TEST_FAULT == 1
    /* The div has to be written in asm. In C, dividing by zero is undefined
     * behaviour, so the compiler may assume the divisor is never zero - and
     * clang does: even through volatile, it turns 1 / x into a compare and a
     * cmov and emits no divide instruction at all. */
    serial_puts("[kern]  provoking a divide by zero\n");
    __asm__ __volatile__("xorl %%ecx, %%ecx\n\t"
                         "movl $1, %%eax\n\t"
                         "xorl %%edx, %%edx\n\t"
                         "divl %%ecx"
                         ::: "eax", "ecx", "edx");
#elif NYRF_TEST_FAULT == 2
    serial_puts("[kern]  provoking a write to an unmapped address\n");
    *(volatile uint32_t *)0x0000400000000000ULL = 0xDEADBEEF;
#endif

    /* Everything after this line trusts bi, so this is the moment to check
     * that it is ours. */
    if (bi == NULL || bi->magic != NYRF_BOOTINFO_MAGIC) {
        boot_fatal("bad BootInfo magic");
    }

    pmm_init(bi);
    pmm_self_test();

    /* -- finding the hardware ---------------------------------------------
     *
     * The RSDP the bootloader collected leads to the MADT (where the APICs
     * are, and how the ISA IRQs are wired to them) and the HPET table. */
    if (!acpi_init(bi->rsdp)) {
        boot_fatal("no usable ACPI tables");
    }
    acpi_madt_info_t madt;
    if (!acpi_parse_madt(&madt)) {
        boot_fatal("no MADT: cannot find the interrupt controllers");
    }

    /* -- interrupt controllers --------------------------------------------
     *
     * The 8259 out, the local APIC and IO APIC in. In that order, so there is
     * never a moment with two controllers able to deliver the same IRQ. */
    pic_disable();
    lapic_init(madt.lapic_phys);
    ioapic_init(&madt);

    /* -- the clock --------------------------------------------------------
     *
     * Calibration polls the HPET with interrupts off for about 50 ms. */
    clock_init();
    serial_printf("[kern]  kernel entered %u ms after power-on (by the TSC)\n",
                  clock_cycles_to_ns(entry_tsc) / 1000000);

    /* -- the screen -------------------------------------------------------
     *
     * From here the framebuffer belongs to the terminal. Nothing draws on it
     * until the shell runs, but clearing it now means the firmware's last
     * frame is gone before anything else can appear. */
    term_init(bi);

    /* -- the scheduler and its first tasks --------------------------------
     *
     * sched_init() turns this very context into the idle task. Then the
     * input devices claim their vectors and unmask their pins - safe because
     * interrupts are still off at the CPU - and the shell is created. */
    sched_init();
    ps2kbd_init();
    ps2mouse_init((int)bi->width, (int)bi->height);
    serial_input_init();

    /* From here, serial output is queued and written by a task of its own,
     * so nothing that prints - the shell above all - waits for the wire. */
    serial_tx_start();

    if (sched_spawn("shell", PRIO_SHELL, shell_main, NULL) < 0) {
        boot_fatal("could not create the shell");
    }

    /* Last, so the first tick interval is not inflated by the setup above:
     * the periodic timer is armed immediately before interrupts open. */
    clock_start();

    serial_puts("[kern]  POC 2 up, entering the scheduler\n");
    sched_start();

    /* The idle task. Runs whenever no other task is ready, and does nothing
     * but wait for the next interrupt.
     *
     * sti and hlt as a pair is the one race-free way to sleep: sti takes
     * effect only after the following instruction, so an interrupt cannot
     * slip in between enabling and halting and leave the CPU asleep with
     * work to do. */
    for (;;) {
        __asm__ __volatile__("sti; hlt");
    }
}
