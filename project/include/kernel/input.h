/* The input queue - one stream of key events from every input device.
 *
 * Two producers feed it, both from interrupt handlers:
 *
 *   kernel/dev/ps2kbd.c        the PS/2 keyboard on IRQ 1 (feature 6, stage a)
 *   kernel/dev/serial_input.c  bytes arriving on COM1 on IRQ 4, so that the
 *                              terminal can be driven from a serial console,
 *                              or from a script, as well as from a keyboard
 *
 * and one consumer, the shell task, which blocks on the queue and is woken by
 * the producers. The consumer never needs to know which device a key came
 * from - a key code is a key code - which is the device independence the
 * research document asks of this layer.
 *
 * The queue is a ring buffer with a single writer side (interrupt context,
 * where handlers cannot nest) and a single reader, so the only
 * synchronisation needed is between "read the queue" and "block on it",
 * which input_read() does with interrupts off.
 */
#ifndef NYRF_INPUT_H
#define NYRF_INPUT_H

#include <stdint.h>

/* Key codes. Printable keys and the control characters a terminal uses
 * (\n, \b, \t, ESC, Ctrl+letter) are their ASCII values; the keys that have
 * no ASCII form are numbered above 0xFF. */
#define KEY_UP     0x100
#define KEY_DOWN   0x101
#define KEY_LEFT   0x102
#define KEY_RIGHT  0x103
#define KEY_HOME   0x104
#define KEY_END    0x105
#define KEY_DELETE 0x106
#define KEY_PGUP   0x107
#define KEY_PGDN   0x108
#define KEY_CTRL_LEFT   0x109
#define KEY_CTRL_RIGHT  0x10A
#define KEY_SHIFT_PGUP  0x10B
#define KEY_SHIFT_PGDN  0x10C
#define KEY_SHIFT_TAB   0x10D
#define KEY_CTRL_DELETE 0x10E
#define KEY_INSERT      0x10F
#define KEY_SUPER       0x110 /* the Windows key, which the desktop takes */
#define KEY_F1          0x111 /* KEY_F1 + n - 1 is Fn, up to F12 */
#define KEY_PRINT       0x11D /* Print Screen */
/* The media keys: a laptop's (HP's F6 to F8 send them, as 0xE0 scancodes)
 * and a USB keyboard's consumer controls. The desktop takes them. */
#define KEY_MUTE            0x11E
#define KEY_VOLUME_DOWN     0x11F
#define KEY_VOLUME_UP       0x120
#define KEY_PLAY            0x121 /* play or pause */
#define KEY_STOP            0x122
#define KEY_PREVIOUS        0x123
#define KEY_NEXT            0x124
#define KEY_BRIGHTNESS_DOWN 0x125
#define KEY_BRIGHTNESS_UP   0x126
#define KEY_MAX    0x130

/* Modifiers held when a key event was made: in `data` of keyboard events. */
#define MOD_SHIFT 0x01
#define MOD_CTRL  0x02
#define MOD_ALT   0x04
#define MOD_SUPER 0x08
/* Not a modifier but a fact about the key, in the same byte: the control
 * code came from Ctrl and a letter. Ctrl+H and Backspace are both 0x08,
 * Ctrl+J and Enter both \n, Ctrl+I and Tab both \t; an editor that binds
 * them apart looks here. */
#define MOD_LETTER 0x80

/* Not keys either, and not from a device: a task telling the desktop that
 * something needs drawing (KEY_WAKE), and the desktop telling the shell that
 * its window changed size (KEY_RESIZE). */
#define KEY_WAKE   0x1FD
#define KEY_RESIZE 0x1FE
#define KEY_CLOSE  0x1FC /* the desktop to a shell: your window is gone, end */

/* The program in front on this task's terminal (proc.c): Ctrl+C put into
 * its queue sets *kill_flag. NULL: none. */
void input_set_foreground(volatile int *kill_flag);

#define INPUT_SOURCE_KEYBOARD 0
#define INPUT_SOURCE_SERIAL   1
#define INPUT_SOURCE_MOUSE    2

/* The mouse: an event, not a key - outside KEY_MAX, so it has no held-down
 * state. Its `pressed` is the buttons held (MOUSE_*), and `data` the
 * pointer's position in screen pixels and the wheel (see the macros). */
#define KEY_MOUSE 0x1FF

#define MOUSE_LEFT   0x01
#define MOUSE_RIGHT  0x02
#define MOUSE_MIDDLE 0x04

