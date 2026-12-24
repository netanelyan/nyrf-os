/* The screen's backlight. See include/kernel/backlight.h.
 *
 * On Intel graphics from Cannon Point's on (Ice Lake, Tiger Lake, Alder
 * Lake) the panel's backlight is a PWM in the display engine, two of them,
 * at 0xC8250 and 0xC8350 of the GPU's first BAR: a control register (bit
 * 31: on), the period in the PWM's own clock, and the duty - how much of
 * each period the light is on. This is what Linux's i915 drives as the
 * "CNP" backlight. The firmware sets one going before the OS starts; it is
 * read, logged, and - if it is on, its period not 0 and its duty within it
 * - only its duty is ever written, never the rest. A panel that takes its
 * brightness over the DisplayPort AUX channel instead shows no PWM on, and
 * is left alone.
 *
 * The duty is never set below a twentieth of the period: a screen turned
 * black could not be seen to be turned up again. */

#include <kernel/backlight.h>
#include <kernel/bootlog.h>
#include <kernel/pci.h>
#include <kernel/vmm.h>

#define PWM_CTL(c)  (0x250 + (c) * 0x100) /* from 0xC8000 */
#define PWM_FREQ(c) (0x254 + (c) * 0x100)
#define PWM_DUTY(c) (0x258 + (c) * 0x100)
#define PWM_ON      (1u << 31)
#define LEVEL_MIN   5

static volatile uint8_t *regs;
static int               tried, present, controller, level;
static uint32_t          period;

static uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(regs + o); }
static void     w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(regs + o) = v; }

int backlight_init(void)
{
    if (tried) {
        return present;
    }
    tried               = 1;
    const pci_dev_t *gpu = NULL;
    for (int i = 0; i < pci_count() && gpu == NULL; i++) {
        const pci_dev_t *p = pci_get(i);
        gpu = p->vendor == 0x8086 && (p->class_code >> 16) == 0x03 ? p : NULL;
    }
    if (gpu == NULL) {
        return 0; /* not Intel graphics: nothing said, as in a virtual machine */
    }
    const uint64_t base = pci_bar_address(gpu, 0);
    if (base == 0 || (regs = vmm_map_phys(base + 0xC8000, 0x1000, VMM_WRITE | VMM_NOCACHE)) == NULL) {
        klog("[backlight] %02x:%02x.%u %04x:%04x: its registers could not be reached\n", gpu->bus, gpu->dev, gpu->fn,
             gpu->vendor, gpu->device);
        return 0;
    }
    uint32_t ctl[2], freq[2], duty[2];
    for (int c = 0; c < 2; c++) {
        ctl[c] = r32(PWM_CTL(c)), freq[c] = r32(PWM_FREQ(c)), duty[c] = r32(PWM_DUTY(c));
    }
    klog("[backlight] %02x:%02x.%u %04x:%04x: PWM 1 control %08x, period %u, duty %u; PWM 2 control %08x, period %u, "
         "duty %u\n",
         gpu->bus, gpu->dev, gpu->fn, gpu->vendor, gpu->device, ctl[0], freq[0], duty[0], ctl[1], freq[1], duty[1]);
    controller = -1;
    for (int c = 0; c < 2 && controller < 0; c++) {
        if ((ctl[c] & PWM_ON) && freq[c] >= 20 && freq[c] != 0xFFFFFFFFu && duty[c] <= freq[c]) {
            controller = c;
        }
    }
    if (controller < 0) {
        klog("[backlight] no PWM on: the panel's brightness is not set this way, and is left as it is\n");
        return 0;
    }
    period  = freq[controller];
    level   = (int)(((uint64_t)duty[controller] * 100 + period / 2) / period);
    level   = level < LEVEL_MIN ? LEVEL_MIN : level;
    present = 1;
    klog("[backlight] PWM %d drives the panel: %d%%\n", controller + 1, level);
    return 1;
}

int backlight_available(void)
{
    return present;
}

int backlight_level(void)
{
    return present ? level : 100;
}

void backlight_set(int percent)
{
    if (!present) {
        return;
    }
    level          = percent < LEVEL_MIN ? LEVEL_MIN : percent > 100 ? 100 : percent;
    uint32_t duty  = (uint32_t)((uint64_t)period * (uint64_t)level / 100);
    const uint32_t floor = period / 20 > 0 ? period / 20 : 1;
    duty           = duty < floor ? floor : duty > period ? period : duty;
    w32(PWM_DUTY(controller), duty);
}
