/* Every app the desktop knows, in one list: the launcher searches it, and
 * `open <name>` and gui_app_by_name() look in it. An app is added here, by
 * its app_t, and nowhere else; the rail keeps its own, shorter, list of the
 * ones pinned to it (desktop.c). */

#include "widgets.h"

#include <kernel/gui.h>

const app_t *const gui_apps[] = {
    &app_terminal, &app_web, &app_files, &app_code, &app_editor, &app_monitor, &app_settings, &app_calc, &app_weather,
    &app_music, &app_clock, &app_feeds, &app_viewer, &app_comet, &app_about, &app_claude, &app_store, &app_spotify,
};
const int gui_app_count = (int)(sizeof(gui_apps) / sizeof(gui_apps[0]));

const app_t *gui_app_by_name(const char *name)
{
    for (int i = 0; i < gui_app_count; i++) {
        const char *n = gui_apps[i]->name;
        /* Case-blind, and on the first word: "about" opens "About nyrf". */
        size_t k = 0;
        while (name[k] != '\0' && n[k] != '\0' && (name[k] | 0x20) == (n[k] | 0x20)) {
            k++;
        }
        if (name[k] == '\0' && (n[k] == '\0' || n[k] == ' ')) {
            return gui_apps[i];
        }
    }
    return NULL;
}
