/* The desktop, from the shell: desktop, open, wallpaper, notify, and fps
 * and icons for looking at the desktop itself.
 *
 * The desktop runs on its own task; these ask it (gui_request) rather than
 * reach into it. `open .` shows the working directory in Files;
 * `open notes/todo.txt` opens the file in Text; `open monitor` an app. */

#include <kernel/nysh.h>
#include <kernel/fmt.h>
#include <kernel/gui.h>
#include <kernel/sound.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/vfs.h>

static int cmd_desktop(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "off") == 0) {
        gui_set_active(0);
        term_puts(C_GREY "the desktop is off: " C_RESET C_BOLD "desktop on" C_RESET C_GREY " brings it back" C_RESET "\n");
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "on") != 0) {
        term_puts(C_RED "usage: desktop [on|off]" C_RESET "\n");
        return 2;
    }
    if (argc == 1 && gui_active()) {
        term_puts("the desktop is on; " C_BOLD "desktop off" C_RESET " for the terminal alone\n");
        return 0;
    }
    gui_set_active(1);
    return 0;
}

static int need_desktop(const char *who)
{
    if (!gui_active()) {
        term_printf(C_RED "%s: the desktop is off" C_RESET C_GREY " (desktop on)" C_RESET "\n", who);
        return 0;
    }
    return 1;
}

static int cmd_open(int argc, char **argv)
{
    if (argc < 2) {
        term_puts(C_RED "usage: open app|path" C_RESET C_GREY
                        "   e.g. open ., open notes/todo.txt, open monitor" C_RESET "\n");
        return 2;
    }
    if (!need_desktop("open")) {
        return 1;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "http://", 7) == 0 || strncmp(argv[i], "https://", 8) == 0) {
            gui_request(GUI_REQ_OPEN, 0, argv[i], NULL); /* in Web */
            continue;
        }
        if (gui_app_by_name(argv[i]) != NULL || (strchr(argv[i], '/') == NULL && gui_has_program(argv[i]))) {
            gui_request(GUI_REQ_OPEN, 0, argv[i], NULL);
            continue;
        }
        char        abs[VFS_PATH_MAX];
        vfs_node_t *n;
        if (vfs_absolute(argv[i], nysh_cwd(), abs, sizeof(abs)) != VFS_OK ||
            vfs_lookup(abs, NULL, &n) != VFS_OK) {
            term_printf(C_RED "open: %s: no such app or file" C_RESET "\n", argv[i]);
            status = 1;
            continue;
        }
        gui_request(GUI_REQ_OPEN, 0, abs, NULL);
    }
    return status;
}

static int cmd_wallpaper(int argc, char **argv)
{
    if (argc < 2) {
        for (int i = 0; i < gui_wallpaper_count(); i++) {
            const int on = i == gui_wallpaper_current();
            term_printf("  %s%s%s" C_RESET "\n", on ? C_BOLD C_CYAN G_ARROW " " : "  ", on ? "" : C_GREY,
                        gui_wallpaper_name(i));
        }
        return 0;
    }
    if (!need_desktop("wallpaper")) {
        return 1;
    }
    for (int i = 0; i < gui_wallpaper_count(); i++) {
        if (strcmp(argv[1], gui_wallpaper_name(i)) == 0) {
            gui_request(GUI_REQ_WALLPAPER, i, NULL, NULL);
            return 0;
        }
    }
    term_printf(C_RED "wallpaper: no %s; " C_RESET C_GREY "wallpaper lists them" C_RESET "\n", argv[1]);
    return 1;
}

static int cmd_notify(int argc, char **argv)
{
    if (argc < 2) {
        term_puts(C_RED "usage: notify title [text...]" C_RESET "\n");
        return 2;
    }
    if (!need_desktop("notify")) {
        return 1;
    }
    char   body[96] = "";
    size_t o        = 0;
    for (int i = 2; i < argc && o + 1 < sizeof(body); i++) {
        o += (size_t)ksnprintf(body + o, sizeof(body) - o, "%s%s", i > 2 ? " " : "", argv[i]);
    }
    gui_request(GUI_REQ_NOTIFY, 0, argv[1], body);
    return 0;
}

