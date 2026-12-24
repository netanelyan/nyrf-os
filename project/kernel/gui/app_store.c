/* Store: what there is for nyrf, to find, install, open and remove - the
 * packages of every source (kernel/lib/pkg.c), and the apps built into
 * nyrf itself, so that this is where Claude and Spotify are found too.
 *
 * It is laid out as a catalogue, not a shop window (DESIGN.md 6): a column
 * of categories down the left, each marked with a diamond; a search field
 * across the top; and the page, a grid of Facet tiles - icon, name, one
 * line of what it is, and its state as a diamond pip (outlined: not
 * installed; leaf: installed; amber: newer in the index) beside a small
 * chamfered button. A tile opens its detail sheet, which slides over the
 * page from the right: what it is, Install, Open, Update and Remove,
 * progress as a row of diamonds that fill, the description, the details
 * and what it may touch. Installed is a list with Update all when the
 * indexes have newer; Sources is where packages come from. A built-in
 * app's sheet says what it needs - an API key for Claude; Spotify Premium
 * and a device to play on for Spotify Remote.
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

#define COL_W      212 /* the category column */
#define HEAD_H     64  /* the search field's band, over the page */
#define HITS_MAX   256
#define TILE_W_MIN 232
#define TILE_H     128
#define GAP        12
#define SHEET_MS   160 /* the sheet sliding in */

/* -- what there is ------------------------------------------------------------------------- */

static const struct {
    const char *name, *summary, *about, *needs, *touches;
} builtins[] = {
    { "Claude", "Chat with Claude, Anthropic's AI",
      "Ask anything and the answer streams in as Claude writes it, laid out from its Markdown: headings, lists, "
      "tables, and code you can copy. Attach text files and pictures, give a chat its own instructions, choose "
      "the model - Opus 5.5, Sonnet 5.5, Haiku 4.5 or Fable 5.1 - and how hard it thinks. Chats are kept on the "
      "home disk.",
      "An API key from console.anthropic.com, which is billed by use. A claude.ai Pro or Max subscription cannot "
      "be used here: Anthropic lets only its own apps sign in with one.",
      "api.anthropic.com, with your key; the files you attach; ~/.config/claude" },
    { "Spotify Remote", "Your music, from your phone, computer or speaker",
      "A remote for Spotify Connect: see what is playing on any of your devices, with its cover, and play, pause, "
      "skip, seek, shuffle and turn it up; browse your playlists and Liked Songs, search, and queue what comes "
      "next. What is playing shows in the top bar.",
      "Spotify Premium, and Spotify open on a phone, a computer or a speaker to play on. Spotify's music is "
      "protected, so nyrf cannot play it itself: it tells another device what to play. You sign in once with "
      "tools/spotify-login.py, on any computer.",
      "api.spotify.com, with your sign-in; ~/.config/spotify" },
    { "Code", "An editor for code, with Claude beside it",
      "Files in a drawer, chips for what is open, syntax colours, and Claude beside it to ask about what is open.",
      NULL, "The folders you open in it; api.anthropic.com when you ask Claude" },
    { "Web", "The web, in tabs", "A browser of nyrf's own: HTML and CSS laid out by its own engine, over TLS 1.3.",
      NULL, "The sites you visit; ~/Downloads; its cookies and history in ~/.config/web" },
    { "Music", "Your WAV and FLAC files", "The songs in ~/Music and ~/Downloads, played through the sound card.",
      NULL, "~/Music and ~/Downloads, read only; the sound card" },
    { "Feeds", "The sites you follow, in one list", "RSS and Atom feeds, newest first; a click opens the story in Web.",
      NULL, "The feeds you add; ~/.config/feeds" },
    { "Weather", "Now, the next hours and the week", "From Open-Meteo, with no account.",
      NULL, "api.open-meteo.com, with the place you choose" },
    { "Files", "Your files and folders", "Places, a path of crumbs, a grid or a list, drag and drop, a Trash.", NULL,
      "Your home folder and the disks" },
};
#define BUILTINS ((int)(sizeof(builtins) / sizeof(builtins[0])))

static const char *const categories[] = { "Games", "Developer tools", "Utilities", "Internet" };
#define CATEGORIES 4

/* The column's pages, in its order: the catalogue, then what is yours. A
 * category's page is P_GAMES + its index in categories[]. */
enum { P_ALL, P_BUILTIN, P_GAMES, P_DEV, P_UTIL, P_NET, P_INSTALLED, P_SOURCES, P_PAGES };
static const char *const pages[P_PAGES] = { "Everything", "Built into nyrf", "Games",     "Developer tools",
                                            "Utilities",  "Internet",       "Installed", "Sources" };

/* -- a job, on a task of its own -------------------------------------------------------------------- */

enum { J_UPDATE, J_INSTALL, J_REMOVE, J_UPGRADE };

typedef struct {
    volatile int      done, orphan, cancel;
    int               kind;
    char              name[48];
    char              current[48]; /* the package it is at, upgrading several */
    volatile int      phase;
    volatile uint64_t got, total;
    int               e, worked;
    char              error[192], result[160];
} job_t;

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
    (void)index, (void)total;
    if (error == NULL || packages > 0) {
        j->worked++;
    } else {
        ksnprintf(j->error, sizeof(j->error), "%s: %s", source, error);
    }
}

