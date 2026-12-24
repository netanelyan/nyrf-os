/* Context menus, in Facet: a list on ink-2, chamfered, under the pointer,
 * above everything but the pointer itself. One at a time; a click on an
 * item picks it, anywhere else closes the menu, as do Escape and choosing.
 * The arrows and Enter work too. A label's shortcut follows a tab in it
 * ("Copy\tCtrl+C") and is drawn right-aligned; the checked item has a
 * diamond before it. Solid, not glass: a menu costs its own pixels and
 * one cached shadow. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/string.h>

#define MENU_MAX 16
#define ITEM_H   28
#define SEP_H    9
#define PAD      6

static struct {
    int         open;
    rect_t      r;
    menu_item_t item[MENU_MAX];
    char        label[MENU_MAX][48];
    int         n, hover;
    menu_pick_t pick;
    void       *ctx;
} m;

static shadow_t sh;

/* The label up to its tab, and the shortcut after it (or ""). */
static int label_len(const char *s)
{
    const char *tab = strchr(s, '\t');
    return tab != NULL ? (int)(tab - s) : (int)strlen(s);
}

static const char *shortcut(const char *s)
{
    const char *tab = strchr(s, '\t');
    return tab != NULL ? tab + 1 : "";
}

int menu_is_open(void)
{
    return m.open;
}

static int item_y(int i)
{
    int y = m.r.y + PAD;
    for (int k = 0; k < i; k++) {
        y += (m.item[k].flags & MENU_SEPARATOR) ? SEP_H : ITEM_H;
    }
    return y;
}

void menu_close(void)
{
    if (m.open) {
        m.open = 0;
        gui_damage_top(rect_inset(m.r, -30));
    }
}

void menu_open(int x, int y, const menu_item_t *items, int n, menu_pick_t pick, void *ctx)
{
    menu_close();
    n      = n > MENU_MAX ? MENU_MAX : n;
    int w  = 180, h = 2 * PAD;
    for (int i = 0; i < n; i++) {
        m.item[i] = items[i];
        ksnprintf(m.label[i], sizeof(m.label[i]), "%s", items[i].label != NULL ? items[i].label : "");
        m.item[i].label = m.label[i];
        const char *sc  = shortcut(m.label[i]);
        const int   tw  = text_width_n(face_regular, 13, m.label[i], label_len(m.label[i]), 0) + 56 +
                       (sc[0] != '\0' ? text_width(face_regular, 12, sc) + 24 : 0);
        w               = tw > w ? tw : w;
        h += (items[i].flags & MENU_SEPARATOR) ? SEP_H : ITEM_H;
    }
    /* Down and right of the pointer, unless that leaves the screen. */
    x      = x + w > scr_w - 4 ? x - w : x;
    y      = y + h > scr_h - 4 ? y - h : y;
    x      = x < 4 ? 4 : x;
    y      = y < 4 ? 4 : y;
    m.r    = rect_make(x, y, w, h);
    m.n    = n;
    m.hover = -1;
    m.pick = pick;
    m.ctx  = ctx;
    m.open = 1;
    if (sh.a == NULL) {
        gfx_shadow_make(&sh, 4, 24);
    }
    gui_damage_top(rect_inset(m.r, -30));
}

void menu_paint(canvas_t *c)
{
    if (!m.open || rect_empty(rect_intersect(rect_inset(m.r, -30), c->clip))) {
        return;
    }
    gfx_shadow(c, m.r, &sh, 6, 89);
    gfx_chamfer(c, m.r.x, m.r.y, m.r.w, m.r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_TITLE));
    gfx_chamfer_stroke(c, m.r.x, m.r.y, m.r.w, m.r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_LINE));
    text_metrics_t tm;
    text_metrics(face_regular, 13, &tm);
    for (int i = 0; i < m.n; i++) {
        const int y = item_y(i);
        if (m.item[i].flags & MENU_SEPARATOR) {
            gfx_fill(c, m.r.x + 12, y + SEP_H / 2, m.r.w - 24, 1, GFX_RGB(UI_LINE));
            continue;
        }
        const int off = (m.item[i].flags & MENU_DISABLED) != 0;
        if (i == m.hover && !off) {
            gfx_chamfer(c, m.r.x + PAD, y, m.r.w - 2 * PAD, ITEM_H, FACET_CHIP, CORNERS_ALL, GFX_RGB(UI_HOVER));
            gfx_fill(c, m.r.x + PAD, y + 4, 2, ITEM_H - 8, GFX_RGB(ui_accent));
        }
        const int      danger = (m.item[i].flags & MENU_DANGER) != 0;
        const uint32_t ink    = off ? GFX_RGB(UI_TEXT3) : danger ? GFX_RGB(UI_EMBER) : GFX_RGB(UI_TEXT);
        const int      base   = y + (ITEM_H + tm.cap) / 2;
        if (m.item[i].flags & MENU_CHECKED) {
            gfx_diamond(c, m.r.x + 18, y + ITEM_H / 2, 3, GFX_RGB(ui_accent));
        }
        char label[48];
        ksnprintf(label, sizeof(label), "%.*s", label_len(m.label[i]), m.label[i]);
        text_draw(c, face_regular, 13, m.r.x + 30, base, ink, label);
        const char *sc = shortcut(m.label[i]);
        if (sc[0] != '\0') {
            text_draw_right(c, face_regular, 12, m.r.x + m.r.w - 16, base, GFX_RGB(UI_TEXT3), sc);
        }
    }
}

static int item_at(int x, int y)
{
    if (!rect_contains(m.r, x, y)) {
        return -1;
    }
    for (int i = 0; i < m.n; i++) {
        const int y0 = item_y(i), h = (m.item[i].flags & MENU_SEPARATOR) ? SEP_H : ITEM_H;
        if (y >= y0 && y < y0 + h) {
            return (m.item[i].flags & (MENU_SEPARATOR | MENU_DISABLED)) ? -1 : i;
        }
    }
    return -1;
}

static void choose(int i)
{
    if (i < 0 || i >= m.n) {
        return;
    }
    const menu_pick_t pick = m.pick;
    void             *ctx  = m.ctx;
    const int         id   = m.item[i].id;
    menu_close();
    if (pick != NULL) {
        pick(ctx, id);
    }
}

int menu_mouse(int x, int y, uint8_t down, uint8_t up)
{
    if (!m.open) {
        return 0;
    }
    const int h = item_at(x, y);
    if (h != m.hover) {
        m.hover = h;
        gui_damage_top(m.r);
    }
    if (down) {
        if (!rect_contains(m.r, x, y)) {
            menu_close();
        }
        return 1;
    }
    if (up && h >= 0) {
        choose(h);
    }
    return 1;
}

int menu_key(const input_event_t *ev)
{
    if (!m.open) {
        return 0;
    }
    if (!ev->pressed) {
        return 1;
    }
    int h = m.hover;
    switch (ev->key) {
    case 0x1B:
        menu_close();
        return 1;
    case '\n':
        choose(m.hover);
        return 1;
    case KEY_UP:
    case KEY_DOWN:
        for (int step = 0; step < m.n; step++) {
            h = ev->key == KEY_UP ? (h <= 0 ? m.n - 1 : h - 1) : (h + 1) % m.n;
            if (!(m.item[h].flags & (MENU_SEPARATOR | MENU_DISABLED))) {
                break;
            }
        }
        m.hover = h;
        gui_damage_top(m.r);
        return 1;
    default:
        return 1;
    }
}
