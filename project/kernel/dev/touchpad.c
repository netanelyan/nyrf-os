/* A touchpad's reports, turned into what a mouse would have done. See
 * include/kernel/hid.h.
 *
 * Integer arithmetic throughout, as the kernel is built without the FPU's
 * registers. Distances are worked in micrometres of the pad's surface -
 * its descriptor gives the physical size of a unit - and speeds in
 * millimetres a second, so a pad behaves the same whatever its
 * resolution. Times come from the pad's own scan time, in 100 us, where it
 * has one: polling reads reports in bursts, and the clock when one is read
 * says little about when the finger was there.
 *
 * Frames. A hybrid pad - ELAN's I2C ones are - names one finger a report:
 * the first report of a scan carries the count of all of them, the rest a
 * count of 0. Taken one by one, each report would say the other fingers
 * had gone, so reports are gathered until the count is reached, and only
 * then is anything decided; a frame left short (a report lost) is taken as
 * it is after 25 ms, without letting go of the fingers it did not name.
 *
 * The pointer. A finger moving slowly moves the pointer about 4 pixels a
 * millimetre, for aiming; faster, the gain rises, to 17 at 150 mm/s and 30
 * at 400 - roughly the curve a Mac's trackpad has - so a quick stroke
 * crosses the screen. Movement is kept in 1/256 pixels, so nothing is lost
 * to rounding however slowly the finger goes. The speed setting scales the
 * whole curve.
 *
 * Scrolling. Two fingers moving together scroll by their mid point:
 * a notch of the wheel each 3 mm when slow, each 1.1 mm when quick, with
 * fractions carried. The first millimetre picks the axis - up and down,
 * across, or both if the fingers go diagonally - so a vertical scroll does
 * not wander sideways. Naturally, as on a phone, the page follows the
 * fingers. When they lift while still moving, the scroll carries on and
 * slows to a stop, as if the page had weight; a finger put down stops it.
 *
 * Clicking. With tapping on, a finger tapped - down and up within 220 ms,
 * not moving more than 1.8 mm - is a left click; two fingers a right
 * click, three a middle one. A tap's button is held for 200 ms after it:
 * a touch in that time that moves is a drag, with the button held until
 * the finger lifts, and one that taps again is a double click. The pad
 * pressed down - a clickpad has one button, under all of it - is a left
 * click, a right click with two fingers on it or a finger in its bottom
 * right corner, and the pointer is held still for 60 ms either side, as a
 * pressing finger rolls. A thumb resting at the bottom while another
 * finger works is not counted as a finger for any of this, and a palm -
 * a contact the pad says it is not confident of - is no finger at all,
 * and makes a touch no tap.
 *
 * A report read twice - polling may find the same one again - is
 * recognised by being byte for byte the last one: a touch pad report
 * carries its scan time, so two real ones always differ. */

#include <kernel/hid.h>
#include <kernel/string.h>

touchpad_prefs_t touchpad_prefs = { .tap = 1, .natural = 1, .speed = 5 };

#define LEFT   0x01
#define RIGHT  0x02
#define MIDDLE 0x04

#define MS          1000000ULL
#define TAP_NS      (220 * MS) /* a touch shorter than this, that did not move, is a tap */
#define TAP_MOVE_UM 1800       /* how far a tap may wander, in micrometres */
#define DRAG_NS     (200 * MS) /* after a tap, how long a touch that drags may wait */
#define STILL_NS    (60 * MS)  /* the pointer held still while a pressing finger rolls */
#define FRAME_NS    (25 * MS)  /* a frame missing a report: taken as it is after this */
#define COAST_MIN   (5 * 256)  /* notches a second: slower than this, a scroll stops with the fingers */
#define COAST_MAX   (60 * 256)
#define COAST_TAU   400        /* ms: how quickly a coasting scroll slows */

enum { TAP_IDLE, TAP_HELD, TAP_DRAG_WAIT, TAP_DRAGGING };

static int iabs(int v)
{
    return v < 0 ? -v : v;
}