static void job_main(void *arg)
{
    job_t   *j  = arg;
    pkg_op_t op = { .progress = on_progress, .ctx = j, .cancel = &j->cancel };
    /* Opened as nyrf starts, the Store can be quicker than DHCP. */
    net_info_t ni;
    net_info(&ni);
    if (!ni.up && j->kind != J_REMOVE) {
        net_wait_up(15000);
    }
    switch (j->kind) {
    case J_UPDATE:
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
    K_NONE, K_PAGE, K_CARD, K_BUILTIN, K_GET, K_OPEN, K_REMOVE, K_UPDATE, K_UPDATE_ALL, K_CLOSE, K_SCRIM, K_SHEET,
    K_SRC_X, K_SRC_ADD, K_REFRESH, K_SEARCH, K_SRC_FIELD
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
    int         detail;  /* the sheet's: a package (>= 0), a built-in (-2 - i), or -1 for none */
    int         sheet_scroll, sheet_h;
    uint64_t    sheet_ms; /* when it began to slide in */
    uint64_t    job_ms;   /* when the job's progress was last drawn */
    textfield_t search, source;
    int         focus;   /* 0 none, 1 search, 2 the source field */
    job_t      *job;
    char        status[200];
    int         status_bad;
    uint64_t    status_ms;
    hit_t       hits[HITS_MAX];
    int         nhits, hover, hover_i;
    int         content_h;
} st_t;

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

/* Facet's inks (DESIGN.md 2), by the palette entries that hold them. */
#define INK0      UI_GLASS
#define INK1      UI_WINDOW
#define INK2      UI_BAR
#define INK3      UI_CARD
#define INK4      UI_HOVER
#define EDGE      UI_LINE
#define ON_ACCENT (ui_light ? UI_TEXT : UI_GLASS) /* text on a facet fill: near black in both */

static int clip_h; /* the window's height, for skipping what is out of sight */

/* A canvas that draws in c's coordinates but only inside r. */
static canvas_t clip_to(const canvas_t *c, rect_t r)
{
    canvas_t n = canvas_sub(c, r.x, r.y, r.w, r.h);
    n.ox       = c->ox;
    n.oy       = c->oy;
    return n;
}

enum { B_SECONDARY, B_PRIMARY, B_DANGER };

/* A small chamfered button: primary is filled with the accent, secondary
 * is ink-3 with an edge, danger an ember outline (DESIGN.md 5). The
 * shared ui_button is a size larger; tiles want these. */
static void button(canvas_t *c, rect_t r, const char *label, int kind, int hover)
{
    uint32_t bg = 0, line = 0, fg;
    if (kind == B_PRIMARY) {
        bg = hover ? gfx_lerp(GFX_RGB(ui_accent), GFX_RGB(UI_TEXT), 40) : GFX_RGB(ui_accent);
        fg = ON_ACCENT;
    } else if (kind == B_DANGER) {
        bg   = hover ? gfx_rgba(UI_EMBER, 40) : 0;
        line = GFX_RGB(UI_EMBER);
        fg   = UI_EMBER;
    } else {
        bg   = GFX_RGB(hover ? INK4 : INK3);
        line = GFX_RGB(EDGE);
        fg   = UI_TEXT;
    }
    if (bg != 0) {
        gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, bg);
    }
    if (line != 0) {
        gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, line);
    }
    text_metrics_t m;
    text_metrics(face_bold, 12, &m);
    text_draw_centered(c, face_bold, 12, r.x + r.w / 2, r.y + (r.h + m.cap) / 2, GFX_RGB(fg), label);
}

/* A field's box: ink-0, an edge, and when focused an accent edge with a
 * 2 px bar inside its left side. */
static void field_box(canvas_t *c, rect_t r, int focused)
{
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_FIELD));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(focused ? ui_accent : EDGE));
    if (focused) {
        gfx_fill(c, r.x + 1, r.y + FACET_BUTTON, 2, r.h - 2 * FACET_BUTTON, GFX_RGB(ui_accent));
    }
}

/* Progress as Facet shows it: n diamonds in a row from x, filling with the
 * accent from the left, f of 1000; the one being filled half lit. */
static int pips(canvas_t *c, int x, int cy, int n, int f)
{
    f              = f < 0 ? 0 : f > 1000 ? 1000 : f;
    const int lit  = f * n / 1000;
    const int part = (f * n) % 1000 >= 500;
    for (int k = 0; k < n; k++) {
        const int cx = x + 4 + k * 11;
        if (k < lit) {
            gfx_diamond(c, cx, cy, 4, GFX_RGB(ui_accent));
        } else if (k == lit && part) {
            gfx_diamond(c, cx, cy, 4, gfx_rgba(ui_accent, 110));
        } else {
            gfx_diamond_stroke(c, cx, cy, 4, GFX_RGB(UI_TEXT3));
        }
    }
    return n * 11;
}

/* A section's heading: a small accent diamond, the name in small capitals,
 * and how many there are. */
static int heading(canvas_t *c, int x, int y, const char *title, int count)
{
    char up[48];
    int  k = 0;
    for (; title[k] != '\0' && k < (int)sizeof(up) - 1; k++) {
        up[k] = title[k] >= 'a' && title[k] <= 'z' ? (char)(title[k] - 32) : title[k];
    }
    up[k] = '\0';
    gfx_diamond(c, x + 3, y + 9, 3, GFX_RGB(ui_accent));
    const int tw = text_draw(c, face_bold, 11, x + 14, y + 13, GFX_RGB(UI_TEXT2), up);
    if (count >= 0) {
        char n[16];
        ksnprintf(n, sizeof(n), "%d", count);
        text_draw(c, face_regular, 11, x + 14 + tw + 8, y + 13, GFX_RGB(UI_TEXT3), n);
    }
    return 28;
}

/* Up to two lines of text in w, the second cut short if it must be. */
static int two_lines(canvas_t *c, int x, int y, int w, int size, uint32_t color, const char *s)
{
    const int n = text_fit(face_regular, size, s, w);
    if (s[n] == '\0') {
        text_draw(c, face_regular, size, x, y, color, s);
        return 1;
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
    text_draw_ex(c, face_regular, size, x, y + size + 6, color, rest, 0, w);
    return 2;
}

static void human(char *out, size_t cap, uint64_t n)
{
    if (n < 1024 * 1024) {
        ksnprintf(out, cap, "%lu KB", (unsigned long)((n + 1023) / 1024));
    } else {
        ksnprintf(out, cap, "%lu.%lu MB", (unsigned long)(n / (1024 * 1024)),
                  (unsigned long)(n % (1024 * 1024) * 10 / (1024 * 1024)));
    }
}

static const char *category_of(const pkg_info_t *p)
{
    return p->category[0] != '\0' ? p->category : "Utilities";
}

/* What a package is to this computer, for its pip. */
enum { ST_NONE, ST_INSTALLED, ST_UPDATE, ST_BUILTIN };

static int state_of(const st_t *s, int i)
{
    return has_update(s, i) ? ST_UPDATE : installed(s, s->avail.p[i].name) != NULL ? ST_INSTALLED : ST_NONE;
}

static void state_pip(canvas_t *c, int state, int cx, int cy)
{
    switch (state) {
    case ST_INSTALLED: gfx_diamond(c, cx, cy, 4, GFX_RGB(UI_LEAF)); break;
    case ST_UPDATE: gfx_diamond(c, cx, cy, 4, GFX_RGB(UI_AMBER)); break;
    case ST_BUILTIN: gfx_diamond_stroke(c, cx, cy, 4, GFX_RGB(ui_accent)); break;
    default: gfx_diamond_stroke(c, cx, cy, 4, GFX_RGB(UI_TEXT3)); break;
    }
}

static void state_text(const st_t *s, int i, char *out, size_t cap)
{
    const pkg_info_t *p = &s->avail.p[i];
    char              size[24];
    human(size, sizeof(size), p->size);
    switch (state_of(s, i)) {
    case ST_UPDATE: ksnprintf(out, cap, "%s is newer", p->version); break;
    case ST_INSTALLED: ksnprintf(out, cap, "Installed"); break;
    default: ksnprintf(out, cap, "%s", size); break;
    }
}

/* The label and kind of a package's one button. */
static const char *pkg_action(const st_t *s, int i, int *kind)
{
    *kind = B_PRIMARY;
    if (has_update(s, i)) {
        return "Update";
    }
    if (installed(s, s->avail.p[i].name) != NULL) {
        *kind = B_SECONDARY;
        return "Open";
    }
    return "Get";
}

/* A job's progress, in words. */
static void progress_text(const st_t *s, char *out, size_t cap)
{
    const job_t *j = s->job;
    char         a[24], t[24];
    human(a, sizeof(a), j->got);
    human(t, sizeof(t), j->total);
    if (j->kind == J_REMOVE) {
        ksnprintf(out, cap, "Removing\xE2\x80\xA6");
    } else if (j->phase == PKG_FETCHING) {
        ksnprintf(out, cap, "Downloading %s of %s", a, t);
    } else {
        ksnprintf(out, cap, "%s", j->phase == PKG_VERIFYING ? "Checking its SHA-256\xE2\x80\xA6" : "Installing\xE2\x80\xA6");
    }
}

/* -- drawing: tiles ------------------------------------------------------------------------------------- */

static void tile_frame(canvas_t *c, rect_t r, int hover)
{
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(hover ? INK3 : INK2));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL,
                       hover ? gfx_rgba(ui_accent, 160) : GFX_RGB(EDGE));
}

