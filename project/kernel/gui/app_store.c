/* Store: what there is for nyrf, to find, install, open and remove - the
 * packages of every source (kernel/lib/pkg.c), and the apps built into
 * nyrf itself, so that this is where Claude and Spotify are found too.
 *
 * Discover opens with a carousel - Claude, Spotify, a game - then nyrf's
 * own apps and the packages by category, as cards. Each has a page of its
 * own: its icon, what it is, Install, Open, Update and Remove with a bar
 * that fills as it downloads and unpacks, its description, and the
 * details. Installed lists what is installed, with Update all when the
 * indexes have newer; Sources is where packages come from. A built-in
 * app's page says what it needs - an API key for Claude; Spotify Premium
 * and a device to play on for Spotify.
 *
 * The packages that come with nyrf (pkg.h: PKG_BUILTIN) are a source of
 * their own, always there, so Discover is never empty: with no network,
 * or a source that is not there, the page says so in words - "You're
 * offline", "No catalogue online yet" - above what came with nyrf, and
 * Sources says the same of each source.
 *
 * Downloading and unpacking happen on a task of its own, one at a time;
 * the window reads its progress every tick. Icons of packages not yet
 * installed come with the index, kept under ~/.local/var/pkg/icons, and
 * are made desktop icons (icon_register) as they are read. Programs made
 * for the terminal open in a new terminal; others start as the
 * launcher's do. */

#include "markdown.h"
#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/net.h>
#include <kernel/pkg.h>
#include <kernel/png.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

#define SIDEBAR_W 220
#define HITS_MAX  256
#define CARD_H    96
#define CAROUSEL  3

/* -- what there is ------------------------------------------------------------------------- */

static const struct {
    const char *name, *summary, *about, *needs;
    uint32_t    hue;
} builtins[] = {
    { "Claude", "Chat with Claude, Anthropic's AI",
      "Ask anything and the answer streams in as Claude writes it, laid out from its Markdown: headings, lists, "
      "tables, and code you can copy. Attach text files and pictures, give a chat its own instructions, choose "
      "the model - Opus 5.5, Sonnet 5.5, Haiku 4.5 or Fable 5.1 - and how hard it thinks. Chats are kept on the "
      "home disk.",
      "Your Anthropic account, connected with an API key: pasted in, or brought on the USB stick as "
      "claude-key.txt. Use is billed in the Console; a claude.ai Pro or Max plan signs in only in Anthropic's "
      "own apps.",
      0xd97757 },
    { "Spotify", "Your music, from your phone, computer or speaker",
      "A remote for Spotify Connect: see what is playing on any of your devices, with its cover, and play, pause, "
      "skip, seek, shuffle and turn it up; browse your playlists and Liked Songs, search, and queue what comes "
      "next. What is playing shows in the top bar.",
      "Spotify Premium, and Spotify open on a phone, a computer or a speaker to play on. Spotify's music is "
      "protected, so nyrf cannot play it itself: it tells another device what to play. You sign in once with "
      "tools/spotify-login.py, on any computer.",
      0x1ed760 },
    { "Code", "An editor for code, with Claude beside it",
      "Files in a tree, tabs, syntax colours, and Claude in a panel to ask about what is open.", NULL, 0x5aa9ff },
    { "Web", "The web, in tabs", "A browser of nyrf's own: HTML and CSS laid out by its own engine, over TLS 1.3.",
      NULL, 0x2a63e6 },
    { "Music", "Your WAV and FLAC files", "The songs in ~/Music and ~/Downloads, played through the sound card.",
      NULL, 0xff5f8f },
    { "Feeds", "The sites you follow, in one list", "RSS and Atom feeds, newest first; a click opens the story in Web.",
      NULL, 0xffa24a },
    { "Weather", "Now, the next hours and the week", "From Open-Meteo, with no account; the window is the colour of the sky.",
      NULL, 0x5cb8ff },
    { "Files", "Your files and folders", "Places, a grid or a list, drag and drop, a Trash.", NULL, 0x6ab4ff },
};
#define BUILTINS ((int)(sizeof(builtins) / sizeof(builtins[0])))

static const char *const categories[] = { "Games", "Developer tools", "Utilities", "Internet" };
#define CATEGORIES 4

enum { P_DISCOVER, P_GAMES, P_DEV, P_UTIL, P_NET, P_INSTALLED, P_BUILTIN, P_SOURCES, P_PAGES };
static const struct {
    const char *label;
    int         icon;
} pages[P_PAGES] = { { "Discover", ICON_STORE }, { "Games", ICON_COMET }, { "Developer tools", ICON_CODE },
                     { "Utilities", ICON_CALC }, { "Internet", ICON_WEB }, { "Installed", ICON_FOLDER },
                     { "Built into nyrf", ICON_ABOUT }, { "Sources", ICON_SETTINGS } };

/* -- a job, on a task of its own -------------------------------------------------------------------- */

enum { J_UPDATE, J_INSTALL, J_REMOVE, J_UPGRADE };

typedef struct {
    volatile int      done, orphan, cancel;
    int               kind;
    char              name[48];
    char              current[48]; /* the package it is at, upgrading several */
    volatile int      phase;
    volatile uint64_t got, total;
    volatile int      stage;   /* updating: 1 once what came with nyrf is ready to show */
    int               e, worked;
    int               offline; /* no network to ask */
    int               missing; /* sources not there: 404 */
    int               local;   /* installing from the built-in source: no network needed */
    char              error[192], result[160];
} job_t;

/* Each source's last answer, for Sources: "" when it worked. */
static char src_said[PKG_SOURCES_MAX][96];
static int  src_known;

static void on_progress(void *ctx, const char *name, int phase, uint64_t done, uint64_t total)
{
    job_t *j = ctx;
    ksnprintf(j->current, sizeof(j->current), "%s", name);
    j->phase = phase;
    j->got   = done;
    j->total = total;
}

static void on_source(void *ctx, const char *source, int index, int total, int packages, const char *error)
{
    job_t *j = ctx;
    (void)total;
    if (error == NULL || packages > 0) {
        j->worked++;
        if (index < PKG_SOURCES_MAX) {
            src_said[index][0] = '\0';
        }
    } else {
        ksnprintf(j->error, sizeof(j->error), "%s: %s", source, error);
        j->missing += strstr(error, "404") != NULL;
        if (index < PKG_SOURCES_MAX) {
            ksnprintf(src_said[index], sizeof(src_said[index]), "%s",
                      strstr(error, "404") != NULL ? "Not online yet: nothing at this address" : error);
        }
    }
    src_known = 1;
}

static void job_main(void *arg)
{
    job_t   *j  = arg;
    pkg_op_t op = { .progress = on_progress, .ctx = j, .cancel = &j->cancel };
    if (j->kind == J_UPDATE) {
        /* What came with nyrf first: its icons are on this computer. */
        pkg_fetch_icons();
        j->stage = 1;
    }
    /* Opened as nyrf starts, the Store can be quicker than DHCP - but with
     * no network card at all there is nothing to wait for. */
    net_info_t ni;
    net_info(&ni);
    if (!ni.up && ni.card && j->kind != J_REMOVE && !j->local) {
        net_wait_up(15000);
        net_info(&ni);
    }
    switch (j->kind) {
    case J_UPDATE:
        if (!ni.up) {
            j->offline = 1;
            j->e       = -1;
            break;
        }
        pkg_update(on_source, j);
        pkg_fetch_icons();
        j->e = j->worked > 0 ? 0 : -1;
        break;
    case J_INSTALL: j->e = pkg_install(j->name, &op); break;
    case J_REMOVE: j->e = pkg_remove(j->name, &op); break;
    case J_UPGRADE: j->e = pkg_upgrade_all(&op) < 0 ? -1 : 0; break;
    default: break;
    }
    if (j->kind != J_UPDATE) {
        ksnprintf(j->error, sizeof(j->error), "%s", op.error);
        ksnprintf(j->result, sizeof(j->result), "%s", op.done);
    }
    sched_preempt_disable();
    if (j->orphan) {
        sched_preempt_enable();
        kfree(j);
    } else {
        j->done = 1;
        sched_preempt_enable();
    }
    sched_exit();
}

