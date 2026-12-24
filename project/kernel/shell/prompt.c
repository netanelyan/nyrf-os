/* Prompt themes - the oh-my-zsh part of nysh. See include/kernel/nysh.h.
 *
 * A theme fills in a prompt_t: an optional top part printed once, the part
 * left of the input, an optional right-hand part, and the compact form a
 * finished prompt is rewritten to when transient prompts are on. Everything
 * is built from the same information:
 *
 *   who and where   root@nyrf, and the working directory, with the home
 *                   directory as ~ and a long path cut to its last two parts
 *   how it went     the last command's exit status, and how long it took
 *                   when that was long enough to notice
 *   what is going   tasks, CPU load, the time
 *
 * Colours are palette indices throughout, so every theme follows the
 * terminal theme. */

#include <kernel/nysh.h>
#include <kernel/timer.h>
#include <kernel/fmt.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/theme.h>
#include <kernel/vfs.h>

const prompt_theme_info_t prompt_themes[] = {
    { "powerline", "segments joined by arrows: who, where, how it went" },
    { "round",     "the same segments, as rounded pills" },
    { "lean",      "two lines: details above, a bare " G_CHEVRON " to type at" },
    { "arrow",     G_ARROW "  and the path, the oh-my-zsh default look" },
    { "rainbow",   "slanted segments, every one a colour" },
    { "classic",   "root@nyrf:~$, as bash would have it" },
    { "minimal",   G_LAMBDA " and nothing else; details on the right" },
};
const int prompt_theme_count = (int)(sizeof(prompt_themes) / sizeof(prompt_themes[0]));

