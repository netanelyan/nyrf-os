/* PIT channel 2 as a polled one-shot. See include/kernel/pit.h. */

#include <kernel/pit.h>
#include <kernel/cpu.h>

#define PIT_CHANNEL2 0x42
#define PIT_COMMAND  0x43

/* Port 0x61, "NMI status and control", a grab bag of legacy bits:
 *   bit 0  channel 2 gate - counting only happens while it is high
 *   bit 1  routes channel 2's output to the PC speaker; kept off
 *   bit 5  channel 2's output, readable */
#define PORT_61          0x61
#define P61_GATE2        0x01
#define P61_SPEAKER      0x02
#define P61_OUT2         0x20

/* Command byte: channel 2 (bits 7-6 = 10), low byte then high byte (bits
 * 5-4 = 11), mode 0 "interrupt on terminal count" (bits 3-1 = 000), binary
 * (bit 0 = 0). In mode 0 the output goes low when the count is written and
 * high when it reaches zero - which is exactly the edge being polled for. */
#define CMD_CH2_LOHI_MODE0 0xB0

void pit_oneshot_start(uint16_t count)
{
    outb(PORT_61, (uint8_t)((inb(PORT_61) & ~P61_SPEAKER) | P61_GATE2));
    outb(PIT_COMMAND, CMD_CH2_LOHI_MODE0);
    outb(PIT_CHANNEL2, (uint8_t)(count & 0xFF));
    outb(PIT_CHANNEL2, (uint8_t)(count >> 8)); /* the second byte starts it */
}

int pit_oneshot_done(void)
{
    return (inb(PORT_61) & P61_OUT2) != 0;
}
