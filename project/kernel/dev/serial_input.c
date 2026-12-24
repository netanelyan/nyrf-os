/* COM1 as a second keyboard.
 *
 * Whatever is typed into the serial console - QEMU's -serial stdio, a
 * terminal emulator on real hardware, or the test harness in tools/check.py -
 * arrives here a byte at a time and goes into the same input queue as the
 * PS/2 keyboard. The terminal mirrors its output to the same port, so the
 * serial line is a complete second console.
 *
 * A terminal emulator does not send key codes, it sends bytes: Enter is a
 * carriage return, Backspace is DEL (0x7F), and the arrow keys are VT100
 * escape sequences such as ESC [ A. This file turns those back into the key
 * codes of include/kernel/input.h, so the shell cannot tell the two
 * keyboards apart.
 */

#include <kernel/input.h>
#include <kernel/lapic.h>
#include <kernel/ioapic.h>
#include <kernel/cpu.h>
#include <kernel/idt.h>
#include <kernel/serial.h>

#define ISA_IRQ_COM1 4

#define ESC 0x1B
#define DEL 0x7F

/* Where we are in an escape sequence:
 *   GROUND  ordinary bytes
 *   ESCAPE  just saw ESC
 *   CSI     saw ESC [ and are collecting a numeric parameter
 *   SS3     saw ESC O, the form some terminals use for Home/End and arrows */
#define STATE_GROUND 0
#define STATE_ESCAPE 1
#define STATE_CSI    2
#define STATE_SS3    3

static int      state;
static unsigned param;
static unsigned modifier;    /* the second parameter: 2 Shift, 5 Ctrl, ... */
static int      in_modifier; /* digits now go to `modifier` */
static int      last_was_cr;

static void emit(uint16_t key, uint64_t tsc)
{
    input_push(key, 1, INPUT_SOURCE_SERIAL, tsc);
}

/* The final byte of ESC [ ... or ESC O ... `mod` is xterm's modifier
 * parameter, 1 + a bitmask: 2 is Shift, 5 is Ctrl, as in ESC [ 1 ; 5 D for
 * Ctrl+Left. */
static uint16_t sequence_key(uint8_t final, unsigned p, unsigned mod)
{
    const int ctrl  = mod >= 2 && ((mod - 1) & 4);
    const int shift = mod >= 2 && ((mod - 1) & 1);

    switch (final) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return ctrl ? KEY_CTRL_RIGHT : KEY_RIGHT;
    case 'D': return ctrl ? KEY_CTRL_LEFT : KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case 'Z': return KEY_SHIFT_TAB;
    case '~':
        /* VT220 style: ESC [ n ~ */
        switch (p) {
        case 1: case 7: return KEY_HOME;
        case 4: case 8: return KEY_END;
        case 2:         return KEY_INSERT;
        case 3:         return ctrl ? KEY_CTRL_DELETE : KEY_DELETE;
        case 5:         return shift ? KEY_SHIFT_PGUP : KEY_PGUP;
        case 6:         return shift ? KEY_SHIFT_PGDN : KEY_PGDN;
        default:        return 0;
        }
    default:
        return 0;
    }
}

static void decode(uint8_t c, uint64_t tsc)
{
    switch (state) {
    case STATE_ESCAPE:
        if (c == '[') {
            state    = STATE_CSI;
            param    = 0;
            modifier = 0;
            in_modifier = 0;
            return;
        }
        if (c == 'O') {
            state = STATE_SS3;
            return;
        }
        /* Not a sequence after all: the ESC was a key of its own. */
        state = STATE_GROUND;
        emit(ESC, tsc);
        break; /* and c is decoded as an ordinary byte below */

    case STATE_CSI:
        if (c >= '0' && c <= '9') {
            if (in_modifier) {
                modifier = modifier * 10 + (unsigned)(c - '0');
            } else {
                param = param * 10 + (unsigned)(c - '0');
            }
            return;
        }
        if (c == ';') {
            in_modifier = 1; /* the next number is the modifier */
            return;
        }
        state = STATE_GROUND;
        if (sequence_key(c, param, modifier) != 0) {
            emit(sequence_key(c, param, modifier), tsc);
        }
        return;

    case STATE_SS3:
        state = STATE_GROUND;
        if (sequence_key(c, 0, 0) != 0) {
            emit(sequence_key(c, 0, 0), tsc);
        }
        return;

    default:
        break;
    }

    /* Ground state. CR is Enter; the LF of a CR LF pair is swallowed so a
     * script sending "\r\n" gets one line, not one plus an empty one. */
    if (c == ESC) {
        state = STATE_ESCAPE;
        return;
    }
    if (c == '\n' && last_was_cr) {
        last_was_cr = 0;
        return;
    }
    last_was_cr = (c == '\r');

    if (c == '\r' || c == '\n') {
        emit('\n', tsc);
    } else if (c == DEL || c == '\b') {
        emit('\b', tsc);
    } else {
        emit(c, tsc);
    }
}

static void com1_irq(interrupt_frame_t *frame)
{
    (void)frame;
    const uint64_t tsc = rdtsc();

    /* Drain everything that is waiting. The line is edge triggered at the IO
     * APIC: if a byte were left behind, the UART would keep its interrupt
     * asserted, no new edge would ever arrive, and input would stop dead. */
    int c;
    for (int i = 0; i < 64 && (c = serial_rx_byte()) >= 0; i++) {
        decode((uint8_t)c, tsc); /* a FIFO holds 16; more than 64 is a port gone wrong */
    }
    lapic_eoi();
}

void serial_input_init(void)
{
    if (!serial_present()) {
        serial_puts("[serial] no COM1 here: the keyboard alone\n");
        return;
    }
    idt_register_handler(IDT_VECTOR_COM1, com1_irq);
    ioapic_route_isa(ISA_IRQ_COM1, IDT_VECTOR_COM1, lapic_id());
    serial_rx_enable();

    /* Anything typed before now is already in the FIFO, and arrived before
     * there was an interrupt to announce it. */
    int c;
    for (int i = 0; i < 64 && (c = serial_rx_byte()) >= 0; i++) {
        decode((uint8_t)c, rdtsc());
    }

    serial_puts("[serial] COM1 receive on IRQ 4: the serial line is a second keyboard\n");
}
