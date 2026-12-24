/* The touchpad's gestures (kernel/dev/touchpad.c), on the host: report
 * sequences fed in as a pad would send them, and the pointer events that
 * come out checked.
 *
 * Two pads. One is a hybrid pad laid out as this laptop's ELAN 04f3:30a0
 * is: a mouse collection on report 1, then a touch pad on report 4 that
 * names one finger a report - X 0..3553 over 112 mm, Y 0..1499 over 47 mm,
 * a finger's width and height, the scan time, the contact count and the
 * button - fourteen bytes with the length, as its HID descriptor says. The
 * other is Microsoft's sample, two fingers a report (parallel), in inches.
 * Every gesture is run on both: the hybrid pad's two fingers come as two
 * reports, the second with a count of 0.
 *
 *   cc -O1 -Wall -Wextra -I include -o build/touchpad_test tools/test/touchpad_test.c && build/touchpad_test
 *
 * Each gesture prints a line of what it produced. */

#include "../../kernel/dev/hid.c"
#include "../../kernel/dev/touchpad.c"

#include <stdio.h>
#include <string.h>

/* -- the two pads --------------------------------------------------------------------------- */

static const uint8_t elan_desc[] = {
    /* the mouse, report 1 */
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x01, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x02,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0x05, 0x01, 0x09, 0x30,
    0x09, 0x31, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x02, 0x81, 0x06, 0xC0, 0xC0,
    /* the touch pad, report 4: one finger */
    0x05, 0x0D, 0x09, 0x05, 0xA1, 0x01, 0x85, 0x04, 0x09, 0x22, 0xA1, 0x02, 0x15, 0x00, 0x25, 0x01, 0x09, 0x47,
    0x09, 0x42, 0x95, 0x02, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x03, 0x25, 0x05, 0x09, 0x51, 0x81, 0x02,
    0x75, 0x01, 0x95, 0x03, 0x81, 0x03,
    0x05, 0x01, 0x15, 0x00, 0x26, 0xE1, 0x0D, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x11, 0x09, 0x30, 0x35, 0x00, 0x46,
    0x60, 0x04, 0x95, 0x01, 0x81, 0x02, 0x26, 0xDB, 0x05, 0x46, 0xD6, 0x01, 0x09, 0x31, 0x81, 0x02,
    0x05, 0x0D, 0x26, 0xFF, 0x00, 0x09, 0x48, 0x09, 0x49, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02, 0xC0,
    /* scan time, contact count, the button */
    0x55, 0x0C, 0x66, 0x01, 0x10, 0x47, 0xFF, 0xFF, 0x00, 0x00, 0x27, 0xFF, 0xFF, 0x00, 0x00, 0x75, 0x10, 0x95,
    0x01, 0x05, 0x0D, 0x09, 0x56, 0x81, 0x02, 0x09, 0x54, 0x25, 0x7F, 0x95, 0x01, 0x75, 0x08, 0x81, 0x02,
    0x05, 0x09, 0x09, 0x01, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, 0x95, 0x07, 0x81, 0x03,
    /* contact count maximum, pad type */
    0x05, 0x0D, 0x85, 0x02, 0x09, 0x55, 0x09, 0x59, 0x75, 0x04, 0x95, 0x02, 0x25, 0x0F, 0xB1, 0x02, 0xC0,
    /* configuration: input mode, the surface and button switches */
    0x05, 0x0D, 0x09, 0x0E, 0xA1, 0x01, 0x85, 0x03, 0x09, 0x22, 0xA1, 0x02, 0x09, 0x52, 0x15, 0x00, 0x25, 0x0A,
    0x75, 0x08, 0x95, 0x01, 0xB1, 0x02, 0xC0, 0x09, 0x22, 0xA1, 0x00, 0x85, 0x06, 0x09, 0x57, 0x09, 0x58,
    0x75, 0x01, 0x95, 0x02, 0x25, 0x01, 0xB1, 0x02, 0x95, 0x06, 0xB1, 0x03, 0xC0, 0xC0,
};

