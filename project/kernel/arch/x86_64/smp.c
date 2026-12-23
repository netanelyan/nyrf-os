/* SMP: the other CPUs started, and made workers for programs (smp.h).
 *
 * Starting one is the INIT-SIPI-SIPI sequence: an INIT IPI resets it, and a
 * Startup IPI sets it running in real mode at a page below 1 MiB, the only
 * place it can start. That page holds ap_boot.asm's trampoline, which takes
 * it into long mode on the kernel's page tables and into ap_main() on a
 * stack of its own. There it is given CPU 0's control registers, the
 * kernel's GDT and IDT, a TSS of its own, its Local APIC, and a tick, and it
 * waits for programs. One CPU at a time, since they share the trampoline's
 * fields. */

#include <kernel/acpi.h>
#include <kernel/cpu.h>
#include <kernel/gdt.h>
#include <kernel/heap.h>
#include <kernel/idt.h>
#include <kernel/lapic.h>
#include <kernel/memmap.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/smp.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/tss.h>
#include <kernel/vmm.h>

#define AP_STACK_SIZE (16 * 1024)
#define MSR_EFER      0xC0000080
#define MSR_PAT       0x277
#define EFER_SCE      (1ULL << 0)
#define EFER_NXE      (1ULL << 11)

extern char ap_trampoline[], ap_trampoline_end[], ap_tr_gdt[], ap_tr_gdtr[], ap_tr_lm_ptr[], ap_tr_lm[];
extern char ap_tr_cr3[], ap_tr_stack[], ap_tr_entry[], ap_tr_arg[];

static int          cpus = 1;
static uint32_t     apic_ids[SMP_MAX_CPUS];
static volatile int alive[SMP_MAX_CPUS];
static uint64_t     bsp_cr0, bsp_cr4, bsp_efer, bsp_pat;

int smp_cpus(void)
{
    return cpus;
}

uint32_t smp_apic_id(int cpu)
{
    return apic_ids[cpu];
}

void smp_send_ipi(int cpu, uint8_t vector)
{
    lapic_send_ipi(apic_ids[cpu], LAPIC_ICR_FIXED | vector);
}

static void spin_us(uint64_t us)
{
    const uint64_t until = timer_now_ns() + us * 1000;
    while (timer_now_ns() < until) {
        cpu_pause();
    }
}

static void ap_main(uint64_t cpu) __attribute__((noreturn));
static void ap_main(uint64_t cpu)
{
    /* CPU 0's paging features and memory types: the page tables are shared,
     * and have to mean the same thing on every CPU. */
    write_cr0(bsp_cr0);
    write_cr4(bsp_cr4);
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | (bsp_efer & (EFER_SCE | EFER_NXE)));
    wrmsr(MSR_PAT, bsp_pat);

    gdt_load();
    tss_init_cpu((int)cpu);
    idt_load();
    lapic_init_ap();
    sched_worker_start((int)cpu);
    alive[cpu] = 1;

    /* Idle: where a worker comes back to when no program is waiting. */
    sched_worker_idle((int)cpu);
}

/* A page below 1 MiB that nothing uses: free memory in the firmware's map,
 * which the physical allocator never hands out down here (pmm.c), not page
 * 0, and below the EBDA. */
static uint64_t low_page(const boot_info_t *bi)
{
    for (uint64_t i = 0; i < memmap_count(bi); i++) {
        const efi_mem_desc_t *d = memmap_entry(bi, i);
        if (d->type != EFI_CONVENTIONAL_MEMORY && d->type != EFI_BOOT_SERVICES_CODE &&
            d->type != EFI_BOOT_SERVICES_DATA) {
            continue;
        }
        uint64_t       start = d->phys_start < 0x1000 ? 0x1000 : d->phys_start;
        const uint64_t end   = d->phys_start + d->num_pages * 4096;
        start                = (start + 0xFFF) & ~0xFFFULL;
        if (start + 4096 <= end && start + 4096 <= 0x9F000) {
            return start;
        }
    }
    return 0;
}