static int64_t iabs64(int64_t v)
{
    return v < 0 ? -v : v;
}

/* The length of (a, b), near enough: the longer and half the shorter. */
static int64_t span(int64_t a, int64_t b)
{
    a = iabs64(a), b = iabs64(b);
    return a > b ? a + b / 2 : b + a / 2;
}

/* Micrometres a pad unit, times 16, from the field's physical range, if
 * it gives one in centimetres or inches; 0 if not. */
static int32_t unit_um16(const hid_field_t *f)
{
    const int64_t logical = (int64_t)f->max - f->min, phys = (int64_t)f->phys_max - f->phys_min;
    const int     sys = f->unit & 0xF, length = (f->unit >> 4) & 0xF;
    if (logical <= 0 || phys <= 0 || length != 1 || (sys != 1 && sys != 3) || f->unit_exp < -6 || f->unit_exp > 2) {
        return 0;
    }
    int64_t um = phys * (sys == 1 ? 10000 : 25400) * 16; /* a centimetre, an inch */
    for (int e = f->unit_exp; e < 0; e++) {
        um /= 10;
    }
    for (int e = f->unit_exp; e > 0; e--) {
        um *= 10;
    }
    um /= logical;
    return um >= 16 && um <= 16 * 1000 ? (int32_t)um : 0; /* a unit between a micrometre and a millimetre */
}

/* The button under the pad: Button 1 in the touch pad collection, as the
 * precision touchpad layout has it - else any one-bit button in the same
 * report, for a pad that puts it elsewhere. */
static const hid_field_t *pad_button(const hid_desc_t *h, uint8_t id)
{
    const hid_field_t *b = hid_find(h, HID_INPUT, HID_PAGE_DIGITIZER, 0x05, HID_PAGE_BUTTON, 1, -1);
    for (int i = 0; i < h->nfields && b == NULL; i++) {
        const hid_field_t *f = &h->field[i];
        if (f->type == HID_INPUT && f->page == HID_PAGE_BUTTON && f->report_id == id && f->size == 1) {
            b = f;
        }
    }
    return b;
}

