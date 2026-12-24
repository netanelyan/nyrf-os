/* Wi-Fi on the desktop: the icon in the top bar, the menu it opens, and
 * the dialog that asks for a network's password. See wifi_menu.h.
 *
 * The icon is a fan of three arcs, lit as strong as the signal of the
 * network joined, hollow while none is, struck through when Wi-Fi is off,
 * and lighting arc by arc while it joins. Its menu is a context menu's
 * glass: a switch for Wi-Fi itself; the networks heard, the remembered
 * ones first, each with its signal, a padlock when it has a password, a
 * tick on the one joined, and a word on those nyrf cannot join (WPA3,
 * Enterprise); then Other Network..., for one that does not announce its
 * name, and Wi-Fi Settings.... Opening it asks for a scan when the last
 * is more than ten seconds old, and it follows what comes in.
 *
 * Choosing a network with a password nyrf does not know opens the dialog:
 * the password, shown or hidden, Cancel and Join. It waits there while the
 * station joins, and says why if it could not - the password not
 * accepted, the network gone - so another can be typed. Everything here
 * runs on the desktop's task; the station is only asked (wifi.h), never
 * waited on. */

#include "widgets.h"
#include "wifi_menu.h"

#include <kernel/fmt.h>
#include <kernel/string.h>

#define MENU_W  300
#define ITEM_H  28
#define HEAD_H  38
#define SEP_H   9
#define LABEL_H 24
#define PAD     6
#define NETS    12

#define DIALOG_W 440
#define ERROR_INK 0xff6b6b

static int32_t  segs[512][4];
static shadow_t shadow;
static rect_t   icon_area;

/* -- the glyphs ------------------------------------------------------------------------------------ */

int wifi_arcs(int rssi)
{
    return rssi >= -60 ? 3 : rssi >= -72 ? 2 : 1;
}

void wifi_glyph(canvas_t *c, int cx, int bottom, int size, int lit, uint32_t ink)
{
    /* A dot, and three arcs about it a little under a quarter turn wide;
     * lit < 0 is off: all of it faint, and a stroke through. */
    const int32_t x = FX(cx), y = FX(bottom), R = FX(size) * 707 / 1000, w = FX(size) / 8 + 48;
    const int     on_dim = lit < 0 ? 55 : 80;
    path_t        p;
    path_init(&p, segs, 512);
    path_circle(&p, x, y - w / 2, w * 3 / 4);
    path_fill(c, &p, lit > 0 ? GFX_RGB(ink) : gfx_rgba(ink, (uint32_t)on_dim));
    for (int k = 0; k < 3; k++) {
        const int32_t r = R * (4 + 3 * k) / 10 + w / 2;
        path_init(&p, segs, 512);
        for (int a = -112; a < 112; a += 16) {
            path_stroke(&p, x + (int32_t)((int64_t)r * gfx_sin(a) / 16384), y - (int32_t)((int64_t)r * gfx_cos(a) / 16384),
                        x + (int32_t)((int64_t)r * gfx_sin(a + 16) / 16384),
                        y - (int32_t)((int64_t)r * gfx_cos(a + 16) / 16384), w);
        }
        path_fill(c, &p, k < lit ? GFX_RGB(ink) : gfx_rgba(ink, (uint32_t)on_dim));
    }
    if (lit < 0) {
        path_init(&p, segs, 512);
        path_stroke(&p, x - R * 3 / 4, y - R / 8, x + R * 3 / 4, y - R, FX(1) + 96);
        path_fill(c, &p, GFX_RGB(ink));
    }
}

