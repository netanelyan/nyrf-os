/* The pieces apps are built from, so that they look like one system, in
 * Facet (DESIGN.md 5): buttons, fields, choices, sliders, progress, list
 * rows, chips, scroll bars, cards, tiles, the sheet, small line glyphs, and
 * monospaced text for code. Each draws; the app keeps the rectangles and
 * hit-tests them itself.
 *
 * Every shape is a chamfer or a diamond from gfx.c - exact half-coverage
 * edges, no sampling - so a widget costs a few spans, and nothing here is
 * cached or remembered between frames except the shared shadow's mask. */

#include "widgets.h"

#include <kernel/font.h>
#include <kernel/heap.h>
#include <kernel/string.h>

static int32_t segs[512][4];

/* Text on a facet fill: dark on a light accent, white on a deep one. */
static uint32_t on_accent(void)
{
    const uint32_t a    = ui_accent;
    const uint32_t luma = ((a >> 16 & 255) * 299 + (a >> 8 & 255) * 587 + (a & 255) * 114) / 1000;
    return luma > 140 ? 0x0d1015 : 0xffffff;
}

static int baseline(rect_t r, face_t *f, int size)
{
    text_metrics_t m;
    text_metrics(f, size, &m);
    return r.y + (r.h + m.cap) / 2;
}

static int cut_for(int h, int want)
{
    return h < 22 ? (want < 4 ? want : 4) : want;
}

/* -- buttons -------------------------------------------------------------------------------------- */

int ui_button_width(const char *label)
{
    return text_width(face_bold, UI_TYPE_BODY, label) + 32;
}

void ui_button_ex(canvas_t *c, rect_t r, const char *label, int kind, int state)
{
    const int cut  = cut_for(r.h, FACET_BUTTON);
    const int off  = (state & UI_ST_DISABLED) != 0;
    const int hov  = !off && (state & UI_ST_HOVER);
    const int down = !off && (state & UI_ST_PRESSED);
    uint32_t  ink  = UI_TEXT;
    switch (kind) {
    case UI_BUTTON_PRIMARY: {
        uint32_t bg = GFX_RGB(ui_accent);
        bg          = down ? gfx_lerp(bg, 0xFF000000u, 40) : hov ? gfx_lerp(bg, 0xFFFFFFFFu, 36) : bg;
        gfx_chamfer(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL, off ? GFX_RGB(UI_HOVER) : bg);
        ink = off ? UI_TEXT3 : on_accent();
        break;
    }
    case UI_BUTTON_QUIET: {
        ink = off ? UI_TEXT3 : ui_accent;
        if (down) {
            gfx_chamfer(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL, gfx_rgba(ui_accent, 30));
        }
        if (hov) {
            const int tw = text_width(face_bold, UI_TYPE_BODY, label);
            gfx_fill(c, r.x + (r.w - tw) / 2, baseline(r, face_bold, UI_TYPE_BODY) + 4, tw, 2, GFX_RGB(ui_accent));
        }
        break;
    }
    case UI_BUTTON_DANGER:
        if (hov || down) {
            gfx_chamfer(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL, gfx_rgba(UI_EMBER, down ? 60 : 34));
        }
        gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL, GFX_RGB(off ? UI_LINE : UI_EMBER));
        ink = off ? UI_TEXT3 : UI_EMBER;
        break;
    default:
        gfx_chamfer(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL,
                    GFX_RGB(down ? UI_HOVER : hov ? UI_RAISED : UI_CARD));
        gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL, GFX_RGB(hov ? UI_TEXT3 : UI_LINE));
        ink = off ? UI_TEXT3 : UI_TEXT;
        break;
    }
    if (state & UI_ST_FOCUSED) {
        gfx_chamfer_stroke(c, r.x - 2, r.y - 2, r.w + 4, r.h + 4, cut + 1, CORNERS_ALL, GFX_RGB(ui_accent));
    }
    if (label != NULL && label[0] != '\0') {
        const int tw = text_width(face_bold, UI_TYPE_BODY, label);
        const int tx = tw < r.w - 12 ? r.x + (r.w - tw) / 2 : r.x + 6;
        text_draw_ex(c, face_bold, UI_TYPE_BODY, tx, baseline(r, face_bold, UI_TYPE_BODY), GFX_RGB(ink), label, 0,
                     r.w - 12);
    }
}

void ui_button(canvas_t *c, rect_t r, const char *label, int primary, int hover)
{
    ui_button_ex(c, r, label, primary ? UI_BUTTON_PRIMARY : UI_BUTTON_SECONDARY, hover ? UI_ST_HOVER : 0);
}