/* -- the window --------------------------------------------------------------------------------------- */

enum {
    K_NONE, K_PAGE, K_CARD, K_BUILTIN, K_GET, K_OPEN, K_REMOVE, K_UPDATE, K_UPDATE_ALL, K_BACK, K_DOT, K_PREV, K_NEXT,
    K_SRC_X, K_SRC_ADD, K_REFRESH, K_SEARCH, K_SRC_FIELD, K_HERO
};

typedef struct {
    rect_t r;
    int    kind, index;
} hit_t;

typedef struct {
    pkg_list_t  avail, inst;
    int        *icon;   /* each of avail's packages' desktop icon, 0 for none */
    int         nicon;
    int         page, scroll;
    int         detail;  /* a package (>= 0), a built-in (-2 - i), or -1 for none */
    textfield_t search, source;
    int         focus;   /* 0 none, 1 search, 2 the source field */
    job_t      *job;
    char        status[200];
    int         status_bad;
    uint64_t    status_ms;
    int         hero;    /* the carousel's card */
    uint64_t    hero_ms;
    hit_t       hits[HITS_MAX];
    int         nhits, hover, hover_i;
    int         content_h;
    int         online; /* ON_*: what the last refresh found */
    int         staged; /* the built-in packages shown, while a refresh goes on */
} st_t;

enum { ON_UNKNOWN, ON_OK, ON_OFFLINE, ON_MISSING, ON_UNREACHABLE };

static st_t *S(const window_t *w)
{
    return (st_t *)w->priv;
}

static uint64_t now_ms(void)
{
    return timer_now_ns() / 1000000;
}

static void hit_add(st_t *s, rect_t r, int kind, int index)
{
    if (s->nhits < HITS_MAX) {
        s->hits[s->nhits++] = (hit_t){ r, kind, index };
    }
}

static int is_hover(const st_t *s, int kind, int index)
{
    return s->hover == kind && s->hover_i == index;
}

static const char *title_of(const pkg_info_t *p)
{
    return p->title[0] != '\0' ? p->title : p->name;
}

/* What is installed of a package: its record, or NULL. */
static const pkg_info_t *installed(const st_t *s, const char *name)
{
    return pkg_find(&s->inst, name);
}

static int has_update(const st_t *s, int i)
{
    const pkg_info_t *in = installed(s, s->avail.p[i].name);
    return in != NULL && pkg_version_cmp(s->avail.p[i].version, in->version) > 0;
}

static int updates(const st_t *s)
{
    int n = 0;
    for (int i = 0; i < s->avail.n; i++) {
        n += has_update(s, i);
    }
    return n;
}

static int builtin_there(int i)
{
    return gui_app_by_name(builtins[i].name) != NULL;
}

/* A PNG on disk as a desktop icon: its id, or 0. */
static int icon_from(const char *path)
{
    const int known = icon_find(path);
    if (known > 0) {
        return known;
    }
    char    *data;
    uint64_t len;
    if (path[0] == '\0' || vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        return 0;
    }
    const char *why;
    surface_t  *pic = png_decode((const uint8_t *)data, len, &why);
    kfree(data);
    return pic != NULL ? icon_register(path, pic) : 0;
}

/* The lists again, from the kept indexes and the records; installed
 * packages no index offers any more are listed too. */
static void reload(st_t *s)
{
    pkg_list_free(&s->avail);
    pkg_list_free(&s->inst);
    pkg_available(&s->avail);
    pkg_installed(&s->inst);
    int extra = 0;
    for (int i = 0; i < s->inst.n; i++) {
        extra += pkg_find(&s->avail, s->inst.p[i].name) == NULL;
    }
    pkg_info_t *all = extra > 0 ? kzalloc(sizeof(pkg_info_t) * (size_t)(s->avail.n + extra)) : NULL;
    if (all != NULL) {
        if (s->avail.p != NULL) {
            memcpy(all, s->avail.p, sizeof(pkg_info_t) * (size_t)s->avail.n);
        }
        int n = s->avail.n;
        for (int i = 0; i < s->inst.n; i++) {
            if (pkg_find(&s->avail, s->inst.p[i].name) == NULL) {
                all[n++] = s->inst.p[i];
            }
        }
        kfree(s->avail.p);
        s->avail.p   = all;
        s->avail.n   = n;
        s->avail.cap = n;
    }
    kfree(s->icon);
    s->nicon = s->avail.n;
    s->icon  = kzalloc(sizeof(int) * (size_t)(s->nicon > 0 ? s->nicon : 1));
    for (int i = 0; i < s->nicon && s->icon != NULL; i++) {
        const pkg_info_t *in = installed(s, s->avail.p[i].name);
        char              path[VFS_PATH_MAX];
        if (in != NULL && in->icon[0] == '/') {
            ksnprintf(path, sizeof(path), "%s", in->icon);
        } else {
            pkg_icon_path(s->avail.p[i].name, path, sizeof(path));
        }
        s->icon[i] = icon_from(path);
    }
    if (s->detail >= s->avail.n) {
        s->detail = -1;
    }
}

static void pkg_icon(canvas_t *c, const st_t *s, int i, int x, int y, int size)
{
    if (s->icon != NULL && i < s->nicon && s->icon[i] > 0) {
        icon_draw(c, s->icon[i], x, y, size);
    } else {
        icon_draw(c, ICON_APP, x, y, size);
    }
}

static void start(window_t *w, int kind, const char *name)
{
    st_t *s = S(w);
    if (s->job != NULL) {
        return;
    }
    job_t *j = kzalloc(sizeof(job_t));
    if (j == NULL) {
        return;
    }
    j->kind = kind;
    ksnprintf(j->name, sizeof(j->name), "%s", name != NULL ? name : "");
    const pkg_info_t *p = name != NULL ? pkg_find(&s->avail, name) : NULL;
    j->local            = p != NULL && strncmp(p->url, "file:", 5) == 0;
    if (sched_create("store", job_main, j, SCHED_PRIO_SHELL) < 0) {
        kfree(j);
        return;
    }
    s->job       = j;
    s->status[0] = '\0';
    gui_redraw(w);
}

/* A job for this package, now: its progress as a fraction of 1000, or -1. */
static int working_on(const st_t *s, const char *name)
{
    const job_t *j = s->job;
    if (j == NULL || (j->kind != J_INSTALL && j->kind != J_REMOVE && j->kind != J_UPGRADE) ||
        (j->kind != J_UPGRADE && strcmp(j->name, name) != 0) ||
        (j->kind == J_UPGRADE && name[0] != '\0' && strcmp(j->current, name) != 0)) {
        return -1;
    }
    const int f = j->total > 0 ? (int)(j->got * 1000 / j->total) : 0;
    /* Downloading is most of the bar; checking and unpacking the rest. */
    return j->phase == 1 ? f * 8 / 10 : j->phase == 2 ? 820 : j->phase == 3 ? 850 + f * 15 / 100 : f;
}

static void open_pkg(const st_t *s, int i)
{
    const pkg_info_t *in = installed(s, s->avail.p[i].name);
    const pkg_info_t *p  = in != NULL ? in : &s->avail.p[i];
    const char       *ex = p->exec[0] != '\0' ? p->exec : p->name;
    if (p->terminal) {
        terminal_run(ex);
    } else {
        gui_launch(ex, title_of(p));
    }
}

/* -- drawing: pieces ------------------------------------------------------------------------------------ */