static void complete_open(int argi, char **argv, completion_t *out)
{
    (void)argv;
    (void)argi;
    static const char *const apps[] = { "files", "monitor", "settings", "calculator", "about", "terminal", "text",
                                        "comet" };
    const char              *word   = nysh_completing_word();
    for (unsigned i = 0; i < sizeof(apps) / sizeof(apps[0]); i++) {
        if (strncmp(apps[i], word, strlen(word)) == 0) {
            completion_add(out, apps[i], "app");
        }
    }
    nysh_complete_path(word, out);
}

static void complete_wallpaper(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi == 1) {
        for (int i = 0; i < gui_wallpaper_count(); i++) {
            completion_add(out, gui_wallpaper_name(i), "wallpaper");
        }
    }
}

static int cmd_exit(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (!gui_active() || term_current() == term_primary()) {
        term_puts(C_GREY "this is the first terminal, which stays; close its window to hide it" C_RESET "\n");
        return 1;
    }
    gui_request_ptr(GUI_REQ_CLOSE_TERMINAL, term_current());
    return 0;
}

static int cmd_screenshot(int argc, char **argv)
{
    char path[VFS_PATH_MAX];
    if (argc > 1) {
        if (vfs_absolute(argv[1], nysh_cwd(), path, sizeof(path)) != VFS_OK) {
            term_printf(C_RED "screenshot: %s: not a path" C_RESET "\n", argv[1]);
            return 2;
        }
    } else {
        gui_screenshot_name(path, sizeof(path));
    }
    char shown[VFS_PATH_MAX];
    nysh_display_path(path, shown, sizeof(shown));
    if (gui_active()) {
        /* The desktop grabs it, between two frames, and says when it is saved. */
        gui_request(GUI_REQ_SCREENSHOT, 0, path, NULL);
        term_printf(C_GREY "the desktop saves it to " C_RESET "%s\n", shown);
        return 0;
    }
    const int r = gui_screenshot_now(path);
    if (r != VFS_OK) {
        term_printf(C_RED "screenshot: %s" C_RESET "\n", vfs_strerror(r));
        return 1;
    }
    term_printf(C_GREEN G_CHECK C_RESET " saved %s\n", shown);
    return 0;
}

static int cmd_comet(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "stats") != 0) {
        gui_request(GUI_REQ_OPEN, 0, "comet", NULL);
        return 0;
    }
    uint64_t  frames, p50, p99, max, late;
    const int alive = comet_frame_stats(&frames, &p50, &p99, &max, &late);
    if (frames == 0) {
        term_puts(C_GREY "no frames yet: open comet first" C_RESET "\n");
        return 1;
    }
    term_printf(C_BOLD "comet" C_RESET C_GREY " (%s): " C_RESET "%lu frames" C_GREY ", each against its 16 ms: "
                "median " C_RESET "%lu us" C_GREY ", p99 " C_RESET "%lu us" C_GREY ", worst " C_RESET "%lu us"
                C_GREY "; " C_RESET "%s%lu" C_RESET C_GREY " more than 1 ms off" C_RESET "\n",
                alive ? "running" : "closed", frames, p50 / 1000, p99 / 1000, max / 1000, late ? C_YELLOW : C_GREEN, late);
    return 0;
}

/* The desktop's frames since the last `fps`: how many, and how long each
 * took to compose and show. `fps reset` only starts counting again. */
