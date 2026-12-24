/* The HID parser and the touchpad interpreter (kernel/dev/hid.c,
 * kernel/dev/touchpad.c), on the host.
 *
 * The descriptor is the one Microsoft gives as its sample of a Windows
 * precision touchpad - the layout ELAN's and Synaptics' I2C touchpads
 * follow: a touch pad collection with a logical collection per finger
 * (confidence, tip switch, contact ID, X, Y), the scan time, the contact
 * count and the pad's button; a configuration collection with the Input
 * Mode feature; and a mouse collection, which the pad reports through
 * until the input mode is set. Two fingers here, as the sample has five
 * of the same.
 *
 * Reports are built with hid_put() into the fields the parser found, and
 * what the touchpad makes of them is checked: a finger moving the pointer,
 * a tap clicking, two fingers tapping for the right button and scrolling,
 * the pad pressed down, a report read twice ignored, the mouse collection.
 *
 *   cc -O1 -Wall -Wextra -I include -o build/hid_test tools/test/hid_test.c && build/hid_test
 */

#include "../../kernel/dev/hid.c"
#include "../../kernel/dev/touchpad.c"

#include <stdio.h>

static const uint8_t ptp_desc[] = {
    0x05, 0x0D, 0x09, 0x05, 0xA1, 0x01, /* Digitizer, Touch Pad, application */
    0x85, 0x01,                         /* report 1 */
    /* finger 1 */
    0x09, 0x22, 0xA1, 0x02, 0x15, 0x00, 0x25, 0x01, 0x09, 0x47, 0x09, 0x42, 0x95, 0x02, 0x75, 0x01, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x02, 0x25, 0x02, 0x09, 0x51, 0x81, 0x02, 0x75, 0x01, 0x95, 0x04, 0x81, 0x03,
    0x05, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x0F, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x13, 0x09, 0x30, 0x35, 0x00,
    0x46, 0x90, 0x01, 0x95, 0x01, 0x81, 0x02, 0x46, 0x13, 0x01, 0x09, 0x31, 0x81, 0x02, 0xC0,
    /* finger 2 */
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, 0x15, 0x00, 0x25, 0x01, 0x09, 0x47, 0x09, 0x42, 0x95, 0x02, 0x75, 0x01,
    0x81, 0x02, 0x95, 0x01, 0x75, 0x02, 0x25, 0x02, 0x09, 0x51, 0x81, 0x02, 0x75, 0x01, 0x95, 0x04, 0x81, 0x03,
    0x05, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x0F, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x13, 0x09, 0x30, 0x35, 0x00,
    0x46, 0x90, 0x01, 0x95, 0x01, 0x81, 0x02, 0x46, 0x13, 0x01, 0x09, 0x31, 0x81, 0x02, 0xC0,
    /* scan time, contact count, the button */
    0x55, 0x0C, 0x66, 0x01, 0x10, 0x47, 0xFF, 0xFF, 0x00, 0x00, 0x27, 0xFF, 0xFF, 0x00, 0x00, 0x75, 0x10, 0x95,
    0x01, 0x05, 0x0D, 0x09, 0x56, 0x81, 0x02, 0x09, 0x54, 0x25, 0x7F, 0x95, 0x01, 0x75, 0x08, 0x81, 0x02,
    0x05, 0x09, 0x09, 0x01, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, 0x95, 0x07, 0x81, 0x03,
    /* the feature: contact count maximum and pad type */
    0x05, 0x0D, 0x85, 0x02, 0x09, 0x55, 0x09, 0x59, 0x75, 0x04, 0x95, 0x02, 0x25, 0x0F, 0xB1, 0x02,
    /* the certification blob: 256 bytes, vendor page */
    0x06, 0x00, 0xFF, 0x85, 0x05, 0x09, 0xC5, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x96, 0x00, 0x01,
    0xB1, 0x02, 0xC0,
    /* configuration: input mode, and the surface and button switches */
    0x05, 0x0D, 0x09, 0x0E, 0xA1, 0x01, 0x85, 0x03, 0x09, 0x22, 0xA1, 0x02, 0x09, 0x52, 0x15, 0x00, 0x25, 0x0A,
    0x75, 0x08, 0x95, 0x01, 0xB1, 0x02, 0xC0, 0x09, 0x22, 0xA1, 0x00, 0x85, 0x04, 0x09, 0x57, 0x09, 0x58,
    0x75, 0x01, 0x95, 0x02, 0x25, 0x01, 0xB1, 0x02, 0x95, 0x06, 0xB1, 0x03, 0xC0, 0xC0,
    /* the mouse */
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x06, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x02,
    0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31,
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06, 0xC0, 0xC0,
};