#define MOUSE_PACK(x, y, wheel) \
    ((uint32_t)((x) & 0x3FFF) | ((uint32_t)((y) & 0x3FFF) << 14) | ((uint32_t)((wheel) & 0xF) << 28))
#define MOUSE_X(d)     ((int)((d) & 0x3FFF))
#define MOUSE_Y(d)     ((int)(((d) >> 14) & 0x3FFF))
#define MOUSE_WHEEL(d) (((int)((d) >> 28) ^ 8) - 8) /* -8..7; negative is up */
/* A touchpad's sideways scroll rides in the high half of `pressed`, above
 * the buttons: -8..7, positive to the right. Only while the desktop has
 * the pointer; to anything else, pressed is the buttons alone. */
#define MOUSE_BUTTONS(p) ((uint8_t)((p) & 0x0F))
#define MOUSE_HWHEEL(p)  (((int)((p) >> 4) ^ 8) - 8)

typedef struct {
    uint16_t key;
    uint8_t  pressed;   /* 1 on press, 0 on release (keyboard only); mouse: buttons */
    uint8_t  source;    /* INPUT_SOURCE_* */
    uint32_t data;      /* mouse: MOUSE_PACK(x, y, wheel) */
    uint64_t tsc;       /* when the interrupt that produced it arrived */
} input_event_t;

/* Producer side, interrupt context only. Drops the event, and counts it, if
 * the queue is full. */
void input_push(uint16_t key, int pressed, uint8_t source, uint64_t tsc);
/* The same, with MOD_LETTER (or another flag) added to the modifiers. */
void input_push_flags(uint16_t key, int pressed, uint8_t source, uint64_t tsc, uint8_t flags);

/* Consumer side, task context. Waits up to `timeout_ticks` (0 = poll) for an
 * event. Returns 1 with *ev filled, or 0 if none arrived in time. */
int input_read(input_event_t *ev, uint64_t timeout_ticks);

/* Whether a key is held right now - the question a game loop asks, as
 * opposed to "what was typed". */
int input_key_down(uint16_t key);

uint64_t input_dropped(void);

/* A mouse event, from interrupt context. Motion with the same buttons as an
 * event still waiting in the queue replaces it rather than queueing behind
 * it: a pointer moved fast would otherwise fill the queue with positions
 * nobody will look at, and push keystrokes out. */
void input_push_mouse(int x, int y, uint8_t buttons, int wheel, uint64_t tsc);
/* The same with a sideways wheel too. */
void input_push_mouse_wheels(int x, int y, uint8_t buttons, int wheel, int hwheel, uint64_t tsc);
/* The position the last mouse event gave, from any device; -1, -1 before
 * the first. */
void input_mouse_position(int *x, int *y);

/* The desktop (kernel/gui). While it runs, the keyboard and the mouse go to
 * a queue of its own, and it hands the shell what belongs to the terminal
 * window; the serial line still goes straight to the shell, so a script on
 * COM1 drives it whatever has the focus. */
void input_set_routed(int on);
int  input_routed(void);
int  input_gui_read(input_event_t *ev, uint64_t timeout_ticks);
void input_forward(const input_event_t *ev);    /* to the primary shell's queue, from a task */

/* Each shell reads its own queue: input_read() takes from the calling
 * task's (task-local, sched.h), the primary shell's by default. The serial
 * line always feeds the primary's. */
typedef struct input_queue input_queue_t;
input_queue_t *input_queue_new(void);
void           input_queue_free(input_queue_t *q);
input_queue_t *input_primary_queue(void);
void           input_bind_queue(input_queue_t *q);
void           input_forward_to(input_queue_t *q, const input_event_t *ev);
void input_gui_wake(void);                       /* KEY_WAKE to the desktop, from a task */

/* The modifiers held now (MOD_*), kept by the keyboard driver. */
uint8_t input_modifiers(void);
void    input_set_modifier(uint8_t mod, int down);

/* The producers. Each claims its vector and opens its IO APIC pin. */
void ps2kbd_init(void);
void serial_input_init(void);

/* The PS/2 mouse, on the same controller as the keyboard; under QEMU or
 * VMware, the absolute pointer of the VMware backdoor, so the host's pointer
 * maps straight onto the screen without being grabbed. width and height are
 * the screen's, for the relative mouse to be clamped to. */
void ps2mouse_init(int width, int height);

/* Bytes the 8042 delivered for the other device - each driver's interrupt
 * hands over what turned out to belong to the other. */
void ps2kbd_byte(uint8_t byte, uint64_t tsc);
void ps2mouse_byte(uint8_t byte, uint64_t tsc);

#endif /* NYRF_INPUT_H */