void ui_icon_button(canvas_t *c, rect_t r, int glyph, int state)
{
    const int cut = cut_for(r.h, FACET_CHIP);
    if (state & UI_ST_PRESSED) {
        gfx_chamfer(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL, GFX_RGB(UI_HOVER));
    } else if (state & (UI_ST_HOVER | UI_ST_ACTIVE)) {
        gfx_chamfer(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL, GFX_RGB(UI_CARD));
    }
    const uint32_t ink = (state & UI_ST_DISABLED) ? UI_TEXT3 : (state & UI_ST_ACTIVE) ? ui_accent : UI_TEXT2;
    const int      gs  = (r.w < r.h ? r.w : r.h) * 9 / 16;
    ui_glyph(c, glyph, r.x + r.w / 2, r.y + r.h / 2, gs, GFX_RGB(ink));
}

void ui_diamond_button(canvas_t *c, int cx, int cy, int r, int glyph, int kind, int state)
{
    const int hov = state & (UI_ST_HOVER | UI_ST_PRESSED);
    uint32_t  ink;
    if (kind == UI_BUTTON_PRIMARY) {
        uint32_t bg = GFX_RGB(ui_accent);
        bg          = (state & UI_ST_PRESSED) ? gfx_lerp(bg, 0xFF000000u, 40) : hov ? gfx_lerp(bg, 0xFFFFFFFFu, 36) : bg;
        gfx_diamond(c, cx, cy, r, (state & UI_ST_DISABLED) ? GFX_RGB(UI_HOVER) : bg);
        ink = (state & UI_ST_DISABLED) ? UI_TEXT3 : on_accent();
    } else {
        if (hov) {
            gfx_diamond(c, cx, cy, r, GFX_RGB(UI_CARD));
        }
        gfx_diamond_stroke(c, cx, cy, r, GFX_RGB(kind == UI_BUTTON_DANGER ? UI_EMBER : hov ? UI_TEXT2 : UI_TEXT3));
        ink = kind == UI_BUTTON_DANGER ? UI_EMBER : (state & UI_ST_ACTIVE) ? ui_accent : UI_TEXT;
    }
    if (glyph != 0) {
        ui_glyph(c, glyph, cx, cy, r * 9 / 10, GFX_RGB(ink));
    }
}

/* -- fields ------------------------------------------------------------------------------------------ */

void ui_field(canvas_t *c, rect_t r, int state)
{
    const int cut = cut_for(r.h, FACET_BUTTON);
    gfx_chamfer(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL, GFX_RGB(UI_FIELD));
    const int      focused = (state & UI_ST_FOCUSED) != 0;
    const uint32_t edge    = focused ? ui_accent : (state & UI_ST_HOVER) ? UI_TEXT3 : UI_LINE;
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, cut, CORNERS_ALL, GFX_RGB(edge));
    if (focused) {
        gfx_fill(c, r.x + 1, r.y + cut, 2, r.h - 2 * cut, GFX_RGB(ui_accent));
    }
}

rect_t ui_field_inner(rect_t r)
{
    return rect_make(r.x + 10, r.y + 2, r.w - 20, r.h - 4);
}

void ui_text_field(canvas_t *c, textfield_t *f, rect_t r, const char *placeholder, int focused)
{
    ui_field(c, r, focused ? UI_ST_FOCUSED : 0);
    tf_draw(c, f, f->multi ? rect_make(r.x + 10, r.y + 6, r.w - 20, r.h - 12) : ui_field_inner(r), placeholder,
            focused);
}

/* -- choices ------------------------------------------------------------------------------------------ */

void ui_checkbox(canvas_t *c, int x, int y, int on, int state)
{
    const int cx = x + UI_CHECK_SIZE / 2, cy = y + UI_CHECK_SIZE / 2, r = UI_CHECK_SIZE / 2 - 1;
    if (on) {
        gfx_diamond(c, cx, cy, r, GFX_RGB((state & UI_ST_DISABLED) ? UI_TEXT3 : ui_accent));
        ui_glyph(c, GLYPH_CHECK, cx, cy, 9, GFX_RGB(on_accent()));
        return;
    }
    if (state & UI_ST_HOVER) {
        gfx_diamond(c, cx, cy, r, GFX_RGB(UI_CARD));
    }
    gfx_diamond_stroke(c, cx, cy, r, GFX_RGB((state & UI_ST_HOVER) ? UI_TEXT2 : UI_TEXT3));
}

void ui_radio(canvas_t *c, int x, int y, int on, int state)
{
    const int cx = x + UI_CHECK_SIZE / 2, cy = y + UI_CHECK_SIZE / 2, r = UI_CHECK_SIZE / 2 - 1;
    if (state & UI_ST_HOVER) {
        gfx_diamond(c, cx, cy, r, GFX_RGB(UI_CARD));
    }
    gfx_diamond_stroke(c, cx, cy, r, GFX_RGB(on ? ui_accent : (state & UI_ST_HOVER) ? UI_TEXT2 : UI_TEXT3));
    if (on) {
        gfx_diamond(c, cx, cy, r - 4, GFX_RGB(ui_accent));
    }
}

