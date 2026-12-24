#ifndef NYRF_USB_H
#define NYRF_USB_H

#include <stddef.h>
#include <stdint.h>

/* USB: an xHCI host controller, and the keyboards and mice on it
 * (kernel/dev/xhci.c). Their keys and movement go into the same input queue
 * as the PS/2 ones, so nothing above this knows which it was. Devices of
 * other kinds go to the class drivers below. */

typedef struct {
    int         port, speed; /* speed: 1 full, 2 low, 3 high, 4 and up super */
    const char *kind;        /* "keyboard", "mouse", "tablet", or what a class driver says */
    uint16_t    vendor, product;
    char        name[48];    /* the device's own, if it says */
} usb_info_t;

int usb_init(void);                     /* at boot: 1 if there is a controller */
int usb_list(usb_info_t *out, int max); /* the devices in use; -1 without a controller */
int usb_ports(void);

/* -- class drivers -----------------------------------------------------------------
 *
 * A device that is not a keyboard or a pointer is offered to the class
 * drivers (kernel/dev/usbnet.c, for now the only one), every configuration
 * it has in turn. The driver that scores one highest gets the device, set
 * to that configuration, and from then on works it through these calls.
 * They run in the USB task - the controller's events are taken there, and
 * a driver's done() is called from it - except usb_queue(), which any task
 * may call: the network task sends that way.
 *
 * A transfer is one TRB: up to 64 KiB, in one physically contiguous buffer
 * that does not cross a 64 KiB boundary (a page always qualifies). Each
 * endpoint's transfers finish in the order they were queued. When one
 * fails and the endpoint halts, the USB task resets it and moves it past
 * the failed transfer; the ones queued after it then go ahead. */

typedef struct usb_dev usb_dev_t;

typedef struct {
    uint8_t  address;  /* bit 7 set: IN */
    uint8_t  type;     /* 2 bulk, 3 interrupt */
    uint16_t mps;      /* the largest packet */
    uint8_t  interval; /* as the endpoint descriptor says */
    uint8_t  burst;    /* SuperSpeed: from the companion descriptor, else 0 */
} usb_endpoint_t;

typedef struct {
    const char *name;
    /* A whole configuration descriptor: how well the driver serves it, 0
     * for not at all. */
    int  (*match)(const uint8_t *cfg, int len);
    /* The device, now in that configuration: 1 if the driver took it. On 0
     * the driver must have let go of everything. */
    int  (*attach)(usb_dev_t *d, const uint8_t *cfg, int len);
    /* A transfer finished: its endpoint (from usb_open()), the tag it was
     * queued with, whether it worked, and the bytes moved. */
    void (*done)(usb_dev_t *d, int ep, uint32_t tag, int ok, uint32_t bytes);
    void (*poll)(usb_dev_t *d);   /* every pass of the USB task, about every 2 ms */
    void (*detach)(usb_dev_t *d); /* unplugged: before the controller lets the slot go */
} usb_class_t;

extern const usb_class_t usbnet_class, usbstore_class;

/* A control transfer on endpoint 0, up to 2048 bytes: 1 if the device did it. */
int  usb_control(usb_dev_t *d, uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint16_t len, void *buf);
/* A string descriptor, as ASCII ('?' for anything else); "" if there is none. */
void usb_string(usb_dev_t *d, uint8_t index, char *out, size_t cap);
/* Opens up to three endpoints in one go: they are 0..n-1 from then on.
 * 1 if the controller took them all. */
int  usb_open(usb_dev_t *d, const usb_endpoint_t *eps, int n);
/* One transfer on endpoint ep: 1 if queued, 0 if its ring is full or the
 * device is gone. */
int  usb_queue(usb_dev_t *d, int ep, uint64_t phys, uint32_t len, uint32_t tag);
int  usb_speed(const usb_dev_t *d);
const char *usb_product_name(const usb_dev_t *d);
/* What usb_list() calls the device: "network (CDC-ECM)". */
void usb_describe(usb_dev_t *d, const char *what);

/* -- the network devices (kernel/dev/usbnet.c) --------------------------------------- */

typedef struct {
    int         present, link, speed; /* speed: the link's Mb/s, if the device said */
    int         bus_speed;            /* as usb_info_t's */
    const char *mode;                 /* "CDC-ECM", "CDC-NCM", "RNDIS" */
    const char *prefer;               /* the order a new device's functions are taken in */
    char        name[64];
    uint64_t    rx_dropped, tx_full;
} usbnet_info_t;

void usbnet_info(usbnet_info_t *out);
/* "auto", "ecm", "ncm" or "rndis": taken first from the next device that
 * offers it. 1 if the name is one of those. */
int  usbnet_prefer(const char *mode);

#endif
