/* The themes. See include/kernel/theme.h.
 *
 * "nyrf" is this project's own. The others reproduce the published palettes
 * of well-known terminal themes, all permissively licensed; the colour values
 * are theirs, credited in each entry. */

#include <kernel/theme.h>
#include <kernel/string.h>

static const theme_t nyrf = {
    .name = "nyrf", .credit = "nyrf OS", .light = 0,
    .bg = 0x0D1017, .fg = 0xD0D6E0, .cursor = 0x5CE1E6,
    .bar_bg = 0x151A24, .bar_fg = 0x9AA5B8,
    .ansi = { 0x1B2030, 0xFF6B7D, 0x7EE0A3, 0xFFD479, 0x6CB6FF, 0xC792EA, 0x5CE1E6, 0xC0C8D8,
              0x4B5469, 0xFF8A96, 0xA3F0BF, 0xFFE3A3, 0x9CCBFF, 0xDDB6F2, 0x8BEFF2, 0xF4F7FB },
};

static const theme_t catppuccin = {
    .name = "catppuccin", .credit = "Catppuccin Mocha (MIT)", .light = 0,
    .bg = 0x1E1E2E, .fg = 0xCDD6F4, .cursor = 0xF5E0DC,
    .bar_bg = 0x181825, .bar_fg = 0xA6ADC8,
    .ansi = { 0x45475A, 0xF38BA8, 0xA6E3A1, 0xF9E2AF, 0x89B4FA, 0xF5C2E7, 0x94E2D5, 0xBAC2DE,
              0x585B70, 0xF38BA8, 0xA6E3A1, 0xF9E2AF, 0x89B4FA, 0xF5C2E7, 0x94E2D5, 0xA6ADC8 },
};

static const theme_t tokyonight = {
    .name = "tokyonight", .credit = "Tokyo Night (Apache-2.0)", .light = 0,
    .bg = 0x1A1B26, .fg = 0xC0CAF5, .cursor = 0xC0CAF5,
    .bar_bg = 0x16161E, .bar_fg = 0xA9B1D6,
    .ansi = { 0x15161E, 0xF7768E, 0x9ECE6A, 0xE0AF68, 0x7AA2F7, 0xBB9AF7, 0x7DCFFF, 0xA9B1D6,
              0x414868, 0xF7768E, 0x9ECE6A, 0xE0AF68, 0x7AA2F7, 0xBB9AF7, 0x7DCFFF, 0xC0CAF5 },
};

static const theme_t gruvbox = {
    .name = "gruvbox", .credit = "Gruvbox dark (MIT)", .light = 0,
    .bg = 0x282828, .fg = 0xEBDBB2, .cursor = 0xEBDBB2,
    .bar_bg = 0x1D2021, .bar_fg = 0xD5C4A1,
    .ansi = { 0x3C3836, 0xCC241D, 0x98971A, 0xD79921, 0x458588, 0xB16286, 0x689D6A, 0xA89984,
              0x928374, 0xFB4934, 0xB8BB26, 0xFABD2F, 0x83A598, 0xD3869B, 0x8EC07C, 0xEBDBB2 },
};

static const theme_t nord = {
    .name = "nord", .credit = "Nord (MIT)", .light = 0,
    .bg = 0x2E3440, .fg = 0xD8DEE9, .cursor = 0xD8DEE9,
    .bar_bg = 0x3B4252, .bar_fg = 0xD8DEE9,
    .ansi = { 0x3B4252, 0xBF616A, 0xA3BE8C, 0xEBCB8B, 0x81A1C1, 0xB48EAD, 0x88C0D0, 0xE5E9F0,
              0x4C566A, 0xBF616A, 0xA3BE8C, 0xEBCB8B, 0x81A1C1, 0xB48EAD, 0x8FBCBB, 0xECEFF4 },
};

static const theme_t dracula = {
    .name = "dracula", .credit = "Dracula (MIT)", .light = 0,
    .bg = 0x282A36, .fg = 0xF8F8F2, .cursor = 0xF8F8F2,
    .bar_bg = 0x21222C, .bar_fg = 0xBFBFBF,
    .ansi = { 0x21222C, 0xFF5555, 0x50FA7B, 0xF1FA8C, 0xBD93F9, 0xFF79C6, 0x8BE9FD, 0xF8F8F2,
              0x6272A4, 0xFF6E6E, 0x69FF94, 0xFFFFA5, 0xD6ACFF, 0xFF92DF, 0xA4FFFF, 0xFFFFFF },
};

static const theme_t rosepine = {
    .name = "rosepine", .credit = "Ros\xC3\xA9 Pine (MIT)", .light = 0,
    .bg = 0x191724, .fg = 0xE0DEF4, .cursor = 0xEBBCBA,
    .bar_bg = 0x1F1D2E, .bar_fg = 0x908CAA,
    .ansi = { 0x26233A, 0xEB6F92, 0x31748F, 0xF6C177, 0x9CCFD8, 0xC4A7E7, 0xEBBCBA, 0xE0DEF4,
              0x6E6A86, 0xEB6F92, 0x31748F, 0xF6C177, 0x9CCFD8, 0xC4A7E7, 0xEBBCBA, 0xE0DEF4 },
};

static const theme_t onedark = {
    .name = "onedark", .credit = "Atom One Dark (MIT)", .light = 0,
    .bg = 0x282C34, .fg = 0xABB2BF, .cursor = 0x528BFF,
    .bar_bg = 0x21252B, .bar_fg = 0x9DA5B4,
    .ansi = { 0x3F4451, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xABB2BF,
              0x5C6370, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xFFFFFF },
};

