/* The ACPI search for I2C devices (kernel/dev/i2c_hid.c), on the host,
 * over table files: a DSDT and SSDTs, as acpidump writes them, or as
 * Windows keeps them under HKLM\HARDWARE\ACPI (each table's value is the
 * table, byte for byte).
 *
 *   cc -O1 -Wall -Wextra -I include -o build/acpi_i2c_test tools/test/acpi_i2c_test.c
 *   build/acpi_i2c_test DSDT.bin SSDT*.bin
 *
 * It prints what the kernel would log at boot, the "[i2c]   ACPI: ..."
 * lines, and fails if no HID-over-I2C device is found. */

#include "../../kernel/dev/i2c_hid.c"
#include "../../kernel/dev/hid.c"
#include "../../kernel/dev/touchpad.c"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

void klog(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}
int ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}
uint64_t cpu_irqoff_start, cpu_irqoff_max; /* irq_save()'s, never run here */
int  term_printf(const char *fmt, ...) { (void)fmt; return 0; }
void term_display_size(int *w, int *h) { *w = 1280, *h = 800; }
void input_push_mouse_wheels(int x, int y, uint8_t b, int w, int hw, uint64_t tsc) { (void)x, (void)y, (void)b, (void)w, (void)hw, (void)tsc; }
void input_mouse_position(int *x, int *y) { *x = *y = -1; }
const void *acpi_dsdt(void) { return NULL; }
const void *acpi_find_table_nth(const char *s, int n) { (void)s, (void)n; return NULL; }
int  i2c_xfer(i2c_bus_t *b, uint8_t a, const uint8_t *w, size_t wl, uint8_t *r, size_t rl)
{
    (void)b, (void)a, (void)w, (void)wl, (void)r, (void)rl;
    return I2C_ENACK;
}
int      i2c_dw_find(i2c_bus_t *out, int max) { (void)out, (void)max; return 0; }
int      i2c_dw_setup(i2c_bus_t *b, int fast) { (void)b, (void)fast; return 1; }
void     sched_sleep(uint64_t t) { (void)t; }
int      sched_create(const char *n, task_entry_t e, void *a, uint32_t p) { (void)n, (void)e, (void)a, (void)p; return 1; }
void     sched_exit(void) { exit(0); }
uint64_t timer_now_ns(void) { return 0; }
uint64_t timer_ms_to_ticks(uint64_t ms) { return ms; }
void    *kmalloc(size_t n) { return malloc(n); }
void    *kzalloc(size_t n) { return calloc(1, n); }
void     kfree(void *p) { free(p); }

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        if (f == NULL) {
            perror(argv[i]);
            return 2;
        }
        static uint8_t t[4 << 20];
        const size_t   n = fread(t, 1, sizeof(t), f);
        fclose(f);
        if (n < 36 || get32(t + 4) != n) {
            printf("%s: %zu bytes, but the table says %u: skipped\n", argv[i], n, (unsigned)(n >= 8 ? get32(t + 4) : 0));
            continue;
        }
        scan_aml(t, (uint32_t)n);
    }
    /* What scan_acpi() logs. */
    for (int i = 0; i < nhints; i++) {
        const hint_t *h = &hints[i];
        printf("hint %d: %s%s, %d address(es) first 0x%02x, %u kHz, bus %s (I2C%d), descriptor register %d, GPIO pin %d %s\n", i,
               h->hid[0] ? h->hid : "-", h->hid_i2c ? " [PNP0C50]" : "", h->naddr, h->addr[0], (unsigned)(h->speed / 1000),
               h->bus, h->bus_index, h->desc_reg, h->gpio_pin, h->gpio);
    }
    int touch = 0;
    for (int i = 0; i < nhints; i++) {
        touch += touch_like(&hints[i]) && hints[i].bus_index >= 0;
    }
    printf(touch ? "a touchpad's place found\n" : "NO touchpad found\n");
    return touch ? 0 : 1;
}
