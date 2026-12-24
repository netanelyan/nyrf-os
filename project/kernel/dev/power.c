/* Switching the machine off, or starting it again - after saving what is
 * kept on disk (include/kernel/disk.h), so neither loses anything. */

#include <kernel/acpi.h>
#include <kernel/bootlog.h>
#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/serial.h>

static void save_first(void)
{
    bootlog_flush();
    if (persist_available()) {
        persist_sync();
    }
}

void power_reboot(void)
{
    save_first();
    /* The 8042 keyboard controller has a line to the CPU's reset pin - the
     * PC/AT's way back out of protected mode - and command 0xFE pulses it. */
    for (int i = 0; i < 100000 && (inb(0x64) & 0x02); i++) {
        cpu_pause();
    }
    outb(0x64, 0xFE);

    /* If that did nothing: a triple fault. With an empty IDT the breakpoint
     * cannot be delivered, nor the fault that causes, and the CPU resets. */
    struct {
        uint16_t limit;
        uint64_t base;
    } __attribute__((packed)) no_idt = { 0, 0 };
    __asm__ __volatile__("lidt %0\n\tint3" : : "m"(no_idt));
}

int power_off(void)
{
    save_first();
    serial_puts("[power] switching off\n");
    acpi_poweroff();
    /* No ACPI that answered: the emulators' own ports, QEMU's and then
     * Bochs's - harmless anywhere else. */
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    return -1;
}
