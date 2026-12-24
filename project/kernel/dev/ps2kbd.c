/* PS/2 keyboard - the first input device (research document, feature 6,
 * stage a). Translates scancodes into the key codes of include/kernel/input.h
 * and hands them to the input queue.
 *
 * The 8042 controller sits behind two ports: 0x60 for data, 0x64 for status
 * (read) and commands (write). Each byte the keyboard sends raises IRQ 1 and
 * waits in the controller's output buffer until it is read from 0x60.
 *
 * Scancode set 1 is what this decodes. The keyboard itself speaks set 2, but
 * the controller translates to set 1 when bit 6 of its configuration byte is
 * set - the IBM PC/AT compatibility arrangement every firmware still ships
 * with. ps2kbd_init() sets that bit explicitly rather than trusting it. In set
 * 1 a key's release code is its press code with bit 7 set, and keys added
 * after the original keyboard are prefixed with 0xE0.
 *
 * The media keys are 0xE0 codes too - a laptop's, which HP puts on F6 to
 * F8 (mute, quieter, louder), and a multimedia keyboard's: E0 20 mute, E0
 * 2E and E0 30 the volume, E0 22 play or pause, E0 24 stop, E0 10 and E0
 * 19 the previous and next track. An 0xE0 code nothing here knows is
 * logged, once each, so a boot log says what a machine's other keys send
 * (a laptop's brightness keys usually send none: they go to the firmware,
 * through ACPI).
 */

#include <kernel/bootlog.h>
#include <kernel/input.h>
#include <kernel/lapic.h>
#include <kernel/ioapic.h>
#include <kernel/cpu.h>
#include <kernel/idt.h>
#include <kernel/serial.h>

#define PS2_DATA    0x60
#define PS2_STATUS  0x64
#define PS2_COMMAND 0x64

#define STATUS_OUTPUT_FULL 0x01 /* a byte is waiting at 0x60 for us */
#define STATUS_INPUT_FULL  0x02 /* the controller has not taken our last byte */
#define STATUS_AUX         0x20 /* the byte waiting is the mouse's */

#define CMD_READ_CONFIG  0x20
#define CMD_WRITE_CONFIG 0x60

#define CONFIG_KBD_IRQ       0x01 /* raise IRQ 1 when a keyboard byte arrives */
#define CONFIG_KBD_CLOCK_OFF 0x10 /* keyboard disabled */
#define CONFIG_TRANSLATE     0x40 /* set 2 -> set 1 translation */

#define ISA_IRQ_KEYBOARD 1

/* Set 1 make codes that are not characters. */
#define SC_LCTRL    0x1D
#define SC_LSHIFT   0x2A
#define SC_RSHIFT   0x36
#define SC_LALT     0x38
#define SC_CAPSLOCK 0x3A
#define SC_EXTENDED 0xE0
#define SC_PAUSE    0xE1
#define SC_RELEASE  0x80

/* US layout, indexed by make code 0x00-0x39. 0 = not a character (a
 * modifier, or a key with no ASCII meaning). */
static const char keymap[0x3A] = {
    0,    27,  '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', '\t',
    'q',  'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0,
    'a',  's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0,  '\\',
    'z',  'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,   '*', 0,   ' ',
};

static const char keymap_shift[0x3A] = {
    0,    27,  '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b', '\t',
    'Q',  'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0,
    'A',  'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0,   '|',
    'Z',  'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,   '*', 0,   ' ',
};

_Static_assert(sizeof(keymap) == 0x3A && sizeof(keymap_shift) == 0x3A,
               "both maps cover make codes 0x00-0x39");

/* The numeric keypad, 0x47-0x53, read as digits regardless of Num Lock. */
static const char keypad[0x53 - 0x47 + 1] = {
    '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.',
};

static int     caps_lock;
static int     extended;      /* the previous byte was 0xE0 */
static uint8_t pause_skip;    /* bytes of the Pause sequence still to swallow */

static int wait_input_clear(void)
{
    for (int i = 0; i < 100000; i++) {
        if (!(inb(PS2_STATUS) & STATUS_INPUT_FULL)) {
            return 1;
        }
        cpu_pause();
    }
    return 0;
}

