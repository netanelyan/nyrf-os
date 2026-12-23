#ifndef NYRF_USB_H
#define NYRF_USB_H

#include <stdint.h>

/* USB: an xHCI host controller, and the keyboards and mice on it
 * (kernel/dev/xhci.c). Their keys and movement go into the same input queue
 * as the PS/2 ones, so nothing above this knows which it was. */

typedef struct {
    int         port, speed; /* speed: 1 full, 2 low, 3 high, 4 and up super */
    const char *kind;        /* "keyboard", "mouse", "tablet" */
    uint16_t    vendor, product;
    char        name[48];    /* the device's own, if it says */
} usb_info_t;

int usb_init(void);                     /* at boot: 1 if there is a controller */
int usb_list(usb_info_t *out, int max); /* the devices in use; -1 without a controller */
int usb_ports(void);

#endif
