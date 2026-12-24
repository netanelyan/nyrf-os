/* Settings: how the desktop and the terminal look.
 *
 * Appearance - dark or light, the wallpaper and the accent colour;
 * Terminal - its theme, text size and prompt; Display - the screen's size,
 * and its brightness where nyrf can set it; System - the dock, the
 * animations and the trackpad; Claude - the model and effort new
 * chats start with, and the API key; Wi-Fi - the networks near, joining
 * one, and the ones remembered (wifi_menu.c draws its pieces, shared with
 * the top bar's menu). Everything applies at once but the
 * screen's size, which the boot loader sets as nyrf starts. The terminal's settings are carried out by the shell's
 * own task, at its next flush (term_request_theme), since the terminal is
 * the shell's. */

#include "widgets.h"
#include "wifi_menu.h"

#include <kernel/backlight.h>
#include <kernel/claude.h>
#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/font.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/hid.h>
#include <kernel/net.h>
#include <kernel/nysh.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/theme.h>
#include <kernel/vfs.h>

#define SIDEBAR_W 184

int ui_magnify = 1, ui_animate = 1;
static int display_w, display_h; /* the size asked for from the next start; 0: none */
static int display_scale = 1;    /* and the scale: 2 draws everything twice the size */

static const uint32_t accents[] = { 0x7c9cff, 0xb58cff, 0xff7ab6, 0xff6b6b, 0xffa94d, 0x4fd18b, 0x3cc8d8 };
#define ACCENTS ((int)(sizeof(accents) / sizeof(accents[0])))

static const struct {
    const char *label;
    int         icon;
} pages[] = { { "Appearance", ICON_ABOUT }, { "Terminal", ICON_TERMINAL }, { "Display", ICON_VIEWER },
              { "System", ICON_MONITOR }, { "Claude", ICON_CLAUDE }, { "Wi-Fi", -1 } };
#define PAGES 6
#define PAGE_DISPLAY 2
#define PAGE_SYSTEM  3
#define PAGE_CLAUDE  4
#define PAGE_WIFI    5 /* its icon is wifi_badge(), not an app's */

/* Claude's settings are claude.c's file, shared with the app and the shell. */
static claude_config_t claude_cfg;
static const char *const claude_models[][2] = { { "claude-opus-5-5", "Opus 5.5" }, { "claude-sonnet-5-5", "Sonnet 5.5" },
                                                { "claude-haiku-4-5", "Haiku 4.5" }, { "claude-fable-5-1", "Fable 5.1" } };
static const char *const claude_efforts[][2] = { { "", "Default" }, { "low", "Low" }, { "medium", "Medium" },
                                                 { "high", "High" }, { "xhigh", "Extra high" }, { "max", "Max" } };

typedef struct {
    int page;
    int hover_page;
    int wifi_hover; /* a network's row, or -1 */
} set_t;

static set_t *S(window_t *w)
{
    return (set_t *)w->priv;
}

/* -- layout -------------------------------------------------------------------------------------- */

static rect_t page_rect(int i)
{
    return rect_make(10, 44 + i * 32, SIDEBAR_W - 20, 30);
}

#define MODE_H 86 /* the dark and light choice, above the wallpapers */

static rect_t mode_rect(int i)
{
    return rect_make(SIDEBAR_W + 32 + i * 174, 92, 160, 58);
}

static rect_t thumb_rect(int i)
{
    return rect_make(SIDEBAR_W + 32 + (i % 3) * 174, 96 + MODE_H + (i / 3) * 136, 160, 100);
}

static rect_t accent_rect(int i)
{
    const int y = 96 + MODE_H + ((gui_wallpaper_count() + 2) / 3) * 136 + 34;
    return rect_make(SIDEBAR_W + 32 + i * 40, y, 28, 28);
}

static rect_t theme_rect(int i)
{
    return rect_make(SIDEBAR_W + 32 + (i % 3) * 174, 96 + (i / 3) * 60, 162, 50);
}

static int theme_rows(void)
{
    return (theme_count + 2) / 3;
}

static rect_t font_rect(int i)
{
    return rect_make(SIDEBAR_W + 32 + i * 136, 96 + theme_rows() * 60 + 40, 128, 34);
}

static rect_t prompt_rect(int i)
{
    return rect_make(SIDEBAR_W + 32 + (i % 4) * 104, 96 + theme_rows() * 60 + 120 + (i / 4) * 42, 96, 34);
}

static rect_t size_rect(int i)
{
    return rect_make(SIDEBAR_W + 32 + (i % 4) * 128, 122 + (i / 4) * 44, 120, 36);
}

static rect_t scale_rect(int rows, int i)
{
    return rect_make(SIDEBAR_W + 32 + i * 128, 122 + rows * 44 + 28, 120, 36);
}

static rect_t restart_rect(int rows)
{
    return rect_make(SIDEBAR_W + 32, 122 + rows * 44 + 128, 132, 34);
}

/* The size from the next start, in pixels: what is asked, else what is. */
static void next_size(int *w, int *h)
{
    *w = display_w != 0 ? display_w : scr_w * gui_scale();
    *h = display_w != 0 ? display_h : scr_h * gui_scale();
}

static rect_t claude_rect(int row, int i)
{
    return row == 0 ? rect_make(SIDEBAR_W + 32 + i * 128, 226, 120, 34)
           : row == 1 ? rect_make(SIDEBAR_W + 32 + i * 86, 300, 80, 34)
                      : rect_make(SIDEBAR_W + 32 + i * 148, 146, 140, 34);
}

static rect_t toggle_rect(int i)
{
    return rect_make(SIDEBAR_W + 32, 96 + i * 64, 480, 52);
}