static int wait_output_full(void)
{
    for (int i = 0; i < 100000; i++) {
        if (inb(PS2_STATUS) & STATUS_OUTPUT_FULL) {
            return 1;
        }
        cpu_pause();
    }
    return 0;
}

static int     shift_down;
static int     ctrl_down;

/* The key code for an 0xE0-prefixed make code, or 0 if it is not one we
 * report. The modifiers the line editor cares about - Ctrl on the arrows and
 * Delete, Shift on the page keys - become key codes of their own, so the
 * input queue never has to carry modifier state. */
static uint16_t extended_key(uint8_t code)
{
    switch (code) {
    case 0x48: return KEY_UP;
    case 0x50: return KEY_DOWN;
    case 0x4B: return ctrl_down ? KEY_CTRL_LEFT : KEY_LEFT;
    case 0x4D: return ctrl_down ? KEY_CTRL_RIGHT : KEY_RIGHT;
    case 0x47: return KEY_HOME;
    case 0x4F: return KEY_END;
    case 0x52: return KEY_INSERT;
    case 0x53: return ctrl_down ? KEY_CTRL_DELETE : KEY_DELETE;
    case 0x49: return shift_down ? KEY_SHIFT_PGUP : KEY_PGUP;
    case 0x51: return shift_down ? KEY_SHIFT_PGDN : KEY_PGDN;
    case 0x1C: return '\n';     /* keypad Enter */
    case 0x35: return '/';      /* keypad slash */
    case 0x37: return KEY_PRINT; /* E0 2A E0 37: the E0 2A is a made-up Shift, and ignored */
    case 0x20: return KEY_MUTE;
    case 0x2E: return KEY_VOLUME_DOWN;
    case 0x30: return KEY_VOLUME_UP;
    case 0x22: return KEY_PLAY;
    case 0x24: return KEY_STOP;
    case 0x10: return KEY_PREVIOUS;
    case 0x19: return KEY_NEXT;
    default:   return 0;
    }
}

/* An 0xE0 code nothing takes: said once, for the boot log. */
static void unhandled(uint8_t code)
{
    static uint64_t said[2];
    if (!((said[code >> 6 & 1] >> (code & 63)) & 1)) {
        said[code >> 6 & 1] |= 1ULL << (code & 63);
        klog("[kbd]   unhandled e0 %02x\n", code);
    }
}

/* One byte of the scancode stream. Kept to table lookups and a few flags:
 * this runs inside the interrupt handler, and its time is latency the shell
 * and every other task pay. */
static void decode(uint8_t byte, uint64_t tsc)
{
    if (pause_skip != 0) {
        pause_skip--;
        return;
    }
    if (byte == SC_PAUSE) {
        pause_skip = 5;         /* E1 1D 45 E1 9D C5: no release, no meaning here */
        return;
    }
    if (byte == SC_EXTENDED) {
        extended = 1;
        return;
    }

    const int     pressed = !(byte & SC_RELEASE);
    const uint8_t code    = byte & (uint8_t)~SC_RELEASE;
    const int     ext     = extended;
    extended              = 0;

    if (ext) {
        if (code == SC_LCTRL) {             /* right Ctrl */
            ctrl_down = pressed;
            input_set_modifier(MOD_CTRL, pressed);
            return;
        }
        if (code == SC_LSHIFT || code == SC_LALT) {
            return;                         /* fake shift around Print Screen; AltGr */
        }
        if (code == 0x5B || code == 0x5C) { /* left and right Windows keys */
            input_set_modifier(MOD_SUPER, pressed);
            input_push(KEY_SUPER, pressed, INPUT_SOURCE_KEYBOARD, tsc);
            return;
        }
        const uint16_t key = extended_key(code);
        if (key != 0) {
            input_push(key, pressed, INPUT_SOURCE_KEYBOARD, tsc);
        } else if (pressed) {
            unhandled(code);
        }
        return;
    }

    switch (code) {
    case SC_LSHIFT:
    case SC_RSHIFT:
        shift_down = pressed;
        input_set_modifier(MOD_SHIFT, pressed);
        return;
    case SC_LCTRL:
        ctrl_down = pressed;
        input_set_modifier(MOD_CTRL, pressed);
        return;
    case SC_LALT:
        input_set_modifier(MOD_ALT, pressed);
        return;
    case 0x57:                              /* F11 */
    case 0x58:                              /* F12 */
        input_push((uint16_t)(KEY_F1 + 10 + (code - 0x57)), pressed, INPUT_SOURCE_KEYBOARD, tsc);
        return;
    case SC_CAPSLOCK:
        if (pressed) {
            caps_lock = !caps_lock;
        }
        return;
    default:
        break;
    }

    if (code >= 0x3B && code <= 0x44) {     /* F1-F10 */
        input_push((uint16_t)(KEY_F1 + (code - 0x3B)), pressed, INPUT_SOURCE_KEYBOARD, tsc);
        return;
    }

    char ch = 0;
    if (code < sizeof(keymap)) {
        ch = shift_down ? keymap_shift[code] : keymap[code];
    } else if (code >= 0x47 && code <= 0x53) {
        ch = keypad[code - 0x47];
    }
    if (ch == 0) {
        return;
    }

    if (caps_lock && ch >= 'a' && ch <= 'z') {
        ch = (char)(ch - 'a' + 'A');
    } else if (caps_lock && ch >= 'A' && ch <= 'Z') {
        ch = (char)(ch - 'A' + 'a');
    }
    uint8_t letter = 0;
    if (ctrl_down && ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'))) {
        ch     = (char)(ch & 0x1F);         /* Ctrl+C = 0x03, Ctrl+L = 0x0C */
        letter = MOD_LETTER;                /* so Ctrl+H is not taken for Backspace */
    }

    if (ch == '\t' && shift_down) {
        input_push_flags(KEY_SHIFT_TAB, pressed, INPUT_SOURCE_KEYBOARD, tsc, letter);
        return;
    }
    input_push_flags((uint16_t)(uint8_t)ch, pressed, INPUT_SOURCE_KEYBOARD, tsc, letter);
}

