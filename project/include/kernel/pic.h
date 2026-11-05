/* The legacy 8259 programmable interrupt controllers.
 *
 * Two of them, master and slave, have been in every PC since 1984, and every
 * x86 machine still has them or emulates them - even one with an APIC.
 * They are not used here; they are *silenced*. The Local APIC replaces them,
 * and a PIC left alone keeps delivering interrupts nobody handles.
 *
 * Silencing takes two steps, and the first is the one usually skipped. The
 * PICs are remapped first, because their power-on vectors (8-15 on the
 * master) overlap the CPU exception range - a stray IRQ 0 would arrive
 * looking exactly like a double fault. Only then are all sixteen lines
 * masked. Remapped and masked, the only thing that can still come out of
 * them is a spurious interrupt, which pic.c recognises and drops.
 */
#ifndef NYRF_PIC_H
#define NYRF_PIC_H

/* Where the sixteen lines land after remapping: 32-39 master, 40-47 slave.
 * The first vectors past the exception range. */
#define PIC_VECTOR_BASE 32

/* Remaps both PICs to PIC_VECTOR_BASE, masks every line, and registers the
 * spurious-interrupt handlers for IRQ 7 and IRQ 15. Requires idt_init(). */
void pic_disable(void);

#endif /* NYRF_PIC_H */
