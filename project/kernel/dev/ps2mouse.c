/* The mouse - the 8042's second ("auxiliary") port, IRQ 12.
 *
 * Two ways to know where the pointer is:
 *
 *   relative   the PS/2 mouse protocol: packets of movement since the last
 *              one, three bytes, or four with a wheel. The position is the
 *              sum, clamped to the screen. Under an emulator this needs the
 *              host's pointer grabbed by the window.
 *
 *   absolute   the VMware backdoor's absolute pointer, which QEMU and VMware
 *              both provide: the host pointer's position, 0-0xFFFF across
 *              the screen, read through I/O port 0x5658. No grab: the guest
 *              pointer is simply wherever the host's is. The PS/2 mouse is
 *              still enabled, because its interrupt is how the backdoor says
 *              data is waiting; the PS/2 bytes themselves are thrown away.
 *
 * Both deliver absolute screen pixels to the input queue (input.h). The
 * keyboard and the mouse share one output buffer at port 0x60; the status
 * register's bit 5 says whose byte is waiting, and each interrupt handler
 * passes on a byte that belongs to the other device.
 */

#include <kernel/input.h>
#include <kernel/lapic.h>
#include <kernel/ioapic.h>
#include <kernel/cpu.h>
#include <kernel/idt.h>
#include <kernel/serial.h>

#define PS2_DATA    0x60
#define PS2_STATUS  0x64
#define PS2_COMMAND 0x64

#define STATUS_OUTPUT_FULL 0x01
#define STATUS_INPUT_FULL  0x02
#define STATUS_AUX         0x20 /* the waiting byte is the mouse's */

#define CMD_READ_CONFIG  0x20
#define CMD_WRITE_CONFIG 0x60
#define CMD_ENABLE_AUX   0xA8
#define CMD_TO_AUX       0xD4 /* the next data byte goes to the mouse */

#define CONFIG_AUX_IRQ       0x02
#define CONFIG_AUX_CLOCK_OFF 0x20

#define MOUSE_SET_DEFAULTS 0xF6
#define MOUSE_ENABLE       0xF4
#define MOUSE_SAMPLE_RATE  0xF3
#define MOUSE_GET_ID       0xF2
#define MOUSE_ACK          0xFA

#define ISA_IRQ_MOUSE 12

/* The VMware backdoor. */
#define VMW_MAGIC        0x564D5868
#define VMW_PORT         0x5658
#define VMW_GETVERSION   10
#define VMW_MOUSE_DATA   39
#define VMW_MOUSE_STATUS 40
#define VMW_MOUSE_CMD    41
#define VMW_MOUSE_READ_ID          0x45414552
#define VMW_MOUSE_REQUEST_ABSOLUTE 0x53424152
#define VMW_MOUSE_VERSION          0x3442554A
#define VMW_MOUSE_ERROR            0xFFFF0000
#define VMW_LEFT   0x20
#define VMW_RIGHT  0x10
#define VMW_MIDDLE 0x08

static int screen_w, screen_h;
static int present, absolute, wheel_mouse;
static int pos_x, pos_y;

static uint8_t packet[4];
static int     packet_len;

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

/* Waits for a byte from the mouse, discarding any from the keyboard. */
static int read_aux(uint8_t *out)
{
    for (int i = 0; i < 200000; i++) {
        const uint8_t st = inb(PS2_STATUS);
        if (st & STATUS_OUTPUT_FULL) {
            const uint8_t b = inb(PS2_DATA);
            if (st & STATUS_AUX) {
                *out = b;
                return 1;
            }
            continue;
        }
        cpu_pause();
    }
    return 0;
}

static int mouse_send(uint8_t byte)
{
    if (!wait_input_clear()) {
        return 0;
    }
    outb(PS2_COMMAND, CMD_TO_AUX);
    if (!wait_input_clear()) {
        return 0;
    }
    outb(PS2_DATA, byte);
    uint8_t ack;
    return read_aux(&ack) && ack == MOUSE_ACK;
}

typedef struct {
    uint32_t eax, ebx, ecx, edx;
} vmw_regs_t;

static vmw_regs_t backdoor(uint32_t cmd, uint32_t arg)
{
    vmw_regs_t r = { VMW_MAGIC, arg, cmd, VMW_PORT };
    __asm__ __volatile__("inl %%dx, %%eax" : "+a"(r.eax), "+b"(r.ebx), "+c"(r.ecx), "+d"(r.edx) : : "memory");
    return r;
}

static int vmmouse_enable(void)
{
    /* Is there a backdoor at all? Without one, the in instruction reads
     * 0xFFFFFFFF and leaves EBX as it was - 0, not the magic. */
    if (backdoor(VMW_GETVERSION, 0).ebx != VMW_MAGIC) {
        return 0;
    }
    backdoor(VMW_MOUSE_CMD, VMW_MOUSE_READ_ID);
    if ((backdoor(VMW_MOUSE_STATUS, 0).eax & 0xFFFF) == 0) {
        return 0;
    }
    if (backdoor(VMW_MOUSE_DATA, 1).eax != VMW_MOUSE_VERSION) {
        return 0;
    }
    backdoor(VMW_MOUSE_CMD, VMW_MOUSE_REQUEST_ABSOLUTE);
    return 1;
}