void wifi_lock(canvas_t *c, int x, int y, uint32_t ink)
{
    path_t p;
    path_init(&p, segs, 512);
    path_rrect(&p, FX(x), FX(y + 5), FX(9), FX(6), 320);
    /* The shackle: a half ring over the body, and its two legs. */
    const int32_t cx = FX(x) + FX(9) / 2, cy = FX(y + 4), r = FX(3) - 32, w = 352;
    for (int a = -256; a < 256; a += 32) {
        path_stroke(&p, cx + (int32_t)((int64_t)r * gfx_sin(a) / 16384), cy - (int32_t)((int64_t)r * gfx_cos(a) / 16384),
                    cx + (int32_t)((int64_t)r * gfx_sin(a + 32) / 16384),
                    cy - (int32_t)((int64_t)r * gfx_cos(a + 32) / 16384), w);
    }
    path_stroke(&p, cx - r, cy, cx - r, FX(y + 6), w);
    path_stroke(&p, cx + r, cy, cx + r, FX(y + 6), w);
    path_fill(c, &p, GFX_RGB(ink));
}

void wifi_badge(canvas_t *c, int x, int y, int size)
{
    gfx_rrect_gradient(c, x, y, size, size, size / 4 + 1, GFX_RGB(0x5aa9ff), GFX_RGB(0x2a6cf5));
    wifi_glyph(c, x + size / 2, y + size * 3 / 4, size * 5 / 8, 3, 0xFFFFFF);
}

/* -- the icon --------------------------------------------------------------------------------------------- */

static struct {
    int            open;
    rect_t         r;
    int            hover;
    wifi_network_t net[NETS];
    int            n, known[NETS];
    int            scans;
    uint64_t       scan_ms, refresh_ms;
} m;

static int joined_lit(void)
{
    wifi_network_t cur;
    const int      s = wifi_state(NULL, 0);
    if (s == WIFI_OFF) {
        return -1;
    }
    if (s == WIFI_JOINING) {
        return (int)(gui_now_ms() / 300 % 4); /* lighting arc by arc */
    }
    return s == WIFI_CONNECTED && wifi_current(&cur) ? wifi_arcs(cur.rssi) : 0;
}

int wifi_menu_icon(canvas_t *c, int right, int cy)
{
    if (!wifi_present()) {
        icon_area = rect_make(0, 0, 0, 0);
        return 0;
    }
    const int w = 18;
    icon_area   = rect_make(right - w - 6, 0, w + 12, TOPBAR_H);
    if (m.open) {
        gfx_rrect(c, icon_area.x, 4, icon_area.w, TOPBAR_H - 8, 7, gfx_rgba(UI_INK, 30));
    }
    wifi_glyph(c, right - w / 2, cy + 6, 16, joined_lit(), UI_TEXT);
    return w + 12;
}

/* -- the menu ------------------------------------------------------------------------------------------------- */

#define R_HEAD     1
#define R_STATUS   2
#define R_LABEL    3
#define R_NET      4
#define R_SEP      5
#define R_OTHER    6
#define R_SETTINGS 7
#define R_EMPTY    8

typedef struct {
    int         kind, y, h, net;
    const char *label;
} row_t;

static row_t rows[NETS + 12];
static int   nrows;
static char  status_line[160];

static int is_known(const char *ssid)
{
    static char k[16][33];
    const int   n = wifi_known(k, 16);
    for (int i = 0; i < n; i++) {
        if (strcmp(k[i], ssid) == 0) {
            return 1;
        }
    }
    return 0;
}

static void add(int kind, int h, int net, const char *label)
{
    if (nrows < (int)(sizeof(rows) / sizeof(rows[0]))) {
        const int y = nrows == 0 ? m.r.y + PAD : rows[nrows - 1].y + rows[nrows - 1].h;
        rows[nrows++] = (row_t){ kind, y, h, net, label };
    }
}