void ui_toggle_ex(canvas_t *c, int x, int y, int on, int state)
{
    /* The track is a long hexagon - a chamfer cut to half its height, so
     * its ends are points - and the thumb a diamond inside it. */
    const int off = (state & UI_ST_DISABLED) != 0;
    uint32_t  bg  = on ? GFX_RGB(ui_accent) : GFX_RGB((state & UI_ST_HOVER) ? UI_LINE : UI_HOVER);
    if (off) {
        bg = GFX_RGB(UI_CARD);
    }
    gfx_chamfer(c, x, y + 2, 38, 18, 9, CORNERS_ALL, bg);
    const int tx = on ? x + 25 : x + 12;
    gfx_diamond(c, tx, y + 11, 6, on ? GFX_RGB(on_accent()) : GFX_RGB(off ? UI_TEXT3 : UI_TEXT));
}

void ui_toggle(canvas_t *c, int x, int y, int on)
{
    ui_toggle_ex(c, x, y, on, 0);
}

static int track_x0(rect_t r)
{
    return r.x + 8;
}

static int track_w(rect_t r)
{
    return r.w - 16 > 1 ? r.w - 16 : 1;
}

void ui_slider(canvas_t *c, rect_t r, int value, int max, int state)
{
    max         = max > 0 ? max : 1;
    value       = value < 0 ? 0 : value > max ? max : value;
    const int x0 = track_x0(r), w = track_w(r), cy = r.y + r.h / 2;
    const int at = x0 + (int)((int64_t)w * value / max);
    gfx_fill(c, x0, cy - 1, w, 3, GFX_RGB(UI_HOVER));
    gfx_fill(c, x0, cy - 1, at - x0, 3, GFX_RGB((state & UI_ST_DISABLED) ? UI_TEXT3 : ui_accent));
    const int tr = (state & (UI_ST_HOVER | UI_ST_PRESSED)) ? 8 : 7;
    gfx_diamond(c, at, cy, tr, GFX_RGB(UI_TEXT));
    gfx_diamond_stroke(c, at, cy, tr, (state & UI_ST_FOCUSED) ? GFX_RGB(ui_accent) : gfx_rgba(0x000000, 60));
}

int ui_slider_value(rect_t r, int x, int max)
{
    const int x0 = track_x0(r), w = track_w(r);
    int       v  = (int)((int64_t)(x - x0) * max / w);
    return v < 0 ? 0 : v > max ? max : v;
}

/* -- progress ----------------------------------------------------------------------------------------- */

void ui_progress(canvas_t *c, rect_t r, int value, int max)
{
    max          = max > 0 ? max : 1;
    value        = value < 0 ? 0 : value > max ? max : value;
    const int y  = r.y + r.h / 2 - 1;
    const int at = (int)((int64_t)r.w * value / max);
    gfx_fill(c, r.x, y, r.w, 3, GFX_RGB(UI_HOVER));
    if (at > 0) {
        /* The filled part's end cut at 45 degrees: a chamfer on its right side. */
        gfx_chamfer(c, r.x, y, at + 2 < r.w ? at + 2 : at, 3, 2, CORNER_TR | CORNER_BR, GFX_RGB(ui_accent));
    }
}

int ui_pips(canvas_t *c, int x, int cy, int n, int lit, uint32_t color)
{
    for (int i = 0; i < n; i++) {
        const int cx = x + 4 + i * 11;
        if (i < lit) {
            gfx_diamond(c, cx, cy, 4, color);
        } else {
            gfx_diamond(c, cx, cy, 4, GFX_RGB(UI_HOVER));
        }
    }
    return n > 0 ? n * 11 - 3 : 0;
}

void ui_busy(canvas_t *c, int x, int cy, uint64_t now_ms)
{
    const int at = (int)(now_ms / 120 % 8);
    for (int i = 0; i < 5; i++) {
        const int d = at - i;
        gfx_diamond(c, x + 4 + i * 11, cy, 4,
                    d == 0 ? GFX_RGB(ui_accent) : d == 1 ? gfx_rgba(ui_accent, 120) : GFX_RGB(UI_HOVER));
    }
}

/* -- lists ------------------------------------------------------------------------------------------- */

void ui_list_row(canvas_t *c, rect_t r, int state)
{
    if (state & UI_ST_ACTIVE) {
        gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(UI_HOVER));
        gfx_fill(c, r.x, r.y, 3, r.h, GFX_RGB(ui_accent));
    } else if (state & UI_ST_HOVER) {
        gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(UI_CARD));
    }
}

