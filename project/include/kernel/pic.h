/* The legacy 8259 PIC pair, taken out of service.
 *
 * Every PC still has one, wired to the same ISA lines the IO APIC sees, and
 * the firmware may have left it live. Two copies of every interrupt arriving
 * through two controllers is not a configuration anyone wants, so it is
 * disabled before the APIC is brought up (feature 2, step 5 of the research
 * document).
 */
#ifndef NYRF_PIC_H
#define NYRF_PIC_H

/* Moves both PICs to IDT_VECTOR_PIC_BASE..+15 and masks all sixteen lines. */
void pic_disable(void);

#endif /* NYRF_PIC_H */