static void layout(void)
{
    char      reason[128];
    const int s = wifi_state(reason, sizeof(reason));
    m.n         = wifi_networks(m.net, NETS);
    for (int i = 0; i < m.n; i++) {
        m.known[i] = is_known(m.net[i].ssid);
    }
    status_line[0] = '\0';
    if (s == WIFI_JOINING) {
        ksnprintf(status_line, sizeof(status_line), "%s", reason);
    } else if (s == WIFI_FAILED) {
        ksnprintf(status_line, sizeof(status_line), "Not joined: %s", reason);
    }
    nrows = 0;
    add(R_HEAD, HEAD_H, -1, "Wi-Fi");
    if (s != WIFI_OFF) {
        add(R_SEP, SEP_H, -1, NULL);
        if (status_line[0] != '\0') {
            add(R_STATUS, 24, -1, status_line);
        }
        int any_known = 0, any_other = 0;
        for (int i = 0; i < m.n; i++) {
            any_known |= m.known[i];
            any_other |= !m.known[i];
        }
        for (int pass = 0; pass < 2; pass++) {
            if ((pass == 0 && !any_known) || (pass == 1 && !any_other)) {
                continue;
            }
            add(R_LABEL, LABEL_H, -1, pass == 0 ? "Known Networks" : "Other Networks");
            for (int i = 0; i < m.n; i++) {
                if (m.known[i] == (pass == 0)) {
                    add(R_NET, ITEM_H, i, NULL);
                }
            }
        }
        if (m.n == 0) {
            add(R_EMPTY, ITEM_H, -1, s == WIFI_SCANNING ? "Looking for networks\xE2\x80\xA6" : "No networks heard yet");
        }
        add(R_SEP, SEP_H, -1, NULL);
        add(R_OTHER, ITEM_H, -1, "Other Network\xE2\x80\xA6");
    }
    add(R_SEP, SEP_H, -1, NULL);
    add(R_SETTINGS, ITEM_H, -1, "Wi-Fi Settings\xE2\x80\xA6");
    m.r.h = rows[nrows - 1].y + rows[nrows - 1].h + PAD - m.r.y;
}

static void damage(void)
{
    if (m.open) {
        gui_damage_top(rect_inset(m.r, -30));
    }
    gui_damage_top(icon_area);
}

static void menu_close_now(void)
{
    damage();
    m.open  = 0;
    m.hover = -1;
    gui_damage_top(icon_area);
}

static void menu_show(void)
{
    if (shadow.a == NULL) {
        gfx_shadow_make(&shadow, 10, 18);
    }
    int x = icon_area.x + icon_area.w - MENU_W + 10;
    x     = x + MENU_W > scr_w - 6 ? scr_w - 6 - MENU_W : x < 6 ? 6 : x;
    m.r   = rect_make(x, TOPBAR_H + 4, MENU_W, 100);
    m.open  = 1;
    m.hover = -1;
    /* Fresh names: a scan when the last one is more than ten seconds old -
     * half a minute while joined, as a scan then takes the radio away
     * from the network for a moment at a time. */
    const uint64_t now   = gui_now_ms();
    const int      s     = wifi_state(NULL, 0);
    const uint64_t stale = s == WIFI_CONNECTED ? 30000 : 10000;
    if (s != WIFI_OFF && (m.scan_ms == 0 || now - m.scan_ms > stale)) {
        wifi_scan();
        m.scan_ms = now;
    }
    layout();
    m.refresh_ms = now;
    damage();
}

static int row_at(int x, int y)
{
    if (!rect_contains(m.r, x, y)) {
        return -1;
    }
    for (int i = 0; i < nrows; i++) {
        if (y >= rows[i].y && y < rows[i].y + rows[i].h) {
            const int k = rows[i].kind;
            if (k == R_NET) {
                return wifi_why_not(m.net[rows[i].net].ssid) == NULL ? i : -1;
            }
            return k == R_HEAD || k == R_OTHER || k == R_SETTINGS ? i : -1;
        }
    }
    return -1;
}

