/* A touchpad's reports, turned into what a mouse would have done. See
 * include/kernel/hid.h.
 *
 * Integer arithmetic throughout, as the kernel is built without the FPU's
 * registers. Movement is kept in 1/256 of a pixel, so a finger moving
 * slowly - a unit or two between reports - still moves the pointer, a
 * pixel every few reports, instead of not at all. The pad's width is a
 * screen and a quarter at rest; a quick stroke goes half as far again,
 * and a fast one twice as far, which is about what a person expects from
 * a laptop.
 *
 * A report read twice - polling may find the same one again - is
 * recognised by being byte for byte the last one: a touch pad report
 * carries its scan time, so two real ones always differ. */

#include <kernel/hid.h>
#include <kernel/string.h>

/* The kernel's input queue, or a test's record of it (hid.h's users give these). */
void touchpad_out(int x, int y, uint8_t buttons, int wheel);
void touchpad_where(int *x, int *y, int *w, int *h);

#define LEFT   0x01
#define RIGHT  0x02
#define MIDDLE 0x04
#define TAP_NS 200000000ULL /* a touch shorter than this, that did not move, is a tap */

static int iabs(int v)
{
    return v < 0 ? -v : v;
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
        t->button = hid_find(h, HID_INPUT, HID_PAGE_DIGITIZER, 0x05, HID_PAGE_BUTTON, 1, -1);
        t->xmin = t->x[0]->min, t->xmax = t->x[0]->max;
        t->ymin = t->y[0]->min, t->ymax = t->y[0]->max;
        if (t->xmax <= t->xmin) {
            t->xmax = t->xmin + 4096;
        }
        if (t->ymax <= t->ymin) {
            t->ymax = t->ymin + 4096;
        }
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

static void out(touchpad_t *t, uint8_t buttons, int wheel)
{
    t->px = t->px < 0 ? 0 : t->px >= t->screen_w ? t->screen_w - 1 : t->px;
    t->py = t->py < 0 ? 0 : t->py >= t->screen_h ? t->screen_h - 1 : t->py;
    touchpad_out(t->px, t->py, buttons, wheel);
}

static void click(touchpad_t *t, uint8_t button)
{
    out(t, button, 0);
    out(t, 0, 0);
}

/* The pointer moved by dx, dy pad units: in 1/256 pixels, accelerated,
 * and what adds up to whole pixels applied. */
static void move(touchpad_t *t, int dx, int dy)
{
    const int64_t range = t->xmax - t->xmin;
    int64_t       mx    = (int64_t)dx * t->screen_w * 5 * 256 / (range * 4);
    int64_t       my    = (int64_t)dy * t->screen_w * 5 * 256 / (range * 4);
    /* Pad units are taken as square: so they are on the pads that state
     * their size, near enough. */
    const int64_t speed = (mx < 0 ? -mx : mx) + (my < 0 ? -my : my);
    if (speed > 24 * 256) {
        mx *= 2, my *= 2;
    } else if (speed > 8 * 256) {
        mx = mx * 3 / 2, my = my * 3 / 2;
    }
    t->acc_x += (int)mx;
    t->acc_y += (int)my;
    const int px = t->acc_x / 256, py = t->acc_y / 256;
    t->acc_x -= px * 256;
    t->acc_y -= py * 256;
    if (px != 0 || py != 0) {
        t->px += px;
        t->py += py;
        out(t, t->buttons, 0);
    }
}

/* Two fingers moving down by dy: the page follows them, as on a phone -
 * so down is the wheel turned up. A notch per twelfth of the pad, counted
 * in pad units, so nothing is lost to rounding however slow the fingers. */
static void scroll(touchpad_t *t, int dy)
{
    const int notch = (int)((t->ymax - t->ymin) / 12) > 0 ? (int)((t->ymax - t->ymin) / 12) : 1;
    t->acc_wheel -= dy;
    int n = t->acc_wheel / notch;
    if (n != 0) {
        t->acc_wheel -= n * notch;
        n = n < -8 ? -8 : n > 7 ? 7 : n;
        out(t, t->buttons, n);
    }
}

static void contacts(touchpad_t *t, const uint8_t *d, size_t len, uint64_t now)
{
    int       prev_x[TOUCH_SLOTS], prev_y[TOUCH_SLOTS], was_down[TOUCH_SLOTS], seen[TOUCH_SLOTS];
    const int count = t->count != NULL ? hid_get(t->count, d, len, 0) : -1;
    for (int k = 0; k < TOUCH_SLOTS; k++) {
        prev_x[k] = t->c[k].x, prev_y[k] = t->c[k].y, was_down[k] = t->c[k].down, seen[k] = 0;
    }
    const int before = was_down[0] + was_down[1] + was_down[2] + was_down[3] + was_down[4];
    for (int s = 0; s < t->slots; s++) {
        if (count > 0 && s >= count) {
            break; /* slots past the contact count hold nothing */
        }
        const int tip  = hid_get(t->tip[s], d, len, 0) != 0;
        const int conf = t->conf[s] != NULL ? hid_get(t->conf[s], d, len, 0) != 0 : 1;
        const int id   = t->cid[s] != NULL ? hid_get(t->cid[s], d, len, 0) : s;
        const int x = hid_get(t->x[s], d, len, 0), y = hid_get(t->y[s], d, len, 0);
        int       k = -1;
        for (int i = 0; i < TOUCH_SLOTS && k < 0; i++) {
            k = t->c[i].down && t->c[i].id == id ? i : -1;
        }
        if (tip && conf) {
            if (k < 0) { /* a finger coming down */
                for (int i = 0; i < TOUCH_SLOTS && k < 0; i++) {
                    k = !t->c[i].down ? i : -1;
                }
                if (k < 0) {
                    continue;
                }
                t->c[k].down = 1, t->c[k].id = id, t->c[k].sx = x, t->c[k].sy = y, t->c[k].since = now;
                prev_x[k] = x, prev_y[k] = y, was_down[k] = 0;
            }
            t->c[k].x = x, t->c[k].y = y;
            seen[k]   = 1;
            /* Further than a tap may go: a twentieth of the pad. */
            if (iabs(x - t->c[k].sx) > (int)((t->xmax - t->xmin) / 20) ||
                iabs(y - t->c[k].sy) > (int)((t->ymax - t->ymin) / 20)) {
                t->moved = 1;
            }
        } else if (k >= 0) {
            t->c[k].down = 0; /* lifted, or a palm */
        }
    }
    /* A report that counts its contacts and is whole names every finger
     * that is down: one it did not name has gone. */
    if (count >= 0 && count <= t->slots) {
        for (int k = 0; k < TOUCH_SLOTS; k++) {
            if (t->c[k].down && !seen[k]) {
                t->c[k].down = 0;
            }
        }
    }
    int n = 0, moving[TOUCH_SLOTS], nm = 0;
    for (int k = 0; k < TOUCH_SLOTS; k++) {
        if (t->c[k].down) {
            n++;
            if (was_down[k]) {
                moving[nm++] = k;
            }
        }
    }
    if (before == 0 && n > 0) { /* a touch begins */
        t->touch_start = now, t->moved = 0, t->fingers_max = 0;
        t->acc_x = t->acc_y = t->acc_wheel = 0;
    }
    t->fingers_max = n > t->fingers_max ? n : t->fingers_max;

    /* The pad pressed down: which button, by the fingers on it. */
    const int pressed = t->button != NULL && hid_get(t->button, d, len, 0) != 0;
    if (pressed && t->pad_buttons == 0) {
        int right = n >= 2;
        for (int k = 0; k < TOUCH_SLOTS && !right && n == 1; k++) {
            right = t->c[k].down && t->c[k].x > t->xmin + (t->xmax - t->xmin) * 3 / 5 &&
                    t->c[k].y > t->ymin + (t->ymax - t->ymin) * 4 / 5;
        }
        t->pad_buttons = right ? RIGHT : LEFT;
        t->buttons     = t->pad_buttons;
        t->moved       = 1; /* a press is not a tap */
        out(t, t->buttons, 0);
    } else if (!pressed && t->pad_buttons != 0) {
        t->pad_buttons = 0;
        t->buttons     = 0;
        out(t, 0, 0);
    }

    if (n == 1 && nm == 1) {
        const int k = moving[0];
        move(t, t->c[k].x - prev_x[k], t->c[k].y - prev_y[k]);
    } else if (n == 2 && nm == 2 && t->pad_buttons == 0) {
        const int dy = ((t->c[moving[0]].y - prev_y[moving[0]]) + (t->c[moving[1]].y - prev_y[moving[1]])) / 2;
        scroll(t, dy);
    } else if (n == 2 && nm >= 1 && t->pad_buttons != 0) {
        /* Dragging with the pad held down by one finger, moved by another. */
        const int k = moving[nm - 1];
        move(t, t->c[k].x - prev_x[k], t->c[k].y - prev_y[k]);
    }

    if (n == 0 && before > 0) { /* the last finger up: was it a tap? */
        if (!t->moved && now - t->touch_start < TAP_NS) {
            click(t, t->fingers_max == 1 ? LEFT : t->fingers_max == 2 ? RIGHT : MIDDLE);
        }
        t->fingers_max = 0;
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
    t->buttons = b;
    out(t, b, wheel);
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
    int x, y;
    touchpad_where(&x, &y, &t->screen_w, &t->screen_h);
    t->screen_w = t->screen_w > 0 ? t->screen_w : 1280;
    t->screen_h = t->screen_h > 0 ? t->screen_h : 800;
    t->px       = x >= 0 ? x : t->screen_w / 2;
    t->py       = y >= 0 ? y : t->screen_h / 2;
    const uint8_t  id = t->uses_ids ? r[0] : 0;
    const uint8_t *d  = t->uses_ids ? r + 1 : r;
    const size_t   n  = t->uses_ids ? len - 1 : len;
    if (t->ptp && id == t->tp_id) {
        contacts(t, d, n, now);
    } else if (t->mx != NULL && id == t->mouse_id) {
        mouse(t, d, n);
    }
}
