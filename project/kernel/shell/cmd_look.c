/* How the terminal looks: themes, fonts, prompts, plugins, and showcases of
 * what it can draw. */

#include <kernel/nysh.h>
#include <kernel/fmt.h>
#include <kernel/font.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/theme.h>

static void rgb_fg(char *buf, size_t cap, uint32_t c)
{
    ksnprintf(buf, cap, "\x1b[38;2;%u;%u;%um", (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
}

static void rgb_bg(char *buf, size_t cap, uint32_t c)
{
    ksnprintf(buf, cap, "\x1b[48;2;%u;%u;%um", (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
}

/* -- theme ------------------------------------------------------------------ */

static void complete_theme(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi == 1) {
        for (int i = 0; i < theme_count; i++) {
            completion_add(out, theme_list[i]->name, theme_list[i]->credit);
        }
        completion_add(out, "next", "the one after the current");
    }
}

/* One line per theme, in that theme's own colours: its name on its own
 * background, then its eight colours as swatches. */
static void theme_line(const theme_t *t, int current)
{
    char bg[32], fg[32], sw[32];
    rgb_bg(bg, sizeof(bg), t->bg);
    rgb_fg(fg, sizeof(fg), t->fg);

    term_printf("  %s " C_RESET "%s%s %-11s " C_RESET " ", current ? C_BOLD C_GREEN G_TRIANGLE : " ",
                bg, fg, t->name);
    for (int i = 1; i < 8; i++) {
        rgb_fg(sw, sizeof(sw), t->ansi[i]);
        term_printf("%s%s" G_FULL G_FULL, bg, sw);
    }
    term_printf(C_RESET "  " C_GREY "%s%s" C_RESET "\n", t->credit, t->light ? ", light" : "");
}

static int cmd_theme(int argc, char **argv)
{
    if (argc == 1) {
        term_puts("\n");
        for (int i = 0; i < theme_count; i++) {
            theme_line(theme_list[i], theme_list[i] == term_theme());
        }
        term_puts("\n  " C_GREY "theme <name> switches; everything on screen is recoloured" C_RESET "\n\n");
        return 0;
    }
    const char *name = argv[1];
    if (strcmp(name, "next") == 0) {
        for (int i = 0; i < theme_count; i++) {
            if (theme_list[i] == term_theme()) {
                name = theme_list[(i + 1) % theme_count]->name;
                break;
            }
        }
    }
    if (!term_set_theme(name)) {
        term_printf(C_RED "theme: no theme called %s" C_RESET "\n", name);
        return 1;
    }
    term_printf(C_GREY "theme " C_RESET C_BOLD "%s" C_RESET C_GREY " " G_MIDDOT " %s" C_RESET "\n", name,
                term_theme()->credit);
    nysh_status_update();
    return 0;
}

/* -- font -------------------------------------------------------------------- */

static void complete_font(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi == 1) {
        for (int i = 0; i < font_count; i++) {
            completion_add(out, font_list[i]->name, "Spleen");
        }
    }
}

static int cmd_font(int argc, char **argv)
{
    if (argc == 1) {
        int sw, sh;
        term_screen_size(&sw, &sh);
        term_puts("\n");
        for (int i = 0; i < font_count; i++) {
            const font_t *f = font_list[i];
            const int     cur = strcmp(f->name, term_font_name()) == 0;
            term_printf("  %s " C_RESET C_BOLD "%-6s" C_RESET C_GREY " Spleen, %3dx%-3d cells, %d glyphs" C_RESET "\n",
                        cur ? C_BOLD C_GREEN G_TRIANGLE : " ", f->name, (sw - 20) / f->width,
                        (sh - f->height - 16) / f->height, f->count);
        }
        term_puts("\n  " C_GREY "font <size> switches; the screen is cleared, since lines wrap differently"
                  C_RESET "\n\n");
        return 0;
    }
    if (font_by_name(argv[1]) == NULL) {
        term_printf(C_RED "font: no font called %s" C_RESET "\n", argv[1]);
        return 1;
    }
    term_set_font(argv[1]);
    term_printf(C_GREY "font " C_RESET C_BOLD "%s" C_RESET C_GREY " " G_MIDDOT " %d" G_TIMES "%d cells" C_RESET "\n",
                argv[1], term_cols(), term_rows());
    nysh_status_update();
    return 0;
}

/* -- prompt ------------------------------------------------------------------ */

static void complete_prompt(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi == 1) {
        for (int i = 0; i < prompt_theme_count; i++) {
            completion_add(out, prompt_themes[i].name, prompt_themes[i].help);
        }
    }
}

static int cmd_prompt(int argc, char **argv)
{
    if (argc == 1) {
        /* Every theme, drawn for real: build each one and print it. */
        const int saved = nysh_prompt_theme;
        term_puts("\n");
        prompt_width = term_cols() - 6;
        for (int i = 0; i < prompt_theme_count; i++) {
            prompt_t p;
            nysh_prompt_theme = i;
            prompt_build(&p);
            term_printf("  %s " C_RESET C_BOLD "%-10s" C_RESET C_GREY "%s" C_RESET "\n",
                        i == saved ? C_BOLD C_GREEN G_TRIANGLE : " ", prompt_themes[i].name, prompt_themes[i].help);
            if (p.top[0] != '\0') {
                term_printf("      %s", p.top);
            }
            term_printf("      %s" C_GREY "command" C_RESET "\n\n", p.left);
        }
        nysh_prompt_theme = saved;
        prompt_width      = 0;
        term_puts("  " C_GREY "prompt <name> switches" C_RESET "\n\n");
        return 0;
    }
    const int t = prompt_theme_by_name(argv[1]);
    if (t < 0) {
        term_printf(C_RED "prompt: no theme called %s" C_RESET "\n", argv[1]);
        return 1;
    }
    nysh_prompt_theme = t;
    return 0;
}

/* -- plugin ------------------------------------------------------------------- */

static void complete_plugin(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi == 1) {
        for (int i = 0; i < PLUGIN_COUNT; i++) {
            completion_add(out, plugin_info[i].name, plugin_info[i].help);
        }
    } else if (argi == 2) {
        completion_add(out, "on", NULL);
        completion_add(out, "off", NULL);
    }
}