static void paint_menu(canvas_t *c)
{
    gfx_shadow(c, m.r, &shadow, 8, 150);
    desktop_glass(c, m.r, 10, gfx_rgba(UI_GLASS, 215));
    gfx_rrect_stroke(c, m.r.x, m.r.y, m.r.w, m.r.h, 10, gfx_rgba(UI_INK, 40));
    text_metrics_t tm;
    text_metrics(face_regular, 13, &tm);
    const int      s = wifi_state(NULL, 0);
    wifi_network_t cur;
    const int      joined = s == WIFI_CONNECTED && wifi_current(&cur);
    char           target[33] = "";
    if (s == WIFI_JOINING && wifi_current(&cur)) {
        ksnprintf(target, sizeof(target), "%s", cur.ssid);
    }
    for (int i = 0; i < nrows; i++) {
        const row_t *r = &rows[i];
        const int    base = r->y + (r->h + tm.cap) / 2;
        const int    hot  = i == m.hover && r->kind != R_HEAD;
        if (hot) {
            gfx_rrect(c, m.r.x + PAD, r->y, m.r.w - 2 * PAD, r->h, 6, GFX_RGB(ui_accent));
        }
        const uint32_t ink = hot ? 0x0b0c10 : UI_TEXT;
        switch (r->kind) {
        case R_HEAD:
            text_draw(c, face_bold, 13, m.r.x + 18, base, GFX_RGB(UI_TEXT), r->label);
            ui_toggle(c, m.r.x + m.r.w - 18 - 38, r->y + (r->h - 22) / 2, s != WIFI_OFF);
            break;
        case R_SEP:
            gfx_fill(c, m.r.x + 10, r->y + SEP_H / 2, m.r.w - 20, 1, gfx_rgba(UI_INK, 30));
            break;
        case R_STATUS:
            text_draw_ex(c, face_regular, 12, m.r.x + 18, base, GFX_RGB(s == WIFI_FAILED ? ERROR_INK : UI_TEXT3),
                         r->label, 0, m.r.w - 36);
            break;
        case R_LABEL:
            text_draw(c, face_bold, 11, m.r.x + 18, base, GFX_RGB(UI_TEXT3), r->label);
            break;
        case R_EMPTY:
            text_draw(c, face_regular, 13, m.r.x + 18, base, GFX_RGB(UI_TEXT3), r->label);
            break;
        case R_NET: {
            const wifi_network_t *n   = &m.net[r->net];
            const char           *why = wifi_why_not(n->ssid);
            const int             on  = joined && strcmp(cur.ssid, n->ssid) == 0;
            const uint32_t        nk  = why != NULL ? UI_TEXT3 : ink;
            if (on) {
                ui_glyph(c, GLYPH_CHECK, m.r.x + 22, r->y + r->h / 2, 12, GFX_RGB(hot ? 0x0b0c10 : ui_accent));
            }
            const int right = m.r.x + m.r.w - 18;
            wifi_glyph(c, right - 8, r->y + r->h / 2 + 5, 14, wifi_arcs(n->rssi), nk);
            if (n->security != WIFI_SEC_OPEN) {
                wifi_lock(c, right - 32, r->y + r->h / 2 - 6, nk);
            }
            int         room    = right - 40 - (m.r.x + 36);
            const char *caption = why != NULL ? (n->security == WIFI_SEC_WPA3 ? "WPA3: not yet" : "not supported")
                                  : strcmp(target, n->ssid) == 0 ? "Joining\xE2\x80\xA6"
                                                                 : NULL;
            if (caption != NULL) {
                const int cw = text_width(face_regular, 11, caption);
                text_draw(c, face_regular, 11, right - 42 - cw, base - 1, GFX_RGB(hot ? 0x0b0c10 : UI_TEXT3), caption);
                room -= cw + 8;
            }
            text_draw_ex(c, face_regular, 13, m.r.x + 36, base, GFX_RGB(nk), n->ssid, 0, room);
            break;
        }
        default:
            text_draw(c, face_regular, 13, m.r.x + 18, base, GFX_RGB(ink), r->label);
            break;
        }
    }
}