int touchpad_setup(touchpad_t *t, const hid_desc_t *h)
{
    memset(t, 0, sizeof(*t));
    t->uses_ids = h->uses_ids;
    for (int s = 0; s < TOUCH_SLOTS && s < h->fingers; s++) {
        const int f = s + 1;
        t->tip[s]   = hid_find(h, HID_INPUT, HID_PAGE_DIGITIZER, 0x05, HID_PAGE_DIGITIZER, 0x42, f);
        t->conf[s]  = hid_find(h, HID_INPUT, HID_PAGE_DIGITIZER, 0x05, HID_PAGE_DIGITIZER, 0x47, f);
        t->cid[s]   = hid_find(h, HID_INPUT, HID_PAGE_DIGITIZER, 0x05, HID_PAGE_DIGITIZER, 0x51, f);
        t->x[s]     = hid_find(h, HID_INPUT, HID_PAGE_DIGITIZER, 0x05, HID_PAGE_DESKTOP, 0x30, f);
        t->y[s]     = hid_find(h, HID_INPUT, HID_PAGE_DIGITIZER, 0x05, HID_PAGE_DESKTOP, 0x31, f);
        if (t->tip[s] == NULL || t->x[s] == NULL || t->y[s] == NULL) {
            break;
        }
        t->slots = s + 1;
    }
    if (t->slots > 0) {
        t->ptp    = 1;
        t->tp_id  = t->x[0]->report_id;
        t->scan   = hid_find(h, HID_INPUT, HID_PAGE_DIGITIZER, 0x05, HID_PAGE_DIGITIZER, 0x56, -1);
        t->count  = hid_find(h, HID_INPUT, HID_PAGE_DIGITIZER, 0x05, HID_PAGE_DIGITIZER, 0x54, -1);
        t->button = pad_button(h, t->tp_id);
        t->xmin = t->x[0]->min, t->xmax = t->x[0]->max;
        t->ymin = t->y[0]->min, t->ymax = t->y[0]->max;
        if (t->xmax <= t->xmin) {
            t->xmax = t->xmin + 4096;
        }
        if (t->ymax <= t->ymin) {
            t->ymax = t->ymin + 4096;
        }
        /* The size of a unit; a pad that does not say is taken as 100 mm
         * across, its units square. */
        t->um_x = unit_um16(t->x[0]);
        t->um_y = unit_um16(t->y[0]);
        t->um_x = t->um_x != 0 ? t->um_x : t->um_y;
        t->um_y = t->um_y != 0 ? t->um_y : t->um_x;
        if (t->um_x == 0) {
            t->um_x = t->um_y = (int32_t)(100000 * 16 / (t->xmax - t->xmin));
            t->um_x = t->um_y = t->um_x > 0 ? t->um_x : 1;
        }
        t->width_mm  = (int)(((int64_t)(t->xmax - t->xmin) * t->um_x + 8000) / 16000);
        t->height_mm = (int)(((int64_t)(t->ymax - t->ymin) * t->um_y + 8000) / 16000);
    }
    t->input_mode     = hid_find(h, HID_FEATURE, HID_PAGE_DIGITIZER, 0x0E, HID_PAGE_DIGITIZER, 0x52, -1);
    t->surface_switch = hid_find(h, HID_FEATURE, HID_PAGE_DIGITIZER, 0x0E, HID_PAGE_DIGITIZER, 0x57, -1);
    t->button_switch  = hid_find(h, HID_FEATURE, HID_PAGE_DIGITIZER, 0x0E, HID_PAGE_DIGITIZER, 0x58, -1);
    t->mx             = hid_find(h, HID_INPUT, HID_PAGE_DESKTOP, 0x02, HID_PAGE_DESKTOP, 0x30, -1);
    t->my             = hid_find(h, HID_INPUT, HID_PAGE_DESKTOP, 0x02, HID_PAGE_DESKTOP, 0x31, -1);
    t->mwheel         = hid_find(h, HID_INPUT, HID_PAGE_DESKTOP, 0x02, HID_PAGE_DESKTOP, 0x38, -1);
    for (int b = 0; b < 3; b++) {
        t->mb[b] = hid_find(h, HID_INPUT, HID_PAGE_DESKTOP, 0x02, HID_PAGE_BUTTON, (uint16_t)(b + 1), -1);
    }
    if (t->mx != NULL) {
        t->mouse_id = t->mx->report_id;
    }
    return t->ptp || t->mx != NULL;
}

/* -- what comes out ------------------------------------------------------------------------- */

static void where(touchpad_t *t)
{
    int x, y;
    touchpad_where(&x, &y, &t->screen_w, &t->screen_h);
    t->screen_w = t->screen_w > 0 ? t->screen_w : 1280;
    t->screen_h = t->screen_h > 0 ? t->screen_h : 800;
    t->px       = x >= 0 ? x : t->screen_w / 2;
    t->py       = y >= 0 ? y : t->screen_h / 2;
}

static void out(touchpad_t *t, int wheel, int hwheel)
{
    t->px = t->px < 0 ? 0 : t->px >= t->screen_w ? t->screen_w - 1 : t->px;
    t->py = t->py < 0 ? 0 : t->py >= t->screen_h ? t->screen_h - 1 : t->py;
    touchpad_out(t->px, t->py, t->buttons, wheel, hwheel);
}

static void press(touchpad_t *t, uint8_t b)
{
    t->buttons |= b;
    out(t, 0, 0);
}

static void release(touchpad_t *t, uint8_t b)
{
    t->buttons &= (uint8_t)~b;
    out(t, 0, 0);
}

/* A tap's button, if one is held, let go. */
static void tap_release(touchpad_t *t)
{
    if (t->tap_button != 0) {
        release(t, t->tap_button);
        t->tap_button = 0;
    }
    t->state = TAP_IDLE;
}

/* -- the pointer ---------------------------------------------------------------------------- */