void ui_list_item(canvas_t *c, rect_t r, int icon, const char *label, const char *detail, int state)
{
    ui_list_row(c, r, state);
    int x = r.x + 12;
    if (state & UI_ST_MARK) {
        gfx_diamond(c, x + 2, r.y + r.h / 2, 3, GFX_RGB(ui_accent));
        x += 12;
    }
    if (icon > 0) {
        const int is = r.h >= 28 ? 18 : 16;
        icon_draw(c, icon, x, r.y + (r.h - is) / 2, is);
        x += is + 8;
    }
    int right = r.x + r.w - 12;
    if (detail != NULL && detail[0] != '\0') {
        const int dw = text_width(face_regular, UI_TYPE_CAPTION, detail);
        text_draw(c, face_regular, UI_TYPE_CAPTION, right - dw, baseline(r, face_regular, UI_TYPE_CAPTION),
                  GFX_RGB(UI_TEXT3), detail);
        right -= dw + 12;
    }
    const int active = (state & UI_ST_ACTIVE) != 0;
    text_draw_ex(c, active ? face_bold : face_regular, UI_TYPE_BODY, x, baseline(r, face_regular, UI_TYPE_BODY),
                 GFX_RGB((state & UI_ST_DISABLED) ? UI_TEXT3 : active ? UI_TEXT : UI_TEXT2), label, 0, right - x);
}

void ui_sidebar(canvas_t *c, rect_t r)
{
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(UI_BAR));
    gfx_fill(c, r.x + r.w - 1, r.y, 1, r.h, GFX_RGB(UI_LINE));
}

void ui_sidebar_item(canvas_t *c, rect_t r, int icon, const char *label, int selected, int hover)
{
    ui_list_item(c, r, icon, label, NULL, (selected ? UI_ST_ACTIVE : 0) | (hover ? UI_ST_HOVER : 0));
}

void ui_section(canvas_t *c, int x, int y, const char *title)
{
    /* Capitals at 11 px, a pixel apart: spaced as a label, not a word. */
    char one[2] = { 0, 0 };
    for (const char *p = title; *p != '\0'; p++) {
        if ((unsigned char)*p >= 0x80) {
            text_draw(c, face_bold, 11, x, y, GFX_RGB(UI_TEXT3), p);
            return;
        }
        one[0] = *p >= 'a' && *p <= 'z' ? (char)(*p - 32) : *p;
        x += text_draw(c, face_bold, 11, x, y, GFX_RGB(UI_TEXT3), one) + 1;
    }
}

/* -- chips ------------------------------------------------------------------------------------------ */

int ui_chip_width(const char *label)
{
    return text_width(face_bold, UI_TYPE_CAPTION, label) + 24;
}

void ui_chip(canvas_t *c, rect_t r, const char *label, int state)
{
    const int active = (state & UI_ST_ACTIVE) != 0;
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CHIP, CORNERS_ALL,
                GFX_RGB(active ? UI_HOVER : (state & UI_ST_HOVER) ? UI_RAISED : UI_CARD));
    int right = r.x + r.w - 12;
    if (state & UI_ST_MARK) {
        gfx_diamond(c, r.x + r.w - 12, r.y + r.h / 2, 3, GFX_RGB(UI_AMBER));
        right -= 10;
    }
    text_draw_ex(c, face_bold, UI_TYPE_CAPTION, r.x + 12, baseline(r, face_bold, UI_TYPE_CAPTION),
                 GFX_RGB(active ? ui_accent : UI_TEXT2), label, 0, right - (r.x + 12));
    if (active) {
        gfx_fill(c, r.x + FACET_CHIP, r.y + r.h - 2, r.w - 2 * FACET_CHIP, 2, GFX_RGB(ui_accent));
    }
}

int ui_chip_row(canvas_t *c, int x, int y, const char *const *labels, int n, int active, int hover, rect_t *out)
{
    int at = x;
    for (int i = 0; i < n; i++) {
        const rect_t r = rect_make(at, y, ui_chip_width(labels[i]), UI_CHIP_H);
        if (c != NULL) {
            ui_chip(c, r, labels[i], (i == active ? UI_ST_ACTIVE : 0) | (i == hover ? UI_ST_HOVER : 0));
        }
        if (out != NULL) {
            out[i] = r;
        }
        at += r.w + 6;
    }
    return n > 0 ? at - 6 - x : 0;
}

/* -- scroll bars ------------------------------------------------------------------------------------- */

rect_t ui_scrollbar_thumb(rect_t track, int total, int visible, int offset)
{
    if (total <= visible || total <= 0) {
        return rect_make(0, 0, 0, 0);
    }
    int h = (int)((int64_t)track.h * visible / total);
    h     = h < 24 ? 24 : h;
    int y = track.y + (int)((int64_t)(track.h - h) * offset / (total - visible));
    y     = y < track.y ? track.y : y > track.y + track.h - h ? track.y + track.h - h : y;
    return rect_make(track.x, y, track.w, h);
}

void ui_scrollbar_ex(canvas_t *c, rect_t track, int total, int visible, int offset, int state)
{
    const rect_t t = ui_scrollbar_thumb(track, total, visible, offset);
    if (rect_empty(t)) {
        return;
    }
    const int hov = (state & (UI_ST_HOVER | UI_ST_PRESSED)) != 0;
    const int w   = hov ? 10 : 6;
    gfx_chamfer(c, track.x + track.w - w, t.y, w, t.h, 2, CORNERS_ALL, gfx_rgba(UI_TEXT3, hov ? 170 : 102));
}