/* A tile: the icon and the name at the top, one line of what it is, and
 * along the bottom its state and its button. */
static void tile_top(canvas_t *c, rect_t r, const char *name, const char *meta, const char *summary)
{
    const int tx = r.x + 68, tw = r.w - 68 - 14;
    text_draw_ex(c, face_bold, 14, tx, r.y + 34, GFX_RGB(UI_TEXT), name, 0, tw);
    text_draw_ex(c, face_regular, 12, tx, r.y + 52, GFX_RGB(UI_TEXT3), meta, 0, tw);
    text_draw_ex(c, face_regular, 12, r.x + 16, r.y + 84, GFX_RGB(UI_TEXT2), summary, 0, r.w - 32);
}

static void tile_pkg(canvas_t *c, st_t *s, int i, rect_t r)
{
    const pkg_info_t *p = &s->avail.p[i];
    tile_frame(c, r, is_hover(s, K_CARD, i) || is_hover(s, K_GET, i));
    hit_add(s, r, K_CARD, i);
    pkg_icon(c, s, i, r.x + 16, r.y + 16, 40);
    char meta[96];
    ksnprintf(meta, sizeof(meta), "%s  \xC2\xB7  %s", category_of(p), p->version);
    tile_top(c, r, title_of(p), meta, p->summary);
    const int cy = r.y + r.h - 22, f = working_on(s, p->name);
    if (f >= 0) {
        const int pw = pips(c, r.x + 16, cy, 8, f);
        char      pc[16];
        ksnprintf(pc, sizeof(pc), "%d%%", f / 10);
        text_draw(c, face_regular, 12, r.x + 16 + pw + 6, cy + 4, GFX_RGB(UI_TEXT2), pc);
        return;
    }
    int         kind;
    const char *label = pkg_action(s, i, &kind);
    const rect_t b    = rect_make(r.x + r.w - 14 - 68, r.y + r.h - 36, 68, 26);
    button(c, b, label, kind, is_hover(s, K_GET, i));
    hit_add(s, b, K_GET, i);
    char st[48];
    state_text(s, i, st, sizeof(st));
    const int state = state_of(s, i);
    state_pip(c, state, r.x + 20, cy);
    text_draw_ex(c, face_regular, 12, r.x + 32, cy + 4, GFX_RGB(state == ST_UPDATE ? UI_AMBER : UI_TEXT3), st, 0,
                 b.x - 8 - (r.x + 32));
}

static void tile_builtin(canvas_t *c, st_t *s, int i, rect_t r)
{
    tile_frame(c, r, is_hover(s, K_BUILTIN, i) || is_hover(s, K_OPEN, -2 - i));
    hit_add(s, r, K_BUILTIN, i);
    const app_t *app = gui_app_by_name(builtins[i].name);
    icon_draw(c, app != NULL ? app->icon : ICON_APP, r.x + 16, r.y + 16, 40);
    tile_top(c, r, builtins[i].name, "Built into nyrf", builtins[i].summary);
    const int    cy = r.y + r.h - 22;
    const rect_t b  = rect_make(r.x + r.w - 14 - 68, r.y + r.h - 36, 68, 26);
    button(c, b, "Open", B_SECONDARY, is_hover(s, K_OPEN, -2 - i));
    hit_add(s, b, K_OPEN, -2 - i);
    state_pip(c, ST_BUILTIN, r.x + 20, cy);
    text_draw_ex(c, face_regular, 12, r.x + 32, cy + 4, GFX_RGB(UI_TEXT3),
                 builtins[i].needs != NULL ? "Needs an account" : "Nothing to set up", 0, b.x - 8 - (r.x + 32));
}