/* -- what the touchpad drives ------------------------------------------------------------- */

static int px = 640, py = 400, events, last_buttons, wheel_sum, presses[8];
void touchpad_out(int x, int y, uint8_t buttons, int wheel)
{
    if (buttons != last_buttons && buttons != 0) {
        presses[buttons & 7]++;
    }
    px = x, py = y, last_buttons = buttons, wheel_sum += wheel, events++;
}
void touchpad_where(int *x, int *y, int *w, int *h)
{
    *x = px, *y = py, *w = 1280, *h = 800;
}

static int errors;
#define CHECK(cond, ...)                                      \
    do {                                                      \
        if (!(cond)) {                                        \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);       \
            printf(__VA_ARGS__);                              \
            printf("\n");                                     \
            errors++;                                         \
        }                                                     \
    } while (0)

static hid_desc_t h;
static touchpad_t t;
static uint16_t   scan;
static uint64_t   now;

typedef struct {
    int down, id, x, y;
} finger_t;

/* A touch pad report: report ID, then the fields. */
static void report(const finger_t *f, int n, int button)
{
    uint8_t      r[64] = { 0 };
    const size_t len   = hid_report_size(&h, HID_INPUT, 1);
    r[0]               = 1;
    for (int i = 0; i < n; i++) {
        hid_put(t.tip[i], r + 1, len, (uint32_t)f[i].down);
        hid_put(t.conf[i], r + 1, len, 1);
        hid_put(t.cid[i], r + 1, len, (uint32_t)f[i].id);
        hid_put(t.x[i], r + 1, len, (uint32_t)f[i].x);
        hid_put(t.y[i], r + 1, len, (uint32_t)f[i].y);
    }
    int down = 0;
    for (int i = 0; i < n; i++) {
        down += f[i].down;
    }
    hid_put(t.count, r + 1, len, (uint32_t)n);
    hid_put(t.scan, r + 1, len, scan += 80); /* 8 ms of 100 us */
    hid_put(t.button, r + 1, len, (uint32_t)button);
    now += 8000000;
    touchpad_report(&t, r, len + 1, now);
    (void)down;
}