void ui_scrollbar(canvas_t *c, rect_t track, int total, int visible, int offset)
{
    ui_scrollbar_ex(c, track, total, visible, offset, 0);
}

/* -- surfaces ---------------------------------------------------------------------------------------- */

void ui_card_ex(canvas_t *c, rect_t r, int state)
{
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_CARD));
    const uint32_t edge = (state & UI_ST_ACTIVE) ? ui_accent : (state & UI_ST_HOVER) ? UI_TEXT3 : UI_LINE;
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(edge));
}

void ui_card(canvas_t *c, rect_t r)
{
    ui_card_ex(c, r, 0);
}

/* The label of a tile: one line, or broken at a space onto a second, the
 * rest cut with an ellipsis. Centred under the icon - a tile is a picture
 * with its caption, not a title. */
static void tile_label(canvas_t *c, int cx, int y, int w, const char *s, uint32_t ink)
{
    int cut = text_fit(face_regular, UI_TYPE_CAPTION, s, w);
    if (s[cut] == '\0') {
        text_draw_centered(c, face_regular, UI_TYPE_CAPTION, cx, y, ink, s);
        return;
    }
    int k = cut;
    while (k > 0 && s[k] != ' ') {
        k--;
    }
    cut = k > 0 ? k : cut;
    char first[96];
    const int n = cut < (int)sizeof(first) - 1 ? cut : (int)sizeof(first) - 1;
    memcpy(first, s, (size_t)n);
    first[n] = '\0';
    text_draw_centered(c, face_regular, UI_TYPE_CAPTION, cx, y, ink, first);
    const char *rest = s + cut + (s[cut] == ' ');
    const int   rw   = text_width(face_regular, UI_TYPE_CAPTION, rest);
    text_draw_ex(c, face_regular, UI_TYPE_CAPTION, cx - (rw < w ? rw : w) / 2, y + 15, ink, rest, 0, w);
}

void ui_tile(canvas_t *c, rect_t r, int icon, int size, const char *label, int state)
{
    if (state & (UI_ST_HOVER | UI_ST_ACTIVE)) {
        gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL,
                    (state & UI_ST_ACTIVE) ? gfx_rgba(ui_accent, 52) : GFX_RGB(UI_CARD));
        if (state & UI_ST_ACTIVE) {
            gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, gfx_rgba(ui_accent, 160));
        }
    }
    const int top = r.y + 8;
    icon_draw(c, icon, r.x + (r.w - size) / 2, top, size);
    if (label != NULL) {
        tile_label(c, r.x + r.w / 2, top + size + 16, r.w - 8, label, GFX_RGB(UI_TEXT));
    }
}

int ui_tag(canvas_t *c, int x, int y, const char *label, uint32_t color)
{
    const int w = text_width(face_bold, 11, label) + 12;
    gfx_chamfer(c, x, y, w, 18, 3, CORNERS_ALL, gfx_rgba(color, 52));
    text_draw(c, face_bold, 11, x + 6, y + 13, GFX_RGB(color), label);
    return w;
}

void ui_shadow(canvas_t *c, rect_t r)
{
    static shadow_t sh;
    if (sh.a == NULL && !gfx_shadow_make(&sh, 4, 24)) {
        return;
    }
    gfx_shadow(c, r, &sh, 6, 89);
}

/* -- the sheet -------------------------------------------------------------------------------------- */

#define SHEET_MS 180

static int sheet_lin(const ui_sheet_t *s)
{
    const uint64_t dt = gui_now_ms() - s->t0;
    return dt >= SHEET_MS ? 1024 : (int)(dt * 1024 / SHEET_MS);
}

static int ease_out(int t)
{
    const int64_t u = 1024 - t;
    return 1024 - (int)(u * u * u / (1024 * 1024));
}

/* How far in it is, 0 to 1024, eased. */
static int sheet_pos(const ui_sheet_t *s)
{
    const int e = ease_out(sheet_lin(s));
    return s->open ? e : 1024 - e;
}

void ui_sheet_show(ui_sheet_t *s, int open)
{
    open = open != 0;
    if (open == s->open) {
        return;
    }
    /* Turned round on its way: from where it is, not from the far end. */
    const int      at = sheet_pos(s);
    const uint64_t now = gui_now_ms();
    s->open            = open;
    const int from     = open ? at : 1024 - at;
    s->t0              = now - (uint64_t)(from * SHEET_MS / 1024);
}

int ui_sheet_moving(const ui_sheet_t *s)
{
    return gui_now_ms() - s->t0 < SHEET_MS;
}

int ui_sheet_visible(const ui_sheet_t *s)
{
    return s->open || ui_sheet_moving(s);
}

rect_t ui_sheet_rect(const ui_sheet_t *s, rect_t area)
{
    int w = s->w > 0 ? s->w : 360;
    w     = w > area.w ? area.w : w;
    const int pos = sheet_pos(s);
    return rect_make(area.x + area.w - w * pos / 1024, area.y, w, area.h);
}