/* Tiles in columns from y, as many across as fit: how tall they took. */
static int grid(canvas_t *c, st_t *s, int x, int y, int w, const int *items, int n, int builtin)
{
    int cols = (w + GAP) / (TILE_W_MIN + GAP);
    cols     = cols < 1 ? 1 : cols;
    const int tw = (w - (cols - 1) * GAP) / cols;
    for (int k = 0; k < n; k++) {
        const rect_t r = rect_make(x + (k % cols) * (tw + GAP), y + (k / cols) * (TILE_H + GAP), tw, TILE_H);
        if (r.y > clip_h || r.y + r.h < 0) {
            continue; /* out of sight: neither drawn nor hit */
        }
        if (builtin) {
            tile_builtin(c, s, items[k], r);
        } else {
            tile_pkg(c, s, items[k], r);
        }
    }
    return n > 0 ? ((n + cols - 1) / cols) * (TILE_H + GAP) - GAP : 0;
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

static int items[256];

static int builtin_items(void)
{
    int n = 0;
    for (int i = 0; i < BUILTINS; i++) {
        if (builtin_there(i)) {
            items[n++] = i;
        }
    }
    return n;
}

static int category_items(const st_t *s, int k)
{
    int n = 0;
    for (int i = 0; i < s->avail.n && n < 256; i++) {
        if (in_category(&s->avail.p[i], k)) {
            items[n++] = i;
        }
    }
    return n;
}

static int note(canvas_t *c, int x, int y, int w, const char *text)
{
    gfx_chamfer(c, x, y, w, 48, FACET_BUTTON, CORNERS_ALL, GFX_RGB(INK2));
    gfx_diamond_stroke(c, x + 20, y + 24, 4, GFX_RGB(UI_TEXT3));
    text_draw_ex(c, face_regular, 13, x + 36, y + 29, GFX_RGB(UI_TEXT2), text, 0, w - 52);
    return 48;
}

/* Everything: what comes with nyrf, then each category in turn. */
static int draw_all(canvas_t *c, st_t *s, int x, int y, int w)
{
    const int y0 = y;
    int       n  = builtin_items();
    y += heading(c, x, y, "Built into nyrf", n);
    y += grid(c, s, x, y, w, items, n, 1) + 28;
    for (int k = 0; k < CATEGORIES; k++) {
        n = category_items(s, k);
        if (n == 0) {
            continue;
        }
        y += heading(c, x, y, categories[k], n);
        y += grid(c, s, x, y, w, items, n, 0) + 28;
    }
    if (s->avail.n == 0) {
        y += note(c, x, y, w,
                  s->job != NULL ? "Reading the sources\xE2\x80\xA6"
                                 : "No packages yet: the sources could not be read. Sources, at the left, has them.");
    }
    return y - y0;
}

static int draw_category(canvas_t *c, st_t *s, int x, int y, int w, int k)
{
    const int n = category_items(s, k);
    if (n == 0) {
        return note(c, x, y, w, s->job != NULL ? "Reading the sources\xE2\x80\xA6" : "Nothing in this category yet.");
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
        y += heading(c, x, y, "Built into nyrf", n);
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
        y += heading(c, x, y, "Packages", n);
        y += grid(c, s, x, y, w, items, n, 0) + 28;
    }
    if (n == 0 && nb == 0) {
        y += note(c, x, y, w, "Nothing matches that.");
    }
    return y - y0;
}

/* A row of a list (Installed, Sources): ink-2, chamfered, an edge. */
static void list_row(canvas_t *c, rect_t r, int hover)
{
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(hover ? INK3 : INK2));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(EDGE));
}

static int draw_installed(canvas_t *c, st_t *s, int x, int y, int w)
{
    const int y0    = y;
    int       shown = 0;
    for (int i = 0; i < s->avail.n; i++) {
        const pkg_info_t *in = installed(s, s->avail.p[i].name);
        if (in == NULL) {
            continue;
        }
        const rect_t r = rect_make(x, y, w, 60);
        y += 60 + 8;
        shown++;
        if (r.y > clip_h || r.y + r.h < 0) {
            continue;
        }
        list_row(c, r, is_hover(s, K_CARD, i));
        hit_add(s, rect_make(r.x, r.y, r.w - 280, r.h), K_CARD, i);
        pkg_icon(c, s, i, r.x + 12, r.y + 12, 36);
        char line[96], size[24];
        human(size, sizeof(size), in->size);
        const int up = has_update(s, i);
        text_draw_ex(c, face_bold, 14, r.x + 60, r.y + 27, GFX_RGB(UI_TEXT), title_of(in), 0, r.w - 360);
        if (up) {
            ksnprintf(line, sizeof(line), "%s \xE2\x86\x92 %s  \xC2\xB7  %s", in->version, s->avail.p[i].version, size);
        } else {
            ksnprintf(line, sizeof(line), "Version %s  \xC2\xB7  %s", in->version, size);
        }
        state_pip(c, up ? ST_UPDATE : ST_INSTALLED, r.x + 64, r.y + 41);
        text_draw_ex(c, face_regular, 12, r.x + 76, r.y + 45, GFX_RGB(up ? UI_AMBER : UI_TEXT3), line, 0, r.w - 380);
        const int f  = working_on(s, in->name);
        int       bx = r.x + r.w - 14;
        if (f >= 0) {
            char words[96];
            progress_text(s, words, sizeof(words));
            pips(c, bx - 12 * 11, r.y + 24, 12, f);
            text_draw_right(c, face_regular, 12, bx, r.y + 46, GFX_RGB(UI_TEXT2), words);
            continue;
        }
        const rect_t rm = rect_make(bx - 80, r.y + 17, 80, 26);
        button(c, rm, "Remove", B_DANGER, is_hover(s, K_REMOVE, i));
        hit_add(s, rm, K_REMOVE, i);
        const rect_t op = rect_make(rm.x - 8 - 68, r.y + 17, 68, 26);
        button(c, op, "Open", B_SECONDARY, is_hover(s, K_OPEN, i));
        hit_add(s, op, K_OPEN, i);
        if (up) {
            const rect_t u = rect_make(op.x - 8 - 76, r.y + 17, 76, 26);
            button(c, u, "Update", B_PRIMARY, is_hover(s, K_UPDATE, i));
            hit_add(s, u, K_UPDATE, i);
        }
    }
    if (shown == 0) {
        y += note(c, x, y, w, "Nothing is installed yet: Everything, at the left, has what there is.");
    }
    return y - y0;
}

/* A remove mark: an outlined diamond with a cross in it. */
static void remove_mark(canvas_t *c, int cx, int cy, int hover)
{
    if (hover) {
        gfx_diamond(c, cx, cy, 11, gfx_rgba(UI_EMBER, 50));
    }
    gfx_diamond_stroke(c, cx, cy, 11, GFX_RGB(hover ? UI_EMBER : UI_TEXT3));
    path_t         p;
    static int32_t segs[96][4];
    path_init(&p, segs, 96);
    path_stroke(&p, FX(cx - 3), FX(cy - 3), FX(cx + 3), FX(cy + 3), 300);
    path_stroke(&p, FX(cx + 3), FX(cy - 3), FX(cx - 3), FX(cy + 3), 300);
    path_fill(c, &p, GFX_RGB(hover ? UI_EMBER : UI_TEXT2));
}

static rect_t source_field(const window_t *w, int y)
{
    const int pw = w->content->w - COL_W - 56;
    return rect_make(COL_W + 28, y, pw - 96, 32);
}