void ps2kbd_byte(uint8_t byte, uint64_t tsc)
{
    decode(byte, tsc);
}

static void keyboard_irq(interrupt_frame_t *frame)
{
    (void)frame;
    const uint64_t tsc = rdtsc();

    /* One byte per interrupt: the controller raises IRQ 1 again for the
     * next. With the mouse on, the one output buffer is shared, and bit 5 of
     * the status says the byte waiting is the mouse's: it goes there. */
    const uint8_t st = inb(PS2_STATUS);
    if (st & STATUS_OUTPUT_FULL) {
        const uint8_t b = inb(PS2_DATA);
        if (st & STATUS_AUX) {
            ps2mouse_byte(b, tsc);
        } else {
            decode(b, tsc);
        }
    }
    lapic_eoi();
}

void ps2kbd_init(void)
{
    /* Throw away anything the firmware left unread: a stale byte would
     * otherwise be decoded as the user's first keystroke, and a full output
     * buffer can hold the IRQ line in a state where no new edge is seen. */
    for (int i = 0; i < 16 && (inb(PS2_STATUS) & STATUS_OUTPUT_FULL); i++) {
        (void)inb(PS2_DATA);
    }

    if (!wait_input_clear()) {
        serial_puts("[kbd]   no PS/2 controller responding; keyboard disabled\n");
        return;
    }
    outb(PS2_COMMAND, CMD_READ_CONFIG);
    if (!wait_output_full()) {
        serial_puts("[kbd]   PS/2 controller did not answer; keyboard disabled\n");
        return;
    }
    const uint8_t before = inb(PS2_DATA);

    /* The firmware may well have run the keyboard by polling, with its
     * interrupt off. Turn it on, make sure the keyboard's clock is enabled,
     * and pin translation on so the decoder above is right by construction. */
    const uint8_t config = (uint8_t)((before | CONFIG_KBD_IRQ | CONFIG_TRANSLATE) &
                                     ~CONFIG_KBD_CLOCK_OFF);
    wait_input_clear();
    outb(PS2_COMMAND, CMD_WRITE_CONFIG);
    wait_input_clear();
    outb(PS2_DATA, config);

    idt_register_handler(IDT_VECTOR_KEYBOARD, keyboard_irq);
    ioapic_route_isa(ISA_IRQ_KEYBOARD, IDT_VECTOR_KEYBOARD, lapic_id());

    serial_printf("[kbd]   PS/2 config %x -> %x (IRQ 1 on, set 1 translation on)\n",
                  (uint64_t)before, (uint64_t)config);
}