rect_t ui_sheet_close(const ui_sheet_t *s, rect_t area)
{
    const rect_t r = ui_sheet_rect(s, area);
    return rect_make(r.x + r.w - 44, r.y + 10, 32, 32);
}

rect_t ui_sheet_paint(canvas_t *c, const ui_sheet_t *s, rect_t area, const char *title, int close_hover)
{
    const int pos = sheet_pos(s);
    if (pos <= 0) {
        return rect_make(0, 0, 0, 0);
    }
    gfx_fill(c, area.x, area.y, area.w, area.h, gfx_rgba(0x000000, (uint32_t)(ui_light ? 40 : 90) * (uint32_t)pos / 1024));
    const rect_t r = ui_sheet_rect(s, area);
    /* Its own shadow, along the edge it came in by. */
    for (int i = 1; i <= 12; i++) {
        gfx_fill(c, r.x - i, r.y, 1, r.h, gfx_rgba(0x000000, (uint32_t)(13 - i) * 5));
    }
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CARD, CORNER_TL, GFX_RGB(UI_WINDOW));
    gfx_fill(c, r.x, r.y + FACET_CARD, 1, r.h - FACET_CARD, GFX_RGB(UI_LINE));
    for (int i = 0; i < FACET_CARD; i++) {
        gfx_fill(c, r.x + FACET_CARD - 1 - i, r.y + i, 1, 1, GFX_RGB(UI_LINE));
    }
    gfx_fill(c, r.x + FACET_CARD, r.y, r.w - FACET_CARD, 2, GFX_RGB(ui_accent));
    if (title != NULL) {
        text_draw_ex(c, face_bold, UI_TYPE_EMPH, r.x + 20, r.y + 32, GFX_RGB(UI_TEXT), title, 0, r.w - 80);
    }
    const rect_t x = ui_sheet_close(s, area);
    ui_diamond_button(c, x.x + x.w / 2, x.y + x.h / 2, 10, GLYPH_CLOSE, UI_BUTTON_SECONDARY,
                      close_hover ? UI_ST_HOVER : 0);
    gfx_fill(c, r.x + 1, r.y + 52, r.w - 1, 1, GFX_RGB(UI_LINE));
    return rect_make(r.x + 1, r.y + 53, r.w - 1, r.h - 53);
}

/* -- glyphs ------------------------------------------------------------------------------------------ */

static void arrowhead(path_t *p, int32_t tx, int32_t ty, int32_t bx0, int32_t by0, int32_t bx1, int32_t by1)
{
    path_move(p, tx, ty);
    path_line(p, bx0, by0);
    path_line(p, bx1, by1);
    path_close(p);
}

/* Line glyphs, a pixel and a half wide, centred on (cx, cy), size across. */
void ui_glyph(canvas_t *c, int glyph, int cx, int cy, int size, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 512);
    const int32_t x = FX(cx), y = FX(cy), k = FX(size) / 2, w = 400;