static const theme_t kanagawa = {
    .name = "kanagawa", .credit = "Kanagawa (MIT)", .light = 0,
    .bg = 0x1F1F28, .fg = 0xDCD7BA, .cursor = 0xC8C093,
    .bar_bg = 0x16161D, .bar_fg = 0xC8C093,
    .ansi = { 0x16161D, 0xC34043, 0x76946A, 0xC0A36E, 0x7E9CD8, 0x957FB8, 0x6A9589, 0xC8C093,
              0x727169, 0xE82424, 0x98BB6C, 0xE6C384, 0x7FB4CA, 0x938AA9, 0x7AA89F, 0xDCD7BA },
};

static const theme_t everforest = {
    .name = "everforest", .credit = "Everforest dark (MIT)", .light = 0,
    .bg = 0x2D353B, .fg = 0xD3C6AA, .cursor = 0xA7C080,
    .bar_bg = 0x232A2E, .bar_fg = 0x9DA9A0,
    .ansi = { 0x475258, 0xE67E80, 0xA7C080, 0xDBBC7F, 0x7FBBB3, 0xD699B6, 0x83C092, 0xD3C6AA,
              0x859289, 0xE67E80, 0xA7C080, 0xDBBC7F, 0x7FBBB3, 0xD699B6, 0x83C092, 0xD3C6AA },
};

static const theme_t latte = {
    .name = "latte", .credit = "Catppuccin Latte (MIT)", .light = 1,
    .bg = 0xEFF1F5, .fg = 0x4C4F69, .cursor = 0xDC8A78,
    .bar_bg = 0xDCE0E8, .bar_fg = 0x5C5F77,
    .ansi = { 0x5C5F77, 0xD20F39, 0x40A02B, 0xDF8E1D, 0x1E66F5, 0xEA76CB, 0x179299, 0xACB0BE,
              0x6C6F85, 0xD20F39, 0x40A02B, 0xDF8E1D, 0x1E66F5, 0xEA76CB, 0x179299, 0xBCC0CC },
};

/* VS Code's integrated terminal, in Dark Modern and Light Modern: Code's
 * terminal panel uses these, so that it is one surface with the panel. */
static const theme_t vscode = {
    .name = "vscode", .credit = "VS Code Dark Modern (MIT)", .light = 0,
    .bg = 0x181818, .fg = 0xCCCCCC, .cursor = 0xAEAFAD,
    .bar_bg = 0x1F1F1F, .bar_fg = 0x9D9D9D,
    .ansi = { 0x000000, 0xCD3131, 0x0DBC79, 0xE5E510, 0x2472C8, 0xBC3FBC, 0x11A8CD, 0xE5E5E5,
              0x666666, 0xF14C4C, 0x23D18B, 0xF5F543, 0x3B8EEA, 0xD670D6, 0x29B8DB, 0xE5E5E5 },
};

static const theme_t vscode_light = {
    .name = "vscode-light", .credit = "VS Code Light Modern (MIT)", .light = 1,
    .bg = 0xF8F8F8, .fg = 0x3B3B3B, .cursor = 0x005FB8,
    .bar_bg = 0xEEEEEE, .bar_fg = 0x616161,
    .ansi = { 0x000000, 0xCD3131, 0x107C10, 0x949800, 0x0451A5, 0xBC05BC, 0x0598BC, 0x555555,
              0x666666, 0xCD3131, 0x14CE14, 0xB5BA00, 0x0451A5, 0xBC05BC, 0x0598BC, 0xA5A5A5 },
};

const theme_t *const theme_list[] = { &nyrf,     &catppuccin, &tokyonight, &gruvbox, &nord,  &dracula,
                                      &rosepine, &onedark,    &kanagawa,   &everforest, &latte, &vscode,
                                      &vscode_light };
const int            theme_count  = (int)(sizeof(theme_list) / sizeof(theme_list[0]));

const theme_t *theme_by_name(const char *name)
{
    for (int i = 0; i < theme_count; i++) {
        if (strcmp(theme_list[i]->name, name) == 0) {
            return theme_list[i];
        }
    }
    return NULL;
}

/* xterm's 256-colour layout above the first sixteen: a 6x6x6 cube with the
 * levels 0, 95, 135, ..., 255, then 24 greys from 8 to 238. */
static uint32_t xterm_color(unsigned n)
{
    if (n >= 232) {
        const unsigned v = 8 + (n - 232) * 10;
        return COLOR_RGB(v, v, v);
    }
    n -= 16;
    static const uint8_t level[6] = { 0, 95, 135, 175, 215, 255 };
    return COLOR_RGB(level[n / 36], level[(n / 6) % 6], level[n % 6]);
}

uint32_t theme_resolve(const theme_t *t, uint32_t spec)
{
    switch (COLOR_KIND(spec)) {
    case 0:
        return spec & 0xFFFFFF;
    case 1: {
        const unsigned n = spec & 0xFF;
        return n < 16 ? t->ansi[n] : xterm_color(n);
    }
    case 2: return t->fg;
    case 3: return t->bg;
    case 4: return t->bar_fg;
    case 5: return t->bar_bg;
    case 6: return t->cursor;
    default: return t->fg;
    }
}

uint32_t color_blend(uint32_t a, uint32_t b, unsigned alpha)
{
    /* (a * alpha + b * (256 - alpha)) / 256 per channel, alpha 255 taken as
     * 256 so that full coverage is exactly a. */
    const unsigned w = alpha >= 255 ? 256 : alpha;
    const unsigned r = (((a >> 16) & 0xFF) * w + ((b >> 16) & 0xFF) * (256 - w)) >> 8;
    const unsigned g = (((a >> 8) & 0xFF) * w + ((b >> 8) & 0xFF) * (256 - w)) >> 8;
    const unsigned l = ((a & 0xFF) * w + (b & 0xFF) * (256 - w)) >> 8;
    return COLOR_RGB(r, g, l);
}