int main(void)
{
    CHECK(hid_parse(ptp_desc, sizeof(ptp_desc), &h) == 1, "the descriptor did not parse");
    CHECK(h.uses_ids && h.fingers == 2, "uses_ids %d, fingers %d", h.uses_ids, h.fingers);
    CHECK(hid_report_size(&h, HID_INPUT, 1) == 2 * 5 + 2 + 1 + 1, "touch pad report of %zu bytes",
          hid_report_size(&h, HID_INPUT, 1));
    CHECK(hid_report_size(&h, HID_FEATURE, 3) == 1, "input mode report of %zu bytes", hid_report_size(&h, HID_FEATURE, 3));
    CHECK(hid_report_size(&h, HID_FEATURE, 5) == 256, "the blob of %zu bytes", hid_report_size(&h, HID_FEATURE, 5));
    CHECK(hid_report_size(&h, HID_INPUT, 6) == 4, "mouse report of %zu bytes", hid_report_size(&h, HID_INPUT, 6));
    CHECK(touchpad_setup(&t, &h) == 1 && t.ptp && t.slots == 2, "not a touchpad: ptp %d slots %d", t.ptp, t.slots);
    CHECK(t.tp_id == 1 && t.mouse_id == 6, "report IDs %u and %u", t.tp_id, t.mouse_id);
    CHECK(t.input_mode != NULL && t.input_mode->report_id == 3 && t.input_mode->bit == 0, "no input mode feature");
    CHECK(t.surface_switch != NULL && t.button_switch != NULL && t.button_switch->bit == 1, "no function switches");
    CHECK(t.scan != NULL && t.count != NULL && t.button != NULL, "scan time, count or button missing");
    CHECK(t.xmax == 4095 && t.ymax == 4095, "ranges %d %d", t.xmax, t.ymax);
    CHECK(t.x[1]->bit == 5 * 8 + 8 && t.y[1]->bit == 5 * 8 + 24, "finger 2's X at %u, Y at %u", t.x[1]->bit, t.y[1]->bit);
    CHECK(t.mx != NULL && (t.mx->flags & HID_RELATIVE) && t.mwheel != NULL && t.mb[1] != NULL, "the mouse collection");
    printf("--- parsed: %d fields, %d fingers\n", h.nfields, h.fingers);

    /* One finger across a quarter of the pad, slowly: the pointer goes right. */
    finger_t f[2] = { { 1, 0, 1000, 2000 }, { 0, 1, 0, 0 } };
    report(f, 1, 0);
    for (int i = 0; i < 50; i++) {
        f[0].x += 20;
        report(f, 1, 0);
    }
    f[0].down = 0;
    report(f, 1, 0);
    /* 1000 units of 4095 is 0.244 of the pad; the pad is 1.25 screens: about 390 px. */
    CHECK(px > 640 + 300 && px < 640 + 480 && py == 400, "after a stroke right the pointer is at %d,%d", px, py);
    CHECK(presses[1] == 0, "a stroke clicked");
    printf("--- one finger: pointer at %d,%d\n", px, py);

    /* A tap: down and up in 16 ms, not moving. */
    f[0] = (finger_t){ 1, 1, 2000, 2000 };
    report(f, 1, 0);
    f[0].down = 0;
    report(f, 1, 0);
    CHECK(presses[1] == 1 && last_buttons == 0, "a tap gave %d left clicks", presses[1]);

    /* A finger resting longer than a tap: no click. */
    f[0] = (finger_t){ 1, 0, 2000, 2000 };
    for (int i = 0; i < 40; i++) {
        report(f, 1, 0);
    }
    f[0].down = 0;
    report(f, 1, 0);
    CHECK(presses[1] == 1, "a long touch clicked");

    /* Two fingers tapping: the right button. */
    f[0] = (finger_t){ 1, 0, 1500, 2000 };
    f[1] = (finger_t){ 1, 1, 2500, 2000 };
    report(f, 2, 0);
    f[0].down = f[1].down = 0;
    report(f, 2, 0);
    CHECK(presses[2] == 1, "a two-finger tap gave %d right clicks", presses[2]);

    /* Two fingers down the pad by a little more than a sixth: two notches, the wheel turned up. */
    const int px_before = px;
    f[0] = (finger_t){ 1, 0, 1500, 1000 };
    f[1] = (finger_t){ 1, 1, 2500, 1000 };
    report(f, 2, 0);
    for (int i = 0; i < 36; i++) {
        f[0].y += 20, f[1].y += 20;
        report(f, 2, 0);
    }
    f[0].down = f[1].down = 0;
    report(f, 2, 0);
    CHECK(wheel_sum == -2 && px == px_before, "two fingers down gave the wheel %d, pointer moved %d", wheel_sum,
          px - px_before);

    /* The pad pressed with one finger: the left button, held, then let go. */
    f[0] = (finger_t){ 1, 0, 1000, 1000 };
    report(f, 1, 0);
    report(f, 1, 1);
    CHECK(last_buttons == 1, "the pad pressed gave buttons %d", last_buttons);
    report(f, 1, 0);
    CHECK(last_buttons == 0, "the pad let go left buttons %d", last_buttons);
    f[0].down = 0;
    report(f, 1, 0);
    CHECK(presses[1] == 2, "the press made %d left clicks in all", presses[1]);
    /* ... in the bottom-right corner: the right button. */
    f[0] = (finger_t){ 1, 0, 3800, 3900 };
    report(f, 1, 0);
    report(f, 1, 1);
    CHECK(last_buttons == 2, "the corner pressed gave buttons %d", last_buttons);
    report(f, 1, 0);
    f[0].down = 0;
    report(f, 1, 0);

    /* The same report read twice is one report. */
    const int ev = events;
    uint8_t   r[16] = { 1 };
    touchpad_report(&t, r, hid_report_size(&h, HID_INPUT, 1) + 1, now);
    const uint64_t rep = t.repeated;
    touchpad_report(&t, r, hid_report_size(&h, HID_INPUT, 1) + 1, now);
    CHECK(t.repeated == rep + 1, "a report read twice was taken twice");
    (void)ev;

    /* The mouse collection: 10 right, 5 up, a notch away from you. */
    const int mx0 = px, my0 = py;
    uint8_t   m[5] = { 6, 0x00, 10, (uint8_t)-5, 1 };
    touchpad_report(&t, m, 5, now);
    CHECK(px == mx0 + 10 && py == my0 - 5, "the mouse report moved %d,%d", px - mx0, py - my0);
    CHECK(wheel_sum == -2 - 1, "the mouse wheel: %d", wheel_sum);
    m[1] = 1;
    touchpad_report(&t, m, 5, now);
    CHECK(last_buttons == 1, "the mouse's button: %d", last_buttons);
    printf("--- gestures checked: %d events\n", events);

    printf(errors == 0 ? "all checks passed\n" : "%d checks FAILED\n", errors);
    return errors != 0;
}