#define S(a, b, cc, d) path_stroke(&p, x + (a), y + (b), x + (cc), y + (d), w)
    switch (glyph) {
    case GLYPH_BACK:
        S(k / 3, -k * 2 / 3, -k / 3, 0);
        S(-k / 3, 0, k / 3, k * 2 / 3);
        break;
    case GLYPH_FORWARD:
    case GLYPH_CHEVRON:
        S(-k / 3, -k * 2 / 3, k / 3, 0);
        S(k / 3, 0, -k / 3, k * 2 / 3);
        break;
    case GLYPH_UP:
        S(-k * 2 / 3, k / 3, 0, -k / 3);
        S(0, -k / 3, k * 2 / 3, k / 3);
        break;
    case GLYPH_DOWN:
        S(-k * 2 / 3, -k / 3, 0, k / 3);
        S(0, k / 3, k * 2 / 3, -k / 3);
        break;
    case GLYPH_GRID: {
        /* Four tiles, their outer corners cut. */
        const int s = size / 2 - 1 > 1 ? size / 2 - 1 : 1, x0 = cx - size / 2, y0 = cy - size / 2;
        gfx_chamfer(c, x0, y0, s, s, 1, CORNER_TL, color);
        gfx_chamfer(c, x0 + size - s, y0, s, s, 1, CORNER_TR, color);
        gfx_chamfer(c, x0, y0 + size - s, s, s, 1, CORNER_BL, color);
        gfx_chamfer(c, x0 + size - s, y0 + size - s, s, s, 1, CORNER_BR, color);
        return;
    }
    case GLYPH_LIST:
        S(-k, -k * 2 / 3, k, -k * 2 / 3);
        S(-k, 0, k, 0);
        S(-k, k * 2 / 3, k, k * 2 / 3);
        break;
    case GLYPH_PLUS:
        S(-k * 3 / 4, 0, k * 3 / 4, 0);
        S(0, -k * 3 / 4, 0, k * 3 / 4);
        break;
    case GLYPH_MINUS:
        S(-k * 3 / 4, 0, k * 3 / 4, 0);
        break;
    case GLYPH_CLOSE:
        S(-k * 9 / 16, -k * 9 / 16, k * 9 / 16, k * 9 / 16);
        S(-k * 9 / 16, k * 9 / 16, k * 9 / 16, -k * 9 / 16);
        break;
    case GLYPH_CHECK:
        S(-k * 2 / 3, 0, -k / 6, k / 2);
        S(-k / 6, k / 2, k * 2 / 3, -k / 2);
        break;
    case GLYPH_SAVE:
        S(0, -k, 0, k / 3);
        S(-k / 2, -k / 6, 0, k / 3);
        S(0, k / 3, k / 2, -k / 6);
        S(-k, k, k, k);
        break;
    case GLYPH_SEARCH: {
        /* A lens that is a diamond, its handle off the lower right edge. */
        const int32_t r = k * 5 / 8, ox = -k / 6, oy = -k / 6;
        S(ox, oy - r, ox + r, oy);
        S(ox + r, oy, ox, oy + r);
        S(ox, oy + r, ox - r, oy);
        S(ox - r, oy, ox, oy - r);
        S(ox + r / 2, oy + r / 2, k * 3 / 4, k * 3 / 4);
        break;
    }
    case GLYPH_MORE: {
        const int d = size / 3 > 3 ? size / 3 : 3, r = size >= 14 ? 2 : 1;
        gfx_diamond(c, cx - d, cy, r, color);
        gfx_diamond(c, cx, cy, r, color);
        gfx_diamond(c, cx + d, cy, r, color);
        return;
    }
    case GLYPH_PLAY:
        arrowhead(&p, x + k * 3 / 4, y, x - k / 2, y - k * 3 / 4, x - k / 2, y + k * 3 / 4);
        break;
    case GLYPH_PAUSE:
        path_rrect(&p, x - k * 5 / 8, y - k * 3 / 4, k / 2, k * 3 / 2, 0);
        path_rrect(&p, x + k / 8, y - k * 3 / 4, k / 2, k * 3 / 2, 0);
        break;
    case GLYPH_STOP:
        path_rrect(&p, x - k * 5 / 8, y - k * 5 / 8, k * 5 / 4, k * 5 / 4, 0);
        break;
    case GLYPH_NEXT:
        arrowhead(&p, x + k / 2, y, x - k * 2 / 3, y - k * 2 / 3, x - k * 2 / 3, y + k * 2 / 3);
        path_rrect(&p, x + k / 2, y - k * 2 / 3, k / 4 + 64, k * 4 / 3, 0);
        break;
    case GLYPH_PREV:
        arrowhead(&p, x - k / 2, y, x + k * 2 / 3, y + k * 2 / 3, x + k * 2 / 3, y - k * 2 / 3);
        path_rrect(&p, x - k / 2 - k / 4 - 64, y - k * 2 / 3, k / 4 + 64, k * 4 / 3, 0);
        break;
    case GLYPH_SEND:
        S(0, k * 3 / 4, 0, -k * 3 / 4);
        S(-k * 5 / 8, -k / 8, 0, -k * 3 / 4);
        S(0, -k * 3 / 4, k * 5 / 8, -k / 8);
        break;
    case GLYPH_REFRESH: {
        /* Three sides of a diamond, and the arrow that would close it. */
        const int32_t r = k * 3 / 4, a = k * 3 / 8;
        S(0, -r, r, 0);
        S(r, 0, 0, r);
        S(0, r, -r, 0);
        arrowhead(&p, x - r + a, y - a, x - r + a / 2, y + a / 2, x - r - a / 2, y - a / 2);
        break;
    }
    case GLYPH_DIAMOND:
        gfx_diamond(c, cx, cy, size / 2 - 1 > 1 ? size / 2 - 1 : 1, color);
        return;
    case GLYPH_TRASH:
        S(-k * 3 / 4, -k / 2, k * 3 / 4, -k / 2);
        S(-k / 4, -k * 3 / 4, k / 4, -k * 3 / 4);
        S(-k / 2, -k / 2, -k * 3 / 8, k * 3 / 4);
        S(-k * 3 / 8, k * 3 / 4, k * 3 / 8, k * 3 / 4);
        S(k * 3 / 8, k * 3 / 4, k / 2, -k / 2);
        S(0, -k / 8, 0, k * 3 / 8);
        break;
    case GLYPH_EDIT:
        path_stroke(&p, x - k / 2, y + k / 2, x + k * 5 / 8, y - k * 5 / 8, w * 2);
        S(-k * 3 / 4, k * 3 / 4, -k * 5 / 8, k * 3 / 8);
        S(-k * 3 / 4, k * 3 / 4, -k * 3 / 8, k * 5 / 8);
        break;
    case GLYPH_SHUFFLE:
        S(-k * 3 / 4, -k / 2, k / 2, k / 2);
        S(-k * 3 / 4, k / 2, k / 2, -k / 2);
        S(k / 4, -k * 3 / 4, k * 3 / 4, -k / 2);
        S(k * 3 / 4, -k / 2, k / 4, -k / 4);
        S(k / 4, k / 4, k * 3 / 4, k / 2);
        S(k * 3 / 4, k / 2, k / 4, k * 3 / 4);
        break;
    case GLYPH_REPEAT:
        S(-k * 3 / 4, -k / 3, k * 3 / 4, -k / 3);
        S(k * 3 / 4, -k / 3, k * 3 / 4, k / 3);
        S(k * 3 / 4, k / 3, -k / 2, k / 3);
        S(-k * 3 / 4, -k / 3, -k * 3 / 4, k / 6);
        S(k * 3 / 8, -k * 2 / 3, k * 3 / 4, -k / 3);
        break;
    case GLYPH_VOLUME:
        path_move(&p, x - k * 3 / 4, y - k / 4);
        path_line(&p, x - k / 3, y - k / 4);
        path_line(&p, x + k / 8, y - k * 3 / 4);
        path_line(&p, x + k / 8, y + k * 3 / 4);
        path_line(&p, x - k / 3, y + k / 4);
        path_line(&p, x - k * 3 / 4, y + k / 4);
        path_close(&p);
        S(k / 2, -k / 3, k * 3 / 4, 0);
        S(k * 3 / 4, 0, k / 2, k / 3);
        break;
    case GLYPH_FOLDER:
        S(-k * 3 / 4, -k / 2, -k / 6, -k / 2);
        S(-k / 6, -k / 2, 0, -k / 3);
        S(0, -k / 3, k * 3 / 4, -k / 3);
        S(k * 3 / 4, -k / 3, k * 3 / 4, k * 5 / 8);
        S(k * 3 / 4, k * 5 / 8, -k * 3 / 4, k * 5 / 8);
        S(-k * 3 / 4, k * 5 / 8, -k * 3 / 4, -k / 2);
        break;
    case GLYPH_HOME:
        S(-k * 7 / 8, 0, 0, -k * 7 / 8);
        S(0, -k * 7 / 8, k * 7 / 8, 0);
        S(-k * 5 / 8, -k / 4, -k * 5 / 8, k * 3 / 4);
        S(-k * 5 / 8, k * 3 / 4, k * 5 / 8, k * 3 / 4);
        S(k * 5 / 8, k * 3 / 4, k * 5 / 8, -k / 4);
        break;
    case GLYPH_SETTINGS: {
        S(-k * 3 / 4, -k * 2 / 3, k * 3 / 4, -k * 2 / 3);
        S(-k * 3 / 4, 0, k * 3 / 4, 0);
        S(-k * 3 / 4, k * 2 / 3, k * 3 / 4, k * 2 / 3);
        path_fill(c, &p, color);
        const int r = size >= 14 ? 3 : 2, h = size / 3;
        gfx_diamond(c, cx + size / 5, cy - h, r, color);
        gfx_diamond(c, cx - size / 4, cy, r, color);
        gfx_diamond(c, cx + size / 10, cy + h, r, color);
        return;
    }
    default:
        break;
    }
