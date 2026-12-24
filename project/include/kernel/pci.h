/* PCI: every function on the machine, found once, and what took each.
 *
 * The configuration space is read through the legacy ports (pci_read() and
 * pci_write(), in kernel/dev/ahci.c, declared in disk.h). The older drivers
 * each look through the first few buses for their own class; this list is
 * found by walking the bridges from bus 0, so it reaches a device behind a
 * PCI Express root port on whatever bus number the firmware gave it - on a
 * laptop that is where the network card and the SSD are. It is made the
 * first time anything asks, which costs a few hundred register reads.
 *
 * A driver that takes a function says so with pci_claim(), and lspci shows
 * it beside the device: on a machine nobody here can see, that is how a
 * boot log tells which device found its driver and which did not. */
#ifndef NYRF_PCI_H
#define NYRF_PCI_H

#include <stdint.h>

#define PCI_MAX 128

typedef struct {
    uint8_t     bus, dev, fn;
    uint8_t     revision;
    uint8_t     header;      /* 0 a device, 1 a bridge to another bus */
    uint8_t     secondary;   /* a bridge's bus on the far side */
    uint16_t    vendor, device;
    uint16_t    sub_vendor, sub_device;
    uint32_t    class_code;  /* class << 16 | subclass << 8 | programming interface */
    uint32_t    bar[6];      /* as read; a 64-bit BAR takes two */
    const char *driver;      /* what claimed it, or NULL */
} pci_dev_t;

int              pci_count(void); /* the functions found (the scan runs on the first call) */
const pci_dev_t *pci_get(int i);
/* The nth function (from 0) with this vendor and device, or NULL. */
const pci_dev_t *pci_find(uint16_t vendor, uint16_t device, int nth);
void             pci_claim(int bus, int dev, int fn, const char *driver);

/* BAR i as a memory address - a 64-bit BAR joined with the next - or 0 if
 * it is an I/O port BAR or empty. */
uint64_t pci_bar_address(const pci_dev_t *d, int i);
/* BAR i read again from the device, and if the firmware left it empty
 * (a 64-bit BAR on bus 0), sized and given an address of nyrf's choosing
 * (see pci.c): the address, or 0 if it has none. */
uint64_t pci_place_bar(const pci_dev_t *d, int i);
/* The first memory BAR's address, and its index; 0 if there is none. */
uint64_t pci_first_memory_bar(const pci_dev_t *d, int *index);
/* Memory decoding and bus mastering on; legacy interrupts off, since
 * everything here polls. */
void     pci_enable(const pci_dev_t *d);
/* A capability's offset in configuration space, or 0. */
int      pci_capability(const pci_dev_t *d, uint8_t id);
/* Into D0 if power management left it asleep: 1 if it is in D0 now. */
int      pci_power_on(const pci_dev_t *d);

const char *pci_class_name(uint32_t class_code);
const char *pci_vendor_name(uint16_t vendor);
/* What the device is, for the ones this machine's users have; NULL if unknown. */
const char *pci_device_name(uint16_t vendor, uint16_t device);

#endif /* NYRF_PCI_H */