static int cmd_fps(int argc, char **argv)
{
    if (!need_desktop("fps")) {
        return 1;
    }
    gui_frame_stats_t s;
    gui_frame_stats(&s, 1);
    if (argc > 1 && strcmp(argv[1], "reset") == 0) {
        return 0;
    }
    if (s.frames == 0) {
        term_printf(C_GREY "no frames in %lu ms: nothing changed on the screen" C_RESET "\n", s.span_ms);
        return 0;
    }
    term_printf(C_BOLD "%lu" C_RESET C_GREY " frames in " C_RESET "%lu ms" C_GREY ", %lu px each; a frame: mean "
                C_RESET "%u.%02u ms" C_GREY " (compose %u.%02u, present %u.%02u), median " C_RESET "%u.%02u"
                C_GREY ", p99 " C_RESET "%u.%02u" C_GREY ", worst " C_RESET "%u.%02u ms" C_RESET "\n",
                s.frames, s.span_ms, s.pixels / s.frames, s.mean_us / 1000, s.mean_us % 1000 / 10,
                s.compose_us / 1000, s.compose_us % 1000 / 10, s.present_us / 1000, s.present_us % 1000 / 10,
                s.p50_us / 1000, s.p50_us % 1000 / 10, s.p99_us / 1000, s.p99_us % 1000 / 10, s.max_us / 1000,
                s.max_us % 1000 / 10);
    return 0;
}

/* Every icon at every size it is drawn at, over the desktop, to look the
 * set over; a click or Escape puts it away. */
static int cmd_icons(int argc, char **argv)
{
    if (!need_desktop("icons")) {
        return 1;
    }
    gui_request(GUI_REQ_ICONS, !(argc > 1 && strcmp(argv[1], "off") == 0), NULL, NULL);
    return 0;
}

static int cmd_beep(int argc, char **argv)
{
    int hz = 880, ms = 200;
    if (argc > 1) {
        hz = 0;
        for (const char *c = argv[1]; *c >= '0' && *c <= '9'; c++) {
            hz = hz * 10 + (*c - '0');
        }
    }
    if (argc > 2) {
        ms = 0;
        for (const char *c = argv[2]; *c >= '0' && *c <= '9'; c++) {
            ms = ms * 10 + (*c - '0');
        }
    }
    if (!sound_available()) {
        term_puts(C_GREY "no sound card" C_RESET C_GREY " (QEMU: -device ich9-intel-hda -device hda-output)" C_RESET "\n");
        return 1;
    }
    sound_tone(hz, ms);
    return 0;
}

static int cmd_volume(int argc, char **argv)
{
    if (argc > 1) {
        int v = 0;
        for (const char *c = argv[1]; *c >= '0' && *c <= '9'; c++) {
            v = v * 10 + (*c - '0');
        }
        sound_set_volume(v);
        sound_play(SFX_CLICK);
    }
    term_printf("volume %d%%  " C_GREY "%s" C_RESET "\n", sound_volume(), sound_describe());
    return 0;
}

const command_t cmds_gui[] = {
    { "beep",      "[hz] [ms]",       "a tone, on the sound card",              "desktop", cmd_beep, NULL, 0 },
    { "comet",     "[stats]",         "the game; or how on time its frames are", "desktop", cmd_comet, NULL, 0 },
    { "volume",    "[percent]",       "how loud sounds are",                    "desktop", cmd_volume, NULL, 0 },
    { "icons",     "[off]",           "every icon at every size, over the desktop", "desktop", cmd_icons, NULL, 0 },
    { "fps",       "[reset]",         "the desktop's frames: how many, how long each took", "desktop", cmd_fps, NULL, 0 },
    { "screenshot", "[file.png]",    "the screen, as a PNG in ~/Pictures",     "desktop", cmd_screenshot, NULL, 0 },
    { "exit",      "",               "close this terminal window",             "desktop", cmd_exit, NULL, 0 },
    { "desktop",   "[on|off]",       "the desktop, or the terminal alone",     "desktop", cmd_desktop, NULL, 0 },
    { "open",      "app|path...",    "an app, a folder in Files, a file in Text", "desktop", cmd_open, complete_open, 0 },
    { "wallpaper", "[name]",         "list the wallpapers, or change it",      "desktop", cmd_wallpaper, complete_wallpaper, 0 },
    { "notify",    "title [text...]", "a notification, top right",             "desktop", cmd_notify, NULL, 0 },
};
const int cmds_gui_count = (int)(sizeof(cmds_gui) / sizeof(cmds_gui[0]));
