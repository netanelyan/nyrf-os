/* 16550 UART logging on COM1 (port 0x3F8).
 *
 * This is the only output channel that survives ExitBootServices, which is why
 * the research document concluded that serial logging and GDB are not
 * alternatives but complements. Every step of the flow prints one line, so the
 * point of failure is visible immediately in the QEMU -serial stdio output.
 *
 * The implementation lives in kernel/dev/serial.c and is compiled into *both*
 * halves of the project - two objects from one source, one per ABI. It is the
 * only file that is, and the reason is that the bootloader's own console dies
 * at ExitBootServices while this keeps working: it talks to the UART through
 * port I/O, owing nothing to the firmware.
 *
 * The header lives under include/kernel/ rather than next to its .c file so
 * that both halves reach it the same way, as <kernel/serial.h>.
 */
#ifndef NYRF_SERIAL_H
#define NYRF_SERIAL_H

#include <stddef.h>
#include <stdint.h>

/* Configures the UART for 115200 8N1. Idempotent, and called once by each
 * half - the kernel cannot assume what state it inherited. */
void serial_init(void);
/* 1 if serial_init() found a UART at COM1. Without one - a laptop - every
 * write is dropped (the boot log keeps its copy) and nothing is read. */
int  serial_present(void);

/* Blocking, one byte at a time; '\n' is expanded to CR LF. There is no
 * buffering anywhere, which is the point: a line is on the wire before the
 * next statement runs, so the log never loses the last thing that happened
 * before a hang. */
void serial_putc(char c);
void serial_puts(const char *s);

/* Many bytes at once, a FIFO's worth per status check, with the same \n
 * translation. What the terminal mirrors its output through. */
void serial_write(const char *s, size_t n);

/* -- kernel only: the background writer ---------------------------------------
 *
 * Every byte on a serial line is slow: 87 us at 115200 baud, and under a
 * hypervisor a trip out of the virtual machine as well. Once the kernel's
 * writer task is up (kernel/dev/serial_tx.c), serial_putc(), serial_puts(),
 * serial_printf() and serial_write() all hand their bytes to it through this
 * sink instead of waiting on the UART themselves. */
void serial_set_sink(void (*fn)(const char *s, size_t n));
/* A copy of every byte, before it goes to the sink or the wire: the boot
 * log (include/kernel/bootlog.h). */
void serial_set_tap(void (*fn)(const char *s, size_t n));
void serial_write_direct(const char *s, size_t n);
int  serial_tx_room(void);      /* bytes the UART can take now: 16 or 0 */
void serial_tx_byte(uint8_t b); /* raw, no \n translation */

/* The writer task, and the ring it drains. serial_tx_start() needs the
 * scheduler initialised; serial_panic() writes out whatever is still queued,
 * directly, and goes back to writing directly - for the paths that are about
 * to halt and would otherwise take their last words with them. */
void serial_tx_start(void);
void serial_panic(void);
uint64_t serial_tx_dropped(void); /* bytes lost to a full ring, from interrupts */

/* Fixed sixteen digits, 0x-prefixed, leading zeros kept - so addresses line up
 * in a column in the log. */
void serial_put_hex(uint64_t value);
void serial_put_dec(uint64_t value);

/* Tiny printf substitute. Supported specifiers: %s, %x (0x-prefixed 64-bit),
 * %u (unsigned decimal), %c, %%. Anything else is printed verbatim.
 *
 * No width, precision or padding. Note that %x and %u each consume a full
 * uint64_t: varargs carry no type information and the compiler cannot check
 * these format strings, so every call site casts its argument explicitly.
 * Passing a 32-bit value unpromoted prints garbage in the high half. */
void serial_printf(const char *fmt, ...);

/* -- receiving: kernel only -------------------------------------------------
 *
 * The bootloader links these too, since it compiles this whole file, but
 * never calls them. They let kernel/dev/serial_input.c turn COM1 into a
 * second keyboard for the terminal. */

/* Raises IRQ 4 for every received byte. */
void serial_rx_enable(void);

/* The next received byte, or -1 if none is waiting. Never blocks. */
int serial_rx_byte(void);

#endif /* NYRF_SERIAL_H */