/* Display's brightness slider, under the rest, when the backlight can be set. */
static rect_t bright_rect(int rows)
{
    return rect_make(SIDEBAR_W + 32, 122 + rows * 44 + 226, 360, 28);
}

/* -- drawing --------------------------------------------------------------------------------------- */

static void heading(canvas_t *c, const char *title, const char *sub)
{
    text_draw(c, face_bold, 22, SIDEBAR_W + 32, 46, GFX_RGB(UI_TEXT), title);
    text_draw(c, face_regular, 13, SIDEBAR_W + 32, 68, GFX_RGB(UI_TEXT3), sub);
}

static void draw_appearance(canvas_t *c)
{
    heading(c, "Appearance", "Dark or light, the wallpaper, and the colour that marks what is chosen.");
    /* Each choice drawn as a little window in its own colours. */
    for (int i = 0; i < 2; i++) {
        const rect_t r  = mode_rect(i);
        const int    on = i == ui_light;
        const uint32_t bg = i ? 0xf5f6f9 : 0x17181d, bar = i ? 0xe7e8ee : 0x202127, ink = i ? 0x1b1d24 : 0xeceef4;
        gfx_rrect(c, r.x, r.y, r.w, r.h, 10, GFX_RGB(bg));
        gfx_rrect(c, r.x + 10, r.y + 10, 52, 38, 6, GFX_RGB(bar));
        gfx_fill(c, r.x + 16, r.y + 20, 32, 3, GFX_RGB(ink));
        gfx_fill(c, r.x + 16, r.y + 28, 24, 3, gfx_rgba(ink, 120));
        gfx_fill(c, r.x + 16, r.y + 36, 28, 3, gfx_rgba(ink, 120));
        text_draw(c, on ? face_bold : face_regular, 13, r.x + 74, r.y + 34, GFX_RGB(ink), i ? "Light" : "Dark");
        if (on) {
            gfx_rrect_stroke(c, r.x - 3, r.y - 3, r.w + 6, r.h + 6, 13, GFX_RGB(ui_accent));
            gfx_rrect_stroke(c, r.x - 2, r.y - 2, r.w + 4, r.h + 4, 12, GFX_RGB(ui_accent));
        } else {
            gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 10, gfx_rgba(UI_INK, 30));
        }
    }
    ui_section(c, SIDEBAR_W + 32, thumb_rect(0).y - 12, "WALLPAPER");
    for (int i = 0; i < gui_wallpaper_count(); i++) {
        const rect_t     r = thumb_rect(i);
        const surface_t *t = gui_wallpaper_thumb(i);
        const int        on = i == gui_wallpaper_current();
        if (t != NULL) {
            gfx_blit_rounded(c, r.x, r.y, t, r.w, r.h, 10, CORNERS_ALL, 255);
        }
        if (on) {
            gfx_rrect_stroke(c, r.x - 3, r.y - 3, r.w + 6, r.h + 6, 13, GFX_RGB(ui_accent));
            gfx_rrect_stroke(c, r.x - 2, r.y - 2, r.w + 4, r.h + 4, 12, GFX_RGB(ui_accent));
        } else {
            gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 10, gfx_rgba(UI_INK, 30));
        }
        char name[24];
        ksnprintf(name, sizeof(name), "%s", gui_wallpaper_name(i));
        name[0] = (char)(name[0] >= 'a' && name[0] <= 'z' ? name[0] - 32 : name[0]);
        text_draw_centered(c, on ? face_bold : face_regular, 12, r.x + r.w / 2, r.y + r.h + 20,
                           GFX_RGB(on ? UI_TEXT : UI_TEXT2), name);
    }
    ui_section(c, SIDEBAR_W + 32, accent_rect(0).y - 12, "ACCENT COLOUR");
    for (int i = 0; i < ACCENTS; i++) {
        const rect_t r = accent_rect(i);
        if (accents[i] == ui_accent) {
            gfx_circle(c, FX(r.x + 14), FX(r.y + 14), FX(16), 0xFFFFFFFFu);
            gfx_circle(c, FX(r.x + 14), FX(r.y + 14), FX(14), GFX_RGB(UI_WINDOW));
        }
        gfx_circle(c, FX(r.x + 14), FX(r.y + 14), FX(11), GFX_RGB(accents[i]));
    }
}

static void draw_terminal(canvas_t *c)
{
    heading(c, "Terminal", "Its colours, the size of its text, and the shape of the prompt.");
    const theme_t *cur = term_theme();
    for (int i = 0; i < theme_count; i++) {
        const theme_t *t  = theme_list[i];
        const rect_t   r  = theme_rect(i);
        const int      on = t == cur;
        gfx_rrect(c, r.x, r.y, r.w, r.h, 10, GFX_RGB(t->bg));
        gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 10, on ? GFX_RGB(ui_accent) : gfx_rgba(UI_INK, 26));
        if (on) {
            gfx_rrect_stroke(c, r.x + 1, r.y + 1, r.w - 2, r.h - 2, 9, GFX_RGB(ui_accent));
        }
        text_draw_ex(c, face_bold, 12, r.x + 12, r.y + 21, GFX_RGB(t->fg), t->name, 0, r.w - 24);
        for (int k = 0; k < 6; k++) {
            gfx_rrect(c, r.x + 12 + k * 16, r.y + 30, 12, 10, 3, GFX_RGB(t->ansi[1 + k]));
        }
    }
    ui_section(c, SIDEBAR_W + 32, font_rect(0).y - 12, "TEXT SIZE");
    static const char *const labels[] = { "Small", "Medium", "Large" };
    for (int i = 0; i < font_count && i < 3; i++) {
        const int on = strcmp(font_list[i]->name, term_font_name()) == 0;
        char      label[32];
        ksnprintf(label, sizeof(label), "%s  %s", labels[i], font_list[i]->name);
        ui_button(c, font_rect(i), label, on, 0);
    }
    ui_section(c, SIDEBAR_W + 32, prompt_rect(0).y - 12, "PROMPT");
    for (int i = 0; i < prompt_theme_count; i++) {
        ui_button(c, prompt_rect(i), prompt_themes[i].name, i == nysh_prompt_theme, 0);
    }
}