static const uint8_t sample_desc[] = {
    0x05, 0x0D, 0x09, 0x05, 0xA1, 0x01, 0x85, 0x01,
    0x09, 0x22, 0xA1, 0x02, 0x15, 0x00, 0x25, 0x01, 0x09, 0x47, 0x09, 0x42, 0x95, 0x02, 0x75, 0x01, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x02, 0x25, 0x02, 0x09, 0x51, 0x81, 0x02, 0x75, 0x01, 0x95, 0x04, 0x81, 0x03,
    0x05, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x0F, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x13, 0x09, 0x30, 0x35, 0x00,
    0x46, 0x90, 0x01, 0x95, 0x01, 0x81, 0x02, 0x46, 0x13, 0x01, 0x09, 0x31, 0x81, 0x02, 0xC0,
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, 0x15, 0x00, 0x25, 0x01, 0x09, 0x47, 0x09, 0x42, 0x95, 0x02, 0x75, 0x01,
    0x81, 0x02, 0x95, 0x01, 0x75, 0x02, 0x25, 0x02, 0x09, 0x51, 0x81, 0x02, 0x75, 0x01, 0x95, 0x04, 0x81, 0x03,
    0x05, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x0F, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x13, 0x09, 0x30, 0x35, 0x00,
    0x46, 0x90, 0x01, 0x95, 0x01, 0x81, 0x02, 0x46, 0x13, 0x01, 0x09, 0x31, 0x81, 0x02, 0xC0,
    0x55, 0x0C, 0x66, 0x01, 0x10, 0x47, 0xFF, 0xFF, 0x00, 0x00, 0x27, 0xFF, 0xFF, 0x00, 0x00, 0x75, 0x10, 0x95,
    0x01, 0x05, 0x0D, 0x09, 0x56, 0x81, 0x02, 0x09, 0x54, 0x25, 0x7F, 0x95, 0x01, 0x75, 0x08, 0x81, 0x02,
    0x05, 0x09, 0x09, 0x01, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, 0x95, 0x07, 0x81, 0x03,
    0xC0,
};

/* -- what the touchpad drives --------------------------------------------------------------- */

#define SCREEN_W 1920
#define SCREEN_H 1080

typedef struct {
    int      presses[8], releases[8]; /* by button bit */
    int      wheel, hwheel, wheel_events, hwheel_events;
    int      moves, moves_held;      /* events that moved the pointer; of them, with a button held */
    int      x0, y0;
    uint64_t first_press_at, last_release_at;
} record_t;

static record_t rec;
static int      px = SCREEN_W / 2, py = SCREEN_H / 2, held;
static uint64_t now;

void touchpad_out(int x, int y, uint8_t buttons, int wheel, int hwheel)
{
    for (int b = 0; b < 3; b++) {
        const int bit = 1 << b;
        if ((buttons & bit) && !(held & bit)) {
            rec.presses[bit]++;
            rec.first_press_at = rec.first_press_at ? rec.first_press_at : now;
        } else if (!(buttons & bit) && (held & bit)) {
            rec.releases[bit]++;
            rec.last_release_at = now;
        }
    }
    if (x != px || y != py) {
        rec.moves++;
        rec.moves_held += buttons != 0;
    }
    rec.wheel += wheel, rec.hwheel += hwheel;
    rec.wheel_events += wheel != 0, rec.hwheel_events += hwheel != 0;
    px = x, py = y, held = buttons;
}

void touchpad_where(int *x, int *y, int *w, int *h)
{
    *x = px, *y = py, *w = SCREEN_W, *h = SCREEN_H;
}

static int errors, checks;
#define CHECK(cond, ...)                                      \
    do {                                                      \
        checks++;                                             \
        if (!(cond)) {                                        \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__);     \
            printf(__VA_ARGS__);                              \
            printf("\n");                                     \
            errors++;                                         \
        }                                                     \
    } while (0)

/* -- a pad, driven ---------------------------------------------------------------------------- */

static hid_desc_t  h;
static touchpad_t  t;
static uint16_t    scan;

typedef struct {
    int down, id, x, y, conf; /* conf: 0 a palm */
} finger_t;

/* One scan of the pad: its fingers in as many reports as it takes - one a
 * report on the hybrid pad, the first carrying the count - then 8 ms. */