static int cmd_plugin(int argc, char **argv)
{
    if (argc == 1) {
        term_puts("\n");
        for (int i = 0; i < PLUGIN_COUNT; i++) {
            const int on = plugin_enabled(i);
            term_printf("  %s " C_RESET C_BOLD "%-20s" C_RESET C_GREY "%s" C_RESET "\n",
                        on ? C_GREEN G_CHECK : C_RED G_CROSS, plugin_info[i].name, plugin_info[i].help);
        }
        term_puts("\n  " C_GREY "plugin <name> on|off" C_RESET "\n\n");
        return 0;
    }
    const int id = plugin_by_name(argv[1]);
    if (id < 0) {
        term_printf(C_RED "plugin: no plugin called %s" C_RESET "\n", argv[1]);
        return 1;
    }
    const int on = argc > 2 ? strcmp(argv[2], "off") != 0 : !plugin_enabled(id);
    plugin_set(id, on);
    term_printf("%s" C_RESET " %s\n", on ? C_GREEN G_CHECK : C_RED G_CROSS, plugin_info[id].name);
    return 0;
}

/* -- colors ------------------------------------------------------------------- */

static int cmd_colors(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static const char *const names[8] = { "black", "red", "green", "yellow", "blue", "magenta", "cyan", "white" };

    term_puts("\n  " C_BOLD "the 16 theme colours" C_RESET "\n");
    for (int bright = 0; bright < 2; bright++) {
        term_puts("  ");
        for (int i = 0; i < 8; i++) {
            term_printf("\x1b[48;5;%dm\x1b[38;5;%dm %-8s" C_RESET " ", i + 8 * bright,
                        (i == 0 || (i == 7 && bright)) ? 15 - 15 * bright : 0, names[i]);
        }
        term_puts("\n");
    }

    term_puts("\n  " C_BOLD "the 256-colour cube" C_RESET "\n");
    for (int g = 0; g < 6; g++) {
        term_puts("  ");
        for (int r = 0; r < 6; r++) {
            for (int b = 0; b < 6; b++) {
                term_printf("\x1b[48;5;%dm  ", 16 + r * 36 + g * 6 + b);
            }
            term_puts(C_RESET " ");
        }
        term_puts("\n");
    }
    term_puts("  ");
    for (int i = 232; i < 256; i++) {
        term_printf("\x1b[48;5;%dm   ", i);
    }
    term_puts(C_RESET "\n");

    /* Truecolor: a hue sweep, each cell's top and bottom halves a different
     * colour - two colours per cell, so twice the resolution. */
    term_puts("\n  " C_BOLD "24-bit truecolor" C_RESET "\n  ");
    const int w = term_cols() - 4;
    for (int x = 0; x < w; x++) {
        const int h  = x * 1536 / w; /* 0..1535 around the colour wheel */
        const int s  = h / 256, f = h % 256;
        int       r = 0, g = 0, b = 0;
        switch (s) {
        case 0: r = 255; g = f; break;
        case 1: r = 255 - f; g = 255; break;
        case 2: g = 255; b = f; break;
        case 3: g = 255 - f; b = 255; break;
        case 4: r = f; b = 255; break;
        default: r = 255; b = 255 - f; break;
        }
        term_printf("\x1b[38;2;%d;%d;%dm\x1b[48;2;%d;%d;%dm\xE2\x96\x80", r, g, b, r / 3, g / 3, b / 3);
    }
    term_puts(C_RESET "\n\n");
    return 0;
}