static void pill(canvas_t *c, rect_t r, const char *label, int primary, int hover)
{
    const uint32_t bg = primary ? (hover ? gfx_lerp(GFX_RGB(ui_accent), 0xFFFFFFFFu, 40) : GFX_RGB(ui_accent))
                                : gfx_rgba(UI_INK, hover ? 40 : 24);
    gfx_rrect(c, r.x, r.y, r.w, r.h, r.h / 2, bg);
    text_draw_centered(c, face_bold, 12, r.x + r.w / 2, r.y + r.h / 2 + 4, GFX_RGB(primary ? 0x0b0c10 : UI_TEXT), label);
}

/* A bar that fills, f of 1000, in a pill's shape. */
static void bar(canvas_t *c, rect_t r, int f)
{
    gfx_rrect(c, r.x, r.y, r.w, r.h, r.h / 2, gfx_rgba(UI_INK, 30));
    const int w = r.w * (f < 0 ? 0 : f > 1000 ? 1000 : f) / 1000;
    if (w > 0) {
        gfx_rrect(c, r.x, r.y, w < r.h ? r.h : w, r.h, r.h / 2, GFX_RGB(ui_accent));
    }
}

/* Up to two lines of text in w, the second cut short if it must be. */
static void two_lines(canvas_t *c, int x, int y, int w, int size, uint32_t color, const char *s)
{
    const int n = text_fit(face_regular, size, s, w);
    if (s[n] == '\0') {
        text_draw(c, face_regular, size, x, y, color, s);
        return;
    }
    int cut = n;
    while (cut > 0 && s[cut] != ' ') {
        cut--;
    }
    cut = cut > 0 ? cut : n;
    char line[160];
    ksnprintf(line, sizeof(line), "%.*s", cut, s);
    text_draw(c, face_regular, size, x, y, color, line);
    const char *rest = s + cut;
    while (*rest == ' ') {
        rest++;
    }
    text_draw_ex(c, face_regular, size, x, y + size + 5, color, rest, 0, w);
}

static const char *pkg_action(const st_t *s, int i, int *primary)
{
    *primary = 1;
    if (has_update(s, i)) {
        return "Update";
    }
    if (installed(s, s->avail.p[i].name) != NULL) {
        *primary = 0;
        return "Open";
    }
    return "Get";
}

static void card_pkg(canvas_t *c, st_t *s, int i, rect_t r)
{
    const pkg_info_t *p = &s->avail.p[i];
    const int         h = is_hover(s, K_CARD, i);
    gfx_rrect(c, r.x, r.y, r.w, r.h, 14, h ? GFX_RGB(UI_HOVER) : GFX_RGB(UI_CARD));
    gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 14, gfx_rgba(UI_INK, 16));
    hit_add(s, r, K_CARD, i);
    pkg_icon(c, s, i, r.x + 16, r.y + 18, 60);
    const int tx = r.x + 92, tw = r.w - 92 - 96;
    text_draw_ex(c, face_bold, 14, tx, r.y + 36, GFX_RGB(UI_TEXT), title_of(p), 0, tw);
    two_lines(c, tx, r.y + 56, tw, 12, UI_TEXT2, p->summary);
    const rect_t b = rect_make(r.x + r.w - 86, r.y + 34, 70, 28);
    const int    f = working_on(s, p->name);
    if (f >= 0) {
        bar(c, rect_make(b.x, b.y + 10, b.w, 8), f);
    } else {
        int         primary;
        const char *label = pkg_action(s, i, &primary);
        pill(c, b, label, primary, is_hover(s, K_GET, i));
        hit_add(s, b, K_GET, i);
    }
}

static void card_builtin(canvas_t *c, st_t *s, int i, rect_t r)
{
    const int h = is_hover(s, K_BUILTIN, i);
    gfx_rrect(c, r.x, r.y, r.w, r.h, 14, h ? GFX_RGB(UI_HOVER) : GFX_RGB(UI_CARD));
    gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 14, gfx_rgba(UI_INK, 16));
    hit_add(s, r, K_BUILTIN, i);
    const app_t *app = gui_app_by_name(builtins[i].name);
    icon_draw(c, app != NULL ? app->icon : ICON_APP, r.x + 16, r.y + 18, 60);
    const int tx = r.x + 92, tw = r.w - 92 - 96;
    text_draw_ex(c, face_bold, 14, tx, r.y + 36, GFX_RGB(UI_TEXT), builtins[i].name, 0, tw);
    two_lines(c, tx, r.y + 56, tw, 12, UI_TEXT2, builtins[i].summary);
    const rect_t b = rect_make(r.x + r.w - 86, r.y + 34, 70, 28);
    pill(c, b, "Open", 0, is_hover(s, K_OPEN, -2 - i));
    hit_add(s, b, K_OPEN, -2 - i);
}

/* Cards in columns from y: how tall they took. */
static int grid(canvas_t *c, st_t *s, int x, int y, int w, const int *items, int n, int builtin)
{
    const int cols = (w + 16) / (300 + 16) > 0 ? (w + 16) / (300 + 16) : 1;
    const int cw   = (w - (cols - 1) * 16) / cols;
    for (int k = 0; k < n; k++) {
        const rect_t r = rect_make(x + (k % cols) * (cw + 16), y + (k / cols) * (CARD_H + 16), cw, CARD_H);
        if (builtin) {
            card_builtin(c, s, items[k], r);
        } else {
            card_pkg(c, s, items[k], r);
        }
    }
    return n > 0 ? ((n + cols - 1) / cols) * (CARD_H + 16) - 16 : 0;
}

static int section(canvas_t *c, int x, int y, const char *title, const char *note)
{
    text_draw(c, face_bold, 17, x, y + 18, GFX_RGB(UI_TEXT), title);
    if (note != NULL) {
        text_draw(c, face_regular, 12, x + text_width(face_bold, 17, title) + 12, y + 18, GFX_RGB(UI_TEXT3), note);
    }
    return 34;
}

/* -- drawing: the pages ---------------------------------------------------------------------------------- */

static int in_category(const pkg_info_t *p, int k)
{
    if (k == 2 && p->category[0] == '\0') {
        return 1; /* with none of its own: a utility */
    }
    return strcmp(p->category, categories[k]) == 0;
}

static int matches(const char *hay, const char *q)
{
    for (; *hay != '\0'; hay++) {
        int k = 0;
        while (q[k] != '\0' && (hay[k] | 0x20) == (q[k] | 0x20)) {
            k++;
        }
        if (q[k] == '\0') {
            return 1;
        }
    }
    return q[0] == '\0';
}

/* The carousel's card k: a built-in (Claude, Spotify) or the first game. */
static void hero_target(const st_t *s, int k, int *pkg, int *builtin)
{
    *pkg = -1, *builtin = -1;
    if (k == 0) {
        *builtin = 0;
    } else if (k == 1) {
        *builtin = 1;
    } else {
        for (int i = 0; i < s->avail.n && *pkg < 0; i++) {
            if (in_category(&s->avail.p[i], 0)) {
                *pkg = i;
            }
        }
        if (*pkg < 0 && s->avail.n > 0) {
            *pkg = 0;
        }
        if (*pkg < 0) {
            *builtin = 3;
        }
    }
}

