#ifndef NYRF_SMP_H
#define NYRF_SMP_H

#include <bootinfo.h>
#include <kernel/gdt.h>

#include <stdint.h>

/* The other CPUs (kernel/arch/x86_64/smp.c starts them; kernel/sched/sched.c
 * gives them work).
 *
 * CPU 0 runs the kernel: every kernel task, every device interrupt, every
 * system call. The others are workers that run programs: a process's ring 3
 * code is handed to whichever worker is free, and comes back to CPU 0 for
 * anything the kernel has to do for it. The kernel stays the uniprocessor it
 * was written as - an interrupts-off section still excludes everything that
 * touches its data, and its timing is what it was - while programs get every
 * core there is. */

#define SMP_MAX_CPUS 16

#define SMP_VECTOR_TIMER 0xE8 /* a worker's own tick: time slices, and Ctrl+C */
#define SMP_VECTOR_WAKE  0xE9 /* to an idle worker: a program is waiting */
#define SMP_VECTOR_HOME  0xEA /* to CPU 0: programs back from the workers */

int      smp_init(const boot_info_t *bi); /* at boot: the CPUs running, this one included */
int      smp_cpus(void);
uint32_t smp_apic_id(int cpu);
void     smp_send_ipi(int cpu, uint8_t vector);

/* Which CPU this is, from the task register: every CPU has a TSS of its own,
 * in GDT order, and ring 3 cannot change which one is loaded. One
 * instruction, and no exit to a hypervisor, as reading the Local APIC's ID
 * would be. */
static inline int smp_this_cpu(void)
{
    uint16_t tr;
    __asm__ __volatile__("str %0" : "=r"(tr));
    return (tr - GDT_SEL_TSS) >> 4;
}

#endif /* NYRF_SMP_H */