static int draw_sources(canvas_t *c, window_t *win, st_t *s, int x, int y, int w)
{
    const int   y0 = y;
    static char src[PKG_SOURCES_MAX][PKG_URL_MAX];
    const int   n = pkg_sources(src, PKG_SOURCES_MAX);
    for (int i = 0; i < n; i++) {
        const rect_t r = rect_make(x, y, w, 44);
        list_row(c, r, 0);
        gfx_diamond(c, r.x + 18, r.y + 22, 3, GFX_RGB(ui_accent));
        text_draw_ex(c, face_regular, 13, r.x + 32, r.y + 27, GFX_RGB(UI_TEXT), src[i], 0, r.w - 180);
        if (strcmp(src[i], PKG_DEFAULT) == 0) {
            text_draw_right(c, face_regular, 12, r.x + r.w - 48, r.y + 27, GFX_RGB(UI_TEXT3), "nyrf's releases");
        }
        remove_mark(c, r.x + r.w - 24, r.y + 22, is_hover(s, K_SRC_X, i));
        hit_add(s, rect_make(r.x + r.w - 38, r.y + 8, 28, 28), K_SRC_X, i);
        y += 52;
    }
    if (n == 0) {
        y += note(c, x, y, w, "No sources: add one below.") + 8;
    }
    y += 16;
    y += heading(c, x, y, "Add a source", -1);
    const rect_t f = source_field(win, y);
    field_box(c, f, s->focus == 2);
    tf_draw(c, &s->source, rect_make(f.x + 12, f.y, f.w - 24, f.h), "https://example.com/packages.txt",
            s->focus == 2 && gui_focused(win));
    hit_add(s, f, K_SRC_FIELD, 0);
    const rect_t add = rect_make(x + w - 84, y + 3, 84, 26);
    button(c, add, "Add", B_PRIMARY, is_hover(s, K_SRC_ADD, 0));
    hit_add(s, add, K_SRC_ADD, 0);
    y += 52;
    const rect_t rf = rect_make(x, y, 120, 26);
    button(c, rf, s->job != NULL && s->job->kind == J_UPDATE ? "Reading\xE2\x80\xA6" : "Read them again",
           B_SECONDARY, is_hover(s, K_REFRESH, 0));
    hit_add(s, rf, K_REFRESH, 0);
    text_draw_ex(c, face_regular, 12, x + 136, y + 17, GFX_RGB(UI_TEXT3),
                 "Each source is an index, packages.txt. What it offers is checked by SHA-256.", 0, w - 140);
    return y + 40 - y0;
}

/* -- drawing: the column, the band at the top, the sheet --------------------------------------------------- */

static rect_t page_row(int i)
{
    return rect_make(0, 40 + i * 30 + (i >= P_INSTALLED ? 32 : 0), COL_W, 28);
}

static void draw_column(canvas_t *c, st_t *s, int ch, int searching)
{
    gfx_fill(c, 0, 0, COL_W, ch, GFX_RGB(INK2));
    gfx_fill(c, COL_W - 1, 0, 1, ch, GFX_RGB(EDGE));
    text_draw(c, face_bold, 11, 20, 28, GFX_RGB(UI_TEXT3), "CATALOGUE");
    text_draw(c, face_bold, 11, 20, page_row(P_INSTALLED).y - 12, GFX_RGB(UI_TEXT3), "YOURS");
    text_metrics_t m;
    text_metrics(face_regular, 13, &m);
    for (int i = 0; i < P_PAGES; i++) {
        const rect_t r   = page_row(i);
        const int    sel = !searching && s->page == i;
        if (sel) {
            gfx_fill(c, r.x, r.y, r.w - 1, r.h, GFX_RGB(INK4));
            gfx_fill(c, r.x, r.y, 3, r.h, GFX_RGB(ui_accent));
            gfx_diamond(c, 24, r.y + 14, 4, GFX_RGB(ui_accent));
        } else {
            if (is_hover(s, K_PAGE, i)) {
                gfx_fill(c, r.x, r.y, r.w - 1, r.h, GFX_RGB(INK3));
            }
            gfx_diamond_stroke(c, 24, r.y + 14, 3, GFX_RGB(UI_TEXT3));
        }
        text_draw_ex(c, sel ? face_bold : face_regular, 13, 38, r.y + (r.h + m.cap) / 2,
                     GFX_RGB(sel ? UI_TEXT : UI_TEXT2), pages[i], 0, COL_W - 80);
        /* How many each holds, quietly; updates waiting in amber. */
        int count = -1;
        if (i == P_ALL) {
            count = s->avail.n + builtin_items();
        } else if (i == P_BUILTIN) {
            count = builtin_items();
        } else if (i >= P_GAMES && i <= P_NET) {
            count = category_items(s, i - P_GAMES);
        } else if (i == P_INSTALLED) {
            count = s->inst.n;
        }
        const int up = i == P_INSTALLED ? updates(s) : 0;
        char      n[16];
        if (up > 0) {
            ksnprintf(n, sizeof(n), "%d", up);
            const int tw = text_width(face_bold, 11, n);
            gfx_diamond(c, COL_W - 22 - tw - 8, r.y + 14, 4, GFX_RGB(UI_AMBER));
            text_draw_right(c, face_bold, 11, COL_W - 18, r.y + 18, GFX_RGB(UI_AMBER), n);
        } else if (count > 0) {
            ksnprintf(n, sizeof(n), "%d", count);
            text_draw_right(c, face_regular, 11, COL_W - 18, r.y + 18, GFX_RGB(UI_TEXT3), n);
        }
        hit_add(s, r, K_PAGE, i);
    }
    /* At the foot: what the sources are doing. */
    if (s->job != NULL && s->job->kind == J_UPDATE) {
        const int f = (int)((now_ms() / 120) % 9) * 125;
        pips(c, 20, ch - 40, 6, f);
        text_draw(c, face_regular, 12, 20, ch - 18, GFX_RGB(UI_TEXT3), "Reading the sources\xE2\x80\xA6");
    } else {
        static char src[PKG_SOURCES_MAX][PKG_URL_MAX];
        const int   ns = pkg_sources(src, PKG_SOURCES_MAX);
        char        line[64];
        ksnprintf(line, sizeof(line), "%d package%s from %d source%s", s->avail.n, s->avail.n == 1 ? "" : "s", ns,
                  ns == 1 ? "" : "s");
        text_draw_ex(c, face_regular, 12, 20, ch - 18, GFX_RGB(UI_TEXT3), line, 0, COL_W - 32);
    }
}

static rect_t search_rect(const window_t *w)
{
    const int aw = w->content->w - COL_W - 56;
    return rect_make(COL_W + 28, 16, aw > 360 ? 360 : aw, 32);
}