/* Pixels a millimetre, times 256, at a finger's speed in mm/s. */
static int64_t gain(const touchpad_t *t, int v)
{
    int64_t g = v <= 10    ? 4 * 256
              : v <= 150   ? 4 * 256 + (int64_t)(v - 10) * 13 * 256 / 140
              : v <= 400   ? 17 * 256 + (int64_t)(v - 150) * 13 * 256 / 250
                           : 30 * 256;
    const int s = touchpad_prefs.speed < 1 ? 1 : touchpad_prefs.speed > 10 ? 10 : touchpad_prefs.speed;
    g           = g * (40 + 12 * s) / 100;
    /* A smaller screen, a little slower: a stroke covers about as much of it. */
    int64_t k = (int64_t)t->screen_w * 256 / 1920;
    k         = k < 154 ? 154 : k > 384 ? 384 : k;
    return g * k / 256;
}

/* The pointer moved by dx, dy pad units in dt nanoseconds. */
static void move(touchpad_t *t, int dx, int dy, uint64_t dt)
{
    const int64_t ux = (int64_t)dx * t->um_x / 16, uy = (int64_t)dy * t->um_y / 16; /* micrometres */
    const int64_t v  = span(ux, uy) * 1000000 / (int64_t)dt;                       /* um/ms: mm/s */
    t->speed         = (int)((t->speed + (v > 2000 ? 2000 : v)) / 2);
    const int64_t g  = gain(t, t->speed);
    t->acc_x += (int)(ux * g / 1000);
    t->acc_y += (int)(uy * g / 1000);
    const int px = t->acc_x / 256, py = t->acc_y / 256;
    t->acc_x -= px * 256;
    t->acc_y -= py * 256;
    if (px != 0 || py != 0) {
        t->px += px;
        t->py += py;
        out(t, 0, 0);
    }
}

/* -- scrolling ------------------------------------------------------------------------------ */

/* Whole notches of what is carried, sent; the fractions kept. */
static void scroll_out(touchpad_t *t)
{
    int w = t->sacc_y / 256, h = t->sacc_x / 256;
    w = w < -8 ? -8 : w > 7 ? 7 : w;
    h = h < -8 ? -8 : h > 7 ? 7 : h;
    if (w != 0 || h != 0) {
        t->sacc_y -= w * 256;
        t->sacc_x -= h * 256;
        out(t, w, h);
    }
}

/* Two fingers' mid point moved by dx, dy pad units in dt nanoseconds. */
static void scroll(touchpad_t *t, int dx, int dy, uint64_t dt, uint64_t now)
{
    int64_t ux = (int64_t)dx * t->um_x / 16, uy = (int64_t)dy * t->um_y / 16;
    if (t->axis == 0) {
        /* The first millimetre says which way. */
        t->ax_x += (int)ux, t->ax_y += (int)uy;
        const int ax = iabs(t->ax_x), ay = iabs(t->ax_y);
        if (ax < 1000 && ay < 1000) {
            return;
        }
        t->axis = ay * 10 >= ax * 25 ? 1 : ax * 10 >= ay * 25 ? 2 : 3;
        ux = t->ax_x, uy = t->ax_y; /* what went before counts */
        t->scrolled = 1;            /* and the touch is no tap */
    }
    if (t->axis == 1) {
        ux = 0;
    } else if (t->axis == 2) {
        uy = 0;
    }
    const int64_t v     = span(ux, uy) * 1000000 / (int64_t)dt; /* mm/s */
    const int64_t notch = v <= 20 ? 3000 : v >= 160 ? 1100 : 3000 - (v - 20) * 1900 / 140; /* micrometres */
    /* In 1/256 notches, the wheel's way: naturally, fingers moving down
     * carry the page down, which is the wheel turned up. */
    int64_t ny = uy * 256 / notch, nx = ux * 256 / notch;
    if (touchpad_prefs.natural) {
        ny = -ny, nx = -nx;
    }
    t->sacc_y += (int)ny;
    t->sacc_x += (int)nx;
    /* Its speed, in 1/256 notches a second, for the coast after. */
    const int64_t vy = ny * 1000000000 / (int64_t)dt, vx = nx * 1000000000 / (int64_t)dt;
    t->vel_y         = (int)((t->vel_y + vy) / 2);
    t->vel_x         = (int)((t->vel_x + vx) / 2);
    t->scroll_at     = now;
    t->coasting      = 0;
    scroll_out(t);
}

