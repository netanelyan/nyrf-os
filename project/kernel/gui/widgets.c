/* The pieces apps are built from, so that they look like one system:
 * buttons, sidebars, cards, toggles, scroll bars, small line glyphs, and
 * monospaced text for code. Each draws; the app keeps the rectangles and
 * hit-tests them itself. */

#include "widgets.h"

#include <kernel/font.h>
#include <kernel/heap.h>
#include <kernel/string.h>

static int32_t segs[512][4];

void ui_button(canvas_t *c, rect_t r, const char *label, int primary, int hover)
{
    const uint32_t bg = primary ? (hover ? gfx_lerp(GFX_RGB(ui_accent), 0xFFFFFFFFu, 30) : GFX_RGB(ui_accent))
                                : GFX_RGB(hover ? UI_HOVER : UI_RAISED);
    gfx_rrect(c, r.x, r.y, r.w, r.h, 8, bg);
    gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 8, gfx_rgba(0xFFFFFF, primary ? 40 : 22));
    text_metrics_t m;
    text_metrics(face_bold, 13, &m);
    text_draw_centered(c, face_bold, 13, r.x + r.w / 2, r.y + (r.h + m.cap) / 2,
                       GFX_RGB(primary ? 0x0b0c10 : UI_TEXT), label);
}

void ui_sidebar(canvas_t *c, rect_t r)
{
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(0x1b1c22));
    gfx_fill(c, r.x + r.w - 1, r.y, 1, r.h, GFX_RGB(UI_LINE));
}

void ui_sidebar_item(canvas_t *c, rect_t r, int icon, const char *label, int selected, int hover)
{
    if (selected) {
        gfx_rrect(c, r.x, r.y, r.w, r.h, 7, gfx_rgba(ui_accent, 60));
    } else if (hover) {
        gfx_rrect(c, r.x, r.y, r.w, r.h, 7, gfx_rgba(0xFFFFFF, 14));
    }
    int x = r.x + 10;
    if (icon > 0) {
        icon_draw(c, icon, x, r.y + (r.h - 18) / 2, 18);
        x += 26;
    }
    text_metrics_t m;
    text_metrics(face_regular, 13, &m);
    text_draw_ex(c, selected ? face_bold : face_regular, 13, x, r.y + (r.h + m.cap) / 2,
                 GFX_RGB(selected ? UI_TEXT : UI_TEXT2), label, 0, r.x + r.w - x - 6);
}

void ui_section(canvas_t *c, int x, int y, const char *title)
{
    text_draw(c, face_bold, 11, x, y, GFX_RGB(UI_TEXT3), title);
}

void ui_card(canvas_t *c, rect_t r)
{
    gfx_rrect(c, r.x, r.y, r.w, r.h, 12, GFX_RGB(UI_CARD));
    gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 12, gfx_rgba(0xFFFFFF, 14));
}

void ui_toggle(canvas_t *c, int x, int y, int on)
{
    gfx_rrect(c, x, y, 38, 22, 11, on ? GFX_RGB(ui_accent) : GFX_RGB(0x3a3b44));
    gfx_circle(c, FX(on ? x + 27 : x + 11), FX(y + 11), FX(9), 0xFFFFFFFFu);
}

void ui_scrollbar(canvas_t *c, rect_t track, int total, int visible, int offset)
{
    if (total <= visible || total <= 0) {
        return;
    }
    int h = track.h * visible / total;
    h     = h < 24 ? 24 : h;
    const int y = track.y + (int)((int64_t)(track.h - h) * offset / (total - visible));
    gfx_rrect(c, track.x, y, track.w, h, track.w / 2, gfx_rgba(0xFFFFFF, 60));
}

/* Line glyphs, two pixels wide, centred on (cx, cy), size across. */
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
    case GLYPH_GRID:
        path_rrect(&p, x - k, y - k, k - 64, k - 64, 96);
        path_rrect(&p, x + 64, y - k, k - 64, k - 64, 96);
        path_rrect(&p, x - k, y + 64, k - 64, k - 64, 96);
        path_rrect(&p, x + 64, y + 64, k - 64, k - 64, 96);
        break;
    case GLYPH_LIST:
        S(-k, -k * 2 / 3, k, -k * 2 / 3);
        S(-k, 0, k, 0);
        S(-k, k * 2 / 3, k, k * 2 / 3);
        break;
    case GLYPH_PLUS:
        S(-k * 3 / 4, 0, k * 3 / 4, 0);
        S(0, -k * 3 / 4, 0, k * 3 / 4);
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