static void draw_band(canvas_t *c, window_t *w, st_t *s)
{
    const int cw = w->content->w;
    gfx_fill(c, COL_W, 0, cw - COL_W, HEAD_H, GFX_RGB(INK1));
    if (s->scroll > 0) {
        gfx_fill(c, COL_W, HEAD_H - 1, cw - COL_W, 1, GFX_RGB(EDGE));
    }
    const rect_t sf = search_rect(w);
    field_box(c, sf, s->focus == 1);
    /* The search mark: a diamond for a lens, with a short handle. */
    gfx_diamond_stroke(c, sf.x + 17, sf.y + 15, 5, GFX_RGB(UI_TEXT3));
    gfx_fill(c, sf.x + 20, sf.y + 20, 2, 2, GFX_RGB(UI_TEXT3));
    gfx_fill(c, sf.x + 22, sf.y + 22, 2, 2, GFX_RGB(UI_TEXT3));
    tf_draw(c, &s->search, rect_make(sf.x + 32, sf.y, sf.w - 40, sf.h), "Search the catalogue  Ctrl+F",
            s->focus == 1 && gui_focused(w));
    hit_add(s, sf, K_SEARCH, 0);
    /* At the right end: Update all, on Installed. */
    const int n_up = updates(s);
    if (s->page == P_INSTALLED && tf_text(&s->search)[0] == '\0' && n_up > 0) {
        const rect_t b = rect_make(cw - 28 - 128, 19, 128, 26);
        if (s->job != NULL && s->job->kind == J_UPGRADE) {
            pips(c, b.x, b.y + 13, 11, working_on(s, ""));
        } else {
            char label[40];
            ksnprintf(label, sizeof(label), "Update all (%d)", n_up);
            button(c, b, label, B_PRIMARY, is_hover(s, K_UPDATE_ALL, 0));
            hit_add(s, b, K_UPDATE_ALL, 0);
        }
    }
}

static int sheet_w(const window_t *w)
{
    const int aw = w->content->w - COL_W;
    return aw - 40 < 460 ? aw - 40 : 460;
}

/* Where the sheet's left edge is: sliding in from the right, eased out. */
static int sheet_x(const window_t *w, const st_t *s)
{
    const int      sw = sheet_w(w), cw = w->content->w;
    const uint64_t t  = now_ms() - s->sheet_ms;
    if (t >= SHEET_MS) {
        return cw - sw;
    }
    const int left = (int)(1000 - t * 1000 / SHEET_MS); /* of 1000 */
    return cw - sw + sw * left / 1000 * left / 1000;
}

static int sheet_open(const st_t *s)
{
    return s->detail != -1;
}

static int detail_row(canvas_t *c, int x, int y, int w, const char *label, const char *value)
{
    text_draw(c, face_regular, 13, x, y + 18, GFX_RGB(UI_TEXT3), label);
    text_draw_ex(c, face_regular, 13, x + 112, y + 18, GFX_RGB(UI_TEXT), value, 0, w - 112);
    return 28;
}

static int touch_row(canvas_t *c, int x, int y, int w, const char *text)
{
    gfx_diamond_stroke(c, x + 4, y + 13, 3, GFX_RGB(ui_accent));
    text_draw_ex(c, face_regular, 13, x + 16, y + 18, GFX_RGB(UI_TEXT2), text, 0, w - 16);
    return 26;
}