int smp_init(const boot_info_t *bi)
{
    apic_ids[0]      = lapic_id();
    const int listed = acpi_madt.cpu_count < ACPI_MAX_CPUS ? (int)acpi_madt.cpu_count : ACPI_MAX_CPUS;
    if (listed <= 1) {
        serial_puts("[smp]   one CPU: the kernel and the programs share it\n");
        return 1;
    }
    const uint64_t low = low_page(bi);
    if (low == 0) {
        serial_puts("[smp]   no free page below 1 MiB to start the other CPUs from\n");
        return 1;
    }
    uint8_t *page = vmm_map_phys(low, 4096, VMM_WRITE);
    if (page == NULL) {
        return 1;
    }
    memcpy(page, ap_trampoline, (size_t)(ap_trampoline_end - ap_trampoline));
#define AT(sym)  (page + ((sym) - ap_trampoline))
#define LIN(sym) ((uint32_t)(low + (uint64_t)((sym) - ap_trampoline)))
    uint8_t *code = AT(ap_tr_gdt) + 8; /* the 32-bit code segment, based at the page */
    code[2]       = (uint8_t)low;
    code[3]       = (uint8_t)(low >> 8);
    code[4]       = (uint8_t)(low >> 16);
    *(uint32_t *)(void *)(AT(ap_tr_gdtr) + 2) = LIN(ap_tr_gdt);
    *(uint32_t *)(void *)AT(ap_tr_lm_ptr)     = LIN(ap_tr_lm);
    *(uint64_t *)(void *)AT(ap_tr_cr3)        = vmm_kernel_space();
    *(uint64_t *)(void *)AT(ap_tr_entry)      = (uint64_t)(uintptr_t)ap_main;

    bsp_cr0  = read_cr0();
    bsp_cr4  = read_cr4();
    bsp_efer = rdmsr(MSR_EFER);
    bsp_pat  = rdmsr(MSR_PAT);
    sched_workers_prepare();

    /* Where the trampoline runs until it is in long mode: the page at its own
     * address. Lower half, in the kernel's tables only. */
    vmm_map_page(low, low, VMM_EXEC); /* read and run only: its fields were written through the direct map */

    for (int i = 0; i < listed && cpus < SMP_MAX_CPUS; i++) {
        const uint32_t id = acpi_madt.cpu_apic_id[i];
        if (id == apic_ids[0]) {
            continue;
        }
        const int cpu   = cpus;
        uint8_t  *stack = kmalloc(AP_STACK_SIZE);
        if (stack == NULL) {
            break;
        }
        *(uint64_t *)(void *)AT(ap_tr_stack) = ((uint64_t)(uintptr_t)(stack + AP_STACK_SIZE)) & ~15ULL;
        *(uint64_t *)(void *)AT(ap_tr_arg)   = (uint64_t)cpu;
        apic_ids[cpu]                        = id;
        __asm__ __volatile__("mfence" ::: "memory");

        lapic_send_ipi(id, LAPIC_ICR_INIT);
        spin_us(10000);
        /* Two Startup IPIs, as the specification has it - the second only if
         * the first was not enough. */
        for (int tries = 0; tries < 2 && !alive[cpu]; tries++) {
            lapic_send_ipi(id, LAPIC_ICR_STARTUP | (uint32_t)(low >> 12));
            for (int w = 0; w < (tries == 0 ? 20 : 2000) && !alive[cpu]; w++) {
                spin_us(100);
            }
        }
        if (alive[cpu]) {
            cpus++;
        } else {
            serial_printf("[smp]   the CPU with APIC id %u did not start\n", (uint64_t)id);
            kfree(stack);
        }
    }
    vmm_unmap_page(low);
#undef AT
#undef LIN
    serial_printf("[smp]   %u CPUs: the kernel on CPU 0, programs on %u more\n", (uint64_t)cpus,
                  (uint64_t)(cpus - 1));
    return cpus;
}