static void draw_system(canvas_t *c)
{
    heading(c, "System", "How the desktop moves.");
    static const char *const title[] = { "Magnify the dock", "Animate windows" };
    static const char *const sub[]   = { "Icons grow as the pointer passes over them.",
                                         "Windows open, close and minimize with motion." };
    for (int i = 0; i < 2; i++) {
        const rect_t r = toggle_rect(i);
        ui_card(c, r);
        text_draw(c, face_bold, 13, r.x + 16, r.y + 22, GFX_RGB(UI_TEXT), title[i]);
        text_draw(c, face_regular, 12, r.x + 16, r.y + 40, GFX_RGB(UI_TEXT3), sub[i]);
        ui_toggle(c, r.x + r.w - 54, r.y + 15, i == 0 ? ui_magnify : ui_animate);
    }
    /* The trackpad: two switches on one card. */
    const rect_t tr = toggle_rect(2);
    ui_card(c, tr);
    text_draw(c, face_bold, 13, tr.x + 16, tr.y + 22, GFX_RGB(UI_TEXT), "Tap to click");
    text_draw(c, face_regular, 12, tr.x + 16, tr.y + 40, GFX_RGB(UI_TEXT3), "Two fingers: a right click.");
    ui_toggle(c, tr.x + tr.w / 2 - 54, tr.y + 15, touchpad_prefs.tap);
    text_draw(c, face_bold, 13, tr.x + tr.w / 2 + 16, tr.y + 22, GFX_RGB(UI_TEXT), "Natural scrolling");
    text_draw(c, face_regular, 12, tr.x + tr.w / 2 + 16, tr.y + 40, GFX_RGB(UI_TEXT3), "The page follows the fingers.");
    ui_toggle(c, tr.x + tr.w - 54, tr.y + 15, touchpad_prefs.natural);
    ui_section(c, SIDEBAR_W + 32, toggle_rect(3).y + 14, "SHORTCUTS");
    static const char *const keys[][2] = {
        { "Super, or Ctrl+Space", "search for apps and files" },
        { "Super+Enter", "the terminal" },
        { "Super+E", "Files" },
        { "Super+arrows", "snap to a half, maximize, minimize" },
        { "Super+D", "show the desktop" },
        { "Super+Q, Alt+F4", "close the window" },
        { "Alt+Tab", "the next window" },
        { "Super+F1, Super+F2", "the screen dimmer, brighter" },
    };
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        const int y = toggle_rect(3).y + 40 + (int)i * 22;
        text_draw(c, face_bold, 12, SIDEBAR_W + 32, y, GFX_RGB(UI_TEXT), keys[i][0]);
        text_draw(c, face_regular, 12, SIDEBAR_W + 200, y, GFX_RGB(UI_TEXT2), keys[i][1]);
    }
}

/* Whether a size is the one in use, and whether it is the one chosen. */
static int is_now(int w, int h)
{
    return w == scr_w * gui_scale() && h == scr_h * gui_scale();
}

static int is_chosen(int w, int h)
{
    return display_w != 0 ? w == display_w && h == display_h : is_now(w, h);
}

