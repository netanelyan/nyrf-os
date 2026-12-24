/* About: what this machine is, and what is running on it - under nyrf's
 * mark, the nested diamond, with the name of the design language it is
 * drawn in: Facet (DESIGN.md). Everything is left-aligned, as Facet asks. */

#include "widgets.h"

#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>
#include <kernel/sysvol.h>
#include <kernel/version.h>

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
    text_draw(c, face_regular, 13, 32, y, GFX_RGB(UI_TEXT3), label);
    text_draw_ex(c, face_regular, 13, 132, y, GFX_RGB(UI_TEXT), value, 0, w - 132 - 28);
}

static void a_draw(window_t *w, canvas_t *c)
{
    const int cw = w->content->w;
    gfx_fill(c, 0, 0, cw, w->content->h, GFX_RGB(UI_WINDOW));
    /* The mark on an ink-2 band, its one bright edge under it. */
    gfx_fill(c, 0, 0, cw, 132, GFX_RGB(UI_BAR));
    gfx_fill(c, 0, 131, cw, 1, GFX_RGB(UI_LINE));
    gfx_fill(c, 32, 130, 64, 2, GFX_RGB(ui_accent));
    icon_logo(c, 32, 30, 64, GFX_RGB(ui_accent));
    text_draw(c, face_bold, 28, 120, 64, GFX_RGB(UI_TEXT), "nyrf OS");
    text_draw(c, face_regular, 13, 120, 88, GFX_RGB(UI_TEXT2), "POC 2  \xC2\xB7  x86-64  \xC2\xB7  built from scratch");
    gfx_diamond(c, 124, 107, 3, GFX_RGB(UI_FACET2));
    text_draw(c, face_regular, 12, 134, 111, GFX_RGB(UI_TEXT3), "Drawn in Facet: chamfers and diamonds, nyrf's own");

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

    text_draw(c, face_bold, 11, 32, 166, GFX_RGB(UI_TEXT3), "THIS MACHINE");
    int y = 196;
    row(c, y, "Processor", cpu, cw);
    row(c, y += 24, "Memory", mem, cw);
    row(c, y += 24, "Display", disp, cw);
    row(c, y += 24, "Tasks", tasks, cw);
    row(c, y += 24, "Up", up, cw);
    row(c, y += 24, "Home", persist_available() ? "on disk, FAT32" : "in memory only", cw);
    char ver[64];
    if (sysvol_installed()) {
        ksnprintf(ver, sizeof(ver), "%s, installed (slot %c)", nyrf_version, sysvol_slot());
    } else {
        ksnprintf(ver, sizeof(ver), "%s, development build", nyrf_version);
    }
    row(c, y += 24, "Version", ver, cw);
    text_draw(c, face_regular, 12, 32, w->content->h - 22, GFX_RGB(UI_TEXT3),
              "Bootloader, kernel, shell and desktop: all our own.");
}

static void a_tick(window_t *w)
{
    gui_redraw(w); /* the uptime */
}

const app_t app_about = {
    .name = "About nyrf", .icon = ICON_ABOUT, .w = 460, .h = 448, .flags = APP_FIXED,
    .draw = a_draw, .tick = a_tick, .tick_ms = 1000,
};
