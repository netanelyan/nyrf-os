/* The machine: time, memory, the CPU, and the fetch screen. */

#include <kernel/nysh.h>
#include <kernel/timer.h>
#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/pmm.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/usb.h>
#include <kernel/vfs.h>
#include <kernel/smp.h>

/* -- CPUID ------------------------------------------------------------------- */

/* The vendor ("GenuineIntel") and, where the CPU has one, the brand string
 * it reports in leaves 0x80000002-4, leading spaces trimmed. */
static void cpu_names(char vendor[13], char brand[49])
{
    uint32_t a, b, c, d;
    cpuid(0, &a, &b, &c, &d);
    memcpy(vendor, &b, 4);
    memcpy(vendor + 4, &d, 4);
    memcpy(vendor + 8, &c, 4);
    vendor[12] = '\0';

    brand[0] = '\0';
    cpuid(0x80000000, &a, &b, &c, &d);
    if (a >= 0x80000004) {
        uint32_t words[12];
        for (uint32_t i = 0; i < 3; i++) {
            cpuid(0x80000002 + i, &words[4 * i], &words[4 * i + 1], &words[4 * i + 2], &words[4 * i + 3]);
        }
        memcpy(brand, words, 48);
        brand[48] = '\0';
        int s = 0;
        while (brand[s] == ' ') {
            s++;
        }
        memmove(brand, brand + s, 49 - (size_t)s);
    }
}

/* -- commands ------------------------------------------------------------------ */

static int cmd_uptime(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const uint64_t ns    = timer_now_ns();
    const uint64_t secs  = ns / 1000000000ULL;
    const uint64_t ticks = timer_ticks();
    const uint64_t idle  = sched_idle_ticks();
    term_printf(C_BOLD "up %lu:%02lu:%02lu" C_RESET C_GREY ".%03lu " G_MIDDOT " %lu ticks at %d Hz " G_MIDDOT
                " %lu switches " G_MIDDOT " cpu busy %lu%% since boot" C_RESET "\n",
                secs / 3600, (secs / 60) % 60, secs % 60, (ns / 1000000) % 1000, ticks, TIMER_HZ,
                sched_switch_count(), ticks ? 100 - idle * 100 / ticks : 0);
    return 0;
}

static const char *const month_names[] = { "January", "February", "March",     "April",   "May",      "June",
                                           "July",    "August",   "September", "October", "November", "December" };

static int cmd_date(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    rtc_time_t t;
    timer_localtime(&t);
    char zone[16];
    timer_zone_name(timer_zone(), zone, sizeof(zone));
    term_printf(C_BOLD "%02u:%02u:%02u" C_RESET "  %u %s %u " C_GREY "%s" C_RESET "\n", t.hour, t.minute,
                t.second, t.day, month_names[(t.month + 11) % 12], t.year, zone);
    return 0;
}

static int cmd_timezone(int argc, char **argv)
{
    char zone[16];
    if (argc >= 2) {
        int m;
        if (!timer_zone_parse(argv[1], &m)) {
            term_printf(C_RED "timezone: %s: not a zone" C_RESET C_GREY "   e.g. UTC+2, UTC-5, UTC+5:30, UTC" C_RESET "\n",
                        argv[1]);
            return 2;
        }
        timer_set_zone(m);
        if (timer_zone_save() != VFS_OK) {
            term_puts(C_RED "timezone: could not keep it in ~/.config/timezone" C_RESET "\n");
        }
    }
    timer_zone_name(timer_zone(), zone, sizeof(zone));
    rtc_time_t t;
    timer_localtime(&t);
    term_printf(C_BOLD "%s" C_RESET "  " C_GREY "it is %02u:%02u here; daylight saving is not followed" C_RESET "\n", zone,
                t.hour, t.minute);
    return 0;
}