static void draw_display(canvas_t *c)
{
    heading(c, "Display", "How much fits on the screen. It is set as nyrf starts: a new size is used from then.");
    const uint16_t *mw, *mh;
    const int       n = gui_modes(&mw, &mh);
    ui_section(c, SIDEBAR_W + 32, 108, "SIZE");
    if (n == 0) {
        text_draw(c, face_regular, 13, SIDEBAR_W + 32, 140, GFX_RGB(UI_TEXT2), "The firmware did not say which sizes it has.");
        return;
    }
    for (int i = 0; i < n; i++) {
        char label[32];
        ksnprintf(label, sizeof(label), "%u \xC3\x97 %u", (unsigned)mw[i], (unsigned)mh[i]);
        const rect_t r = size_rect(i);
        ui_button(c, r, label, is_chosen(mw[i], mh[i]), 0);
        if (is_now(mw[i], mh[i])) {
            gfx_circle(c, FX(r.x + r.w - 9), FX(r.y + 9), FX(3), GFX_RGB(is_chosen(mw[i], mh[i]) ? 0x0b0c10 : ui_accent));
        }
    }
    const int rows = (n + 3) / 4;
    int       nw, nh;
    next_size(&nw, &nh);
    /* Twice the size: for screens 2048 wide and more, where 100% is small. */
    ui_section(c, SIDEBAR_W + 32, scale_rect(rows, 0).y - 12, "SCALE");
    for (int i = 0; i < 2; i++) {
        const int big = nw >= 2048;
        ui_button(c, scale_rect(rows, i), i ? "200%" : "100%", (i ? 2 : 1) == (big ? display_scale : 1), 0);
        if (i == 1 && !big) {
            gfx_rrect(c, scale_rect(rows, 1).x, scale_rect(rows, 1).y, 120, 36, 8, gfx_rgba(UI_WINDOW, 150));
        }
    }
    const int pending = !is_now(nw, nh) || (nw >= 2048 ? display_scale : 1) != gui_scale();
    char      line[160];
    ksnprintf(line, sizeof(line), "Now %d \xC3\x97 %d at %d%%, marked with a dot.", scr_w * gui_scale(),
              scr_h * gui_scale(), gui_scale() * 100);
    if (pending) {
        ksnprintf(line, sizeof(line), "Now %d \xC3\x97 %d at %d%%; %d \xC3\x97 %d at %d%% from the next start.",
                  scr_w * gui_scale(), scr_h * gui_scale(), gui_scale() * 100, nw, nh,
                  (nw >= 2048 ? display_scale : 1) * 100);
        ui_button(c, restart_rect(rows), "Restart now", 1, 0);
    }
    text_draw(c, face_regular, 13, SIDEBAR_W + 32, restart_rect(rows).y - 14, GFX_RGB(UI_TEXT2), line);
    if (!persist_available()) {
        text_draw(c, face_regular, 12, SIDEBAR_W + 32, restart_rect(rows).y + 64, GFX_RGB(UI_TEXT3),
                  "There is no home disk to keep the choice on, so nyrf starts at the firmware's size.");
    }
    if (backlight_available()) {
        const rect_t s  = bright_rect(rows);
        const int    v  = backlight_level(), sy = s.y + s.h / 2;
        ui_section(c, SIDEBAR_W + 32, s.y - 12, "BRIGHTNESS");
        gfx_rrect(c, s.x, sy - 3, s.w, 6, 3, gfx_rgba(UI_INK, 40));
        gfx_rrect(c, s.x, sy - 3, s.w * v / 100, 6, 3, GFX_RGB(ui_accent));
        gfx_circle(c, FX(s.x + s.w * v / 100), FX(sy), FX(8), GFX_RGB(0xFFFFFF));
        gfx_circle(c, FX(s.x + s.w * v / 100), FX(sy), FX(8) + 64, gfx_rgba(0x000000, 30));
        gfx_circle(c, FX(s.x + s.w * v / 100), FX(sy), FX(8) - 64, GFX_RGB(0xFFFFFF));
        char pct[8];
        ksnprintf(pct, sizeof(pct), "%d%%", v);
        text_draw(c, face_regular, 12, s.x + s.w + 16, sy + 5, GFX_RGB(UI_TEXT2), pct);
    }
}

static void draw_claude(canvas_t *c)
{
    heading(c, "Claude", "The model and effort new chats start with, and the Anthropic account nyrf connects with.");
    char         line[96];
    const size_t kn = strlen(claude_cfg.key);
    ui_section(c, SIDEBAR_W + 32, 108, "ANTHROPIC ACCOUNT");
    if (kn >= 4) {
        gfx_circle(c, FX(SIDEBAR_W + 36), FX(128), FX(4), GFX_RGB(UI_LEAF));
        ksnprintf(line, sizeof(line), "Connected  \xC2\xB7  key ending %s", claude_cfg.key + kn - 4);
        text_draw(c, face_regular, 13, SIDEBAR_W + 48, 132, GFX_RGB(UI_TEXT2), line);
    } else {
        text_draw(c, face_regular, 13, SIDEBAR_W + 32, 132, GFX_RGB(UI_TEXT3),
                  "Not connected: an API key from your Anthropic account connects it.");
    }
    ui_button(c, claude_rect(2, 0), claude_cfg.key[0] ? "Account" : "Connect", 1, 0);
    if (claude_cfg.key[0]) {
        ui_button(c, claude_rect(2, 1), "Disconnect", 0, 0);
    }
    ui_section(c, SIDEBAR_W + 32, 214, "MODEL");
    for (int i = 0; i < 4; i++) {
        ui_button(c, claude_rect(0, i), claude_models[i][1], strcmp(claude_cfg.model, claude_models[i][0]) == 0, 0);
    }
    ui_section(c, SIDEBAR_W + 32, 288, "EFFORT");
    for (int i = 0; i < 6; i++) {
        ui_button(c, claude_rect(1, i), claude_efforts[i][1], strcmp(claude_cfg.effort, claude_efforts[i][0]) == 0, 0);
    }
    text_draw(c, face_regular, 12, SIDEBAR_W + 32, 364, GFX_RGB(UI_TEXT3),
              "More effort thinks longer before answering. Haiku 4.5 has no effort setting.");
}

/* -- Wi-Fi ---------------------------------------------------------------------------------------- */

#define WIFI_ROWS  6
#define WIFI_KNOWN 3

static wifi_network_t wifi_nets[WIFI_ROWS];
static int            wifi_n;
static char           wifi_known_ssid[16][33];
static int            wifi_known_n;

static rect_t wifi_card_rect(void)
{
    return rect_make(SIDEBAR_W + 32, 92, 512, 58);
}

static rect_t wifi_leave_rect(void)
{
    const rect_t r = wifi_card_rect();
    return rect_make(r.x + r.w - 54 - 104, r.y + 13, 92, 32);
}

static rect_t wifi_row_rect(int i)
{
    return rect_make(SIDEBAR_W + 32, 194 + i * 30, 512, 30);
}

static rect_t wifi_other_rect(void)
{
    return rect_make(SIDEBAR_W + 32 + 512 - 128, 160, 128, 26);
}

static rect_t wifi_known_rect(int i)
{
    return rect_make(SIDEBAR_W + 32, 418 + i * 30, 512, 30);
}

static rect_t wifi_forget_rect(int i)
{
    const rect_t r = wifi_known_rect(i);
    return rect_make(r.x + r.w - 84, r.y + 3, 76, 24);
}

static void wifi_refresh(void)
{
    wifi_n       = wifi_networks(wifi_nets, WIFI_ROWS);
    wifi_known_n = wifi_known(wifi_known_ssid, 16);
}

