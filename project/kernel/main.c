/* nyrf OS kernel - kernel_main, the order everything comes up in.
 *
 * It receives boot_info_t and brings up, in dependency order, features 2 and
 * 3 of the research document: our own GDT, TSS and IDT; the physical memory
 * manager; our own page tables with the kernel in the higher half; the heap;
 * the ACPI MADT; the legacy PICs silenced and the Local APIC enabled. Each
 * layer runs a self-test on every boot. After those come the calibrated tick
 * and its measurements, and the scheduler: features 4 and 7. Then the devices
 * a person uses it through - the IO APIC, the terminal on the framebuffer, the
 * keyboard, the mouse and the serial line - and the shell, nysh, which from
 * there on is how the machine is driven and measured (feature 6 and 7).
 *
 * POC 1's graded test pattern is still there to check a framebuffer by eye:
 * `pattern` in the shell draws it (term_test_pattern() in terminal.c).
 *
 * Serial logging is linked in as well. After ExitBootServices it is the only
 * output channel left, and without it a black screen cannot be told apart from
 * a kernel that was never reached.
 *
 * What is worth noticing is how little this file is allowed to assume. There
 * is no firmware to call, no memory it did not receive an address for, no libc
 * and no allocator. Every number it works from arrived in the struct.
 */

#include <bootinfo.h>
#include <kernel/serial.h>

#include <stddef.h>
#include <kernel/gdt.h>     /* next to the serial.h include */
#include <kernel/idt.h>
#include <kernel/pmm.h>
#include <kernel/vmm.h>
#include <kernel/heap.h>
#include <kernel/acpi.h>
#include <kernel/pic.h>
#include <kernel/lapic.h>
#include <kernel/hpet.h>
#include <kernel/histogram.h>
#include <kernel/usb.h>
#include <kernel/smp.h>
#include <kernel/timer.h>
#include <kernel/sched.h>
#include <kernel/cpu.h>
#include <kernel/ioapic.h>
#include <kernel/input.h>
#include <kernel/shell.h>
#include <kernel/terminal.h>
#include <kernel/nysh.h>
#include <kernel/vfs.h>
#include <kernel/gui.h>
#include <kernel/disk.h>
#include <kernel/sysvol.h>
#include <kernel/net.h>
#include <kernel/sound.h>
#include <kernel/proc.h>
#include <kernel/bootlog.h>
#include <kernel/iommu.h>
#include <kernel/i2c.h>
#include <kernel/claude.h>

/* Deliberate fault, to prove the exception path actually runs.
 *
 *   0   off - normal boot, to the shell
 *   1   divide by zero              -> #DE, vector 0,  no error code
 *   2   write to an unmapped address -> #PF, vector 14, error code and CR2
 *   3   write into kernel .text      -> #PF, error 0x3: present, write
 *   4   call into kernel .bss        -> #PF, error 0x11: present, fetch (NX)
 *   5   read through a null pointer  -> #PF, error 0x0, CR2 = 0
 *   6   overflow a task's stack      -> #DF, vector 8, on the IST stack
 *
 * Not a vector number, because 0 is a real vector and would collide with
 * "off". Cases 1 and 2 exercise both stub shapes - one pushes a dummy error
 * code, the other does not - which is the part most likely to be wrong and the
 * hardest to spot by reading. Cases 3 to 5 run after vmm_init() and prove the
 * page tables enforce what they claim: read-only code, non-executable data,
 * and no mapping at all at address 0. Case 5 could not work before our own
 * page tables: the firmware identity-maps page 0, so a null read used to
 * quietly succeed. Case 6 proves that the page below a task's stack is
 * unmapped, and that the double fault handler survives having no stack to be
 * called on.
 *
 * Overridable from the build, so proving it does not mean editing the file:
 *   make run-fat KERNEL_CFLAGS_EXTRA=-DNYRF_TEST_FAULT=2
 */
#ifndef NYRF_TEST_FAULT
#define NYRF_TEST_FAULT 0
#endif

#if NYRF_TEST_FAULT == 6
/* Would take 2^64 calls to end, and uses its frame after each one so that the
 * compiler cannot turn the recursion into a loop. */