static int cmd_clock(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const timer_info_t *ci = timer_info();
    char lines[6][192];

    ksnprintf(lines[0], sizeof(lines[0]), C_GREY "reference  " C_RESET C_BOLD "%s" C_RESET " %lu.%03lu MHz",
              ci->source, ci->source_hz / 1000000, (ci->source_hz / 1000) % 1000);
    ksnprintf(lines[1], sizeof(lines[1]), C_GREY "TSC        " C_RESET C_BOLD "%lu.%03lu MHz" C_RESET C_GREY
              "   median of %d windows of %d ms, spread %lu ppm" C_RESET,
              ci->tsc_hz / 1000000, (ci->tsc_hz / 1000) % 1000, TIMER_CALIBRATION_RUNS, TIMER_CALIBRATION_MS,
              (uint64_t)((ci->tsc_max_hz - ci->tsc_min_hz) * 1000000ULL / ci->tsc_hz));
    ksnprintf(lines[2], sizeof(lines[2]), C_GREY "LAPIC      " C_RESET C_BOLD "%lu.%03lu MHz" C_RESET C_GREY
              "   undivided, spread %lu ppm" C_RESET,
              ci->lapic_hz / 1000000, (ci->lapic_hz / 1000) % 1000,
              (uint64_t)((ci->lapic_max_hz - ci->lapic_min_hz) * 1000000ULL / ci->lapic_hz));
    ksnprintf(lines[3], sizeof(lines[3]), C_GREY "tick       " C_RESET C_BOLD "%d Hz" C_RESET C_GREY
              "   %u LAPIC counts " G_MIDDOT " %lu TSC cycles" C_RESET,
              TIMER_HZ, ci->lapic_count, ci->tick_cycles);
    ksnprintf(lines[4], sizeof(lines[4]), C_GREY "ticks      " C_RESET "%lu" C_GREY " since start, " C_RESET
              "%lu" C_GREY " taken, " C_RESET "%lu" C_GREY " caught up" C_RESET, timer_ticks(),
              timer_delivered_ticks(), timer_caught_up_ticks());
    ksnprintf(lines[5], sizeof(lines[5]), C_GREY "booted     " C_RESET "%04u-%02u-%02u %02u:%02u:%02u" C_GREY
              " UTC, by the RTC" C_RESET, ci->boot_rtc.year, ci->boot_rtc.month, ci->boot_rtc.day,
              ci->boot_rtc.hour, ci->boot_rtc.minute, ci->boot_rtc.second);

    const char *l[6] = { lines[0], lines[1], lines[2], lines[3], lines[4], lines[5] };
    term_puts("\n");
    ui_box("clock", l, 6, 0, C_CYAN);
    term_puts("\n");
    return 0;
}

static int cmd_mem(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const uint64_t total = pmm_tracked_count(), free_pages = pmm_free_count(), used = total - free_pages;
    char   bar[512];
    size_t bl = 0;
    bar[0]    = '\0';
    ui_bar(bar, sizeof(bar), &bl, (unsigned)(used * 1000 / (total ? total : 1)), 40, C_BLUE);
    term_printf("  %s  " C_BOLD "%lu MiB" C_RESET C_GREY " used of %lu MiB " G_MIDDOT " %lu pages free" C_RESET "\n",
                bar, used >> 8, total >> 8, free_pages);
    return 0;
}

/* Each CPU, and what it did over a quarter of a second: CPU 0 by the ticks
 * idle was not charged, the workers by the time they spent in programs. */