static void draw_sheet(canvas_t *c, window_t *win, st_t *s)
{
    const int cw = win->content->w, ch = win->content->h;
    const int sw = sheet_w(win), sx = sheet_x(win, s);
    /* The page recedes under it; a click there closes it. */
    gfx_fill(c, COL_W, 0, cw - COL_W, ch, gfx_rgba(INK0, 150));
    hit_add(s, rect_make(COL_W, 0, cw - COL_W, ch), K_SCRIM, 0);
    /* The sheet: ink-1, its left corners cut, an edge down its left; the
     * top and bottom of the outline fall outside the window. */
    gfx_chamfer(c, sx, -1, sw + 2, ch + 2, FACET_WINDOW, CORNER_TL | CORNER_BL, GFX_RGB(INK1));
    gfx_chamfer_stroke(c, sx, -1, sw + 2, ch + 2, FACET_WINDOW, CORNER_TL | CORNER_BL, GFX_RGB(EDGE));
    gfx_fill(c, sx, 40, 2, 40, GFX_RGB(ui_accent)); /* its one bright edge */
    hit_add(s, rect_make(sx, 0, sw, ch), K_SHEET, 0);
    canvas_t  sc = clip_to(c, rect_make(sx + 1, 0, sw - 1, ch));
    const int x  = sx + 28, w = sw - 56;
    int       y  = 28 - s->sheet_scroll;

    const int         bi = s->detail <= -2 ? -2 - s->detail : -1;
    const pkg_info_t *p  = bi < 0 ? &s->avail.p[s->detail] : NULL;
    const pkg_info_t *in = p != NULL ? installed(s, p->name) : NULL;
    /* Close, at the right end of the top row. */
    const int ccx = sx + sw - 30, ccy = 30 - s->sheet_scroll;
    if (is_hover(s, K_CLOSE, 0)) {
        gfx_diamond(&sc, ccx, ccy, 11, GFX_RGB(INK3));
    }
    gfx_diamond_stroke(&sc, ccx, ccy, 11, GFX_RGB(UI_TEXT3));
    {
        path_t         pa;
        static int32_t segs[96][4];
        path_init(&pa, segs, 96);
        path_stroke(&pa, FX(ccx - 3), FX(ccy - 3), FX(ccx + 3), FX(ccy + 3), 300);
        path_stroke(&pa, FX(ccx + 3), FX(ccy - 3), FX(ccx - 3), FX(ccy + 3), 300);
        path_fill(&sc, &pa, GFX_RGB(UI_TEXT2));
    }
    hit_add(s, rect_make(ccx - 14, ccy - 14, 28, 28), K_CLOSE, 0);

    if (bi >= 0) {
        const app_t *app = gui_app_by_name(builtins[bi].name);
        icon_draw(&sc, app != NULL ? app->icon : ICON_APP, x, y, 56);
    } else {
        pkg_icon(&sc, s, s->detail, x, y, 56);
    }
    char meta[160], size[24];
    if (bi >= 0) {
        ksnprintf(meta, sizeof(meta), "Built into nyrf  \xC2\xB7  nothing to install");
    } else {
        human(size, sizeof(size), p->size);
        ksnprintf(meta, sizeof(meta), "%s  \xC2\xB7  %s  \xC2\xB7  %s", category_of(p), p->version, size);
    }
    text_draw_ex(&sc, face_bold, 20, x + 72, y + 24, GFX_RGB(UI_TEXT), bi >= 0 ? builtins[bi].name : title_of(p), 0,
                 w - 72 - 24);
    text_draw_ex(&sc, face_regular, 12, x + 72, y + 46, GFX_RGB(UI_TEXT3), meta, 0, w - 72);
    y += 56 + 24;
    const int lines = two_lines(&sc, x, y + 4, w, 13, GFX_RGB(UI_TEXT2), bi >= 0 ? builtins[bi].summary : p->summary);
    y += lines * 19 + 16;

    /* What can be done, or how far it has got. */
    if (bi >= 0) {
        const rect_t b = rect_make(x, y, 96, 30);
        button(&sc, b, "Open", B_PRIMARY, is_hover(s, K_OPEN, -2 - bi));
        hit_add(s, b, K_OPEN, -2 - bi);
        y += 30;
    } else {
        const int f = working_on(s, p->name);
        if (f >= 0) {
            char words[96];
            progress_text(s, words, sizeof(words));
            const int pw = pips(&sc, x, y + 8, 16, f);
            char      pc[16];
            ksnprintf(pc, sizeof(pc), "%d%%", f / 10);
            text_draw(&sc, face_bold, 12, x + pw + 8, y + 12, GFX_RGB(UI_TEXT), pc);
            text_draw(&sc, face_regular, 12, x, y + 34, GFX_RGB(UI_TEXT2), words);
            y += 40;
        } else {
            int bx = x;
            if (in == NULL || has_update(s, s->detail)) {
                const rect_t b = rect_make(bx, y, 104, 30);
                button(&sc, b, in == NULL ? "Install" : "Update", B_PRIMARY, is_hover(s, K_GET, s->detail));
                hit_add(s, b, K_GET, s->detail);
                bx += 104 + 8;
            }
            if (in != NULL) {
                const rect_t o = rect_make(bx, y, 80, 30);
                button(&sc, o, "Open", B_SECONDARY, is_hover(s, K_OPEN, s->detail));
                hit_add(s, o, K_OPEN, s->detail);
                const rect_t r = rect_make(x + w - 88, y, 88, 30);
                button(&sc, r, "Remove", B_DANGER, is_hover(s, K_REMOVE, s->detail));
                hit_add(s, r, K_REMOVE, s->detail);
            }
            y += 30;
        }
    }
    y += 24;
    gfx_fill(&sc, x, y, w, 1, GFX_RGB(EDGE));
    y += 20;

    /* What it needs, for the built-ins that need something. */
    if (bi >= 0 && builtins[bi].needs != NULL) {
        md_style_t st;
        md_style_default(&st);
        st.plain   = 1;
        st.size    = 13;
        md_doc_t *d = md_layout(builtins[bi].needs, strlen(builtins[bi].needs), w - 36, &st);
        const int h = md_height(d) + 52;
        gfx_chamfer(&sc, x, y, w, h, FACET_CARD, CORNERS_ALL, GFX_RGB(INK2));
        gfx_chamfer_stroke(&sc, x, y, w, h, FACET_CARD, CORNERS_ALL, GFX_RGB(EDGE));
        gfx_fill(&sc, x + 1, y + FACET_CARD, 2, h - 2 * FACET_CARD, GFX_RGB(UI_AMBER));
        text_draw(&sc, face_bold, 13, x + 18, y + 26, GFX_RGB(UI_TEXT), "What it needs");
        md_draw(&sc, d, x + 18, y + 38, NULL, -1);
        md_free(d);
        y += h + 24;
    }
    y += heading(&sc, x, y, "About", -1);
    const char *about = bi >= 0 ? builtins[bi].about : p->description[0] ? p->description : p->summary;
    {
        md_style_t st;
        md_style_default(&st);
        st.plain   = 1;
        md_doc_t *d = md_layout(about, strlen(about), w, &st);
        md_draw(&sc, d, x, y, NULL, -1);
        y += md_height(d) + 24;
        md_free(d);
    }
    if (p != NULL) {
        y += heading(&sc, x, y, "Details", -1);
        char dl[24];
        human(size, sizeof(size), p->size);
        human(dl, sizeof(dl), p->download);
        y += detail_row(&sc, x, y, w, "Version", p->version);
        y += detail_row(&sc, x, y, w, "Installed", in != NULL ? in->version : "No");
        y += detail_row(&sc, x, y, w, "Size", size);
        y += detail_row(&sc, x, y, w, "Download", p->download > 0 ? dl : "-");
        y += detail_row(&sc, x, y, w, "Needs", p->depends[0] ? p->depends : "Nothing else");
        y += detail_row(&sc, x, y, w, "From", p->source);
        y += 20;
    }
    /* What it may touch: for a package, where it goes and how it runs. */
    y += heading(&sc, x, y, "What it may touch", -1);
    if (p != NULL) {
        char line[160];
        ksnprintf(line, sizeof(line), "Installs under ~/.local: bin and share/%s", p->name);
        y += touch_row(&sc, x, y, w, line);
        y += touch_row(&sc, x, y, w, p->terminal ? "Runs in the terminal, as your shell does" : "Opens a window of its own");
        y += touch_row(&sc, x, y, w, "Your files and the network, as any program you run");
        y += touch_row(&sc, x, y, w, "Checked against its index's SHA-256 before unpacking");
    } else {
        y += touch_row(&sc, x, y, w, builtins[bi].touches);
        y += touch_row(&sc, x, y, w, "Part of nyrf: nothing is downloaded");
    }
    y += 28;
    s->sheet_h = y + s->sheet_scroll;
    ui_scrollbar(c, rect_make(cw - 8, 4, 4, ch - 8), s->sheet_h, ch, s->sheet_scroll);
}