/* -- the password dialog ----------------------------------------------------------------------------------------- */

static struct {
    int         open, other, joining, show, focus, hover, from_known;
    textfield_t name, pass;
    char        ssid[33];
    char        error[160];
    rect_t      r;
} d;

static rect_t field_rect(int which)
{
    /* which: 0 the name (Other Network only), 1 the password */
    const int y = d.r.y + 96 + (d.other && which == 1 ? 62 : 0);
    return rect_make(d.r.x + 88, y + 18, d.r.w - 112, 34);
}

static rect_t show_rect(void)
{
    const rect_t f = field_rect(1);
    return rect_make(f.x, f.y + f.h + 12, 140, 18);
}

static rect_t button_rect(int join)
{
    return rect_make(d.r.x + d.r.w - 24 - 96 - (join ? 0 : 106), d.r.y + d.r.h - 24 - 32, 96, 32);
}

static void dialog_damage(void)
{
    if (d.open) {
        gui_damage_top(rect_inset(d.r, -40));
    }
}

static void dialog_open(const char *ssid, int other)
{
    if (shadow.a == NULL) {
        gfx_shadow_make(&shadow, 10, 18);
    }
    dialog_damage();
    if (d.name.s == NULL) {
        tf_init(&d.name, 0, 32);
        tf_init(&d.pass, 0, 64);
    }
    tf_set(&d.name, ssid != NULL ? ssid : "");
    tf_set(&d.pass, "");
    d.pass.secret = 1;
    d.show        = 0;
    d.open        = 1;
    d.other       = other;
    d.joining     = 0;
    d.hover       = 0;
    d.focus       = other ? 0 : 1;
    d.error[0]    = '\0';
    ksnprintf(d.ssid, sizeof(d.ssid), "%s", ssid != NULL ? ssid : "");
    const int h = other ? 334 : 272;
    d.r         = rect_make((scr_w - DIALOG_W) / 2, TOPBAR_H + (scr_h - TOPBAR_H - h) / 3, DIALOG_W, h);
    dialog_damage();
}

static void dialog_close(void)
{
    dialog_damage();
    d.open    = 0;
    d.joining = 0;
    tf_set(&d.pass, ""); /* the password does not stay in memory longer than it must */
}

static void dialog_join(void)
{
    const char *name = d.other ? tf_text(&d.name) : d.ssid;
    const char *pass = tf_text(&d.pass);
    const int   pl   = (int)strlen(pass);
    if (name[0] == '\0') {
        ksnprintf(d.error, sizeof(d.error), "Type the network's name.");
    } else if (pl > 0 && (pl < 8 || pl > 63)) {
        ksnprintf(d.error, sizeof(d.error), "A WPA2 password is 8 to 63 characters.");
    } else if (!d.other && pl == 0) {
        ksnprintf(d.error, sizeof(d.error), "Type the password.");
    } else {
        ksnprintf(d.ssid, sizeof(d.ssid), "%s", name);
        d.error[0] = '\0';
        d.joining  = wifi_join(d.ssid, pl > 0 ? pass : NULL) == 0;
        if (!d.joining) {
            wifi_state(d.error, sizeof(d.error));
        }
    }
    dialog_damage();
}