static int draw_carousel(canvas_t *c, st_t *s, int x, int y, int w)
{
    int pkg, bi;
    hero_target(s, s->hero, &pkg, &bi);
    const int    h    = 200;
    const rect_t r    = rect_make(x, y, w, h);
    uint32_t     hue  = bi >= 0 ? builtins[bi].hue : ui_accent;
    const uint32_t top = gfx_lerp(GFX_RGB(hue), GFX_RGB(0x101116), 150), bottom = GFX_RGB(0x0d0e12);
    gfx_rrect_gradient(c, r.x, r.y, r.w, r.h, 18, top, bottom);
    gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 18, gfx_rgba(0xFFFFFF, 26));
    hit_add(s, r, K_HERO, s->hero);
    const char *title = bi >= 0 ? builtins[bi].name : title_of(&s->avail.p[pkg]);
    const char *sum   = bi >= 0 ? builtins[bi].summary : s->avail.p[pkg].summary;
    const char *kick  = bi >= 0 ? "BUILT INTO NYRF" : "FEATURED";
    if (bi >= 0) {
        const app_t *app = gui_app_by_name(builtins[bi].name);
        icon_draw(c, app != NULL ? app->icon : ICON_APP, r.x + 36, r.y + 40, 120);
    } else {
        pkg_icon(c, s, pkg, r.x + 36, r.y + 40, 120);
    }
    const int tx = r.x + 186;
    text_draw(c, face_bold, 11, tx, r.y + 58, gfx_rgba(0xFFFFFF, 170), kick);
    text_draw_ex(c, face_light, 30, tx, r.y + 94, GFX_RGB(0xFFFFFF), title, 0, r.w - 220);
    text_draw_ex(c, face_regular, 14, tx, r.y + 120, gfx_rgba(0xFFFFFF, 210), sum, 0, r.w - 220);
    const rect_t b = rect_make(tx, r.y + 140, 96, 32);
    if (bi >= 0) {
        pill(c, b, "Open", 1, is_hover(s, K_OPEN, -2 - bi));
        hit_add(s, b, K_OPEN, -2 - bi);
    } else {
        const int f = working_on(s, s->avail.p[pkg].name);
        if (f >= 0) {
            bar(c, rect_make(b.x, b.y + 12, 140, 8), f);
        } else {
            int         primary;
            const char *label = pkg_action(s, pkg, &primary);
            pill(c, b, label, 1, is_hover(s, K_GET, pkg));
            hit_add(s, b, K_GET, pkg);
        }
    }
    /* The arrows, and a dot for each card. */
    for (int k = 0; k < 2; k++) {
        const rect_t ar = rect_make(r.x + r.w - 92 + k * 42, r.y + r.h - 50, 32, 32);
        gfx_circle(c, FX(ar.x + 16), FX(ar.y + 16), FX(16), gfx_rgba(0xFFFFFF, is_hover(s, k ? K_NEXT : K_PREV, 0) ? 60 : 30));
        ui_glyph(c, k ? GLYPH_FORWARD : GLYPH_BACK, ar.x + 16, ar.y + 16, 12, GFX_RGB(0xFFFFFF));
        hit_add(s, ar, k ? K_NEXT : K_PREV, 0);
    }
    for (int k = 0; k < CAROUSEL; k++) {
        const int dx = r.x + r.w / 2 + (k - 1) * 16;
        gfx_circle(c, FX(dx), FX(r.y + h + 14), FX(k == s->hero ? 4 : 3),
                   k == s->hero ? GFX_RGB(UI_TEXT) : gfx_rgba(UI_INK, 70));
        hit_add(s, rect_make(dx - 7, r.y + h + 6, 14, 16), K_DOT, k);
    }
    return h + 28;
}

static int items[256];

/* Why there is nothing from the sources, in words, with what is offered
 * anyway: a card at the top of Discover and Sources. Its height. */
static int network_note(canvas_t *c, const st_t *s, int x, int y, int w)
{
    const char *title, *text;
    switch (s->online) {
    case ON_OFFLINE:
        title = "You're offline";
        text  = "Everything that came with nyrf is below. Connect to a network to see more.";
        break;
    case ON_MISSING:
        title = "No catalogue online yet";
        text  = "nyrf's online catalogue has not been published yet. Everything that came with nyrf is below.";
        break;
    case ON_UNREACHABLE:
        title = "The catalogue could not be reached";
        text  = "Everything that came with nyrf is below. The Store asks again the next time it opens.";
        break;
    default: return 0;
    }
    const int h = 64;
    gfx_rrect(c, x, y, w, h, 12, gfx_rgba(UI_INK, 10));
    gfx_rrect_stroke(c, x, y, w, h, 12, gfx_rgba(UI_INK, 18));
    /* A cloud, crossed for offline: drawn, small. */
    const int cx = x + 32, cy = y + h / 2;
    const uint32_t ink = GFX_RGB(s->online == ON_OFFLINE ? UI_TEXT2 : UI_AMBER);
    gfx_circle(c, FX(cx - 5), FX(cy + 2), FX(6), ink);
    gfx_circle(c, FX(cx + 3), FX(cy - 2), FX(8), ink);
    gfx_circle(c, FX(cx + 10), FX(cy + 3), FX(5), ink);
    gfx_rrect(c, cx - 11, cy + 2, 26, 7, 3, ink);
    if (s->online == ON_OFFLINE) {
        path_t         p;
        static int32_t segs[32][4];
        path_init(&p, segs, 32);
        path_stroke(&p, FX(cx - 12), FX(cy - 12), FX(cx + 16), FX(cy + 14), 700);
        path_fill(c, &p, gfx_over(GFX_RGB(UI_WINDOW), gfx_rgba(UI_INK, 10)));
        path_init(&p, segs, 32);
        path_stroke(&p, FX(cx - 12), FX(cy - 12), FX(cx + 16), FX(cy + 14), 300);
        path_fill(c, &p, ink);
    }
    text_draw(c, face_bold, 13, x + 64, y + 27, GFX_RGB(UI_TEXT), title);
    text_draw_ex(c, face_regular, 12, x + 64, y + 46, GFX_RGB(UI_TEXT2), text, 0, w - 80);
    return h + 20;
}

static int draw_discover(canvas_t *c, st_t *s, int x, int y, int w)
{
    const int y0 = y;
    y += network_note(c, s, x, y, w);
    y += draw_carousel(c, s, x, y, w) + 12;
    int n = 0;
    for (int i = 0; i < BUILTINS; i++) {
        if (builtin_there(i) && i < 4) {
            items[n++] = i;
        }
    }
    y += section(c, x, y, "Built into nyrf", "ready to open");
    y += grid(c, s, x, y, w, items, n, 1) + 28;
    for (int k = 0; k < CATEGORIES; k++) {
        n = 0;
        for (int i = 0; i < s->avail.n && n < 256; i++) {
            if (in_category(&s->avail.p[i], k)) {
                items[n++] = i;
            }
        }
        if (n == 0) {
            continue;
        }
        y += section(c, x, y, categories[k], NULL);
        y += grid(c, s, x, y, w, items, n, 0) + 28;
    }
    if (s->avail.n == 0) {
        text_draw(c, face_regular, 13, x, y + 10, GFX_RGB(UI_TEXT3),
                  s->job != NULL ? "Looking for what there is\xE2\x80\xA6" : "There are no packages to offer yet.");
        y += 40;
    }
    return y - y0;
}

static int draw_category(canvas_t *c, st_t *s, int x, int y, int w, int k)
{
    int n = 0;
    for (int i = 0; i < s->avail.n && n < 256; i++) {
        if (in_category(&s->avail.p[i], k)) {
            items[n++] = i;
        }
    }
    if (n == 0) {
        text_draw(c, face_regular, 13, x, y + 20, GFX_RGB(UI_TEXT3), "Nothing here yet.");
        return 40;
    }
    return grid(c, s, x, y, w, items, n, 0);
}

static int draw_search(canvas_t *c, st_t *s, int x, int y, int w)
{
    const char *q  = tf_text(&s->search);
    const int   y0 = y;
    int         n  = 0;
    for (int i = 0; i < BUILTINS; i++) {
        if (builtin_there(i) && (matches(builtins[i].name, q) || matches(builtins[i].summary, q))) {
            items[n++] = i;
        }
    }
    if (n > 0) {
        y += section(c, x, y, "Built into nyrf", NULL);
        y += grid(c, s, x, y, w, items, n, 1) + 28;
    }
    const int nb = n;
    n            = 0;
    for (int i = 0; i < s->avail.n && n < 256; i++) {
        const pkg_info_t *p = &s->avail.p[i];
        if (matches(p->name, q) || matches(title_of(p), q) || matches(p->summary, q) || matches(p->description, q) ||
            matches(p->category, q)) {
            items[n++] = i;
        }
    }
    if (n > 0) {
        y += section(c, x, y, "Packages", NULL);
        y += grid(c, s, x, y, w, items, n, 0) + 28;
    }
    if (n == 0 && nb == 0) {
        text_draw(c, face_regular, 13, x, y + 20, GFX_RGB(UI_TEXT3), "Nothing matches that.");
        y += 40;
    }
    return y - y0;
}