static void draw_wifi(canvas_t *c, const set_t *s)
{
    heading(c, "Wi-Fi", "The networks near, and the ones nyrf joins by itself when they are.");
    const rect_t card = wifi_card_rect();
    ui_card(c, card);
    wifi_badge(c, card.x + 14, card.y + 13, 32);
    text_draw(c, face_bold, 13, card.x + 58, card.y + 25, GFX_RGB(UI_TEXT), "Wi-Fi");
    if (!wifi_present()) {
        text_draw(c, face_regular, 12, card.x + 58, card.y + 43, GFX_RGB(UI_TEXT3), "No Wi-Fi radio on this machine");
        text_draw(c, face_regular, 12, SIDEBAR_W + 32, card.y + card.h + 30, GFX_RGB(UI_TEXT2),
                  "nyrf found no Wi-Fi card it has a driver for. In QEMU, tools/drive.py --wifi-sim gives it a");
        text_draw(c, face_regular, 12, SIDEBAR_W + 32, card.y + card.h + 48, GFX_RGB(UI_TEXT2),
                  "simulated radio and access points to join.");
        return;
    }
    wifi_refresh();
    char           reason[128], line[192];
    const int      st = wifi_state(reason, sizeof(reason));
    wifi_network_t cur;
    const int      joined = st == WIFI_CONNECTED && wifi_current(&cur);
    uint32_t       ink    = UI_TEXT3;
    if (joined) {
        net_info_t n;
        net_info(&n);
        char ip[16] = "";
        if (n.up && strcmp(n.driver, "wifi") == 0) {
            net_format_ip(n.ip, ip, sizeof(ip));
        }
        ksnprintf(line, sizeof(line), "Joined to %s%s%s", cur.ssid, ip[0] ? " \xC2\xB7 " : "", ip);
        ink = UI_TEXT2;
    } else if (st == WIFI_FAILED) {
        ksnprintf(line, sizeof(line), "Not joined: %s", reason);
        ink = 0xff6b6b;
    } else {
        ksnprintf(line, sizeof(line), "%s", st == WIFI_OFF        ? "Off"
                                            : st == WIFI_JOINING  ? reason
                                            : st == WIFI_SCANNING ? "On \xC2\xB7 looking for networks\xE2\x80\xA6"
                                                                  : "On \xC2\xB7 not joined");
    }
    text_draw_ex(c, face_regular, 12, card.x + 58, card.y + 43, GFX_RGB(ink), line, 0, card.w - 58 - 170);
    ui_toggle(c, card.x + card.w - 54, card.y + 18, st != WIFI_OFF);
    if (joined) {
        ui_button(c, wifi_leave_rect(), "Disconnect", 0, 0);
    }
    if (st == WIFI_OFF) {
        return;
    }
    ui_section(c, SIDEBAR_W + 32, 184, "NETWORKS");
    ui_button(c, wifi_other_rect(), "Other Network\xE2\x80\xA6", 0, 0);
    if (wifi_n == 0) {
        text_draw(c, face_regular, 13, SIDEBAR_W + 32, 216, GFX_RGB(UI_TEXT3), "Looking for networks\xE2\x80\xA6");
    } else {
        ui_card(c, rect_make(SIDEBAR_W + 32, 192, 512, wifi_n * 30 + 4));
    }
    for (int i = 0; i < wifi_n; i++) {
        const rect_t          r   = wifi_row_rect(i);
        const wifi_network_t *n   = &wifi_nets[i];
        const char           *why = wifi_why_not(n->ssid);
        const int             on  = joined && strcmp(cur.ssid, n->ssid) == 0;
        if (i == s->wifi_hover && why == NULL) {
            gfx_rrect(c, r.x + 4, r.y + 2, r.w - 8, r.h - 2, 7, gfx_rgba(UI_INK, 14));
        }
        if (i > 0) {
            gfx_fill(c, r.x + 14, r.y + 1, r.w - 28, 1, gfx_rgba(UI_INK, 18));
        }
        const uint32_t nk = why != NULL ? UI_TEXT3 : UI_TEXT;
        if (on) {
            ui_glyph(c, GLYPH_CHECK, r.x + 20, r.y + r.h / 2 + 1, 12, GFX_RGB(ui_accent));
        }
        text_draw_ex(c, on ? face_bold : face_regular, 13, r.x + 36, r.y + 20, GFX_RGB(nk), n->ssid, 0, 200);
        char cap[112];
        if (why != NULL) {
            ksnprintf(cap, sizeof(cap), "%s \xC2\xB7 channel %d", why, n->channel);
        } else {
            ksnprintf(cap, sizeof(cap), "%s, channel %d", n->security == WIFI_SEC_OPEN ? "Open" : "WPA2", n->channel);
        }
        text_draw_right(c, face_regular, 11, r.x + r.w - 64, r.y + 19, GFX_RGB(UI_TEXT3), cap);
        if (n->security != WIFI_SEC_OPEN) {
            wifi_lock(c, r.x + r.w - 52, r.y + 9, nk);
        }
        wifi_glyph(c, r.x + r.w - 24, r.y + r.h / 2 + 6, 14, wifi_arcs(n->rssi), nk);
    }
    ui_section(c, SIDEBAR_W + 32, 408, "REMEMBERED");
    if (wifi_known_n == 0) {
        text_draw(c, face_regular, 12, SIDEBAR_W + 32, 436, GFX_RGB(UI_TEXT3),
                  "None yet. A network joined is kept with its key, not its password.");
    }
    for (int i = 0; i < wifi_known_n && i < WIFI_KNOWN; i++) {
        const rect_t r = wifi_known_rect(i);
        text_draw_ex(c, face_regular, 13, r.x + 4, r.y + 20, GFX_RGB(UI_TEXT), wifi_known_ssid[i], 0, r.w - 100);
        ui_button(c, wifi_forget_rect(i), "Forget", 0, 0);
    }
    if (wifi_known_n > WIFI_KNOWN) {
        ksnprintf(line, sizeof(line), "and %d more: wifi known, in the terminal", wifi_known_n - WIFI_KNOWN);
        text_draw(c, face_regular, 12, SIDEBAR_W + 32, wifi_known_rect(WIFI_KNOWN).y + 16, GFX_RGB(UI_TEXT3), line);
    }
}