static int cmd_cpus(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const int n = smp_cpus();
    uint64_t  before[SMP_MAX_CPUS] = { 0 }, after[SMP_MAX_CPUS] = { 0 };
    char      name[SMP_MAX_CPUS][16];
    const uint64_t idle0 = sched_idle_ticks(), tick0 = timer_ticks(), tsc0 = rdtsc();
    for (int c = 1; c < n; c++) {
        sched_cpu_info(c, &before[c], name[c], sizeof(name[c]));
    }
    sched_sleep(timer_ms_to_ticks(250));
    const uint64_t idle1 = sched_idle_ticks(), tick1 = timer_ticks(), tsc1 = rdtsc();
    for (int c = 1; c < n; c++) {
        sched_cpu_info(c, &after[c], name[c], sizeof(name[c]));
    }
    const uint64_t ticks = tick1 > tick0 ? tick1 - tick0 : 1, cycles = tsc1 > tsc0 ? tsc1 - tsc0 : 1;
    for (int c = 0; c < n; c++) {
        uint64_t permille = 0;
        if (c == 0) {
            const uint64_t idle = idle1 - idle0;
            permille            = idle >= ticks ? 0 : (ticks - idle) * 1000 / ticks;
        } else {
            permille = (after[c] - before[c]) * 1000 / cycles;
        }
        permille = permille > 1000 ? 1000 : permille;
        char   bar[512];
        size_t bl = 0;
        bar[0]    = '\0';
        ui_bar(bar, sizeof(bar), &bl, (unsigned)permille, 20, c == 0 ? C_BLUE : C_GREEN);
        term_printf("  " C_BOLD "cpu %d" C_RESET "  %s %3u%%  " C_GREY "%s" C_RESET "\n", c, bar,
                    (unsigned)(permille / 10),
                    c == 0              ? "the kernel: its tasks, interrupts and system calls"
                    : name[c][0] != '\0' ? name[c]
                                        : "idle, waiting for a program");
    }
    if (n == 1) {
        term_puts(C_GREY "  one CPU: programs share it with the kernel" C_RESET "\n");
    }
    return 0;
}

static int cmd_usb(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    usb_info_t d[8];
    const int  n = usb_list(d, 8);
    if (n < 0) {
        term_puts(C_GREY "no USB controller (xHCI) on this machine" C_RESET "\n");
        return 1;
    }
    term_printf(C_BOLD "xHCI" C_RESET C_GREY " %d ports" C_RESET "\n", usb_ports());
    if (n == 0) {
        term_puts(C_GREY "  no keyboard, mouse or tablet plugged in" C_RESET "\n");
    }
    for (int i = 0; i < n; i++) {
        const char *speed = d[i].speed == 1 ? "12 Mb/s" : d[i].speed == 2 ? "1.5 Mb/s" : d[i].speed == 3 ? "480 Mb/s" : "5 Gb/s";
        term_printf("  port %-3d %-9s %-26s " C_GREY "%04x:%04x %s" C_RESET "\n", d[i].port, d[i].kind,
                    d[i].name[0] ? d[i].name : "-", d[i].vendor, d[i].product, speed);
    }
    return 0;
}

static int cmd_cpu(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char     vendor[13], brand[49];
    uint32_t a, b, c, d;
    cpu_names(vendor, brand);
    cpuid(1, &a, &b, &c, &d);

    const unsigned family = ((a >> 8) & 0xF) + (((a >> 8) & 0xF) == 0xF ? ((a >> 20) & 0xFF) : 0);
    const unsigned model  = ((a >> 4) & 0xF) | ((((a >> 8) & 0xF) >= 6) ? ((a >> 12) & 0xF0) : 0);

    term_printf("  " C_GREY "brand    " C_RESET C_BOLD "%s" C_RESET "\n", brand[0] ? brand : "(none reported)");
    term_printf("  " C_GREY "vendor   " C_RESET "%s" C_GREY "   family %u, model %u, stepping %u" C_RESET "\n",
                vendor, family, model, a & 0xF);
    term_printf("  " C_GREY "measured " C_RESET "%lu MHz" C_GREY " by the TSC" C_RESET "\n",
                timer_info()->tsc_hz / 1000000);

    static const struct { int reg; int bit; const char *name; } features[] = {
        { 3, 4, "tsc" },   { 3, 9, "apic" },  { 3, 25, "sse" },   { 3, 26, "sse2" },  { 2, 0, "sse3" },
        { 2, 19, "sse4.1" }, { 2, 20, "sse4.2" }, { 2, 21, "x2apic" }, { 2, 24, "tsc-deadline" },
        { 2, 28, "avx" },  { 2, 31, "hypervisor" },
    };
    term_puts("  " C_GREY "features " C_RESET);
    for (unsigned i = 0; i < sizeof(features) / sizeof(features[0]); i++) {
        const uint32_t r  = features[i].reg == 3 ? d : c;
        const int      on = (r >> features[i].bit) & 1;
        term_printf("%s%s" C_RESET " ", on ? C_GREEN : C_GREY C_DIM, features[i].name);
    }
    term_puts("\n");
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    term_puts(C_YELLOW G_BOLT C_RESET " rebooting\n");
    term_flush();
    power_reboot(); /* saves the home directory first */
    return 1;
}