static void human(char *out, size_t cap, uint64_t n)
{
    if (n < 1024 * 1024) {
        ksnprintf(out, cap, "%lu KB", (unsigned long)((n + 1023) / 1024));
    } else {
        ksnprintf(out, cap, "%lu.%lu MB", (unsigned long)(n / (1024 * 1024)), (unsigned long)(n % (1024 * 1024) * 10 / (1024 * 1024)));
    }
}

static int draw_installed(canvas_t *c, st_t *s, int x, int y, int w)
{
    const int y0 = y, n_up = updates(s);
    if (n_up > 0) {
        char label[40];
        ksnprintf(label, sizeof(label), "Update all (%d)", n_up);
        const rect_t b = rect_make(x + w - 150, y - 58, 150, 32);
        if (s->job != NULL && s->job->kind == J_UPGRADE) {
            bar(c, rect_make(b.x, b.y + 12, b.w, 8), working_on(s, ""));
        } else {
            pill(c, b, label, 1, is_hover(s, K_UPDATE_ALL, 0));
            hit_add(s, b, K_UPDATE_ALL, 0);
        }
    }
    int shown = 0;
    for (int i = 0; i < s->avail.n; i++) {
        const pkg_info_t *in = installed(s, s->avail.p[i].name);
        if (in == NULL) {
            continue;
        }
        const rect_t r = rect_make(x, y, w, 76);
        gfx_rrect(c, r.x, r.y, r.w, r.h, 12, is_hover(s, K_CARD, i) ? GFX_RGB(UI_HOVER) : GFX_RGB(UI_CARD));
        hit_add(s, rect_make(r.x, r.y, r.w - 330, r.h), K_CARD, i);
        pkg_icon(c, s, i, r.x + 14, r.y + 14, 48);
        char line[96], size[24];
        human(size, sizeof(size), in->size);
        text_draw_ex(c, face_bold, 14, r.x + 76, r.y + 32, GFX_RGB(UI_TEXT), title_of(in), 0, r.w - 420);
        if (has_update(s, i)) {
            ksnprintf(line, sizeof(line), "%s \xE2\x86\x92 %s  \xC2\xB7  %s", in->version, s->avail.p[i].version, size);
        } else {
            ksnprintf(line, sizeof(line), "Version %s  \xC2\xB7  %s", in->version, size);
        }
        text_draw(c, face_regular, 12, r.x + 76, r.y + 52, GFX_RGB(has_update(s, i) ? 0xffb454 : UI_TEXT3), line);
        const int f = working_on(s, in->name);
        int       bx = r.x + r.w - 16;
        if (f >= 0) {
            bar(c, rect_make(bx - 220, r.y + 34, 220, 8), f);
        } else {
            const rect_t rm = rect_make(bx - 88, r.y + 22, 88, 32);
            pill(c, rm, "Remove", 0, is_hover(s, K_REMOVE, i));
            hit_add(s, rm, K_REMOVE, i);
            bx = rm.x - 10;
            const rect_t op = rect_make(bx - 80, r.y + 22, 80, 32);
            pill(c, op, "Open", 0, is_hover(s, K_OPEN, i));
            hit_add(s, op, K_OPEN, i);
            bx = op.x - 10;
            if (has_update(s, i)) {
                const rect_t up = rect_make(bx - 88, r.y + 22, 88, 32);
                pill(c, up, "Update", 1, is_hover(s, K_UPDATE, i));
                hit_add(s, up, K_UPDATE, i);
            }
        }
        y += 76 + 10;
        shown++;
    }
    if (shown == 0) {
        text_draw(c, face_regular, 13, x, y + 20, GFX_RGB(UI_TEXT3), "Nothing is installed yet: Discover has what there is.");
        y += 40;
    }
    return y - y0;
}

static int draw_builtins(canvas_t *c, st_t *s, int x, int y, int w)
{
    int n = 0;
    for (int i = 0; i < BUILTINS; i++) {
        if (builtin_there(i)) {
            items[n++] = i;
        }
    }
    return grid(c, s, x, y, w, items, n, 1);
}

static int draw_sources(canvas_t *c, st_t *s, int x, int y, int w)
{
    const int   y0 = y;
    static char src[PKG_SOURCES_MAX][PKG_URL_MAX];
    const int   n  = pkg_sources(src, PKG_SOURCES_MAX);
    y += network_note(c, s, x, y, w);
    {
        /* What came with nyrf: always there, and not to be removed. */
        const rect_t r = rect_make(x, y, w, 54);
        char         line[96];
        const int    k = pkg_builtin();
        gfx_rrect(c, r.x, r.y, r.w, r.h, 10, GFX_RGB(UI_CARD));
        icon_draw(c, ICON_ABOUT, r.x + 14, r.y + 13, 28);
        text_draw(c, face_bold, 13, r.x + 54, r.y + 23, GFX_RGB(UI_TEXT), "Built into nyrf");
        ksnprintf(line, sizeof(line), "%d package%s on this computer, ready with no network", k, k == 1 ? "" : "s");
        text_draw_ex(c, face_regular, 12, r.x + 54, r.y + 41, GFX_RGB(UI_TEXT2), line, 0, r.w - 70);
        y += 64;
    }
    for (int i = 0; i < n; i++) {
        const int    said = src_known && src_said[i][0] != '\0';
        const rect_t r    = rect_make(x, y, w, said ? 54 : 46);
        gfx_rrect(c, r.x, r.y, r.w, r.h, 10, GFX_RGB(UI_CARD));
        text_draw_ex(c, face_regular, 13, r.x + 16, r.y + (said ? 23 : 28), GFX_RGB(UI_TEXT), src[i], 0, r.w - 200);
        if (said) {
            gfx_circle(c, FX(r.x + 20), FX(r.y + 37), FX(3), GFX_RGB(UI_AMBER));
            text_draw_ex(c, face_regular, 12, r.x + 30, r.y + 41, GFX_RGB(UI_TEXT2),
                         s->online == ON_OFFLINE ? "Offline: asked again when the network is up" : src_said[i], 0,
                         r.w - 90);
        }
        if (strcmp(src[i], PKG_DEFAULT) == 0) {
            text_draw_right(c, face_regular, 11, r.x + r.w - 52, r.y + (said ? 23 : 28), GFX_RGB(UI_TEXT3),
                            "nyrf's releases");
        }
        const rect_t xr = rect_make(r.x + r.w - 40, r.y + (r.h - 28) / 2, 28, 28);
        gfx_circle(c, FX(xr.x + 14), FX(xr.y + 14), FX(12), gfx_rgba(UI_INK, is_hover(s, K_SRC_X, i) ? 50 : 20));
        path_t           p;
        static int32_t   segs[64][4];
        path_init(&p, segs, 64);
        path_stroke(&p, FX(xr.x + 10), FX(xr.y + 10), FX(xr.x + 18), FX(xr.y + 18), 320);
        path_stroke(&p, FX(xr.x + 18), FX(xr.y + 10), FX(xr.x + 10), FX(xr.y + 18), 320);
        path_fill(c, &p, GFX_RGB(UI_TEXT2));
        hit_add(s, xr, K_SRC_X, i);
        y += r.h + 10;
    }
    if (n == 0) {
        text_draw(c, face_regular, 13, x, y + 16, GFX_RGB(UI_TEXT3), "No sources: add one below.");
        y += 36;
    }
    y += 10;
    ui_section(c, x, y + 4, "ADD A SOURCE");
    y += 16;
    const rect_t f = rect_make(x, y, w - 110, 38);
    gfx_rrect(c, f.x, f.y, f.w, f.h, 9, GFX_RGB(UI_FIELD));
    gfx_rrect_stroke(c, f.x, f.y, f.w, f.h, 9, s->focus == 2 ? GFX_RGB(ui_accent) : gfx_rgba(UI_INK, 30));
    tf_draw(c, &s->source, rect_make(f.x + 12, f.y, f.w - 24, f.h), "https://example.com/packages.txt", s->focus == 2);
    hit_add(s, f, K_SRC_FIELD, 0);
    const rect_t add = rect_make(x + w - 100, y + 3, 100, 32);
    pill(c, add, "Add", 1, is_hover(s, K_SRC_ADD, 0));
    hit_add(s, add, K_SRC_ADD, 0);
    y += 56;
    const rect_t rf = rect_make(x, y, 150, 32);
    pill(c, rf, s->job != NULL && s->job->kind == J_UPDATE ? "Refreshing\xE2\x80\xA6" : "Refresh now", 0,
         is_hover(s, K_REFRESH, 0));
    hit_add(s, rf, K_REFRESH, 0);
    text_draw_ex(c, face_regular, 12, x + 166, y + 21, GFX_RGB(UI_TEXT3),
                 "Each source is an index, packages.txt. The packages beside it are checked by SHA-256.", 0, w - 170);
    return y + 40 - y0;
}