static void vmmouse_poll(uint64_t tsc)
{
    for (int guard = 0; guard < 64; guard++) {
        const uint32_t st = backdoor(VMW_MOUSE_STATUS, 0).eax;
        if ((st & VMW_MOUSE_ERROR) == VMW_MOUSE_ERROR) {
            vmmouse_enable(); /* the queue overflowed: start over */
            return;
        }
        if ((st & 0xFFFF) < 4) {
            return;
        }
        const vmw_regs_t d = backdoor(VMW_MOUSE_DATA, 4);
        uint8_t buttons = 0;
        buttons |= (d.eax & VMW_LEFT) ? MOUSE_LEFT : 0;
        buttons |= (d.eax & VMW_RIGHT) ? MOUSE_RIGHT : 0;
        buttons |= (d.eax & VMW_MIDDLE) ? MOUSE_MIDDLE : 0;
        pos_x = (int)((uint64_t)(d.ebx & 0xFFFF) * (uint64_t)screen_w / 0x10000);
        pos_y = (int)((uint64_t)(d.ecx & 0xFFFF) * (uint64_t)screen_h / 0x10000);
        int wheel = (int)(int32_t)d.edx;
        wheel     = wheel < -8 ? -8 : wheel > 7 ? 7 : wheel;
        input_push_mouse(pos_x, pos_y, buttons, wheel, tsc);
    }
}

void ps2mouse_byte(uint8_t byte, uint64_t tsc)
{
    if (!present) {
        return;
    }
    if (absolute) {
        vmmouse_poll(tsc);
        return;
    }

    /* Byte 0 always has bit 3 set: a byte without it cannot start a packet,
     * so it is dropped, which brings a stream that lost a byte back into
     * step. */
    if (packet_len == 0 && !(byte & 0x08)) {
        return;
    }
    packet[packet_len++] = byte;
    if (packet_len < (wheel_mouse ? 4 : 3)) {
        return;
    }
    packet_len = 0;

    const uint8_t b0 = packet[0];
    if (b0 & 0xC0) {
        return; /* overflow: the movement is meaningless */
    }
    const int dx = (int)packet[1] - ((b0 & 0x10) ? 256 : 0);
    const int dy = (int)packet[2] - ((b0 & 0x20) ? 256 : 0);
    int wheel    = 0;
    if (wheel_mouse) {
        wheel = (int)(packet[3] & 0x0F);
        wheel = wheel >= 8 ? wheel - 16 : wheel;
    }
    pos_x += dx;
    pos_y -= dy; /* the mouse counts up as positive; the screen counts down */
    pos_x = pos_x < 0 ? 0 : pos_x >= screen_w ? screen_w - 1 : pos_x;
    pos_y = pos_y < 0 ? 0 : pos_y >= screen_h ? screen_h - 1 : pos_y;

    uint8_t buttons = 0;
    buttons |= (b0 & 0x01) ? MOUSE_LEFT : 0;
    buttons |= (b0 & 0x02) ? MOUSE_RIGHT : 0;
    buttons |= (b0 & 0x04) ? MOUSE_MIDDLE : 0;
    input_push_mouse(pos_x, pos_y, buttons, wheel, tsc);
}

static void mouse_irq(interrupt_frame_t *frame)
{
    (void)frame;
    const uint64_t tsc = rdtsc();
    const uint8_t  st  = inb(PS2_STATUS);
    if (st & STATUS_OUTPUT_FULL) {
        const uint8_t b = inb(PS2_DATA);
        if (st & STATUS_AUX) {
            ps2mouse_byte(b, tsc);
        } else {
            ps2kbd_byte(b, tsc);
        }
    }
    lapic_eoi();
}

void ps2mouse_init(int width, int height)
{
    screen_w = width;
    screen_h = height;
    pos_x    = width / 2;
    pos_y    = height / 2;

    if (!wait_input_clear()) {
        return;
    }
    outb(PS2_COMMAND, CMD_ENABLE_AUX);

    /* The aux port's interrupt on and its clock enabled, keeping the rest
     * of what ps2kbd_init() set. */
    wait_input_clear();
    outb(PS2_COMMAND, CMD_READ_CONFIG);
    uint8_t config = 0;
    for (int i = 0; i < 100000 && !(inb(PS2_STATUS) & STATUS_OUTPUT_FULL); i++) {
        cpu_pause();
    }
    config = inb(PS2_DATA);
    config = (uint8_t)((config | CONFIG_AUX_IRQ) & ~CONFIG_AUX_CLOCK_OFF);
    wait_input_clear();
    outb(PS2_COMMAND, CMD_WRITE_CONFIG);
    wait_input_clear();
    outb(PS2_DATA, config);

    if (!mouse_send(MOUSE_SET_DEFAULTS)) {
        serial_puts("[mouse] no PS/2 mouse answering; mouse disabled\n");
        return;
    }

    /* The IntelliMouse knock: sample rates 200, 100, 80 in a row, and a
     * mouse with a wheel answers the next "get ID" with 3 instead of 0, and
     * from then on sends four-byte packets. */
    mouse_send(MOUSE_SAMPLE_RATE);
    mouse_send(200);
    mouse_send(MOUSE_SAMPLE_RATE);
    mouse_send(100);
    mouse_send(MOUSE_SAMPLE_RATE);
    mouse_send(80);
    uint8_t id = 0;
    if (mouse_send(MOUSE_GET_ID) && read_aux(&id)) {
        wheel_mouse = id == 3;
    }
    if (!mouse_send(MOUSE_ENABLE)) {
        serial_puts("[mouse] PS/2 mouse would not enable; mouse disabled\n");
        return;
    }

    absolute = vmmouse_enable();
    present  = 1;
    idt_register_handler(IDT_VECTOR_MOUSE, mouse_irq);
    ioapic_route_isa(ISA_IRQ_MOUSE, IDT_VECTOR_MOUSE, lapic_id());

    serial_printf("[mouse] PS/2 mouse on IRQ 12, id %u (%s), %s\n", (uint64_t)id,
                  wheel_mouse ? "wheel" : "no wheel",
                  absolute ? "absolute through the VMware backdoor" : "relative");
}