static void paint_dialog(canvas_t *c)
{
    const rect_t r = d.r;
    gfx_shadow(c, r, &shadow, 10, 170);
    gfx_rrect(c, r.x, r.y, r.w, r.h, 14, GFX_RGB(UI_WINDOW));
    gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 14, gfx_rgba(UI_INK, 40));
    wifi_badge(c, r.x + 24, r.y + 26, 48);
    char title[96];
    if (d.other) {
        ksnprintf(title, sizeof(title), "Find and join a Wi-Fi network");
    } else {
        ksnprintf(title, sizeof(title), "Join \xE2\x80\x9C%s\xE2\x80\x9D", d.ssid);
    }
    text_draw_ex(c, face_bold, 15, r.x + 88, r.y + 44, GFX_RGB(UI_TEXT), title, 0, r.w - 112);
    text_draw_ex(c, face_regular, 12, r.x + 88, r.y + 66, GFX_RGB(UI_TEXT2),
                 d.other ? "Its name, and its password if it has one: WPA2 or open."
                         : "This network needs a WPA2 password.",
                 0, r.w - 112);
    for (int which = d.other ? 0 : 1; which < 2; which++) {
        const rect_t f = field_rect(which);
        ui_section(c, f.x, f.y - 8, which == 0 ? "NETWORK NAME" : "PASSWORD");
        gfx_rrect(c, f.x, f.y, f.w, f.h, 9, GFX_RGB(UI_FIELD));
        gfx_rrect_stroke(c, f.x, f.y, f.w, f.h, 9, d.focus == which && !d.joining ? GFX_RGB(ui_accent) : gfx_rgba(UI_INK, 30));
        tf_draw(c, which == 0 ? &d.name : &d.pass, rect_make(f.x + 12, f.y, f.w - 24, f.h),
                which == 0 ? "nyrf-home" : (d.other ? "none for an open network" : NULL), d.focus == which && !d.joining);
    }
    /* Show the password: a box to tick. */
    const rect_t sr = show_rect();
    gfx_rrect(c, sr.x, sr.y + 1, 16, 16, 4, d.show ? GFX_RGB(ui_accent) : GFX_RGB(UI_FIELD));
    if (!d.show) {
        gfx_rrect_stroke(c, sr.x, sr.y + 1, 16, 16, 4, gfx_rgba(UI_INK, 60));
    } else {
        ui_glyph(c, GLYPH_CHECK, sr.x + 8, sr.y + 9, 11, GFX_RGB(0x0b0c10));
    }
    text_draw(c, face_regular, 12, sr.x + 24, sr.y + 14, GFX_RGB(UI_TEXT2), "Show password");
    if (d.joining) {
        text_draw(c, face_regular, 12, r.x + 88, button_rect(1).y + 21, GFX_RGB(UI_TEXT3), "Joining\xE2\x80\xA6");
    } else if (d.error[0] != '\0') {
        text_draw_ex(c, face_regular, 12, r.x + 88, sr.y + 40, GFX_RGB(ERROR_INK), d.error, 0, r.w - 112);
    }
    ui_button(c, button_rect(0), "Cancel", 0, d.hover == 1);
    ui_button(c, button_rect(1), d.joining ? "Joining\xE2\x80\xA6" : "Join", 1, d.hover == 2);
}

static int dialog_mouse(int x, int y, uint8_t buttons, uint8_t down, uint8_t up)
{
    const int h = rect_contains(button_rect(0), x, y) ? 1 : rect_contains(button_rect(1), x, y) ? 2 : 0;
    if (h != d.hover) {
        d.hover = h;
        dialog_damage();
    }
    gui_event_t e = { .x = x, .y = y, .buttons = buttons, .button = MOUSE_LEFT, .clicks = 1 };
    if (down & MOUSE_LEFT) {
        e.type = GUI_MOUSE_DOWN;
        if (h == 1) {
            if (d.joining) {
                wifi_leave(); /* Cancel while it joins: stop joining */
            }
            dialog_close();
            return 1;
        }
        if (h == 2 && !d.joining) {
            dialog_join();
            return 1;
        }
        if (rect_contains(show_rect(), x, y)) {
            d.show        = !d.show;
            d.pass.secret = !d.show;
        }
        for (int which = d.other ? 0 : 1; which < 2 && !d.joining; which++) {
            const rect_t f = field_rect(which);
            if (tf_mouse(which == 0 ? &d.name : &d.pass, rect_make(f.x + 12, f.y, f.w - 24, f.h), &e)) {
                d.focus = which;
            }
        }
        dialog_damage();
    } else if (up & MOUSE_LEFT) {
        e.type = GUI_MOUSE_UP;
        tf_mouse(d.focus == 0 ? &d.name : &d.pass, field_rect(d.focus), &e);
    } else if (buttons & MOUSE_LEFT) {
        e.type = GUI_MOUSE_MOVE;
        const rect_t f = field_rect(d.focus);
        if (tf_mouse(d.focus == 0 ? &d.name : &d.pass, rect_make(f.x + 12, f.y, f.w - 24, f.h), &e)) {
            dialog_damage();
        }
    }
    return 1; /* it is modal: the rest of the screen waits */
}