void settings_open_wifi(void)
{
    window_t *w = gui_open(&app_settings);
    if (w != NULL && w->priv != NULL) {
        S(w)->page = PAGE_WIFI;
        if (wifi_state(NULL, 0) != WIFI_OFF) {
            wifi_scan();
        }
        gui_redraw(w);
    }
}

static void s_draw(window_t *w, canvas_t *c)
{
    set_t *s = S(w);
    if (s == NULL) {
        return;
    }
    gfx_fill(c, 0, 0, w->content->w, w->content->h, GFX_RGB(UI_WINDOW));
    ui_sidebar(c, rect_make(0, 0, SIDEBAR_W, w->content->h));
    ui_section(c, 20, 30, "SETTINGS");
    for (int i = 0; i < PAGES; i++) {
        if (pages[i].icon < 0) {
            /* Wi-Fi's badge is drawn, not an app's icon: the label where an icon's would be. */
            const rect_t   r = page_rect(i);
            text_metrics_t m;
            text_metrics(face_regular, 13, &m);
            ui_sidebar_item(c, r, 0, "", i == s->page, i == s->hover_page);
            wifi_badge(c, r.x + 10, r.y + (r.h - 18) / 2, 18);
            text_draw_ex(c, i == s->page ? face_bold : face_regular, 13, r.x + 36, r.y + (r.h + m.cap) / 2,
                         GFX_RGB(i == s->page ? UI_TEXT : UI_TEXT2), pages[i].label, 0, r.w - 42);
            continue;
        }
        ui_sidebar_item(c, page_rect(i), pages[i].icon, pages[i].label, i == s->page, i == s->hover_page);
    }
    if (s->page == 0) {
        draw_appearance(c);
    } else if (s->page == 1) {
        draw_terminal(c);
    } else if (s->page == PAGE_DISPLAY) {
        draw_display(c);
    } else if (s->page == PAGE_CLAUDE) {
        draw_claude(c);
    } else if (s->page == PAGE_WIFI) {
        draw_wifi(c, s);
    } else {
        draw_system(c);
    }
}

/* -- kept: ~/.config/desktop ------------------------------------------------------------------- *
 *
 * One setting a line, name=value. Read at boot before the wallpaper is
 * painted, written whenever Settings changes one - and with the home
 * directory on a disk, kept across boots. */

#define SETTINGS_FILE NYSH_HOME "/.config/desktop"

int  ui_wallpaper_start;
char ui_wallpaper_file[VFS_PATH_MAX]; /* a picture, if the wallpaper is one */

static uint32_t hex(const char *s)
{
    uint32_t v = 0;
    for (; *s != '\0'; s++) {
        const char c = *s;
        v            = v * 16 + (uint32_t)(c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                                                  : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0);
    }
    return v;
}

void settings_load(void)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(SETTINGS_FILE, NULL, &data, &len) != VFS_OK) {
        return;
    }
    for (char *line = data; line < data + len;) {
        char *end = line;
        while (end < data + len && *end != '\n') {
            end++;
        }
        *end      = '\0';
        char *eq  = strchr(line, '=');
        if (eq != NULL) {
            *eq               = '\0';
            const char *k = line, *v = eq + 1;
            if (strcmp(k, "wallpaper") == 0 && strncmp(v, "file:", 5) == 0) {
                ksnprintf(ui_wallpaper_file, VFS_PATH_MAX, "%s", v + 5);
            } else if (strcmp(k, "wallpaper") == 0) {
                for (int i = 0; i < gui_wallpaper_count(); i++) {
                    ui_wallpaper_start = strcmp(v, gui_wallpaper_name(i)) == 0 ? i : ui_wallpaper_start;
                }
            } else if (strcmp(k, "accent") == 0) {
                ui_accent = hex(v) & 0xFFFFFF;
            } else if (strcmp(k, "mode") == 0) {
                ui_set_light(strcmp(v, "light") == 0);
            } else if (strcmp(k, "display") == 0) {
                int dw = 0, dh = 0;
                const char *p = v;
                while (*p >= '0' && *p <= '9') {
                    dw = dw * 10 + (*p++ - '0');
                }
                if (*p++ == 'x') {
                    while (*p >= '0' && *p <= '9') {
                        dh = dh * 10 + (*p++ - '0');
                    }
                }
                display_w = dw, display_h = dh;
            } else if (strcmp(k, "scale") == 0) {
                display_scale = v[0] == '2' ? 2 : 1;
            } else if (strcmp(k, "magnify") == 0) {
                ui_magnify = v[0] == '1';
            } else if (strcmp(k, "animate") == 0) {
                ui_animate = v[0] == '1';
            } else if (strcmp(k, "theme") == 0) {
                term_set_theme(v); /* at boot: this task owns the terminal yet */
            } else if (strcmp(k, "font") == 0 && strcmp(v, term_font_name()) != 0) {
                term_set_font(v);
            } else if (strcmp(k, "tap") == 0) {
                touchpad_prefs.tap = v[0] == '1';
            } else if (strcmp(k, "natural") == 0) {
                touchpad_prefs.natural = v[0] == '1';
            } else if (strcmp(k, "tpspeed") == 0) {
                const int n = v[0] == '1' && v[1] == '0' ? 10 : v[0] - '0';
                touchpad_prefs.speed = n >= 1 && n <= 10 ? n : 5;
            } else if (strcmp(k, "prompt") == 0) {
                for (int i = 0; i < prompt_theme_count; i++) {
                    nysh_prompt_theme = strcmp(v, prompt_themes[i].name) == 0 ? i : nysh_prompt_theme;
                }
            }
        }
        line = end + 1;
    }
    kfree(data);
}