static void coast_start(touchpad_t *t, uint64_t now)
{
    const int v = iabs(t->vel_x) > iabs(t->vel_y) ? iabs(t->vel_x) : iabs(t->vel_y);
    if (v < COAST_MIN || now - t->scroll_at > 50 * MS) {
        return; /* the fingers had stopped before they lifted */
    }
    if (v > COAST_MAX) {
        t->vel_x = (int)((int64_t)t->vel_x * COAST_MAX / v);
        t->vel_y = (int)((int64_t)t->vel_y * COAST_MAX / v);
    }
    t->coasting = 1;
    t->coast_at = now;
}

static void coast(touchpad_t *t, uint64_t now)
{
    uint64_t dt = (now - t->coast_at) / MS;
    if (dt < 4) {
        return;
    }
    dt          = dt > 50 ? 50 : dt;
    t->coast_at = now;
    t->sacc_x += (int)((int64_t)t->vel_x * (int64_t)dt / 1000);
    t->sacc_y += (int)((int64_t)t->vel_y * (int64_t)dt / 1000);
    scroll_out(t);
    t->vel_x -= (int)((int64_t)t->vel_x * (int64_t)dt / COAST_TAU);
    t->vel_y -= (int)((int64_t)t->vel_y * (int64_t)dt / COAST_TAU);
    if (iabs(t->vel_x) < 2 * 256 && iabs(t->vel_y) < 2 * 256) {
        t->coasting = 0;
        t->sacc_x = t->sacc_y = 0;
    }
}

/* -- a frame -------------------------------------------------------------------------------- */

static int bottom(const touchpad_t *t, int k)
{
    return t->c[k].y > t->ymin + (t->ymax - t->ymin) * 78 / 100;
}

static int corner(const touchpad_t *t, int k)
{
    return bottom(t, k) && t->c[k].x > t->xmin + (t->xmax - t->xmin) * 58 / 100;
}

/* The button the pad gave as it went down: by the fingers on it. */
static uint8_t which_button(const touchpad_t *t)
{
    int n = 0, finger = -1, thumb = -1;
    for (int k = 0; k < TOUCH_SLOTS; k++) {
        if (t->c[k].down && t->c[k].thumb) {
            thumb = k;
        } else if (t->c[k].down) {
            n++, finger = k;
        }
    }
    if (n >= 3) {
        return MIDDLE;
    }
    if (n == 2) {
        return RIGHT;
    }
    /* One finger, or a thumb pressing while one rests above: the corner
     * decides. */
    const int k = thumb >= 0 ? thumb : finger;
    return k >= 0 && corner(t, k) ? RIGHT : LEFT;
}

/* The last frame's positions, and which fingers were down in it. */
typedef struct {
    int x[TOUCH_SLOTS], y[TOUCH_SLOTS], was[TOUCH_SLOTS];
} before_t;