static int dialog_key(const input_event_t *ev)
{
    if (!ev->pressed) {
        return 1;
    }
    if (ev->key == 0x1B) {
        if (d.joining) {
            wifi_leave();
        }
        dialog_close();
        return 1;
    }
    if (d.joining) {
        return 1;
    }
    if (ev->key == '\n') {
        dialog_join();
        return 1;
    }
    if (ev->key == '\t' || ev->key == KEY_SHIFT_TAB) {
        d.focus = d.other ? !d.focus : 1;
        dialog_damage();
        return 1;
    }
    const gui_event_t e = { .type = GUI_KEY, .key = ev->key, .mods = (uint8_t)ev->data };
    if (tf_key(d.focus == 0 ? &d.name : &d.pass, &e) != TF_IGNORED) {
        d.error[0] = '\0';
        dialog_damage();
    }
    return 1;
}

/* -- joining ------------------------------------------------------------------------------------------------------- */

static char asked_known[33]; /* a remembered network joined from the menu: its key may be stale */

void wifi_menu_choose(const wifi_network_t *n)
{
    const char *why = wifi_why_not(n->ssid);
    if (why != NULL) {
        char line[160];
        ksnprintf(line, sizeof(line), "%s: %s.", n->ssid, why);
        gui_notify("Wi-Fi", line);
        return;
    }
    if (n->security == WIFI_SEC_OPEN || is_known(n->ssid)) {
        if (n->security != WIFI_SEC_OPEN) {
            ksnprintf(asked_known, sizeof(asked_known), "%s", n->ssid);
        }
        wifi_join(n->ssid, NULL);
        return;
    }
    dialog_open(n->ssid, 0);
}

void wifi_menu_other(void)
{
    dialog_open(NULL, 1);
}

static void pick(int i)
{
    const row_t *r = &rows[i];
    switch (r->kind) {
    case R_HEAD:
        wifi_set_power(wifi_state(NULL, 0) == WIFI_OFF);
        layout();
        damage();
        return;
    case R_NET: {
        const wifi_network_t n = m.net[r->net];
        menu_close_now();
        wifi_network_t cur;
        if (wifi_state(NULL, 0) == WIFI_CONNECTED && wifi_current(&cur) && strcmp(cur.ssid, n.ssid) == 0) {
            return; /* the one joined already */
        }
        wifi_menu_choose(&n);
        return;
    }
    case R_OTHER:
        menu_close_now();
        wifi_menu_other();
        return;
    case R_SETTINGS:
        menu_close_now();
        settings_open_wifi();
        return;
    default:
        return;
    }
}

/* -- the hooks -------------------------------------------------------------------------------------------------- */

int wifi_menu_open(void)
{
    return m.open || d.open;
}

void wifi_menu_paint(canvas_t *c)
{
    if (m.open && !rect_empty(rect_intersect(rect_inset(m.r, -30), c->clip))) {
        paint_menu(c);
    }
    if (d.open && !rect_empty(rect_intersect(rect_inset(d.r, -40), c->clip))) {
        paint_dialog(c);
    }
}