/* What the terminal will be once a pending change is made: the request is
 * the shell's to carry out, so its own state may not show it yet. */
static const char *want_theme, *want_font;

void settings_save(void)
{
    char        text[1024], wallpaper[VFS_PATH_MAX + 8];
    const char *picture = gui_wallpaper_picture();
    if (picture != NULL) {
        ksnprintf(wallpaper, sizeof(wallpaper), "file:%s", picture);
    } else {
        ksnprintf(wallpaper, sizeof(wallpaper), "%s", gui_wallpaper_name(gui_wallpaper_current()));
    }
    ksnprintf(text, sizeof(text),
              "wallpaper=%s\naccent=%06x\nmode=%s\nmagnify=%d\nanimate=%d\ntheme=%s\nfont=%s\nprompt=%s\n",
              wallpaper, (unsigned)ui_accent, ui_light ? "light" : "dark", ui_magnify, ui_animate,
              want_theme != NULL ? want_theme : term_theme()->name, want_font != NULL ? want_font : term_font_name(),
              prompt_themes[nysh_prompt_theme].name);
    if (display_w != 0) {
        /* Read by the boot loader too, from the home disk: boot/main.c. */
        const size_t at = strlen(text);
        ksnprintf(text + at, sizeof(text) - at, "display=%dx%d\n", display_w, display_h);
    }
    if (display_scale == 2) {
        const size_t at = strlen(text);
        ksnprintf(text + at, sizeof(text) - at, "scale=2\n"); /* read by gui.c as the desktop starts */
    }
    const size_t at = strlen(text); /* the trackpad's: kernel/dev/touchpad.c */
    ksnprintf(text + at, sizeof(text) - at, "tap=%d\nnatural=%d\ntpspeed=%d\n", touchpad_prefs.tap, touchpad_prefs.natural,
              touchpad_prefs.speed);
    vfs_mkdir_p(NYSH_HOME "/.config", NULL);
    vfs_write_file(SETTINGS_FILE, NULL, text, strlen(text), 0);
}

/* -- input ------------------------------------------------------------------------------------------- */

static void s_event_inner(window_t *w, const gui_event_t *e);

static void s_event(window_t *w, const gui_event_t *e)
{
    s_event_inner(w, e);
    if (e->type == GUI_MOUSE_DOWN) {
        settings_save();
    }
}

