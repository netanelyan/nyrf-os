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
    uint16_t unit;            /* the HID unit code: 0x11 centimetres, 0x13 inches */
    int8_t   unit_exp;        /* and its power of ten: the physical range is in 10^unit_exp units */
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
 * under the pad - once its Input Mode feature is set to 3.
 *
 * A pad may name every finger in each report (parallel), or one finger a
 * report (hybrid: the first report of a scan carries the count of them
 * all, the rest a count of 0); either way the reports of one scan are put
 * together into a frame before anything is made of them.
 *
 * From frames come, as on a Mac: one finger moving the pointer, faster
 * the faster it goes; two scrolling, either way, with the page carried on
 * a little after they lift; a tap a left click, two fingers tapping a
 * right click, three a middle one, and a tap then a touch that moves a
 * drag; the pad pressed down a left click, or a right click with two
 * fingers on it or in its bottom-right corner. A finger the pad is not
 * confident of - a palm - is not a finger, and a thumb resting at the
 * bottom while another finger works does not count either. */

#define TOUCH_SLOTS 5

/* What a person may change, kept in ~/.config/desktop by Settings:
 * tap=1, natural=1, tpspeed=5. */
typedef struct {
    int tap;     /* tapping clicks */
    int natural; /* scrolling moves the page the way the fingers go */
    int speed;   /* the pointer, 1 (slow) to 10; 5 by default */
} touchpad_prefs_t;

extern touchpad_prefs_t touchpad_prefs;

typedef struct {
    int      ptp;                  /* a touch pad collection was found */
    int      uses_ids;
    uint8_t  tp_id, mouse_id;
    int      slots;                /* fingers one report can carry */
    const hid_field_t *tip[TOUCH_SLOTS], *conf[TOUCH_SLOTS], *cid[TOUCH_SLOTS], *x[TOUCH_SLOTS], *y[TOUCH_SLOTS];
    const hid_field_t *scan, *count, *button;
    const hid_field_t *mb[3], *mx, *my, *mwheel;
    const hid_field_t *input_mode, *surface_switch, *button_switch;
    int32_t  xmin, xmax, ymin, ymax;
    int32_t  um_x, um_y;           /* micrometres a pad unit, times 16 */
    int      width_mm, height_mm;
    /* the frame being put together */
    struct {
        int id, tip, conf, x, y;
    } f[TOUCH_SLOTS];
    int      fn, fwant, fbutton;
    uint32_t fscan;
    uint64_t fsince;
    /* what the fingers are doing */
    struct {
        int      down, id, x, y, sx, sy; /* sx, sy: where it came down */
        int      thumb;                  /* resting at the bottom while another works */
    } c[TOUCH_SLOTS];
    uint32_t last_scan;
    int      have_scan;
    uint64_t last_frame;       /* ns */
    int      fingers_max;      /* in this touch, from the first finger down to the last up */
    uint64_t touch_start;
    int      moved, pressed, palm, scrolled; /* this touch: went further than a tap, pressed the pad, ... */
    int      state;            /* tapping: TAP_* in touchpad.c */
    uint64_t tap_at;
    int      speed;            /* the finger's, mm/s, smoothed */
    int      acc_x, acc_y;     /* left over: 1/256 pixels */
    int      sacc_x, sacc_y;   /* and 1/256 notches */
    int      axis;             /* the scroll's: 0 not yet, 1 up and down, 2 across, 3 both */
    int      ax_x, ax_y;       /* micrometres moved before the axis was chosen */
    int      vel_x, vel_y;     /* the scroll's speed: 1/256 notches a second */
    uint64_t scroll_at;        /* the last scroll step */
    int      coasting;
    uint64_t coast_at;
    uint64_t still_until;      /* the pointer held still: just after the pad clicked */
    uint8_t  buttons, pad_buttons, tap_button;
    int      px, py, screen_w, screen_h;
    uint8_t  last[64];
    size_t   last_len;
    uint64_t reports, repeated, frames, hybrid_reports; /* hybrid: reports that finished another's frame */
} touchpad_t;

/* Its fields found in a parsed descriptor: 1 if it is a touchpad or a mouse. */
int  touchpad_setup(touchpad_t *t, const hid_desc_t *h);
/* One input report as the device sent it, its ID byte first if it uses
 * IDs. Turns it into pointer events. now is in nanoseconds. */
void touchpad_report(touchpad_t *t, const uint8_t *r, size_t len, uint64_t now);
/* Time passing with no report: a tap's button let go once no drag
 * follows, a scroll coasting to a stop. Every few milliseconds. */
void touchpad_tick(touchpad_t *t, uint64_t now);

/* What touchpad.c drives: the kernel's input queue, or a test's record of
 * it. hwheel is sideways, positive to the right. */
void touchpad_out(int x, int y, uint8_t buttons, int wheel, int hwheel);
void touchpad_where(int *x, int *y, int *w, int *h);

#endif /* NYRF_HID_H */