/* -- pattern ------------------------------------------------------------------- */

/* POC 1's test pattern, the screen's own check (term_test_pattern()): until a
 * key, then the terminal is drawn back as it was. */
static int cmd_pattern(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    term_flush();
    term_test_pattern();
    while (nysh_getkey(-1) == 0) {
    }
    term_redraw();
    return 0;
}

/* -- glyphs -------------------------------------------------------------------- */

static int cmd_glyphs(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    term_puts("\n");
    term_puts("  " C_BOLD "powerline " C_RESET "\x1b[44;30m left " "\x1b[34;45m" G_PL_RIGHT "\x1b[30m mid "
              "\x1b[35;49m" G_PL_RIGHT C_RESET "  \x1b[36m" G_PL_ROUND_L "\x1b[46;30m pill \x1b[49;36m"
              G_PL_ROUND_R C_RESET "  \x1b[33m" G_PL_LEFT "\x1b[43;30m right " C_RESET "  "
              G_PL_RIGHT_THIN " " G_PL_LEFT_THIN " " G_BRANCH " " G_LOCK "\n\n");

    term_puts("  " C_BOLD "boxes     " C_RESET "\xE2\x95\xAD\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\xE2\x95\xAE "
              "\xE2\x94\x8C\xE2\x94\x80\xE2\x94\xAC\xE2\x94\x80\xE2\x94\x90 \xE2\x94\x8F\xE2\x94\x81\xE2\x94\xB3"
              "\xE2\x94\x81\xE2\x94\x93 \xE2\x95\x94\xE2\x95\x90\xE2\x95\xA6\xE2\x95\x90\xE2\x95\x97\n");
    term_puts("            \xE2\x94\x82   \xE2\x94\x82 \xE2\x94\x9C\xE2\x94\x80\xE2\x94\xBC\xE2\x94\x80\xE2\x94\xA4 "
              "\xE2\x94\xA3\xE2\x94\x81\xE2\x95\x8B\xE2\x94\x81\xE2\x94\xAB \xE2\x95\xA0\xE2\x95\x90\xE2\x95\xAC"
              "\xE2\x95\x90\xE2\x95\xA3\n");
    term_puts("            \xE2\x95\xB0\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\xE2\x95\xAF \xE2\x94\x94\xE2\x94\x80"
              "\xE2\x94\xB4\xE2\x94\x80\xE2\x94\x98 \xE2\x94\x97\xE2\x94\x81\xE2\x94\xBB\xE2\x94\x81\xE2\x94\x9B "
              "\xE2\x95\x9A\xE2\x95\x90\xE2\x95\xA9\xE2\x95\x90\xE2\x95\x9D\n\n");

    char   line[512];
    size_t n = 0;
    line[0]  = '\0';
    for (uint32_t cp = 0x2581; cp <= 0x2588; cp++) {
        ui_put_cp(line, sizeof(line), &n, cp);
    }
    ui_put_cp(line, sizeof(line), &n, ' ');
    for (uint32_t cp = 0x2588; cp <= 0x258F; cp++) {
        ui_put_cp(line, sizeof(line), &n, cp);
    }
    ui_put_cp(line, sizeof(line), &n, ' ');
    for (uint32_t cp = 0x2591; cp <= 0x2593; cp++) {
        ui_put_cp(line, sizeof(line), &n, cp);
    }
    ui_put_cp(line, sizeof(line), &n, ' ');
    for (uint32_t cp = 0x2596; cp <= 0x259F; cp++) {
        ui_put_cp(line, sizeof(line), &n, cp);
    }
    term_printf("  " C_BOLD "blocks    " C_RESET C_CYAN "%s" C_RESET "\n", line);

    n = 0;
    line[0] = '\0';
    for (uint32_t cp = 0x2800; cp < 0x2800 + 48; cp++) {
        ui_put_cp(line, sizeof(line), &n, cp * 37 % 256 + 0x2800);
    }
    term_printf("  " C_BOLD "braille   " C_RESET C_GREEN "%s" C_RESET "\n", line);

    term_puts("  " C_BOLD "symbols   " C_RESET C_YELLOW G_STAR " " G_BOLT " " C_GREEN G_CHECK " " C_RED G_CROSS " "
              C_MAGENTA G_DOT " " G_RING " " G_DIAMOND " " C_CYAN G_TRIANGLE " " G_SMALL_TRI " " G_CHEVRON " " G_ARROW
              " " C_RED G_HEART C_RESET " " G_HOME " " G_TRIGRAM " " G_LAMBDA " " G_UP G_DOWN G_RIGHTARROW " "
              G_PLUSMINUS " " G_MICRO " " G_DEGREE "\n");
    term_puts("  " C_BOLD "text      " C_RESET C_BOLD "bold" C_RESET " " C_DIM "dim" C_RESET " " C_ITALIC "italic"
              C_RESET " " C_UNDER "underline" C_RESET " \x1b[9mstrike" C_RESET " " C_INVERSE " inverse " C_RESET
              "  " "\xCE\x91\xCE\xB2\xCE\xB3\xCE\xB4 \xD0\x96\xD0\xB8\xD0\xB7\xD0\xBD\xD1\x8C \xC3\xA9\xC3\xA0\xC3\xBC"
              "\xC3\xB1\xC3\xB8\n\n");
    return 0;
}

