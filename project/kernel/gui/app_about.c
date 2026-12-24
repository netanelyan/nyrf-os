/* About: what this machine is, and what is running on it. */

#include "widgets.h"

#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>

static void cpu_brand(char *out, size_t cap)
{
    uint32_t a, b, c, d;
    cpuid(0x80000000, &a, &b, &c, &d);
    if (a < 0x80000004) {
        ksnprintf(out, cap, "x86-64 processor");
        return;
    }
    uint32_t words[13];
    for (uint32_t i = 0; i < 3; i++) {
        cpuid(0x80000002 + i, &words[4 * i], &words[4 * i + 1], &words[4 * i + 2], &words[4 * i + 3]);
    }
    words[12]        = 0;
    const char *name = (const char *)words;
    while (*name == ' ') {
        name++;
    }
    ksnprintf(out, cap, "%s", name);
}

static void row(canvas_t *c, int y, const char *label, const char *value, int w)
{
    text_draw_right(c, face_regular, 13, w / 2 - 8, y, GFX_RGB(UI_TEXT3), label);
    text_draw_ex(c, face_regular, 13, w / 2 + 8, y, GFX_RGB(UI_TEXT), value, 0, w / 2 - 36);
}

static void a_draw(window_t *w, canvas_t *c)
{
    const int cw = w->content->w;
    gfx_gradient(c, 0, 0, cw, w->content->h, GFX_RGB(UI_BAR), GFX_RGB(UI_WINDOW));
    icon_draw(c, ICON_ABOUT, (cw - 92) / 2, 26, 92);
    text_draw_centered(c, face_bold, 26, cw / 2, 158, GFX_RGB(UI_TEXT), "nyrf OS");
    text_draw_centered(c, face_regular, 13, cw / 2, 182, GFX_RGB(UI_TEXT2), "POC 2  \xC2\xB7  x86-64  \xC2\xB7  built from scratch");

    char cpu[64], mem[48], disp[32], up[32], tasks[32];
    cpu_brand(cpu, sizeof(cpu));
    const uint64_t total = pmm_tracked_count() * 4096 / (1024 * 1024);
    const uint64_t used  = (pmm_tracked_count() - pmm_free_count()) * 4096 / (1024 * 1024);
    ksnprintf(mem, sizeof(mem), "%lu MB, %lu MB in use", total, used);
    int sw, sh;
    term_display_size(&sw, &sh);
    ksnprintf(disp, sizeof(disp), "%d \xC3\x97 %d", sw, sh);
    const uint64_t s = timer_now_ns() / 1000000000ULL;
    ksnprintf(up, sizeof(up), "%lu:%02lu:%02lu", s / 3600, s / 60 % 60, s % 60);
    task_info_t info[SCHED_SNAPSHOT_MAX];
    ksnprintf(tasks, sizeof(tasks), "%d, preemptive, 1000 Hz", sched_snapshot(info, SCHED_SNAPSHOT_MAX));

    gfx_fill(c, 40, 204, cw - 80, 1, GFX_RGB(UI_LINE));
    int y = 232;
    row(c, y, "Processor", cpu, cw);
    row(c, y += 24, "Memory", mem, cw);
    row(c, y += 24, "Display", disp, cw);
    row(c, y += 24, "Tasks", tasks, cw);
    row(c, y += 24, "Up", up, cw);
    row(c, y += 24, "Home", persist_available() ? "on disk, FAT32" : "in memory only", cw);
    text_draw_centered(c, face_regular, 12, cw / 2, w->content->h - 18, GFX_RGB(UI_TEXT3),
                       "Bootloader, kernel, shell and desktop: all our own.");
}

static void a_tick(window_t *w)
{
    gui_redraw(w); /* the uptime */
}

const app_t app_about = {
    .name = "About nyrf", .icon = ICON_ABOUT, .w = 460, .h = 424, .flags = APP_FIXED,
    .draw = a_draw, .tick = a_tick, .tick_ms = 1000,
};

const app_t *gui_app_by_name(const char *name)
{
    static const app_t *const all[] = { &app_terminal, &app_files, &app_monitor, &app_settings, &app_calc,
                                        &app_about, &app_editor, &app_comet, &app_viewer, &app_web, &app_weather, &app_music, &app_clock, &app_feeds };
    for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        const char *n = all[i]->name;
        /* Case-blind, and on the first word: "about" opens "About nyrf". */
        size_t k = 0;
        while (name[k] != '\0' && n[k] != '\0' && (name[k] | 0x20) == (n[k] | 0x20)) {
            k++;
        }
        if (name[k] == '\0' && (n[k] == '\0' || n[k] == ' ')) {
            return all[i];
        }
    }
    return NULL;
}