static uint64_t overflow_stack(uint64_t depth)
{
    volatile uint64_t frame[32];
    frame[0] = depth;
    return (depth == UINT64_MAX) ? 0 : overflow_stack(depth + 1) + frame[0];
}

static void overflow_task(void *arg)
{
    (void)arg;
    (void)overflow_stack(0);
}
#endif

#if NYRF_TEST_FAULT == 4
/* Will hold a ret instruction: perfectly valid code, on a page mapped
 * read/write and non-executable. The byte is stored at runtime on purpose -
 * an initialised array that is never written is one clang promotes to a
 * constant and moves into .rodata, which would test the wrong page. */
static uint8_t data_code[16];
#endif

/* Called from _start with the physical address of boot_info_t in RDI. Never
 * returns. */
/* A step of the boot begun, said in the log and written to disk at once:
 * on a machine nyrf has not met, a boot that stops leaves a log that ends at
 * the step that stopped it. Nothing is written before the home is mounted,
 * nor ever on the development layout, which keeps no log. */
static void boot_step(const char *what)
{
    klog("[boot]  %s\n", what);
    bootlog_flush();
}

void kernel_main(boot_info_t *bi_phys)
{
    /* The TSC counts from power-on, so this is how long the firmware and the
     * bootloader took - converted once the TSC is calibrated, below. */
    const uint64_t entry_tsc = rdtsc();

    /* Re-initialised rather than inherited: the kernel cannot assume the
     * bootloader left the UART in any particular state, and serial_init is
     * cheap and idempotent. */
    serial_init();
    bootlog_init(); /* from here every line is also kept, for ~/.log */
    serial_puts("\n[kern]  nyrf OS kernel reached\n");

    /* Roadmap step 1: replace the firmware's GDT with our own, so that the
     * segment registers point at descriptors this kernel owns rather than at
     * ones sitting in memory the kernel is free to reclaim. Precondition for
     * an IDT, and through that for every interrupt.
     *
     * Placed before the BootInfo check on purpose: it depends on nothing in
     * bi, and it is worth doing even on the path where the kernel is about to
     * refuse to draw - a fault in that state should land somewhere defined. */
    gdt_init();             /* first thing after the kernel announces itself */

    /* Roadmap step 2: our own interrupt table, so that a fault becomes a
     * register dump on the serial line instead of a triple fault and a silent
     * reset. Immediately after the GDT because it depends on it twice - gates
     * name a code selector from it, and the TSS descriptor lives in it.
     *
     * Interrupts stay masked. Every vector gets a gate; the exceptions dump
     * and halt, and the rest are claimed below through
     * idt_register_handler(). */
    idt_init();

#if NYRF_TEST_FAULT == 1
    /* The div has to be written in asm. In C, dividing by zero is undefined
     * behaviour, so the compiler may assume the divisor is never zero - and
     * clang does: even through volatile, it turns 1 / x into a compare and a
     * cmov (1 / x is 1 for x == 1, -1 for x == -1, else 0) and emits no
     * divide instruction at all. The kernel then carries on and the handler
     * never runs. */
    serial_puts("[kern]  provoking a divide by zero\n");
    __asm__ __volatile__("xorl %%ecx, %%ecx\n\t"
                         "movl $1, %%eax\n\t"
                         "xorl %%edx, %%edx\n\t"
                         "divl %%ecx"
                         ::: "eax", "ecx", "edx");
#elif NYRF_TEST_FAULT == 2
    /* 2^46: canonical, so the CPU will try to translate it rather than
     * rejecting the address outright as a #GP, and far beyond anything the
     * firmware mapped - so the translation fails and we get the #PF we want,
     * with this address in CR2. */
    serial_puts("[kern]  provoking a write to an unmapped address\n");
    *(volatile uint32_t *)0x0000400000000000ULL = 0xDEADBEEF;
#endif

    /* The first thing worth proving about the handoff, and the reason magic
     * exists at all: that the pointer in RDI really is our struct. Everything
     * after this line treats bi as authoritative, so a wrong pointer caught
     * here is a clean stop, while one caught later is a wild write into video
     * memory - or into something that is not video memory.
     *
     * The bootloader passed a physical address. From here the kernel reaches
     * physical memory only through the direct map, so the pointer is moved
     * there first - the boot tables already provide it, and our own tables
     * will keep it at the same address. */
    if (bi_phys == NULL) {
        serial_puts("[kern]  null BootInfo, refusing to draw\n");
        cpu_halt_forever();
    }
    const boot_info_t *bi = phys_to_virt((uint64_t)(uintptr_t)bi_phys);
    if (bi->magic != NYRF_BOOTINFO_MAGIC) {
        serial_puts("[kern]  bad BootInfo magic, refusing to draw\n");
        cpu_halt_forever();
    }

    /* Roadmap step 3: take ownership of RAM. After the magic check rather
     * than with the descriptor tables above, because unlike them it reads bi
     * - and it trusts mmap_ptr enough to write a bitmap wherever the map says
     * there is free memory.
     *
     * The self-test runs on every boot: three allocations and three frees,
     * well under a millisecond, and make check then covers the allocator for
     * free. */
    pmm_init(bi);
    pmm_self_test();

    /* Roadmap step 4: our own page tables, built from PMM pages. After this
     * there is no identity map: the kernel runs at 0xFFFFFFFF80xxxxxx with
     * per-section permissions, and physical memory is reached through the
     * direct map only. */
    vmm_init(bi);
    vmm_self_test();

#if NYRF_TEST_FAULT == 3
    serial_puts("[kern]  provoking a write into kernel .text\n");
    *(volatile uint8_t *)(uintptr_t)&kernel_main = 0x90;
#elif NYRF_TEST_FAULT == 4
    serial_puts("[kern]  provoking an instruction fetch from kernel data\n");
    *(volatile uint8_t *)data_code = 0xC3;
    ((void (*)(void))(uintptr_t)data_code)();
#elif NYRF_TEST_FAULT == 5
    serial_puts("[kern]  provoking a null pointer read\n");
    (void)*(volatile uint64_t *)0;
#endif

    /* Small allocations on top of the PMM. Nothing uses it yet; the scheduler
     * will, for task structures and stacks. */
    heap_self_test();

    /* Feature 2, the interrupt controllers. After the VMM rather than with
     * the descriptor tables, because both steps need it: the ACPI tables are
     * read through the direct map, and the Local APIC's registers have to be
     * mapped uncached. A missing MADT is survivable - the Local APIC's
     * address comes from its MSR anyway - so it is reported, not fatal. */
    acpi_init(bi->rsdp);

    /* An IOMMU the firmware left on would put its own page tables between
     * every device and memory - tables in the boot services memory about
     * to be reused. Off, before any device is given an address. */
    iommu_init();

    /* Only now can boot services memory be handed to the PMM: the CPU has
     * stopped walking the firmware's page tables, and ACPI has been read in
     * case the firmware kept anything of it there. */
    pmm_reclaim_boot_memory(bi);

    pic_disable();
    lapic_init(acpi_madt.lapic_address);
    lapic_self_test();

    /* Roadmap step 5: the tick, and how punctual it is. The HPET is the
     * clock that states its own frequency. Without one the timer calibrates
     * against the PIT instead, whose frequency is a constant of the PC -
     * slower and coarser, but still a ruler (research document, decision 3;
     * tested with -machine q35,hpet=off). */
    if (hpet_init() != 0) {
        serial_puts("[kern]  no HPET: calibrating against the PIT\n");
    }
    hist_self_test();
    timer_init();
    serial_printf("[kern]  kernel entered %u ms after power-on (by the TSC)\n",
                  timer_cycles_to_ns(entry_tsc) / 1000000);

    /* The two self-tests that take time - a second of ticks, and a second of
     * tasks - timed, so that what the boot itself costs can be told apart. */
    const uint64_t tests_tsc = rdtsc();
    timer_self_test();

    /* From here on this function is a task like any other. */
    sched_init();
#if NYRF_TEST_FAULT == 6
    serial_puts("[kern]  provoking a stack overflow in a task\n");
    sched_create("overflow", overflow_task, NULL, SCHED_PRIO_HIGH);
#endif
    sched_self_test();
    serial_printf("[kern]  self-tests took %u ms\n", timer_cycles_to_ns(rdtsc() - tests_tsc) / 1000000);

    /* The filesystem: "/" in RAM, filled from the bootloader's initrd. */
    vfs_init(bi->initrd_ptr, bi->initrd_size);

    /* The disks and their partitions; the system partition on /system, when
     * nyrf was installed and booted from one; then the home directory as it
     * was left, if a disk keeps it. */
    sysvol_init(bi);
    if (sysvol_missing()) {
        /* Booted from a USB stick: its disk shows itself only once the USB
         * controller is up and the stick answers - a second or two. The
         * home is beside the system, so it waits for that too. */
        usb_init();
        for (int seen = 0, k = 0; sysvol_missing() && k < 8; k++) {
            seen = usbstore_wait(seen, 1000);
            sysvol_retry();
        }
    }
    persist_init();
    bootlog_start(); /* the log so far, and from now on, into ~/.log/boot-N.log */
    const int safe = bi->boot_magic == NYRF_BOOT_MAGIC && (bi->boot_flags & NYRF_BOOT_SAFE);
    if (safe) {
        klog("[kern]  safe mode: one CPU; no sound, touchpad or RTL8168 drivers\n");
    }
    /* The folders a home has - on a disk kept from before they were thought of, too. */
    vfs_mkdir_p(NYSH_HOME "/Music", NULL);
    vfs_mkdir_p(NYSH_HOME "/Downloads", NULL);
    /* An API key left in the home's root from Windows, as claude-key.txt,
     * goes where Claude keeps it, and the plain file goes. */
    claude_key_import(NULL, 0);
    timer_zone_load();
    boot_step("net");
    net_init_cards(!safe);
    boot_step("sound");
    if (!safe) {
        sound_init();
    }
    sched_fpu_boot();
    boot_step("usb");
    usb_init();
    boot_step("i2c");
    if (!safe) {
        i2c_init(); /* the touchpad, looked for by a task after boot */
    }
    proc_init();

    /* The other CPUs, as workers for programs (smp.h). */
    boot_step("smp");
    if (!safe) {
        smp_init(bi);
    }

    /* Device interrupts go through the IO APIC, which the MADT located. */
    boot_step("ioapic");
    ioapic_init();

    /* The framebuffer becomes the terminal's (feature 6). From here nothing
     * else draws on it - the shell writes text, the terminal draws cells. */
    boot_step("terminal");
    term_init(bi);
    boot_step("input");

    /* The input devices claim their vectors and open their IO APIC pins:
     * the PS/2 keyboard, the mouse on the same controller, and COM1, which
     * makes the serial line a second keyboard.
     *
     * With interrupts closed, although the tick is running by now. Setting up
     * the mouse means talking to the 8042 and polling for its answers - the
     * configuration byte, the mouse's acknowledgements - and once the
     * keyboard's line is open, the keyboard's interrupt handler would take
     * those answers first and decode them as keys: a 7 typed at the prompt
     * by nobody. The tick misses a few milliseconds, which the timer catches
     * up on. */
    const uint64_t devices = irq_save();
    ps2kbd_init();
    ps2mouse_init((int)bi->width, (int)bi->height);
    serial_input_init();
    irq_restore(devices);

    /* From here serial output is queued and written by a task of its own, so
     * nothing that prints - the shell above all - waits for the wire. */
    boot_step("serial writer");
    serial_tx_start();

    /* The desktop: the terminal goes into a window on it, and the keyboard
     * and mouse to the desktop, which passes the terminal what is its. */
    boot_step("desktop");
    gui_init(bi);
    boot_step("shell");

    if (sched_create("shell", shell_main, NULL, SCHED_PRIO_SHELL) < 0) {
        serial_puts("[kern]  FATAL: no memory for the shell\n");
        cpu_halt_forever();
    }

    /* Nothing is left for main to do: everything from here is the shell's,
     * and the tasks it starts. main ends; idle takes it off the lists. */
    sched_exit();
}
