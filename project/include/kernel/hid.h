/* HID: report descriptors parsed into the fields of each report
 * (kernel/dev/hid.c), and a touchpad made of them (kernel/dev/touchpad.c).
 *
 * A HID device describes its reports in a small bytecode: global items
 * (usage page, logical range, report size, count and ID) that stay until
 * changed, local items (usages) that last until the next main item, and
 * main items - Input, Output, Feature - each of which lays down count
 * fields of size bits at the next place in its report. Collections group
 * them: an application collection is one device (a mouse, a touch pad, its
 * configuration), and a touch pad has a logical collection per finger.
 *
 * The parser keeps every non-constant field with the application
 * collection and the finger it is in, and where it starts: the bit offset
 * after the report ID byte. A variable main item with several usages
 * becomes one field per usage (X, then Y); an array, or a block of more
 * than sixteen values, stays one field. Nothing is allocated, and nothing
 * here touches hardware, so the host can test it (tools/test/hid_test.c). */
#ifndef NYRF_HID_H
#define NYRF_HID_H

#include <stddef.h>
#include <stdint.h>

#define HID_INPUT   0
#define HID_OUTPUT  1
#define HID_FEATURE 2

#define HID_CONSTANT 0x01
#define HID_VARIABLE 0x02
#define HID_RELATIVE 0x04

#define HID_PAGE_DESKTOP   0x01
#define HID_PAGE_BUTTON    0x09
#define HID_PAGE_CONSUMER  0x0C
#define HID_PAGE_DIGITIZER 0x0D

#define HID_FIELDS_MAX 160

typedef struct {
    uint8_t  type, report_id, flags, size;
    uint16_t count;           /* 1 for a field split from a variable item */
    uint16_t page, usage;     /* an array's usages run from usage to usage_max */
    uint16_t usage_max;
    uint32_t bit;             /* where it starts, after the report ID */
    int32_t  min, max;        /* the logical range */
    int32_t  phys_min, phys_max;
    uint16_t app_page, app_usage; /* the application collection it is in */
    uint8_t  finger;          /* a touch pad's finger collection, from 1; 0 outside one */
} hid_field_t;

typedef struct {
    hid_field_t field[HID_FIELDS_MAX];
    int         nfields;
    int         uses_ids;     /* every report starts with its ID byte */
    int         dropped;      /* fields that did not fit */
    int         fingers;      /* the most finger collections in one touch pad */
    uint16_t    bits[3][256]; /* each report's length, in bits, by type and ID */
} hid_desc_t;

/* 1 if the descriptor parsed to the end. */
int hid_parse(const uint8_t *d, size_t len, hid_desc_t *out);
/* A field by where it is and what it is; finger 0 matches outside a finger
 * collection only, -1 anywhere. NULL if there is none. */
const hid_field_t *hid_find(const hid_desc_t *h, int type, uint16_t app_page, uint16_t app_usage, uint16_t page,
                            uint16_t usage, int finger);
/* Element i of a field in a report (after its ID byte), sign-extended
 * when the logical range is; 0 past the report's end. */
int32_t hid_get(const hid_field_t *f, const uint8_t *data, size_t len, int element);
/* Writes a value into a report being built. */
void    hid_put(const hid_field_t *f, uint8_t *data, size_t len, uint32_t value);
/* A report's length in bytes, its ID not counted. */
size_t  hid_report_size(const hid_desc_t *h, int type, int id);

/* -- a touchpad (touchpad.c) --------------------------------------------------------
 *
 * Either kind of report a precision touchpad sends: the mouse collection's
 * relative movement and buttons, which it sends until told otherwise, and
 * the touch pad collection's contacts - each finger's position, tip
 * switch and confidence, the scan time, the contact count and the button
 * under the pad - once its Input Mode feature is set to 3. From contacts
 * come: one finger moving the pointer, with acceleration; two scrolling;
 * a tap a left click and a two-finger tap a right click; the pad pressed
 * down a left click, or a right click with two fingers on it or in its
 * bottom-right corner. Palms (confidence 0) are ignored. */

#define TOUCH_SLOTS 5

typedef struct {
    int      ptp;                  /* a touch pad collection was found */
    int      uses_ids;
    uint8_t  tp_id, mouse_id;
    int      slots;
    const hid_field_t *tip[TOUCH_SLOTS], *conf[TOUCH_SLOTS], *cid[TOUCH_SLOTS], *x[TOUCH_SLOTS], *y[TOUCH_SLOTS];
    const hid_field_t *scan, *count, *button;
    const hid_field_t *mb[3], *mx, *my, *mwheel;
    const hid_field_t *input_mode, *surface_switch, *button_switch;
    int32_t  xmin, xmax, ymin, ymax;
    /* what the fingers are doing */
    struct {
        int      down, id, x, y, sx, sy; /* sx, sy: where it came down */
        uint64_t since;
    } c[TOUCH_SLOTS];
    int      fingers_max;      /* in this touch, from the first finger down to the last up */
    uint64_t touch_start;
    int      moved;            /* the touch went further than a tap may */
    int      acc_x, acc_y, acc_wheel; /* left over: 1/256 pixels; pad units short of a notch */
    uint8_t  buttons, pad_buttons;
    int      px, py, screen_w, screen_h;
    uint8_t  last[64];
    size_t   last_len;
    uint64_t reports, repeated;
} touchpad_t;

/* Its fields found in a parsed descriptor: 1 if it is a touchpad or a mouse. */
int  touchpad_setup(touchpad_t *t, const hid_desc_t *h);
/* One input report as the device sent it, its ID byte first if it uses
 * IDs. Turns it into pointer events. now is in nanoseconds. */
void touchpad_report(touchpad_t *t, const uint8_t *r, size_t len, uint64_t now);

#endif /* NYRF_HID_H */
