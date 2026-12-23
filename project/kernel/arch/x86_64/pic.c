/* Retiring the 8259 PIC. See include/kernel/pic.h. */

#include <kernel/pic.h>
#include <kernel/cpu.h>
#include <kernel/idt.h>
#include <kernel/serial.h>

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1

/* Initialisation command word 1: start the init sequence (bit 4), and expect
 * a fourth command word (bit 0). Edge triggered, cascaded - the defaults. */
#define ICW1_INIT_WITH_ICW4 0x11
/* ICW4 bit 0: 8086 mode, rather than the 8080 mode nothing has used since. */
#define ICW4_8086           0x01

void pic_disable(void)
{
    /* Masking alone is not enough, and the reason is the vector numbers. The
     * PIC's reset vectors are 0x08-0x0F, the same numbers as CPU exceptions:
     * a PIC interrupt that slips through - the spurious IRQ 7 an 8259 can
     * raise even while masked is the classic - would arrive dressed as a
     * double fault. So the pair is first re-initialised to deliver on
     * 0x20-0x2F, where irq_dispatch() would at least name it correctly, and
     * only then masked.
     *
     * The init sequence is four writes per chip, in a fixed order, with a
     * pause after each: the 8259 predates CPUs that could talk to it this
     * fast. */
    outb(PIC1_CMD, ICW1_INIT_WITH_ICW4);  io_wait();
    outb(PIC2_CMD, ICW1_INIT_WITH_ICW4);  io_wait();
    outb(PIC1_DATA, IDT_VECTOR_PIC_BASE);     io_wait(); /* ICW2: vector base */
    outb(PIC2_DATA, IDT_VECTOR_PIC_BASE + 8); io_wait();
    outb(PIC1_DATA, 0x04); io_wait();     /* ICW3: a slave hangs off IRQ 2 */
    outb(PIC2_DATA, 0x02); io_wait();     /* ICW3: ...and this is its number */
    outb(PIC1_DATA, ICW4_8086); io_wait();
    outb(PIC2_DATA, ICW4_8086); io_wait();

    /* OCW1: one mask bit per line, 1 = masked. */
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);

    serial_printf("[pic]   8259s remapped to %x-%x and fully masked\n",
                  (uint64_t)IDT_VECTOR_PIC_BASE, (uint64_t)(IDT_VECTOR_PIC_BASE + 15));
}