static int cmd_shutdown(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    term_puts(C_GREY "saving, and switching off" C_RESET "\n");
    term_flush();
    power_off();
    term_puts(C_RED "shutdown: the machine did not switch off" C_RESET "\n");
    return 1;
}

/* -- fetch: the screenshot command --------------------------------------------- */

static int cmd_fetch(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const theme_t      *t  = term_theme();
    const timer_info_t *ci = timer_info();
    char vendor[13], brand[49];
    cpu_names(vendor, brand);

    task_info_t tasks[SCHED_SNAPSHOT_MAX];
    const int   ntasks = sched_snapshot(tasks, SCHED_SNAPSHOT_MAX);
    const uint64_t secs = timer_now_ns() / 1000000000ULL;
    const uint64_t total = pmm_tracked_count(), used = total - pmm_free_count();
    int sw, sh;
    term_display_size(&sw, &sh);

    char l[14][192];
    int  n = 0;
    ksnprintf(l[n++], sizeof(l[0]), C_BOLD C_CYAN "root" C_RESET "@" C_BOLD C_MAGENTA "nyrf" C_RESET);
    ksnprintf(l[n++], sizeof(l[0]), C_GREY G_H G_H G_H G_H G_H G_H G_H G_H G_H C_RESET);
    ksnprintf(l[n++], sizeof(l[0]), C_BOLD C_CYAN "OS      " C_RESET "nyrf OS POC 2 x86_64");
    ksnprintf(l[n++], sizeof(l[0]), C_BOLD C_CYAN "Kernel  " C_RESET "nyrf, %d priorities, %d Hz tick",
              SCHED_PRIORITIES, TIMER_HZ);
    ksnprintf(l[n++], sizeof(l[0]), C_BOLD C_CYAN "Uptime  " C_RESET "%lu min %lu s", secs / 60, secs % 60);
    ksnprintf(l[n++], sizeof(l[0]), C_BOLD C_CYAN "Shell   " C_RESET "nysh " NYSH_VERSION " + oh-my-nysh (%s)",
              prompt_themes[nysh_prompt_theme].name);
    ksnprintf(l[n++], sizeof(l[0]), C_BOLD C_CYAN "Terminal" C_RESET " %s, Spleen %s, %d" G_TIMES "%d", t->name,
              term_font_name(), term_cols(), term_rows());
    ksnprintf(l[n++], sizeof(l[0]), C_BOLD C_CYAN "Display " C_RESET "%d" G_TIMES "%d framebuffer", sw, sh);
    ksnprintf(l[n++], sizeof(l[0]), C_BOLD C_CYAN "CPU     " C_RESET "%.40s" C_GREY " x%d" C_RESET,
              brand[0] ? brand : vendor, smp_cpus());
    ksnprintf(l[n++], sizeof(l[0]), C_BOLD C_CYAN "Clock   " C_RESET "%s " G_RIGHTARROW " TSC %lu MHz",
              ci->source, ci->tsc_hz / 1000000);
    ksnprintf(l[n++], sizeof(l[0]), C_BOLD C_CYAN "Memory  " C_RESET "%lu MiB / %lu MiB", used >> 8, total >> 8);
    ksnprintf(l[n++], sizeof(l[0]), C_BOLD C_CYAN "Tasks   " C_RESET "%d", ntasks);
    l[n][0] = '\0';
    n++;
    /* The palette, as the classic row of blocks. */
    size_t len = 0;
    l[n][0]    = '\0';
    for (int i = 0; i < 8; i++) {
        len += (size_t)ksnprintf(l[n] + len, sizeof(l[0]) - len, "\x1b[48;5;%dm   ", i + 8);
    }
    ksnprintf(l[n] + len, sizeof(l[0]) - len, C_RESET);
    n++;

    const char *side[14];
    for (int i = 0; i < n; i++) {
        side[i] = l[i];
    }
    term_puts("\n");
    /* The logo at twice size, 46 x 14 pixels in 7 rows, with the info lines
     * beside it - at its own size, if the terminal is too narrow for that. */
    int widest = 0;
    for (int i = 0; i < n; i++) {
        widest = ui_width(side[i]) > widest ? ui_width(side[i]) : widest;
    }
    const int scale = 2 + 2 * 23 + 3 + widest < term_cols() ? 2 : 1;
    ui_pixels(nysh_logo, nysh_logo_rows, scale, t->ansi[ANSI_CYAN], t->ansi[ANSI_MAGENTA], 2, side, n);
    term_puts("\n");
    return 0;
}