static int draw_detail(canvas_t *c, st_t *s, int x, int y, int w)
{
    const int y0 = y;
    const rect_t back = rect_make(x - 8, y - 6, 86, 30);
    if (is_hover(s, K_BACK, 0)) {
        gfx_rrect(c, back.x, back.y, back.w, back.h, 8, gfx_rgba(UI_INK, 20));
    }
    ui_glyph(c, GLYPH_BACK, back.x + 16, back.y + 15, 12, GFX_RGB(UI_TEXT2));
    text_draw(c, face_regular, 13, back.x + 28, back.y + 20, GFX_RGB(UI_TEXT2), "Back");
    hit_add(s, back, K_BACK, 0);
    y += 40;
    const int bi = s->detail <= -2 ? -2 - s->detail : -1;
    const pkg_info_t *p  = bi < 0 ? &s->avail.p[s->detail] : NULL;
    const pkg_info_t *in = p != NULL ? installed(s, p->name) : NULL;
    if (bi >= 0) {
        const app_t *app = gui_app_by_name(builtins[bi].name);
        icon_draw(c, app != NULL ? app->icon : ICON_APP, x, y, 112);
    } else {
        pkg_icon(c, s, s->detail, x, y, 112);
    }
    const int tx = x + 140;
    text_draw_ex(c, face_bold, 28, tx, y + 34, GFX_RGB(UI_TEXT), bi >= 0 ? builtins[bi].name : title_of(p), 0, w - 140);
    text_draw_ex(c, face_regular, 14, tx, y + 60, GFX_RGB(UI_TEXT2), bi >= 0 ? builtins[bi].summary : p->summary, 0, w - 140);
    char meta[160], size[24];
    if (bi >= 0) {
        ksnprintf(meta, sizeof(meta), "Built into nyrf  \xC2\xB7  nothing to install");
    } else {
        human(size, sizeof(size), p->size);
        ksnprintf(meta, sizeof(meta), "%s  \xC2\xB7  Version %s  \xC2\xB7  %s%s", p->category[0] ? p->category : "Utilities",
                  p->version, size, in != NULL ? "  \xC2\xB7  Installed" : "");
    }
    text_draw(c, face_regular, 12, tx, y + 82, GFX_RGB(UI_TEXT3), meta);
    const int by = y + 94;
    if (bi >= 0) {
        const rect_t b = rect_make(tx, by, 110, 34);
        pill(c, b, "Open", 1, is_hover(s, K_OPEN, -2 - bi));
        hit_add(s, b, K_OPEN, -2 - bi);
    } else {
        const int f = working_on(s, p->name);
        if (f >= 0) {
            const job_t *j = s->job;
            bar(c, rect_make(tx, by + 8, 260, 10), f);
            char line[96], a[24], t[24];
            human(a, sizeof(a), j->got);
            human(t, sizeof(t), j->total);
            if (j->kind == J_REMOVE) {
                ksnprintf(line, sizeof(line), "Removing\xE2\x80\xA6");
            } else if (j->phase == PKG_FETCHING) {
                ksnprintf(line, sizeof(line), "Downloading %s of %s", a, t);
            } else {
                ksnprintf(line, sizeof(line), "%s", j->phase == PKG_VERIFYING ? "Checking its SHA-256\xE2\x80\xA6" : "Installing\xE2\x80\xA6");
            }
            text_draw(c, face_regular, 12, tx + 276, by + 18, GFX_RGB(UI_TEXT2), line);
        } else {
            int bx = tx;
            if (in == NULL || has_update(s, s->detail)) {
                const rect_t b = rect_make(bx, by, 120, 34);
                pill(c, b, in == NULL ? "Install" : "Update", 1, is_hover(s, K_GET, s->detail));
                hit_add(s, b, K_GET, s->detail);
                bx += 130;
            }
            if (in != NULL) {
                const rect_t o = rect_make(bx, by, 100, 34);
                pill(c, o, "Open", in == NULL, is_hover(s, K_OPEN, s->detail));
                hit_add(s, o, K_OPEN, s->detail);
                bx += 110;
                const rect_t r = rect_make(bx, by, 100, 34);
                pill(c, r, "Remove", 0, is_hover(s, K_REMOVE, s->detail));
                hit_add(s, r, K_REMOVE, s->detail);
            }
        }
    }
    y += 150;
    gfx_fill(c, x, y, w, 1, GFX_RGB(UI_LINE));
    y += 24;
    /* What it needs, for the built-ins that need something. */
    if (bi >= 0 && builtins[bi].needs != NULL) {
        md_style_t st;
        md_style_default(&st);
        st.plain = 1;
        st.size  = 13;
        md_doc_t *d  = md_layout(builtins[bi].needs, strlen(builtins[bi].needs), w - 40, &st);
        const int h  = md_height(d) + 54;
        gfx_rrect(c, x, y, w, h, 12, gfx_rgba(builtins[bi].hue, 30));
        gfx_rrect_stroke(c, x, y, w, h, 12, gfx_rgba(builtins[bi].hue, 90));
        text_draw(c, face_bold, 13, x + 20, y + 28, GFX_RGB(UI_TEXT), "What it needs");
        md_draw(c, d, x + 20, y + 40, NULL, -1);
        md_free(d);
        y += h + 24;
    }
    const char *about = bi >= 0 ? builtins[bi].about : p->description[0] ? p->description : p->summary;
    {
        md_style_t st;
        md_style_default(&st);
        st.plain = 1;
        md_doc_t *d = md_layout(about, strlen(about), w > 680 ? 680 : w, &st);
        md_draw(c, d, x, y, NULL, -1);
        y += md_height(d) + 24;
        md_free(d);
    }
    if (p != NULL) {
        ui_section(c, x, y + 4, "DETAILS");
        y += 20;
        char dl[24];
        human(size, sizeof(size), p->size);
        human(dl, sizeof(dl), p->download);
        const char *rows[][2] = {
            { "Version", p->version }, { "Installed", in != NULL ? in->version : "No" }, { "Size", size },
            { "Download", p->download > 0 ? dl : "-" }, { "Runs", p->terminal ? "In the terminal" : "In a window of its own" },
            { "Needs", p->depends[0] ? p->depends : "Nothing else" }, { "From", p->source },
        };
        for (unsigned k = 0; k < sizeof(rows) / sizeof(rows[0]); k++) {
            text_draw(c, face_regular, 13, x, y + 20, GFX_RGB(UI_TEXT3), rows[k][0]);
            text_draw_ex(c, face_regular, 13, x + 120, y + 20, GFX_RGB(UI_TEXT), rows[k][1], 0, w - 120);
            y += 28;
        }
    }
    return y - y0;
}