static void s_event_inner(window_t *w, const gui_event_t *e)
{
    set_t *s = S(w);
    if (s == NULL) {
        return;
    }
    if (e->type == GUI_MOUSE_MOVE || e->type == GUI_LEAVE) {
        int h = -1, wh = -1;
        for (int i = 0; e->type == GUI_MOUSE_MOVE && i < PAGES; i++) {
            h = rect_contains(page_rect(i), e->x, e->y) ? i : h;
        }
        for (int i = 0; e->type == GUI_MOUSE_MOVE && s->page == PAGE_WIFI && i < wifi_n; i++) {
            wh = rect_contains(wifi_row_rect(i), e->x, e->y) ? i : wh;
        }
        if (h != s->hover_page || wh != s->wifi_hover) {
            s->hover_page = h;
            s->wifi_hover = wh;
            gui_redraw(w);
        }
        return;
    }
    if (e->type != GUI_MOUSE_DOWN || !(e->button & MOUSE_LEFT)) {
        return;
    }
    for (int i = 0; i < PAGES; i++) {
        if (rect_contains(page_rect(i), e->x, e->y)) {
            s->page = i;
            if (i == PAGE_CLAUDE) {
                claude_config_load(&claude_cfg);
            }
            if (i == PAGE_WIFI && wifi_state(NULL, 0) != WIFI_OFF) {
                wifi_scan();
            }
            gui_redraw(w);
            return;
        }
    }
    if (s->page == 0) {
        for (int i = 0; i < 2; i++) {
            if (rect_contains(mode_rect(i), e->x, e->y) && i != ui_light) {
                ui_set_light(i);
                settings_save();
                return;
            }
        }
        for (int i = 0; i < gui_wallpaper_count(); i++) {
            if (rect_contains(thumb_rect(i), e->x, e->y) && i != gui_wallpaper_current()) {
                gui_set_wallpaper(i);
                gui_redraw(w);
                return;
            }
        }
        for (int i = 0; i < ACCENTS; i++) {
            if (rect_contains(accent_rect(i), e->x, e->y)) {
                ui_accent = accents[i];
                gui_damage(rect_make(0, 0, 1 << 14, 1 << 14)); /* everything marks with it */
                for (window_t *o = win_bottom; o != NULL; o = o->next) {
                    gui_redraw(o);
                }
                return;
            }
        }
    } else if (s->page == 1) {
        for (int i = 0; i < theme_count; i++) {
            if (rect_contains(theme_rect(i), e->x, e->y)) {
                terminals_request_theme(theme_list[i]->name);
                want_theme = theme_list[i]->name;
                gui_redraw(w);
                return;
            }
        }
        for (int i = 0; i < font_count && i < 3; i++) {
            if (rect_contains(font_rect(i), e->x, e->y)) {
                terminals_request_font(font_list[i]->name);
                want_font = font_list[i]->name;
                gui_redraw(w);
                return;
            }
        }
        for (int i = 0; i < prompt_theme_count; i++) {
            if (rect_contains(prompt_rect(i), e->x, e->y)) {
                nysh_prompt_theme = i;
                gui_redraw(w);
                return;
            }
        }
    } else if (s->page == PAGE_CLAUDE) {
        for (int i = 0; i < 6; i++) {
            if (i < 4 && rect_contains(claude_rect(0, i), e->x, e->y)) {
                ksnprintf(claude_cfg.model, sizeof(claude_cfg.model), "%s", claude_models[i][0]);
                claude_config_save(&claude_cfg);
            } else if (rect_contains(claude_rect(1, i), e->x, e->y)) {
                ksnprintf(claude_cfg.effort, sizeof(claude_cfg.effort), "%s", claude_efforts[i][0]);
                claude_config_save(&claude_cfg);
            }
        }
        if (rect_contains(claude_rect(2, 0), e->x, e->y)) {
            claude_signin();
        } else if (claude_cfg.key[0] && rect_contains(claude_rect(2, 1), e->x, e->y)) {
            claude_cfg.key[0] = '\0';
            claude_config_save(&claude_cfg);
        }
        gui_redraw(w);
    } else if (s->page == PAGE_WIFI && wifi_present()) {
        const int      st   = wifi_state(NULL, 0);
        const rect_t   card = wifi_card_rect();
        wifi_network_t cur;
        if (rect_contains(rect_make(card.x + card.w - 60, card.y, 60, card.h), e->x, e->y)) {
            wifi_set_power(st == WIFI_OFF);
        } else if (st == WIFI_CONNECTED && rect_contains(wifi_leave_rect(), e->x, e->y)) {
            wifi_leave();
        } else if (st != WIFI_OFF && rect_contains(wifi_other_rect(), e->x, e->y)) {
            wifi_menu_other();
        }
        for (int i = 0; st != WIFI_OFF && i < wifi_n; i++) {
            const int joined = st == WIFI_CONNECTED && wifi_current(&cur) && strcmp(cur.ssid, wifi_nets[i].ssid) == 0;
            if (rect_contains(wifi_row_rect(i), e->x, e->y) && !joined) {
                wifi_menu_choose(&wifi_nets[i]);
            }
        }
        for (int i = 0; st != WIFI_OFF && i < wifi_known_n && i < WIFI_KNOWN; i++) {
            if (rect_contains(wifi_forget_rect(i), e->x, e->y)) {
                wifi_forget(wifi_known_ssid[i]);
            }
        }
        gui_redraw(w);
    } else if (s->page == PAGE_DISPLAY) {
        const uint16_t *mw, *mh;
        const int       n = gui_modes(&mw, &mh);
        for (int i = 0; i < n; i++) {
            if (rect_contains(size_rect(i), e->x, e->y)) {
                display_w = mw[i], display_h = mh[i];
                settings_save();
                persist_sync();
                gui_redraw(w);
                return;
            }
        }
        const int rows = (n + 3) / 4;
        int       nw, nh;
        next_size(&nw, &nh);
        for (int i = 0; i < 2; i++) {
            if (rect_contains(scale_rect(rows, i), e->x, e->y) && (i == 0 || nw >= 2048)) {
                display_scale = i ? 2 : 1;
                settings_save();
                persist_sync();
                gui_redraw(w);
                return;
            }
        }
        const rect_t br = rect_inset(bright_rect(rows), -8);
        if (backlight_available() && rect_contains(br, e->x, e->y)) {
            const rect_t s = bright_rect(rows);
            osd_set_brightness((e->x - s.x) * 100 / s.w);
            gui_redraw(w);
            return;
        }
        const int pending = !is_now(nw, nh) || (nw >= 2048 ? display_scale : 1) != gui_scale();
        if (pending && rect_contains(restart_rect(rows), e->x, e->y)) {
            gui_notify("Restarting", "Saving your home directory first.");
            power_reboot();
        }
    } else {
        for (int i = 0; i < 2; i++) {
            if (rect_contains(toggle_rect(i), e->x, e->y)) {
                if (i == 0) {
                    ui_magnify = !ui_magnify;
                } else {
                    ui_animate = !ui_animate;
                }
                gui_redraw(w);
                return;
            }
        }
        const rect_t tr = toggle_rect(2);
        if (rect_contains(tr, e->x, e->y)) {
            if (e->x < tr.x + tr.w / 2) {
                touchpad_prefs.tap = !touchpad_prefs.tap;
            } else {
                touchpad_prefs.natural = !touchpad_prefs.natural;
            }
            gui_redraw(w);
            return;
        }
    }
}

static void s_tick(window_t *w)
{
    /* The terminal's theme may have changed from the shell. */
    gui_redraw(w);
}

static void s_open(window_t *w)
{
    w->priv = kzalloc(sizeof(set_t));
    if (w->priv != NULL) {
        S(w)->hover_page = -1;
        S(w)->wifi_hover = -1;
    }
}

static void s_close(window_t *w)
{
    kfree(w->priv);
    w->priv = NULL;
}

const app_t app_settings = {
    .name = "Settings", .icon = ICON_SETTINGS, .w = 760, .h = 540, .min_w = 720, .min_h = 480,
    .open = s_open, .draw = s_draw, .event = s_event, .tick = s_tick, .tick_ms = 2000, .close = s_close,
};