/* -- cursor ---------------------------------------------------------------------- */

static void complete_cursor(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi == 1) {
        completion_add(out, "beam", NULL);
        completion_add(out, "block", NULL);
        completion_add(out, "underline", NULL);
    } else if (argi == 2) {
        completion_add(out, "blink", NULL);
        completion_add(out, "steady", NULL);
    }
}

static int cursor_shape = 5; /* DECSCUSR: 1 block, 3 underline, 5 beam; +1 steady */

static int cmd_cursor(int argc, char **argv)
{
    if (argc < 2) {
        term_puts(C_RED "usage: cursor beam|block|underline [blink|steady]" C_RESET "\n");
        return 1;
    }
    int shape = strcmp(argv[1], "block") == 0 ? 1 : strcmp(argv[1], "underline") == 0 ? 3 : 5;
    if (argc > 2 && strcmp(argv[2], "steady") == 0) {
        shape++;
    }
    cursor_shape = shape;
    term_printf("\x1b[%d q", shape);
    return 0;
}

int nysh_cursor_shape(void)
{
    return cursor_shape;
}

const command_t cmds_look[] = {
    { "theme",  "[name|next]",      "colour themes; everything recolours live", "look", cmd_theme, complete_theme, 0 },
    { "font",   "[size]",           "8x16, 12x24 or 16x32",                     "look", cmd_font, complete_font, 0 },
    { "prompt", "[name]",           "prompt themes, each previewed",            "look", cmd_prompt, complete_prompt, 0 },
    { "plugin", "[name [on|off]]",  "shell features: highlighting, suggestions" , "look", cmd_plugin, complete_plugin, 0 },
    { "colors", "",                 "16 colours, the 256 cube, truecolor",      "look", cmd_colors, NULL, 0 },
    { "glyphs", "",                 "everything the terminal can draw",         "look", cmd_glyphs, NULL, 0 },
    { "cursor", "shape [blink]",    "beam, block or underline",                 "look", cmd_cursor, complete_cursor, 0 },
    { "pattern", "",                "POC 1's test pattern: colour order, stride", "look", cmd_pattern, NULL, CMD_FULLSCREEN },
};
const int cmds_look_count = (int)(sizeof(cmds_look) / sizeof(cmds_look[0]));