static void s_draw(window_t *w, canvas_t *c)
{
    st_t     *s  = S(w);
    const int cw = w->content->w, ch = w->content->h;
    if (s == NULL) {
        return;
    }
    s->nhits = 0;
    gfx_fill(c, 0, 0, cw, ch, GFX_RGB(UI_WINDOW));
    /* The side: the search, the pages, Sources at the bottom. */
    ui_sidebar(c, rect_make(0, 0, SIDEBAR_W, ch));
    icon_draw(c, ICON_STORE, 18, 16, 26);
    text_draw(c, face_bold, 17, 52, 35, GFX_RGB(UI_TEXT), "Store");
    const rect_t sf = rect_make(12, 58, SIDEBAR_W - 24, 32);
    gfx_rrect(c, sf.x, sf.y, sf.w, sf.h, 9, GFX_RGB(UI_FIELD));
    gfx_rrect_stroke(c, sf.x, sf.y, sf.w, sf.h, 9, gfx_rgba(UI_INK, s->focus == 1 ? 60 : 20));
    tf_draw(c, &s->search, rect_make(sf.x + 12, sf.y, sf.w - 24, sf.h), "Search", s->focus == 1 && gui_focused(w));
    hit_add(s, sf, K_SEARCH, 0);
    const int searching = tf_text(&s->search)[0] != '\0';
    for (int i = 0; i < P_PAGES; i++) {
        const rect_t r = i == P_SOURCES ? rect_make(10, ch - 46, SIDEBAR_W - 20, 32)
                                        : rect_make(10, 104 + i * 34 + (i >= P_INSTALLED ? 14 : 0), SIDEBAR_W - 20, 32);
        if (i == P_INSTALLED) {
            gfx_fill(c, 22, r.y - 9, SIDEBAR_W - 44, 1, GFX_RGB(UI_LINE));
        }
        ui_sidebar_item(c, r, pages[i].icon, pages[i].label, !searching && s->page == i && s->detail == -1,
                        is_hover(s, K_PAGE, i));
        if (i == P_INSTALLED && updates(s) > 0) {
            char n[8];
            ksnprintf(n, sizeof(n), "%d", updates(s));
            gfx_rrect(c, r.x + r.w - 32, r.y + 7, 24, 18, 9, GFX_RGB(0xffb454));
            text_draw_centered(c, face_bold, 11, r.x + r.w - 20, r.y + 20, GFX_RGB(0x1b1d24), n);
        }
        hit_add(s, r, K_PAGE, i);
    }

    /* The page, scrolled. */
    const int x0 = SIDEBAR_W + 32, pw = cw - SIDEBAR_W - 64;
    canvas_t  pc = canvas_sub(c, 0, 0, cw, ch);
    const int top = -s->scroll;
    const char *title = searching ? "Search" : s->detail != -1 ? "" : pages[s->page].label;
    static const char *const subs[P_PAGES] = {
        "Programs for nyrf, and the apps it comes with.", "Games to install.", "Tools for writing programs.",
        "Small things that help.", "Programs for the network.", "What you have installed, and what is newer.",
        "Apps that come with nyrf: nothing to install.", "Where packages come from.",
    };
    int y = top + 30;
    const int first_hit = s->nhits;
    if (title[0] != '\0') {
        text_draw(&pc, face_bold, 24, x0, y + 24, GFX_RGB(UI_TEXT), title);
        text_draw(&pc, face_regular, 13, x0, y + 46, GFX_RGB(UI_TEXT3), searching ? tf_text(&s->search) : subs[s->page]);
        y += 76;
    }
    int h;
    if (searching) {
        h = draw_search(&pc, s, x0, y, pw);
    } else if (s->detail != -1) {
        h = draw_detail(&pc, s, x0, y, pw);
    } else {
        switch (s->page) {
        case P_DISCOVER: h = draw_discover(&pc, s, x0, y, pw); break;
        case P_INSTALLED: h = draw_installed(&pc, s, x0, y, pw); break;
        case P_BUILTIN: h = draw_builtins(&pc, s, x0, y, pw); break;
        case P_SOURCES: h = draw_sources(&pc, s, x0, y, pw); break;
        default: h = draw_category(&pc, s, x0, y, pw, s->page - P_GAMES); break;
        }
    }
    s->content_h = y + h + 40 - top;
    /* What is under the sidebar of the page's hits is not the page's. */
    for (int i = first_hit; i < s->nhits; i++) {
        if (s->hits[i].r.x < SIDEBAR_W) {
            s->hits[i].kind = K_NONE;
        }
    }
    if (s->status[0] != '\0' && now_ms() - s->status_ms < 6000) {
        const int tw = text_width(face_regular, 13, s->status) + 40;
        const int bx = SIDEBAR_W + (cw - SIDEBAR_W - tw) / 2;
        gfx_rrect(c, bx, ch - 56, tw, 38, 19, s->status_bad ? GFX_RGB(0x5a2326) : GFX_RGB(UI_RAISED));
        gfx_rrect_stroke(c, bx, ch - 56, tw, 38, 19, gfx_rgba(UI_INK, 30));
        text_draw(c, face_regular, 13, bx + 20, ch - 32, GFX_RGB(UI_TEXT), s->status);
    }
    ui_scrollbar(c, rect_make(cw - 8, 4, 4, ch - 8), s->content_h, ch, s->scroll);
}

/* -- input ------------------------------------------------------------------------------------------------ */

static void set_status(st_t *s, int bad, const char *text)
{
    ksnprintf(s->status, sizeof(s->status), "%s", text);
    s->status_bad = bad;
    s->status_ms  = now_ms();
}

static void go(window_t *w, int page)
{
    st_t *s   = S(w);
    s->page   = page;
    s->detail = -1;
    s->scroll = 0;
    tf_set(&s->search, "");
    s->focus = 0;
}

static void click(window_t *w, int kind, int index)
{
    st_t *s = S(w);
    switch (kind) {
    case K_PAGE: go(w, index); break;
    case K_CARD:
        s->detail = index;
        s->scroll = 0;
        break;
    case K_BUILTIN:
        s->detail = -2 - index;
        s->scroll = 0;
        break;
    case K_HERO: {
        int pkg, bi;
        hero_target(s, index, &pkg, &bi);
        s->detail = bi >= 0 ? -2 - bi : pkg;
        s->scroll = 0;
        break;
    }
    case K_GET:
        if (index >= 0 && index < s->avail.n) {
            if (installed(s, s->avail.p[index].name) != NULL && !has_update(s, index)) {
                open_pkg(s, index);
            } else {
                start(w, J_INSTALL, s->avail.p[index].name);
            }
        }
        break;
    case K_UPDATE:
        if (index >= 0 && index < s->avail.n) {
            start(w, J_INSTALL, s->avail.p[index].name);
        }
        break;
    case K_OPEN:
        if (index <= -2) {
            const app_t *app = gui_app_by_name(builtins[-2 - index].name);
            if (app != NULL) {
                gui_open(app);
            }
        } else if (index >= 0 && index < s->avail.n) {
            open_pkg(s, index);
        }
        break;
    case K_REMOVE:
        if (index >= 0 && index < s->avail.n) {
            start(w, J_REMOVE, s->avail.p[index].name);
        }
        break;
    case K_UPDATE_ALL: start(w, J_UPGRADE, NULL); break;
    case K_BACK:
        s->detail = -1;
        s->scroll = 0;
        break;
    case K_DOT:
        s->hero    = index;
        s->hero_ms = now_ms();
        break;
    case K_PREV:
    case K_NEXT:
        s->hero    = (s->hero + (kind == K_NEXT ? 1 : CAROUSEL - 1)) % CAROUSEL;
        s->hero_ms = now_ms();
        break;
    case K_SRC_X: {
        static char src[PKG_SOURCES_MAX][PKG_URL_MAX];
        const int   n = pkg_sources(src, PKG_SOURCES_MAX);
        if (index >= 0 && index < n) {
            pkg_source_remove(src[index]);
            set_status(s, 0, "Removed. Refresh to forget its packages.");
        }
        break;
    }
    case K_SRC_ADD: {
        const char *url = tf_text(&s->source);
        if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
            set_status(s, 1, "A source is an http:// or https:// address of a packages.txt.");
        } else if (pkg_source_add(url) != 0) {
            set_status(s, 1, "There is no room for another source.");
        } else {
            tf_set(&s->source, "");
            start(w, J_UPDATE, NULL);
        }
        break;
    }
    case K_REFRESH: start(w, J_UPDATE, NULL); break;
    case K_SEARCH: s->focus = 1; break;
    case K_SRC_FIELD: s->focus = 2; break;
    default: break;
    }
}