/* -- cal ---------------------------------------------------------------------- */

static int day_of_week(int y, int m, int d)
{
    /* Sakamoto's method: 0 = Sunday. */
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) {
        y--;
    }
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

static int days_in_month(int y, int m)
{
    static const int days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    const int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    return days[m - 1] + (m == 2 && leap);
}

static int cmd_cal(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    rtc_time_t now;
    timer_localtime(&now);
    const int y = now.year, m = now.month;

    char title[40];
    ksnprintf(title, sizeof(title), "%s %d", month_names[m - 1], y);
    term_printf("\n  " C_BOLD "%*s%s" C_RESET "\n", (20 - (int)strlen(title)) / 2, "", title);
    term_puts("  " C_GREY "Su Mo Tu We Th Fr Sa" C_RESET "\n  ");

    const int first = day_of_week(y, m, 1);
    for (int i = 0; i < first; i++) {
        term_puts("   ");
    }
    for (int d = 1; d <= days_in_month(y, m); d++) {
        const int dow = (first + d - 1) % 7;
        if (d == now.day) {
            term_printf("\x1b[7;1m%2d" C_RESET " ", d);
        } else if (dow == 5 || dow == 6) {
            term_printf(C_CYAN "%2d" C_RESET " ", d); /* Friday and Saturday: the weekend here */
        } else {
            term_printf("%2d ", d);
        }
        if (dow == 6 && d != days_in_month(y, m)) {
            term_puts("\n  ");
        }
    }
    term_puts("\n\n");
    return 0;
}

const command_t cmds_system[] = {
    { "fetch",  "",  "the system at a glance, with the logo",     "system", cmd_fetch, NULL, 0 },
    { "uptime", "",  "time since boot, ticks, switches, load",     "system", cmd_uptime, NULL, 0 },
    { "date",   "",  "the wall clock (RTC at boot + uptime)",      "system", cmd_date, NULL, 0 },
    { "cal",    "",  "this month, today marked",                   "system", cmd_cal, NULL, 0 },
    { "timezone", "[UTC+2]", "the time zone shown, kept in ~/.config/timezone", "system", cmd_timezone, NULL, 0 },
    { "clock",  "",  "time sources and calibration",               "system", cmd_clock, NULL, 0 },
    { "cpu",    "",  "what CPUID says, and the measured clock",    "system", cmd_cpu, NULL, 0 },
    { "mem",    "",  "physical memory in use",                     "system", cmd_mem, NULL, 0 },
    { "usb",    "",  "the USB keyboards and mice plugged in",      "system", cmd_usb, NULL, 0 },
    { "cpus",   "",  "every CPU, and what it is running",          "system", cmd_cpus, NULL, 0 },
    { "reboot", "",  "reset the machine",                          "system", cmd_reboot, NULL, 0 },
    { "shutdown", "", "switch the machine off",                    "system", cmd_shutdown, NULL, 0 },
};
const int cmds_system_count = (int)(sizeof(cmds_system) / sizeof(cmds_system[0]));