static void scan_out(const finger_t *f, int n, int button)
{
    const size_t len = hid_report_size(&h, HID_INPUT, t.tp_id);
    scan             = (uint16_t)(scan + 80); /* 8 ms of 100 us */
    for (int at = 0; at < n || (n == 0 && at == 0); at += t.slots) {
        uint8_t r[64] = { 0 };
        r[0]          = t.tp_id;
        for (int s = 0; s < t.slots && at + s < n; s++) {
            const finger_t *g = &f[at + s];
            hid_put(t.tip[s], r + 1, len, (uint32_t)g->down);
            hid_put(t.conf[s], r + 1, len, (uint32_t)g->conf);
            hid_put(t.cid[s], r + 1, len, (uint32_t)g->id);
            hid_put(t.x[s], r + 1, len, (uint32_t)g->x);
            hid_put(t.y[s], r + 1, len, (uint32_t)g->y);
        }
        hid_put(t.count, r + 1, len, at == 0 ? (uint32_t)n : 0);
        hid_put(t.scan, r + 1, len, scan);
        hid_put(t.button, r + 1, len, (uint32_t)button);
        touchpad_report(&t, r, len + 1, now);
        now += 200000; /* the next report of the scan, read a moment later */
    }
    now += 8000000 - 200000 * (uint64_t)((n + t.slots - 1) / t.slots);
    touchpad_tick(&t, now);
}

/* Time passing with nothing touched, the pad's task ticking every 8 ms. */
static void idle(int ms)
{
    for (int i = 0; i < ms / 8; i++) {
        now += 8000000;
        touchpad_tick(&t, now);
    }
}

/* Pad units for millimetres. */
static int ux(int mm10)
{
    return (int)((int64_t)mm10 * 100 * 16 / t.um_x);
}
static int uy(int mm10)
{
    return (int)((int64_t)mm10 * 100 * 16 / t.um_y);
}
static int at_x(int pct)
{
    return t.xmin + (t.xmax - t.xmin) * pct / 100;
}
static int at_y(int pct)
{
    return t.ymin + (t.ymax - t.ymin) * pct / 100;
}

static void begin(const char *what)
{
    memset(&rec, 0, sizeof(rec));
    rec.x0 = px = SCREEN_W / 2, rec.y0 = py = SCREEN_H / 2;
    printf("  %-34s", what);
}

/* One finger, from (x, y) by (dx, dy) tenths of a mm over `scans` scans, then lifted. */
static void stroke(int x, int y, int dx, int dy, int scans, int button)
{
    finger_t f = { 1, 3, x, y, 1 };
    scan_out(&f, 1, button);
    for (int i = 1; i <= scans; i++) {
        f.x = x + ux(dx) * i / scans, f.y = y + uy(dy) * i / scans;
        scan_out(&f, 1, button);
    }
    f.down = 0;
    scan_out(&f, 1, 0);
}

static void tap(int fingers)
{
    finger_t f[3] = { { 1, 1, at_x(40), at_y(40), 1 }, { 1, 2, at_x(55), at_y(42), 1 }, { 1, 4, at_x(68), at_y(41), 1 } };
    scan_out(f, fingers, 0);
    scan_out(f, fingers, 0);
    for (int i = 0; i < fingers; i++) {
        f[i].down = 0;
    }
    scan_out(f, fingers, 0);
}

/* Two fingers 20 mm apart moved together by (dx, dy) tenths of a mm over `scans` scans. */
static void two_fingers(int dx, int dy, int scans)
{
    finger_t f[2] = { { 1, 1, at_x(35), at_y(40), 1 }, { 1, 2, at_x(35) + ux(200), at_y(40), 1 } };
    scan_out(f, 2, 0);
    for (int i = 1; i <= scans; i++) {
        f[0].x = at_x(35) + ux(dx) * i / scans, f[0].y = at_y(40) + uy(dy) * i / scans;
        f[1].x = f[0].x + ux(200), f[1].y = f[0].y;
        scan_out(f, 2, 0);
    }
    f[0].down = f[1].down = 0;
    scan_out(f, 2, 0);
}