static void gestures(touchpad_t *t, const before_t *b, int before, int button, uint64_t dt, uint64_t now)
{
    int n = 0, ne = 0, moving[TOUCH_SLOTS], nm = 0;
    for (int k = 0; k < TOUCH_SLOTS; k++) {
        if (!t->c[k].down) {
            continue;
        }
        n++;
        if (!t->c[k].thumb) {
            ne++;
            if (b->was[k]) {
                moving[nm++] = k;
            }
        }
    }
    if (before == 0 && n > 0) { /* a touch begins */
        t->touch_start = now, t->fingers_max = 0;
        t->acc_x = t->acc_y = t->sacc_x = t->sacc_y = 0;
        t->axis = t->ax_x = t->ax_y = t->vel_x = t->vel_y = 0;
        t->coasting = 0; /* a finger put down stops a coasting page */
        if (t->state == TAP_HELD) {
            t->state = TAP_DRAG_WAIT; /* a drag, perhaps */
        }
    }
    t->fingers_max = ne > t->fingers_max ? ne : t->fingers_max;
    if (t->state == TAP_DRAG_WAIT && ne >= 2) {
        tap_release(t); /* two fingers: not a drag after all */
    }

    /* The pad pressed down, or let go. */
    if (button && t->pad_buttons == 0) {
        tap_release(t);
        t->pad_buttons = which_button(t);
        t->pressed     = 1;
        t->still_until = now + STILL_NS;
        press(t, t->pad_buttons);
    } else if (!button && t->pad_buttons != 0) {
        const uint8_t b = t->pad_buttons;
        t->pad_buttons  = 0;
        t->still_until  = now + STILL_NS;
        release(t, b);
    }

    if (t->moved && t->state == TAP_DRAG_WAIT) {
        t->state = TAP_DRAGGING;
    }
    if (now >= t->still_until) {
        if (t->pad_buttons != 0 && nm >= 1) {
            /* Dragging with the pad held: the finger that moves most, as
             * another may be holding the pad down. */
            int best = moving[0], most = -1;
            for (int i = 0; i < nm; i++) {
                const int k = moving[i], d = iabs(t->c[k].x - b->x[k]) + iabs(t->c[k].y - b->y[k]);
                if (d > most) {
                    most = d, best = k;
                }
            }
            move(t, t->c[best].x - b->x[best], t->c[best].y - b->y[best], dt);
        } else if (ne == 1 && nm == 1 && !t->scrolled) {
            const int k = moving[0];
            move(t, t->c[k].x - b->x[k], t->c[k].y - b->y[k], dt);
        } else if (ne == 2 && nm == 2) {
            const int k0 = moving[0], k1 = moving[1];
            const int dx = ((t->c[k0].x - b->x[k0]) + (t->c[k1].x - b->x[k1])) / 2;
            const int dy = ((t->c[k0].y - b->y[k0]) + (t->c[k1].y - b->y[k1])) / 2;
            scroll(t, dx, dy, dt, now);
        }
    }
    if (t->scrolled && ne < 2 && !t->coasting && (t->vel_x != 0 || t->vel_y != 0)) {
        coast_start(t, now); /* a finger lifted: what was scrolling carries on */
        if (!t->coasting) {
            t->vel_x = t->vel_y = 0;
        }
    }

    if (n == 0 && before > 0) { /* the last finger up: was it a tap? */
        const int tap = touchpad_prefs.tap && now - t->touch_start < TAP_NS && !t->moved && !t->pressed && !t->palm &&
                        !t->scrolled && t->fingers_max > 0;
        if (t->state == TAP_DRAGGING || (t->state == TAP_DRAG_WAIT && !(tap && t->fingers_max == 1))) {
            tap_release(t);
        } else if (t->state == TAP_DRAG_WAIT) {
            /* Tapped again: the first click ends and a second begins. */
            release(t, t->tap_button);
            press(t, t->tap_button);
            t->state  = TAP_HELD;
            t->tap_at = now;
        } else if (tap && t->fingers_max == 1) {
            t->tap_button = LEFT;
            t->state      = TAP_HELD;
            t->tap_at     = now;
            press(t, LEFT);
        } else if (tap) {
            const uint8_t b = t->fingers_max == 2 ? RIGHT : MIDDLE;
            press(t, b);
            release(t, b);
        }
        t->fingers_max = 0;
    }
}

/* The frame gathered so far: the fingers it names set down, moved or
 * lifted - and, when it is whole, any it does not name lifted too. */
