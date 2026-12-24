/* I2C: the Intel LPSS controllers of a laptop's chipset (kernel/dev/i2c_dw.c),
 * and the HID devices on them - the touchpad above all (kernel/dev/i2c_hid.c).
 *
 * An Intel laptop's touchpad is not on PS/2 or USB but on I2C: a
 * DesignWare I2C master behind the chipset's LPSS ("low power subsystem"),
 * one PCI function per bus, and on one of the buses a device speaking HID
 * over I2C. Windows finds it in ACPI (an I2cSerialBus resource names the
 * bus and the address, a GpioInt the interrupt line); there is no AML
 * interpreter here, so the tables are searched for those resources by
 * their bytes, and the usual addresses are probed on every bus besides.
 * The device is polled rather than interrupted, from a task started after
 * boot, so a bus that hangs never stalls anything else. */
#ifndef NYRF_I2C_H
#define NYRF_I2C_H

#include <kernel/pci.h>

#include <stddef.h>
#include <stdint.h>

#define I2C_ENACK    -1 /* nobody answered at the address */
#define I2C_EABORT   -2 /* the transfer was abandoned: a byte not acknowledged, arbitration lost */
#define I2C_ETIMEOUT -3

typedef struct {
    const pci_dev_t  *pci;
    volatile uint8_t *regs;
    int               index;            /* n of the firmware's I2Cn; -1 if not known */
    int               tx_depth, rx_depth;
    uint32_t          clk_khz;          /* the controller's input clock, as assumed */
    int               fast, ready;
    uint32_t          version;          /* IC_COMP_VERSION: "1.21a" is 0x3132312A */
    uint32_t          last_abort;       /* IC_TX_ABRT_SOURCE of the last abort */
} i2c_bus_t;

#define I2C_BUSES_MAX 8

/* The LPSS I2C controllers on PCI, found and brought out of reset: how many. */
int        i2c_dw_find(i2c_bus_t *out, int max);
/* Standard mode (100 kHz) or fast (400 kHz): 1 if the controller took it. */
int        i2c_dw_setup(i2c_bus_t *b, int fast);
/* Writes w, then - with a repeated start - reads r, at a 7-bit address:
 * 0, or an I2C_E* error. Either length may be 0. Sleeps while it waits. */
int        i2c_xfer(i2c_bus_t *b, uint8_t addr, const uint8_t *w, size_t wlen, uint8_t *r, size_t rlen);

void i2c_init(void);                     /* at boot: the task that finds the touchpad and polls it */
void i2c_info_lines(const char *indent); /* for hwinfo: the controllers and what is on them */

#endif /* NYRF_I2C_H */