static void run(const char *name, const uint8_t *desc, size_t len)
{
    CHECK(hid_parse(desc, len, &h) == 1, "the descriptor did not parse");
    CHECK(touchpad_setup(&t, &h) == 1 && t.ptp, "not a touchpad");
    CHECK(t.button != NULL && t.count != NULL && t.scan != NULL, "button, count or scan time missing");
    printf("%s: %d finger%s a report, %d x %d mm, %d fields\n", name, t.slots, t.slots == 1 ? "" : "s", t.width_mm,
           t.height_mm, h.nfields);
    touchpad_prefs = (touchpad_prefs_t){ .tap = 1, .natural = 1, .speed = 5 };
    now            = 1000000000;
    idle(100);

    /* The pointer: 10 mm slowly (5 mm/s), then 10 mm quickly (250 mm/s). */
    begin("10 mm slowly, 10 mm quickly");
    stroke(at_x(30), at_y(50), 100, 0, 250, 0);
    const int slow = px - rec.x0;
    px = rec.x0;
    stroke(at_x(30), at_y(50), 100, 0, 5, 0);
    const int fast = px - rec.x0;
    printf("%d px, then %d px; no click\n", slow, fast);
    CHECK(slow >= 30 && slow <= 60, "10 mm slowly moved %d px", slow);
    CHECK(fast >= 4 * slow, "10 mm quickly moved %d px, slowly %d: no acceleration", fast, slow);
    CHECK(rec.presses[1] + rec.presses[2] == 0 && py == rec.y0, "a stroke clicked, or went off its line");
    idle(300);

    /* A tap: a left click, its button held until no drag can follow. */
    begin("one-finger tap");
    tap(1);
    const int down_after_tap = held;
    idle(300);
    printf("left %d, released %d ms after the press\n", rec.presses[1],
           (int)((rec.last_release_at - rec.first_press_at) / 1000000));
    CHECK(rec.presses[1] == 1 && rec.releases[1] == 1 && down_after_tap == 1 && held == 0, "a tap gave %d/%d left",
          rec.presses[1], rec.releases[1]);

    begin("two-finger tap");
    tap(2);
    idle(300);
    printf("right %d, left %d\n", rec.presses[2], rec.presses[1]);
    CHECK(rec.presses[2] == 1 && rec.releases[2] == 1 && rec.presses[1] == 0, "a two-finger tap");

    if (t.slots == 1 || t.slots >= 3) {
        begin("three-finger tap");
        tap(3);
        idle(300);
        printf("middle %d\n", rec.presses[4]);
        CHECK(rec.presses[4] == 1 && rec.presses[1] + rec.presses[2] == 0, "a three-finger tap");
    }

    begin("a tap, tapping off");
    touchpad_prefs.tap = 0;
    tap(1);
    tap(2);
    idle(300);
    touchpad_prefs.tap = 1;
    printf("%d clicks\n", rec.presses[1] + rec.presses[2]);
    CHECK(rec.presses[1] + rec.presses[2] == 0, "tapping off, yet it clicked");

    begin("a long touch");
    {
        finger_t f = { 1, 1, at_x(50), at_y(50), 1 };
        for (int i = 0; i < 40; i++) {
            scan_out(&f, 1, 0);
        }
        f.down = 0;
        scan_out(&f, 1, 0);
        idle(300);
    }
    printf("%d clicks\n", rec.presses[1]);
    CHECK(rec.presses[1] == 0, "a long touch clicked");

    begin("double tap");
    tap(1);
    idle(80);
    tap(1);
    idle(300);
    printf("left %d, released %d\n", rec.presses[1], rec.releases[1]);
    CHECK(rec.presses[1] == 2 && rec.releases[1] == 2 && held == 0, "a double tap gave %d presses", rec.presses[1]);

    begin("tap and drag");
    tap(1);
    idle(60);
    stroke(at_x(30), at_y(30), 150, 100, 40, 0);
    const int held_after = held;
    idle(300);
    printf("left %d, %d moves with it held, %+d,%+d px\n", rec.presses[1], rec.moves_held, px - rec.x0, py - rec.y0);
    CHECK(rec.presses[1] == 1 && rec.releases[1] == 1 && rec.moves_held > 10 && held_after == 0,
          "tap and drag: %d presses, %d moves held, held after %d", rec.presses[1], rec.moves_held, held_after);

    begin("palm");
    {
        finger_t f = { 1, 1, at_x(50), at_y(80), 0 };
        for (int i = 0; i < 6; i++) {
            f.x += ux(40);
            scan_out(&f, 1, 0);
        }
        f.down = 0;
        scan_out(&f, 1, 0);
        idle(300);
    }
    printf("%d moves, %d clicks\n", rec.moves, rec.presses[1]);
    CHECK(rec.moves == 0 && rec.presses[1] == 0, "a palm moved the pointer %d times or clicked", rec.moves);

    /* The pad pressed down. */
    begin("click, one finger");
    stroke(at_x(40), at_y(40), 0, 0, 3, 1);
    idle(300);
    printf("left %d, right %d\n", rec.presses[1], rec.presses[2]);
    CHECK(rec.presses[1] == 1 && rec.releases[1] == 1 && rec.presses[2] == 0, "a click");

    begin("click, two fingers");
    {
        finger_t f[2] = { { 1, 1, at_x(40), at_y(40), 1 }, { 1, 2, at_x(55), at_y(40), 1 } };
        scan_out(f, 2, 0);
        scan_out(f, 2, 1);
        scan_out(f, 2, 1);
        scan_out(f, 2, 0);
        f[0].down = f[1].down = 0;
        scan_out(f, 2, 0);
        idle(300);
    }
    printf("right %d, left %d\n", rec.presses[2], rec.presses[1]);
    CHECK(rec.presses[2] == 1 && rec.releases[2] == 1 && rec.presses[1] == 0, "a two-finger click");

    begin("click, bottom-right corner");
    stroke(at_x(85), at_y(92), 0, 0, 3, 1);
    idle(300);
    printf("right %d, left %d\n", rec.presses[2], rec.presses[1]);
    CHECK(rec.presses[2] == 1 && rec.presses[1] == 0, "the corner");

    begin("click by a thumb, a finger resting");
    {
        finger_t f[2] = { { 1, 1, at_x(45), at_y(20), 1 }, { 1, 2, at_x(30), at_y(95), 1 } };
        scan_out(f, 2, 0);
        scan_out(f, 2, 0);
        scan_out(f, 2, 1);
        scan_out(f, 2, 0);
        f[0].down = f[1].down = 0;
        scan_out(f, 2, 0);
        idle(300);
    }
    printf("left %d, right %d\n", rec.presses[1], rec.presses[2]);
    CHECK(rec.presses[1] == 1 && rec.presses[2] == 0, "a thumb's click, left of the corner");

    begin("click and drag");
    stroke(at_x(30), at_y(40), 200, 0, 30, 1);
    idle(300);
    printf("left %d, %d moves held, %+d px\n", rec.presses[1], rec.moves_held, px - rec.x0);
    CHECK(rec.presses[1] == 1 && rec.moves_held > 5 && px > rec.x0 + 50, "a click and drag");

    /* Scrolling. */
    begin("two fingers down 20 mm, slowly");
    two_fingers(0, 200, 100);
    idle(100);
    printf("wheel %+d in %d events, across %+d, pointer %+d,%+d\n", rec.wheel, rec.wheel_events, rec.hwheel,
           px - rec.x0, py - rec.y0);
    CHECK(rec.wheel <= -5 && rec.wheel >= -8 && rec.wheel_events >= 5 && rec.hwheel == 0, "scrolled %d, across %d",
          rec.wheel, rec.hwheel);
    CHECK(px == rec.x0 && py == rec.y0 && rec.presses[1] + rec.presses[2] == 0, "scrolling moved or clicked");

    begin("two fingers right 20 mm");
    two_fingers(200, 0, 60);
    idle(100);
    printf("across %+d, wheel %+d\n", rec.hwheel, rec.wheel);
    CHECK(rec.hwheel <= -5 && rec.wheel == 0, "across %d, wheel %d", rec.hwheel, rec.wheel);

    begin("two fingers down, natural off");
    touchpad_prefs.natural = 0;
    two_fingers(0, 200, 100);
    idle(100);
    touchpad_prefs.natural = 1;
    printf("wheel %+d\n", rec.wheel);
    CHECK(rec.wheel >= 5, "natural off: wheel %d", rec.wheel);

    begin("a flick up, and the coast after");
    two_fingers(0, -150, 6);
    const int during = rec.wheel;
    idle(3000);
    printf("%+d while touching, %+d in all\n", during, rec.wheel);
    CHECK(during > 0 && rec.wheel > during + 3, "no coast: %d then %d", during, rec.wheel);
    CHECK(!t.coasting, "still coasting after three seconds");

    begin("a flick, stopped by a finger");
    two_fingers(0, -150, 6);
    idle(40);
    const int before_stop = rec.wheel;
    {
        finger_t f = { 1, 1, at_x(50), at_y(50), 1 };
        scan_out(&f, 1, 0);
        const int at_touch = rec.wheel;
        idle(500);
        CHECK(rec.wheel == at_touch, "a finger down did not stop the coast (%d, then %d)", at_touch, rec.wheel);
        f.down = 0;
        for (int i = 0; i < 30; i++) {
            scan_out(&f, 1, 0);
        }
    }
    idle(300);
    printf("%+d, then nothing more\n", before_stop);

    /* The same report read twice is one report. */
    begin("a report read twice");
    {
        uint8_t      r[64] = { 0 };
        const size_t len2  = hid_report_size(&h, HID_INPUT, t.tp_id) + 1;
        r[0]               = t.tp_id;
        hid_put(t.tip[0], r + 1, len2 - 1, 1);
        hid_put(t.conf[0], r + 1, len2 - 1, 1);
        hid_put(t.count, r + 1, len2 - 1, 1);
        hid_put(t.x[0], r + 1, len2 - 1, (uint32_t)at_x(50));
        hid_put(t.y[0], r + 1, len2 - 1, (uint32_t)at_y(50));
        const uint64_t rep = t.repeated;
        touchpad_report(&t, r, len2, now);
        touchpad_report(&t, r, len2, now);
        CHECK(t.repeated == rep + 1, "a report read twice was taken twice");
        hid_put(t.tip[0], r + 1, len2 - 1, 0);
        touchpad_report(&t, r, len2, now += 8000000);
        idle(300);
        printf("ignored\n");
    }
    printf("\n");
}