static void frame(touchpad_t *t, int whole, uint64_t now)
{
    before_t b;
    int      seen[TOUCH_SLOTS], before = 0;
    for (int k = 0; k < TOUCH_SLOTS; k++) {
        b.x[k] = t->c[k].x, b.y[k] = t->c[k].y, b.was[k] = t->c[k].down, seen[k] = 0;
        before += t->c[k].down;
    }
    if (before == 0) { /* what this touch has done, from nothing */
        t->moved = t->pressed = t->palm = t->scrolled = 0;
    }
    for (int i = 0; i < t->fn; i++) {
        const int id = t->f[i].id, x = t->f[i].x, y = t->f[i].y;
        int       k  = -1;
        for (int j = 0; j < TOUCH_SLOTS && k < 0; j++) {
            k = t->c[j].down && t->c[j].id == id ? j : -1;
        }
        if (t->f[i].tip && t->f[i].conf) {
            if (k < 0) { /* a finger coming down */
                for (int j = 0; j < TOUCH_SLOTS && k < 0; j++) {
                    k = !t->c[j].down ? j : -1;
                }
                if (k < 0) {
                    continue;
                }
                t->c[k].down = 1, t->c[k].id = id, t->c[k].sx = x, t->c[k].sy = y, t->c[k].thumb = 0;
                b.x[k] = x, b.y[k] = y, b.was[k] = 0;
            }
            t->c[k].x = x, t->c[k].y = y;
            seen[k]   = 1;
            const int64_t wx = (int64_t)(x - t->c[k].sx) * t->um_x / 16, wy = (int64_t)(y - t->c[k].sy) * t->um_y / 16;
            if (!t->c[k].thumb && span(wx, wy) > TAP_MOVE_UM) {
                t->moved = 1;
            }
        } else {
            if (t->f[i].tip) {
                t->palm = 1; /* the pad is not sure it is a finger */
            }
            if (k >= 0) {
                t->c[k].down = 0;
            }
        }
    }
    if (whole) {
        for (int k = 0; k < TOUCH_SLOTS; k++) {
            if (t->c[k].down && !seen[k]) {
                t->c[k].down = 0;
            }
        }
    }
    /* A thumb: down in the bottom fifth, while a finger works 15 mm or
     * more above it. Once one, one until it lifts. */
    for (int k = 0; k < TOUCH_SLOTS; k++) {
        for (int j = 0; j < TOUCH_SLOTS && t->c[k].down && !t->c[k].thumb && bottom(t, k); j++) {
            if (j != k && t->c[j].down && !bottom(t, j) &&
                (int64_t)(t->c[k].y - t->c[j].y) * t->um_y / 16 > 15000) {
                t->c[k].thumb = 1;
            }
        }
    }
    /* How long since the last frame: by the pad's scan time, in 100 us,
     * if it has one and it is believable; else by the clock. */
    uint64_t dt = now - t->last_frame;
    if (t->scan != NULL) {
        const uint32_t d = (t->fscan - t->last_scan) & 0xFFFF;
        if (t->have_scan && d > 0 && d < 1000) {
            dt = (uint64_t)d * 100000;
        }
        t->last_scan = t->fscan;
        t->have_scan = 1;
    }
    dt            = dt < 2 * MS ? 2 * MS : dt > 100 * MS ? 100 * MS : dt;
    t->last_frame = now;
    const int button = t->fbutton;
    t->fn = t->fwant = t->fbutton = 0;
    t->frames++;
    gestures(t, &b, before, button, dt, now);
}

