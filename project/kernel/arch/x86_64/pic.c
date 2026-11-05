/* Remapping and masking the 8259 PICs. See include/kernel/pic.h for why. */

#include <kernel/pic.h>
#include <kernel/idt.h>
#include <kernel/cpu.h>
#include <kernel/serial.h>

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1

/* The initialisation sequence is four "initialisation command words", sent in
 * a fixed order the chip counts through:
 *
 *   ICW1  to the command port: start initialising, and expect an ICW4
 *   ICW2  to the data port:    the vector of line 0
 *   ICW3  to the data port:    how master and slave are cascaded
 *   ICW4  to the data port:    8086 mode rather than 8080 */
#define ICW1_INIT_ICW4  0x11
#define ICW3_MASTER     0x04 /* a slave hangs off line 2 - as a bit mask */
#define ICW3_SLAVE      0x02 /* I am the slave on line 2 - as a number   */
#define ICW4_8086       0x01

#define OCW3_READ_ISR   0x0B /* next read of the command port is the ISR */
#define PIC_EOI         0x20

/* Counted rather than logged: a spurious interrupt is expected now and then,
 * and logging from an interrupt handler is exactly the kind of long work a
 * handler must not do. */
static volatile uint64_t spurious_count;

/* A spurious IRQ is one the PIC raised and then had nothing to back up by the
 * time the CPU asked for the vector - a glitch on a line - so it reports its
 * lowest-priority line, 7. The tell is the in-service register: a real IRQ 7
 * would have set bit 7 there, a spurious one does not. A real one must be
 * acknowledged; a spurious one must not be, or the EOI would retire some
 * other interrupt that is genuinely in service. */
static uint8_t read_isr(uint16_t cmd_port)
{
    outb(cmd_port, OCW3_READ_ISR);
    return inb(cmd_port);
}

static void master_irq7(interrupt_frame_t *frame)
{
    (void)frame;
    if (read_isr(PIC1_CMD) & 0x80) {
        outb(PIC1_CMD, PIC_EOI); /* masked, so this should never be real */
    } else {
        spurious_count++;
    }
}

/* The slave's IRQ 15 is the same story with one twist: the master *did* see a
 * real interrupt on its cascade line 2, so the master still needs its EOI even
 * when the slave's is skipped. */
static void slave_irq15(interrupt_frame_t *frame)
{
    (void)frame;
    if (read_isr(PIC2_CMD) & 0x80) {
        outb(PIC2_CMD, PIC_EOI);
    } else {
        spurious_count++;
    }
    outb(PIC1_CMD, PIC_EOI);
}

void pic_disable(void)
{
    outb(PIC1_CMD, ICW1_INIT_ICW4);  io_wait();
    outb(PIC2_CMD, ICW1_INIT_ICW4);  io_wait();
    outb(PIC1_DATA, PIC_VECTOR_BASE);     io_wait();
    outb(PIC2_DATA, PIC_VECTOR_BASE + 8); io_wait();
    outb(PIC1_DATA, ICW3_MASTER);    io_wait();
    outb(PIC2_DATA, ICW3_SLAVE);     io_wait();
    outb(PIC1_DATA, ICW4_8086);      io_wait();
    outb(PIC2_DATA, ICW4_8086);      io_wait();

    /* The interrupt mask registers: a set bit masks that line. 0xFF on both
     * is all sixteen - the write the research document names, ports 0x21 and
     * 0xA1. */
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);

    idt_register_handler(PIC_VECTOR_BASE + 7, master_irq7);
    idt_register_handler(PIC_VECTOR_BASE + 15, slave_irq15);

    serial_printf("[pic]   8259s remapped to vectors %u-%u and fully masked (IMR %x/%x)\n",
                  (uint64_t)PIC_VECTOR_BASE, (uint64_t)(PIC_VECTOR_BASE + 15),
                  (uint64_t)inb(PIC1_DATA), (uint64_t)inb(PIC2_DATA));
}