static void s_draw(window_t *w, canvas_t *c)
{
    st_t     *s  = S(w);
    const int cw = w->content->w, ch = w->content->h;
    if (s == NULL) {
        return;
    }
    s->nhits = 0;
    clip_h   = ch;
    gfx_fill(c, 0, 0, cw, ch, GFX_RGB(INK1));
    const int searching = tf_text(&s->search)[0] != '\0';
    draw_column(c, s, ch, searching);

    /* The page, scrolled, under the band at the top. */
    const rect_t pr = rect_make(COL_W, HEAD_H, cw - COL_W, ch - HEAD_H);
    canvas_t     pc = clip_to(c, pr);
    const int    x0 = COL_W + 28, pw = cw - COL_W - 56;
    const int    top = HEAD_H + 8 - s->scroll;
    static const char *const subs[P_PAGES] = {
        "Programs for nyrf, and the apps it comes with.",
        "Apps that come with nyrf: nothing to install.",
        "Games to install.",
        "Tools for writing programs.",
        "Small things that help.",
        "Programs for the network.",
        "What you have installed, and what is newer.",
        "Where packages come from.",
    };
    int y = top;
    const int first_hit = s->nhits;
    text_draw(&pc, face_bold, 20, x0, y + 22, GFX_RGB(UI_TEXT), searching ? "Search" : pages[s->page]);
    if (searching) {
        char line[96];
        ksnprintf(line, sizeof(line), "For \xE2\x80\x9C%s\xE2\x80\x9D", tf_text(&s->search));
        text_draw_ex(&pc, face_regular, 13, x0, y + 44, GFX_RGB(UI_TEXT2), line, 0, pw);
    } else {
        text_draw(&pc, face_regular, 13, x0, y + 44, GFX_RGB(UI_TEXT2), subs[s->page]);
    }
    y += 68;
    int h;
    if (searching) {
        h = draw_search(&pc, s, x0, y, pw);
    } else {
        switch (s->page) {
        case P_ALL: h = draw_all(&pc, s, x0, y, pw); break;
        case P_BUILTIN: h = grid(&pc, s, x0, y, pw, items, builtin_items(), 1); break;
        case P_INSTALLED: h = draw_installed(&pc, s, x0, y, pw); break;
        case P_SOURCES: h = draw_sources(&pc, w, s, x0, y, pw); break;
        default: h = draw_category(&pc, s, x0, y, pw, s->page - P_GAMES); break;
        }
    }
    s->content_h = y + h + 32 - top + 8;
    /* The page's hits are only where the page shows. */
    for (int i = first_hit; i < s->nhits; i++) {
        s->hits[i].r = rect_intersect(s->hits[i].r, pr);
        if (rect_empty(s->hits[i].r)) {
            s->hits[i].kind = K_NONE;
        }
    }
    draw_band(c, w, s);
    ui_scrollbar(c, rect_make(cw - 8, HEAD_H + 4, 4, ch - HEAD_H - 8), s->content_h, ch - HEAD_H, s->scroll);

    /* What just happened, at the foot of the page, left-aligned. */
    if (s->status[0] != '\0' && now_ms() - s->status_ms < 6000) {
        const int tw = text_width(face_regular, 13, s->status) + 52;
        const int bx = x0, by = ch - 60;
        gfx_chamfer(c, bx, by, tw, 40, FACET_BUTTON, CORNERS_ALL, GFX_RGB(INK3));
        gfx_chamfer_stroke(c, bx, by, tw, 40, FACET_BUTTON, CORNERS_ALL,
                           s->status_bad ? GFX_RGB(UI_EMBER) : GFX_RGB(EDGE));
        gfx_diamond(c, bx + 20, by + 20, 4, GFX_RGB(s->status_bad ? UI_EMBER : UI_LEAF));
        text_draw(c, face_regular, 13, bx + 34, by + 25, GFX_RGB(UI_TEXT), s->status);
    }
    if (sheet_open(s)) {
        draw_sheet(c, w, s);
    }
}

/* -- input ------------------------------------------------------------------------------------------------ */

static void set_status(st_t *s, int bad, const char *text)
{
    ksnprintf(s->status, sizeof(s->status), "%s", text);
    s->status_bad = bad;
    s->status_ms  = now_ms();
}

static void show(st_t *s, int detail)
{
    if (s->detail == -1) {
        s->sheet_ms = now_ms(); /* slides in only when it was not already open */
    }
    s->detail       = detail;
    s->sheet_scroll = 0;
    s->hover        = K_NONE; /* what was under the pointer is under the sheet now */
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
    case K_CARD: show(s, index); break;
    case K_BUILTIN: show(s, -2 - index); break;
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
    case K_CLOSE:
    case K_SCRIM: s->detail = -1; break;
    case K_SRC_X: {
        static char src[PKG_SOURCES_MAX][PKG_URL_MAX];
        const int   n = pkg_sources(src, PKG_SOURCES_MAX);
        if (index >= 0 && index < n) {
            pkg_source_remove(src[index]);
            set_status(s, 0, "Removed. Read the sources again to forget its packages.");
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
    /* The last drawn is on top: buttons over the tiles they sit on, the
     * sheet over the page. */
    for (int i = s->nhits - 1; i >= 0; i--) {
        if (s->hits[i].kind != K_NONE && rect_contains(s->hits[i].r, x, y)) {
            *index = s->hits[i].index;
            return s->hits[i].kind;
        }
    }
    *index = -1;
    return K_NONE;
}

static void scroll_by(window_t *w, int dy)
{
    st_t *s = S(w);
    if (sheet_open(s)) {
        const int max   = s->sheet_h - w->content->h;
        s->sheet_scroll = s->sheet_scroll + dy > max ? max : s->sheet_scroll + dy;
        s->sheet_scroll = s->sheet_scroll < 0 ? 0 : s->sheet_scroll;
        return;
    }
    const int max = s->content_h - (w->content->h - HEAD_H);
    s->scroll     = s->scroll + dy > max ? max : s->scroll + dy;
    s->scroll     = s->scroll < 0 ? 0 : s->scroll;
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
            tf_mouse(&s->search, search_rect(w), e);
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
    case GUI_MOUSE_UP: tf_mouse(&s->search, search_rect(w), e); break;
    case GUI_LEAVE:
        s->hover = K_NONE;
        gui_redraw(w);
        break;
    case GUI_WHEEL:
        scroll_by(w, e->wheel * 60);
        gui_redraw(w);
        break;
    case GUI_KEY: {
        if (e->key == 0x06 || e->key == 0x0B) { /* Ctrl+F, Ctrl+K: search */
            s->focus  = 1;
            s->detail = -1;
        } else if (s->focus == 1) {
            const int r = tf_key(&s->search, e);
            if (r == TF_ESCAPE) {
                tf_set(&s->search, "");
                s->focus = 0;
            }
            if (r == TF_CHANGED) {
                s->scroll = 0;
                s->detail = -1;
            }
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
            s->focus  = 1;
            s->detail = -1;
            tf_key(&s->search, e);
        } else if (e->key == KEY_PGDN || e->key == KEY_PGUP) {
            scroll_by(w, (e->key == KEY_PGDN ? 1 : -1) * (w->content->h - 120));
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
    const uint64_t now = now_ms();
    job_t         *j   = s->job;
    if (j != NULL && j->done) {
        s->job = NULL;
        reload(s);
        if (j->e != 0) {
            set_status(s, 1, j->error[0] ? j->error : "That did not work.");
        } else if (j->kind == J_INSTALL || j->kind == J_UPGRADE) {
            char line[200];
            ksnprintf(line, sizeof(line), j->result[0] ? "Installed %s" : "Up to date", j->result);
            set_status(s, 0, line);
        } else if (j->kind == J_REMOVE) {
            char line[96];
            ksnprintf(line, sizeof(line), "Removed %s", j->name);
            set_status(s, 0, line);
        } else if (j->kind == J_UPDATE && j->error[0]) {
            set_status(s, 1, j->error); /* some source failed, though others worked */
        }
        kfree(j);
        gui_redraw(w);
    } else if (j != NULL && now - s->job_ms >= 100) {
        s->job_ms = now; /* the pips, ten times a second */
        gui_redraw(w);
    }
    /* The sheet sliding in: every tick until it is there. */
    if (sheet_open(s) && now - s->sheet_ms <= SHEET_MS + 20) {
        gui_redraw(w);
    }
    if (s->status[0] != '\0' && now - s->status_ms > 6000 && now - s->status_ms < 6100) {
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
    .open = s_open, .draw = s_draw, .event = s_event, .tick = s_tick, .tick_ms = 20, .close = s_close,
};