static int hit_at(const st_t *s, int x, int y, int *index)
{
    /* The last drawn is on top: buttons over the cards they sit on. */
    for (int i = s->nhits - 1; i >= 0; i--) {
        if (s->hits[i].kind != K_NONE && rect_contains(s->hits[i].r, x, y)) {
            *index = s->hits[i].index;
            return s->hits[i].kind;
        }
    }
    *index = -1;
    return K_NONE;
}

static void s_event(window_t *w, const gui_event_t *e)
{
    st_t *s = S(w);
    if (s == NULL) {
        return;
    }
    switch (e->type) {
    case GUI_MOUSE_DOWN: {
        int       index;
        const int k = hit_at(s, e->x, e->y, &index);
        if (k != K_SEARCH && k != K_SRC_FIELD) {
            s->focus = 0;
        }
        if (k == K_SEARCH) {
            s->focus = 1;
            tf_mouse(&s->search, rect_make(24, 58, SIDEBAR_W - 48, 32), e);
        } else if (k != K_NONE) {
            click(w, k, index);
        }
        gui_redraw(w);
        break;
    }
    case GUI_MOUSE_MOVE: {
        int       index;
        const int k = hit_at(s, e->x, e->y, &index);
        if (k != s->hover || index != s->hover_i) {
            s->hover   = k;
            s->hover_i = index;
            gui_redraw(w);
        }
        gui_set_cursor(k == K_SEARCH || k == K_SRC_FIELD ? CURSOR_TEXT : CURSOR_ARROW);
        break;
    }
    case GUI_MOUSE_UP: tf_mouse(&s->search, rect_make(24, 58, SIDEBAR_W - 48, 32), e); break;
    case GUI_LEAVE:
        s->hover = K_NONE;
        gui_redraw(w);
        break;
    case GUI_WHEEL: {
        const int max = s->content_h - w->content->h;
        s->scroll += e->wheel * 60;
        s->scroll = s->scroll > max ? max : s->scroll;
        s->scroll = s->scroll < 0 ? 0 : s->scroll;
        gui_redraw(w);
        break;
    }
    case GUI_KEY: {
        if (e->key == 0x06 || e->key == 0x0B) { /* Ctrl+F, Ctrl+K: search */
            s->focus = 1;
        } else if (s->focus == 1) {
            const int r = tf_key(&s->search, e);
            if (r == TF_ESCAPE) {
                tf_set(&s->search, "");
                s->focus = 0;
            }
            s->scroll = r == TF_CHANGED ? 0 : s->scroll;
        } else if (s->focus == 2) {
            const int r = tf_key(&s->source, e);
            if (r == TF_ENTER) {
                click(w, K_SRC_ADD, 0);
            } else if (r == TF_ESCAPE) {
                s->focus = 0;
            }
        } else if (e->key == 0x1B || e->key == '\b') {
            s->detail = -1;
        } else if (e->key >= 0x20 && e->key < 0x7F) {
            /* Typing anywhere searches. */
            s->focus = 1;
            tf_key(&s->search, e);
        } else if (e->key == KEY_PGDN || e->key == KEY_PGUP) {
            s->scroll += (e->key == KEY_PGDN ? 1 : -1) * (w->content->h - 80);
            const int max = s->content_h - w->content->h;
            s->scroll = s->scroll > max ? max : s->scroll;
            s->scroll = s->scroll < 0 ? 0 : s->scroll;
        }
        gui_redraw(w);
        break;
    }
    default: break;
    }
}

static void s_tick(window_t *w)
{
    st_t *s = S(w);
    if (s == NULL) {
        return;
    }
    job_t *j = s->job;
    if (j != NULL && j->kind == J_UPDATE && j->stage && !s->staged) {
        s->staged = 1;
        reload(s); /* the icons of what came with nyrf */
        gui_redraw(w);
    }
    if (j != NULL && j->done) {
        s->job = NULL;
        reload(s);
        if (j->kind == J_UPDATE) {
            s->online = j->offline ? ON_OFFLINE : j->e == 0 ? ON_OK : j->missing > 0 ? ON_MISSING : ON_UNREACHABLE;
        }
        if (j->kind == J_UPDATE && j->e != 0) {
            /* Said on the page, in words, rather than as the error. */
        } else if (j->e != 0) {
            set_status(s, 1, j->error[0] ? j->error : "That did not work.");
        } else if (j->kind == J_INSTALL || j->kind == J_UPGRADE) {
            char line[200];
            ksnprintf(line, sizeof(line), j->result[0] ? "Installed %s" : "Up to date", j->result);
            set_status(s, 0, line);
        } else if (j->kind == J_REMOVE) {
            char line[96];
            ksnprintf(line, sizeof(line), "Removed %s", j->name);
            set_status(s, 0, line);
        }
        kfree(j);
        gui_redraw(w);
    } else if (j != NULL) {
        gui_redraw(w); /* the bar */
    }
    if (s->page == P_DISCOVER && s->detail == -1 && now_ms() - s->hero_ms > 7000) {
        s->hero    = (s->hero + 1) % CAROUSEL;
        s->hero_ms = now_ms();
        gui_redraw(w);
    }
    if (s->status[0] != '\0' && now_ms() - s->status_ms > 6000 && now_ms() - s->status_ms < 6300) {
        gui_redraw(w);
    }
}

static void s_open(window_t *w)
{
    st_t *s = kzalloc(sizeof(st_t));
    w->priv = s;
    if (s == NULL) {
        return;
    }
    s->detail  = -1;
    s->hover   = K_NONE;
    s->hero_ms = now_ms();
    tf_init(&s->search, 0, 60);
    tf_init(&s->source, 0, PKG_URL_MAX - 1);
    reload(s);
    /* Nothing known yet, or not this boot: what there is, fetched. */
    static int fetched_this_boot;
    if (s->avail.n == 0 || !fetched_this_boot) {
        fetched_this_boot = 1;
        start(w, J_UPDATE, NULL);
    }
}

static void s_close(window_t *w)
{
    st_t *s = S(w);
    if (s == NULL) {
        return;
    }
    if (s->job != NULL) {
        sched_preempt_disable();
        if (s->job->done) {
            sched_preempt_enable();
            kfree(s->job);
        } else {
            s->job->orphan = 1; /* an install goes on to its end: half a package is worse */
            sched_preempt_enable();
        }
    }
    pkg_list_free(&s->avail);
    pkg_list_free(&s->inst);
    kfree(s->icon);
    tf_free(&s->search);
    tf_free(&s->source);
    kfree(s);
    w->priv = NULL;
}

const app_t app_store = {
    .name = "Store", .icon = ICON_STORE, .w = 1040, .h = 690, .min_w = 760, .min_h = 480, .flags = APP_SEAMLESS,
    .open = s_open, .draw = s_draw, .event = s_event, .tick = s_tick, .tick_ms = 100, .close = s_close,
};