int prompt_theme_by_name(const char *name)
{
    for (int i = 0; i < prompt_theme_count; i++) {
        if (strcmp(prompt_themes[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

int prompt_width;

/* Only show durations someone would notice. */
#define SHOW_DURATION_NS 1000000000ULL

typedef struct {
    int      ok;
    int      status;
    int      slow;
    char     took[24];
    char     clock[16];
    char     cwd[48];
    int      tasks;
} info_t;

static void gather(info_t *in)
{
    in->status = nysh.last_status;
    in->ok     = in->status == 0;
    in->slow   = nysh.commands_run > 0 && nysh.last_duration_ns >= SHOW_DURATION_NS;
    ui_duration(in->took, sizeof(in->took), nysh.last_duration_ns);

    rtc_time_t t;
    timer_localtime(&t);
    ksnprintf(in->clock, sizeof(in->clock), "%02u:%02u:%02u", t.hour, t.minute, t.second);

    static task_info_t tasks[SCHED_SNAPSHOT_MAX];
    in->tasks = sched_snapshot(tasks, SCHED_SNAPSHOT_MAX);

    /* The directory, ~ for home; a long one as its last two parts. */
    char shown[VFS_PATH_MAX];
    nysh_display_path(nysh_cwd(), shown, sizeof(shown));
    if (strlen(shown) < sizeof(in->cwd)) {
        ksnprintf(in->cwd, sizeof(in->cwd), "%s", shown);
    } else {
        int slashes = 0;
        const char *tail = shown + strlen(shown);
        while (tail > shown && slashes < 2) {
            tail--;
            slashes += *tail == '/';
        }
        ksnprintf(in->cwd, sizeof(in->cwd), G_ELLIPSIS "%s", tail);
    }
}

static void finish(prompt_t *p)
{
    p->left_w      = ui_width(p->left);
    p->right_w     = ui_width(p->right);
    p->transient_w = ui_width(p->transient);
}

/* The transient form most themes share: a chevron coloured by status. */
static void chevron_transient(prompt_t *p, const info_t *in)
{
    ksnprintf(p->transient, sizeof(p->transient), "%s" G_CHEVRON C_RESET " ",
              in->ok ? C_BOLD C_GREEN : C_BOLD C_RED);
}

static void theme_segments(prompt_t *p, const info_t *in, int style)
{
    pl_t l;
    pl_init(&l, p->left, sizeof(p->left), style);
    pl_seg(&l, ANSI_BLUE, PL_AUTO, C_BOLD " " G_DIAMOND " root@nyrf " C_NOBOLD);
    pl_seg(&l, PL_SURFACE2, PL_FG, " " G_FOLDER " %s ", in->cwd);
    if (in->ok) {
        pl_seg(&l, ANSI_GREEN, PL_AUTO, " " G_CHECK " ");
    } else {
        pl_seg(&l, ANSI_RED, PL_AUTO, C_BOLD " " G_CROSS " %d " C_NOBOLD, in->status);
    }
    if (in->slow) {
        pl_seg(&l, ANSI_YELLOW, PL_AUTO, " %s ", in->took);
    }
    pl_end(&l);
    pl_text(&l, " ");

    pl_t r;
    pl_init(&r, p->right, sizeof(p->right), style);
    pl_rseg(&r, PL_SURFACE2, PL_FG, " " G_TRIGRAM " %d ", in->tasks);
    pl_rseg(&r, ANSI_CYAN, PL_AUTO, " %s ", in->clock);
    pl_rend(&r);

    chevron_transient(p, in);
}

static void theme_lean(prompt_t *p, const info_t *in)
{
    char   left[256], right[128];
    size_t n = (size_t)ksnprintf(left, sizeof(left), C_BOLD C_BLUE G_FOLDER " %s" C_RESET, in->cwd);
    if (!in->ok) {
        n += (size_t)ksnprintf(left + n, sizeof(left) - n, C_RED "  " G_CROSS " %d" C_RESET, in->status);
    }
    if (in->slow) {
        ksnprintf(left + n, sizeof(left) - n, C_YELLOW "  took %s" C_RESET, in->took);
    }
    ksnprintf(right, sizeof(right), C_GREY "%d tasks " G_MIDDOT " " C_RESET C_CYAN "%s" C_RESET,
              in->tasks, in->clock);

    /* The details line, its right part pushed against the edge with spaces:
     * the top part is printed once and never redrawn, so it cannot use the
     * cursor tricks the editing line does. */
    const int width = prompt_width > 0 ? prompt_width : term_cols();
    const int pad   = width - ui_width(left) - ui_width(right);
    n             = (size_t)ksnprintf(p->top, sizeof(p->top), "%s", left);
    for (int i = 0; i < pad && n + 1 < sizeof(p->top); i++) {
        p->top[n++] = ' ';
    }
    ksnprintf(p->top + n, sizeof(p->top) - n, "%s\n", right);

    ksnprintf(p->left, sizeof(p->left), "%s" G_CHEVRON C_RESET " ", in->ok ? C_GREEN : C_RED);
    chevron_transient(p, in);
}

static void theme_arrow(prompt_t *p, const info_t *in)
{
    ksnprintf(p->left, sizeof(p->left), "%s" G_ARROW "  " C_RESET C_BOLD C_CYAN "%s" C_RESET " ",
              in->ok ? C_BOLD C_GREEN : C_BOLD C_RED, in->cwd);
    if (in->slow) {
        ksnprintf(p->right, sizeof(p->right), C_YELLOW "%s" C_RESET, in->took);
    }
    ksnprintf(p->transient, sizeof(p->transient), "%s", p->left);
}

static void theme_rainbow(prompt_t *p, const info_t *in)
{
    pl_t l;
    pl_init(&l, p->left, sizeof(p->left), PL_SLANT);
    pl_seg(&l, ANSI_MAGENTA, PL_AUTO, " %s ", in->clock);
    pl_seg(&l, ANSI_BLUE, PL_AUTO, C_BOLD " root " C_NOBOLD);
    pl_seg(&l, ANSI_CYAN, PL_AUTO, " " G_FOLDER " %s ", in->cwd);
    if (in->ok) {
        pl_seg(&l, ANSI_GREEN, PL_AUTO, " " G_CHECK " ");
    } else {
        pl_seg(&l, ANSI_RED, PL_AUTO, " " G_CROSS " %d ", in->status);
    }
    if (in->slow) {
        pl_seg(&l, ANSI_YELLOW, PL_AUTO, " %s ", in->took);
    }
    pl_end(&l);
    pl_text(&l, " ");

    pl_t r;
    pl_init(&r, p->right, sizeof(p->right), PL_SLANT);
    pl_rseg(&r, PL_SURFACE2, PL_FG, " " G_TRIGRAM " %d ", in->tasks);
    pl_rend(&r);
    chevron_transient(p, in);
}

static void theme_classic(prompt_t *p, const info_t *in)
{
    /* The $ goes red after a failure. */
    ksnprintf(p->left, sizeof(p->left),
              C_BOLD C_GREEN "root@nyrf" C_RESET ":" C_BOLD C_BLUE "%s" C_RESET "%s$" C_RESET " ",
              in->cwd, in->ok ? "" : C_RED);
    ksnprintf(p->transient, sizeof(p->transient), "%s", p->left);
}

static void theme_minimal(prompt_t *p, const info_t *in)
{
    ksnprintf(p->left, sizeof(p->left), "%s" G_LAMBDA C_RESET " ", in->ok ? C_BOLD C_MAGENTA : C_BOLD C_RED);
    size_t n = 0;
    if (!in->ok) {
        n += (size_t)ksnprintf(p->right + n, sizeof(p->right) - n, C_RED G_CROSS " %d  " C_RESET, in->status);
    }
    if (in->slow) {
        n += (size_t)ksnprintf(p->right + n, sizeof(p->right) - n, C_YELLOW "%s  " C_RESET, in->took);
    }
    ksnprintf(p->right + n, sizeof(p->right) - n, C_GREY "%s" C_RESET, in->clock);
    ksnprintf(p->transient, sizeof(p->transient), "%s", p->left);
}

void prompt_build(prompt_t *p)
{
    info_t in;
    gather(&in);

    p->top[0]       = '\0';
    p->left[0]      = '\0';
    p->right[0]     = '\0';
    p->transient[0] = '\0';

    switch (nysh_prompt_theme) {
    case 1:  theme_segments(p, &in, PL_ROUND); break;
    case 2:  theme_lean(p, &in); break;
    case 3:  theme_arrow(p, &in); break;
    case 4:  theme_rainbow(p, &in); break;
    case 5:  theme_classic(p, &in); break;
    case 6:  theme_minimal(p, &in); break;
    default: theme_segments(p, &in, PL_ARROW); break;
    }
    finish(p);
}