#undef S
    path_fill(c, &p, color);
}

/* -- monospaced text --------------------------------------------------------------------- */

int ui_mono_width(void)
{
    return font_8_16.width;
}

int ui_mono_height(void)
{
    return font_8_16.height;
}

/* n bytes of UTF-8 in the terminal's bitmap font: crisp at any colour, and
 * every character one cell wide, which an editor's cursor needs. y is the
 * top of the line. Returns the cells drawn. */
int ui_mono(canvas_t *c, int x, int y, const char *s, int n, uint32_t color)
{
    const font_t *f  = &font_8_16;
    int           cx = x, cells = 0;
    /* A glyph's bits to coverage, one row at a time. */
    static uint8_t mask[16 * 16];
    for (int i = 0; i < n;) {
        uint32_t cp = (unsigned char)s[i++];
        if (cp >= 0xC0) {
            const int more = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : 1;
            cp &= more == 3 ? 0x07 : more == 2 ? 0x0F : 0x1F;
            for (int k = 0; k < more && i < n; k++) {
                cp = (cp << 6) | ((unsigned char)s[i++] & 0x3F);
            }
        }
        if (cp != ' ' && cp != '\t') {
            const uint16_t *g = font_glyph(f, cp);
            if (g == NULL) {
                g = font_glyph(f, '?');
            }
            if (g != NULL) {
                for (int r = 0; r < f->height; r++) {
                    for (int b = 0; b < f->width; b++) {
                        mask[r * f->width + b] = (g[r] & (0x8000u >> b)) ? 255 : 0;
                    }
                }
                gfx_mask(c, cx, y, mask, f->width, f->height, f->width, color);
            }
        }
        cx += f->width;
        cells++;
    }
    return cells;
}