static void contacts(touchpad_t *t, const uint8_t *d, size_t len, uint64_t now)
{
    const int count = t->count != NULL ? hid_get(t->count, d, len, 0) : -1;
    int       here  = t->slots; /* the fingers this report names */
    if (count > 0 || count < 0) {
        if (t->fwant > t->fn && t->fn > 0) {
            frame(t, 0, now); /* the last frame never finished: as it is */
        }
        t->fn      = 0;
        t->fwant   = count > 0 ? count : t->slots;
        t->fbutton = 0;
        t->fsince  = now;
        t->fscan   = t->scan != NULL ? (uint32_t)hid_get(t->scan, d, len, 0) : 0;
        here       = t->fwant < t->slots ? t->fwant : t->slots;
    } else if (t->fwant > t->fn) {
        /* The rest of a hybrid frame. */
        here = t->fwant - t->fn < t->slots ? t->fwant - t->fn : t->slots;
        t->hybrid_reports++;
    } else {
        /* A count of 0 and no frame begun: everything lifted - unless it
         * names a finger, when the report that began its frame was lost. */
        for (int s = 0; s < t->slots; s++) {
            if (hid_get(t->tip[s], d, len, 0) != 0) {
                return;
            }
        }
        t->fn = t->fwant = 0;
        t->fbutton       = t->button != NULL && hid_get(t->button, d, len, 0) != 0;
        frame(t, 1, now);
        return;
    }
    for (int s = 0; s < here && t->fn < TOUCH_SLOTS; s++) {
        t->f[t->fn].tip  = hid_get(t->tip[s], d, len, 0) != 0;
        t->f[t->fn].conf = t->conf[s] != NULL ? hid_get(t->conf[s], d, len, 0) != 0 : 1;
        t->f[t->fn].id   = t->cid[s] != NULL ? hid_get(t->cid[s], d, len, 0) : s;
        t->f[t->fn].x    = hid_get(t->x[s], d, len, 0);
        t->f[t->fn].y    = hid_get(t->y[s], d, len, 0);
        t->fn++;
    }
    t->fbutton |= t->button != NULL && hid_get(t->button, d, len, 0) != 0;
    if (t->fn >= t->fwant || t->fn >= TOUCH_SLOTS) {
        frame(t, 1, now);
    }
}

static void mouse(touchpad_t *t, const uint8_t *d, size_t len)
{
    uint8_t b = 0;
    for (int i = 0; i < 3; i++) {
        b |= t->mb[i] != NULL && hid_get(t->mb[i], d, len, 0) ? (uint8_t)(1u << i) : 0;
    }
    const int x = hid_get(t->mx, d, len, 0), y = t->my != NULL ? hid_get(t->my, d, len, 0) : 0;
    if (t->mx->flags & HID_RELATIVE) {
        t->px += x;
        t->py += y;
    } else { /* an absolute pointer: its range across the screen */
        const int64_t rx = t->mx->max - t->mx->min, ry = t->my != NULL ? t->my->max - t->my->min : 0;
        t->px = rx > 0 ? (int)((int64_t)(x - t->mx->min) * t->screen_w / rx) : t->px;
        t->py = ry > 0 ? (int)((int64_t)(y - t->my->min) * t->screen_h / ry) : t->py;
    }
    int wheel = t->mwheel != NULL ? -hid_get(t->mwheel, d, len, 0) : 0; /* USB counts away from you as up */
    wheel     = wheel < -8 ? -8 : wheel > 7 ? 7 : wheel;
    t->buttons = (uint8_t)(b | t->tap_button | t->pad_buttons);
    out(t, wheel, 0);
}

void touchpad_report(touchpad_t *t, const uint8_t *r, size_t len, uint64_t now)
{
    if (len == 0) {
        return;
    }
    if (len == t->last_len && len <= sizeof(t->last) && memcmp(r, t->last, len) == 0) {
        t->repeated++; /* the same report, read again */
        return;
    }
    if (len <= sizeof(t->last)) {
        memcpy(t->last, r, len);
        t->last_len = len;
    }
    t->reports++;
    where(t);
    const uint8_t  id = t->uses_ids ? r[0] : 0;
    const uint8_t *d  = t->uses_ids ? r + 1 : r;
    const size_t   n  = t->uses_ids ? len - 1 : len;
    if (t->ptp && id == t->tp_id) {
        contacts(t, d, n, now);
    } else if (t->mx != NULL && id == t->mouse_id) {
        mouse(t, d, n);
    }
}

void touchpad_tick(touchpad_t *t, uint64_t now)
{
    if (t->fwant > t->fn && t->fn > 0 && now - t->fsince > FRAME_NS) {
        where(t);
        frame(t, 0, now);
    }
    if (t->state == TAP_HELD && now - t->tap_at > DRAG_NS) {
        where(t);
        tap_release(t); /* no drag came: the tap's click ends */
    }
    if (t->coasting) {
        where(t);
        coast(t, now);
    }
}