int main(void)
{
    run("hybrid pad (ELAN 04f3:30a0 layout)", elan_desc, sizeof(elan_desc));
    CHECK(t.tp_id == 4 && t.mouse_id == 1 && t.slots == 1, "the ELAN layout: reports %u and %u, %d slots", t.tp_id,
          t.mouse_id, t.slots);
    CHECK(t.width_mm == 112 && t.height_mm == 47, "the ELAN's size: %d x %d mm", t.width_mm, t.height_mm);
    CHECK(hid_report_size(&h, HID_INPUT, 4) + 1 + 2 == 14, "the ELAN's report is %zu bytes",
          hid_report_size(&h, HID_INPUT, 4) + 1);
    {
        /* Hybrid: the second finger's report lost - its frame is taken as
         * it is, and the finger it did not name is not let go. */
        const int frames = (int)t.frames;
        finger_t  f[2]   = { { 1, 1, at_x(30), at_y(40), 1 }, { 1, 2, at_x(60), at_y(40), 1 } };
        scan_out(f, 2, 0);
        uint8_t      r[64] = { 0 };
        const size_t len   = hid_report_size(&h, HID_INPUT, 4);
        r[0]               = 4;
        hid_put(t.tip[0], r + 1, len, 1);
        hid_put(t.conf[0], r + 1, len, 1);
        hid_put(t.cid[0], r + 1, len, 1);
        hid_put(t.x[0], r + 1, len, (uint32_t)f[0].x);
        hid_put(t.y[0], r + 1, len, (uint32_t)f[0].y);
        hid_put(t.count, r + 1, len, 2);
        hid_put(t.scan, r + 1, len, scan += 80);
        touchpad_report(&t, r, len + 1, now);
        idle(40); /* its partner never comes */
        CHECK(t.c[0].down + t.c[1].down == 2 && (int)t.frames == frames + 2, "a lost report: %d down, %d frames",
              t.c[0].down + t.c[1].down, (int)t.frames - frames);
        f[0].down = f[1].down = 0;
        scan_out(f, 2, 0);
        idle(300);
        printf("  %-34s%s\n", "a hybrid report lost", "taken as it was after 25 ms, no finger let go");
    }
    {
        /* The mouse collection, as the pad reports before its input mode is set. */
        const int mx0 = px, my0 = py;
        uint8_t   m[4] = { 1, 0x00, 10, (uint8_t)-5 };
        touchpad_report(&t, m, 3 + 1, now);
        CHECK(px == mx0 + 10 && py == my0 - 5, "the mouse report moved %d,%d", px - mx0, py - my0);
        m[1] = 1;
        touchpad_report(&t, m, 4, now);
        CHECK(held == 1, "the mouse's button: %d", held);
        m[1] = 0;
        touchpad_report(&t, m, 4, now);
        printf("  %-34s%s\n\n", "the mouse collection", "moves and clicks");
    }
    run("parallel pad (Microsoft's sample)", sample_desc, sizeof(sample_desc));
    printf(errors == 0 ? "all %d checks passed\n" : "%d of %d checks FAILED\n", errors == 0 ? checks : errors, checks);
    return errors != 0;
}