int wifi_menu_mouse(int x, int y, uint8_t buttons, uint8_t down, uint8_t up)
{
    if (d.open) {
        return dialog_mouse(x, y, buttons, down, up);
    }
    if ((down & MOUSE_LEFT) && rect_contains(icon_area, x, y) && icon_area.w > 0) {
        if (m.open) {
            menu_close_now();
        } else {
            menu_show();
        }
        return 1;
    }
    if (!m.open) {
        return 0;
    }
    const int h = row_at(x, y);
    if (h != m.hover) {
        m.hover = h;
        damage();
    }
    if (down) {
        if (!rect_contains(m.r, x, y)) {
            menu_close_now();
            return 0; /* the click is still someone's: it only closed the menu */
        }
        if (h >= 0) {
            pick(h);
        }
        return 1;
    }
    return rect_contains(m.r, x, y);
}

int wifi_menu_key(const input_event_t *ev)
{
    if (ev->key == KEY_SUPER) {
        return 0; /* the launcher's, even now */
    }
    if (d.open) {
        return dialog_key(ev);
    }
    if (!m.open) {
        return 0;
    }
    if (ev->pressed && ev->key == 0x1B) {
        menu_close_now();
    } else if (ev->pressed && (ev->key == KEY_UP || ev->key == KEY_DOWN)) {
        int h = m.hover;
        for (int step = 0; step < nrows; step++) {
            h = ev->key == KEY_UP ? (h <= 0 ? nrows - 1 : h - 1) : (h + 1) % nrows;
            const int k = rows[h].kind;
            if ((k == R_NET && wifi_why_not(m.net[rows[h].net].ssid) == NULL) || k == R_OTHER || k == R_SETTINGS) {
                break;
            }
        }
        m.hover = h;
        damage();
    } else if (ev->pressed && ev->key == '\n' && m.hover >= 0) {
        pick(m.hover);
    }
    return 1;
}

uint64_t wifi_menu_tick(uint64_t now)
{
    if (!wifi_present()) {
        return 1000;
    }
    static int      last_state = -1, last_lit = -9;
    char            reason[128];
    const int       s   = wifi_state(reason, sizeof(reason));
    const int       lit = joined_lit();
    uint64_t        next = s == WIFI_JOINING ? 100 : 1000;
    if (lit != last_lit || s != last_state) {
        gui_damage_top(icon_area);
        last_lit = lit;
    }
    if (s != last_state) {
        /* A remembered network whose key no longer works: ask for the password. */
        if (s == WIFI_FAILED && asked_known[0] != '\0' && strstr(reason, "password") != NULL && !d.open) {
            dialog_open(asked_known, 0);
            ksnprintf(d.error, sizeof(d.error), "The password it was joined with before was not accepted.");
        }
        if (s != WIFI_JOINING) {
            asked_known[0] = '\0';
        }
        last_state = s;
    }
    if (d.open && d.joining) {
        wifi_network_t cur;
        if (s == WIFI_CONNECTED && wifi_current(&cur) && strcmp(cur.ssid, d.ssid) == 0) {
            char line[96];
            ksnprintf(line, sizeof(line), "Joined %s.", d.ssid);
            dialog_close();
            gui_notify("Wi-Fi", line);
        } else if (s == WIFI_FAILED || s == WIFI_IDLE || s == WIFI_OFF) {
            d.joining = 0;
            ksnprintf(d.error, sizeof(d.error), "Could not join: %s.", s == WIFI_FAILED ? reason : "stopped");
            d.focus      = 1;
            d.pass.anchor = 0;
            d.pass.cur    = d.pass.n;
            dialog_damage();
        }
        next = 100;
    }
    if (m.open && now - m.refresh_ms >= 500) {
        const rect_t before = m.r;
        layout();
        m.refresh_ms = now;
        gui_damage_top(rect_inset(before, -30));
        damage();
    }
    if (m.open) {
        next = next < 500 ? next : 500;
    }
    return next;
}
