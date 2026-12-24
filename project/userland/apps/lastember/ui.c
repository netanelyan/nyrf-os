/* The HUD, the panels and the menus - ui.js with index.html and style.css
 * drawn instead of laid out.
 *
 * The original's HUD is HTML over the canvas, styled to look like pixel
 * art: square panels with a hard two-pixel border, a bevel and a drop, the
 * Tiny5 pixel font for text and Jersey 15 for titles. Here the same boxes
 * are drawn at the same CSS sizes, one window pixel to a CSS pixel, every
 * frame, in the order the page stacks them: the HUD, then the dawn's
 * perks, the title, the pause menu, the end of a run, the help.
 *
 * What the page did with buttons and focus is kept too: every button
 * drawn records where it is, so a click finds it, and each screen's
 * buttons are a list the arrow keys walk and Enter presses - the whole game
 * plays from the keyboard, as the original does. */

#include "gfx.h"

static surf_t  win;
static double  now_t; /* seconds, for the animations */
static double  ua = 1; /* how opaque what is drawn now is */

int ui_inv_dirty = 1;

/* -- colours (style.css's :root) -------------------------------------------------------------- */

#define C_INK       HEX(0x0e1714)
#define C_PANEL     RGBA(16, 25, 21, 0.92)
#define C_PANEL_SOL HEX(0x121d19)
#define C_LINE      RGBA(236, 228, 210, 0.16)
#define C_EDGE      HEX(0x3b4c42)
#define C_EDGE_DARK HEX(0x070b09)
#define C_BIRCH     HEX(0xece4d2)
#define C_LICHEN    HEX(0xa7b59a)
#define C_EMBER     HEX(0xff8a3d)
#define C_EMBER_HOT HEX(0xffc861)
#define C_EMBER_INK HEX(0x1b0f06)
#define C_HEALTH    HEX(0xe0524a)
#define C_FOOD      HEX(0xe8a548)
#define C_WARM      HEX(0xff7b3a)
#define C_COLD      HEX(0x7cc4e6)
#define C_GOOD      HEX(0x9fd67a)
#define C_BAD       HEX(0xff7a6a)

static const pfont_t *const TINY = &font_tiny5, *const JERSEY = &font_jersey;

/* A CSS size in Tiny5 (whose x-height the page fixes at 0.52 of it) and
 * in Jersey 15, as whole pixels per font pixel. */
static int ts(double css)
{
    const int s = (int)floor(css * 0.13 + 0.5);
    return s < 1 ? 1 : s;
}

static int js(double css)
{
    const int s = (int)floor(css * 750.0 / 1350 / 15 + 0.5);
    return s < 1 ? 1 : s;
}

/* -- drawing ---------------------------------------------------------------------------------- */

static uint32_t A(uint32_t c)
{
    return ua >= 1 ? c : col_alpha(c, ua);
}

static void box(int x, int y, int w, int h, uint32_t c)
{
    surf_fill(&win, x, y, w, h, A(c));
}

static void frame(int x, int y, int w, int h, int t, uint32_t c)
{
    box(x, y, w, t, c);
    box(x, y + h - t, w, t, c);
    box(x, y + t, t, h - 2 * t, c);
    box(x + w - t, y + t, t, h - 2 * t, c);
}

static int text(const pfont_t *f, int sc, int x, int y, const char *s, uint32_t c)
{
    return pf_draw(&win, f, sc, x, y, s, A(c), 0);
}

static int text_sp(const pfont_t *f, int sc, int x, int y, const char *s, uint32_t c, int sp)
{
    return pf_draw(&win, f, sc, x, y, s, A(c), sp);
}

static int tw(const pfont_t *f, int sc, const char *s)
{
    return pf_width(f, sc, s, 0);
}

/* Text with a hard drop shadow, as text-shadow: Npx Npx 0. */
static int text_shadow(const pfont_t *f, int sc, int x, int y, const char *s, uint32_t c, uint32_t sh, int d, int sp)
{
    pf_draw(&win, f, sc, x + d, y + d, s, A(sh), sp);
    return pf_draw(&win, f, sc, x, y, s, A(c), sp);
}

static void upper(char *d, size_t cap, const char *s)
{
    size_t i = 0;
    for (; s[i] && i + 1 < cap; i++) {
        d[i] = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 32) : s[i];
    }
    d[i] = '\0';
}

static void icon_at(const surf_t *ic, int x, int y, int scale)
{
    surf_blit(&win, ic, x, y, ic->w * scale, ic->h * scale, ua);
}

/* Lines of text no wider than maxw, broken at spaces. */
#define MAX_LINES 12
static int wrap(const pfont_t *f, int sc, const char *s, int maxw, char out[][160])
{
    int  n = 0;
    char line[160];
    line[0] = '\0';
    while (*s && n < MAX_LINES) {
        while (*s == ' ') {
            s++;
        }
        const char *e = s;
        while (*e && *e != ' ') {
            e++;
        }
        char word[96];
        int  wl = (int)(e - s) < 95 ? (int)(e - s) : 95;
        memcpy(word, s, (size_t)wl);
        word[wl] = '\0';
        char trial[256];
        snprintf(trial, sizeof(trial), "%s%s%s", line, line[0] ? " " : "", word);
        if (line[0] && tw(f, sc, trial) > maxw) {
            snprintf(out[n++], 160, "%s", line);
            snprintf(line, sizeof(line), "%s", word);
        } else {
            snprintf(line, sizeof(line), "%s", trial);
        }
        s = e;
    }
    if (line[0] && n < MAX_LINES) {
        snprintf(out[n++], 160, "%s", line);
    }
    return n;
}

/* .card: the panel, a two-pixel dark border, the bevel, an outer ring in
 * the edge colour and a drop beneath. */
static void card(int x, int y, int w, int h, int ring, uint32_t ring_col)
{
    box(x, y + 3, w, h, RGBA(0, 0, 0, 0.5));
    if (ring) {
        frame(x - 2, y - 2, w + 4, h + 4, 2, ring_col);
    }
    box(x + 2, y + 2, w - 4, h - 4, C_PANEL);
    frame(x, y, w, h, 2, C_EDGE_DARK);
    /* bevel: light in at the top left, dark at the bottom right */
    box(x + 2, y + 2, w - 4, 2, RGBA(255, 255, 255, 0.06));
    box(x + 2, y + 4, 2, h - 6, RGBA(255, 255, 255, 0.06));
    box(x + 2, y + h - 4, w - 4, 2, RGBA(0, 0, 0, 0.3));
    box(x + w - 4, y + 2, 2, h - 6, RGBA(0, 0, 0, 0.3));
}

/* kbd: a key cap. Returns its width; it is h tall from y. */
static int kbd(int x, int y, const char *label, int sc, uint32_t bg, uint32_t fg, uint32_t border, int padx, int h)
{
    const int w = tw(TINY, sc, label) + padx * 2 + 4;
    box(x, y, w, h, border);
    box(x + 2, y + 2, w - 4, h - 5, bg);
    box(x + 2, y + 2, w - 4, 1, RGBA(255, 255, 255, 0.12));
    box(x + 2, y + 2, 1, h - 5, RGBA(255, 255, 255, 0.12));
    const int inner = h - 5;
    text(TINY, sc, x + 2 + padx, y + 2 + (inner - 5 * sc) / 2 + 5 * sc, label, fg);
    return w;
}

static int kbd_std(int x, int y, const char *label, int sc)
{
    return kbd(x, y, label, sc, HEX(0x2a3630), C_BIRCH, HEX(0x0b110e), sc >= 2 ? 6 : 4, sc >= 2 ? 21 : 13);
}

/* -- hit areas -------------------------------------------------------------------------------- */

enum {
    A_NONE, A_BLOCK, A_CRAFT_TOGGLE, A_BUILD_TOGGLE, A_PAUSE, A_CRAFT_CLOSE, A_TIP_SKIP, A_CRAFT, A_BUILD_PICK,
    A_BUILD_DONE, A_NEW, A_CONTINUE, A_HELP, A_RESUME, A_SOUND, A_QUIT, A_AGAIN, A_TITLE, A_HELP_CLOSE, A_PERK
};

typedef struct {
    int x, y, w, h, action, arg;
} hit_t;

static hit_t hits[160], hits_prev[160];
static int   nhits, nhits_prev;
static int   mouse_x = -1, mouse_y = -1;

static void hit(int x, int y, int w, int h, int action, int arg)
{
    if (nhits < 160) {
        hits[nhits++] = (hit_t){ x, y, w, h, action, arg };
    }
}

static int hovering(int x, int y, int w, int h)
{
    return mouse_x >= x && mouse_y >= y && mouse_x < x + w && mouse_y < y + h;
}

/* -- state ------------------------------------------------------------------------------------ */

typedef struct {
    char   text[160];
    int    kind;
    double t;
    char   key[16];
} toast_t;

static toast_t toasts[4];
static int     ntoasts;
static struct {
    char   key[16];
    double at;
} toast_keys[24];
static int ntoast_keys;

static char   banner_title[48], banner_sub[160];
static double banner_t = -1;

static double hurt_v, low_v;
static int    hud_on, title_on, pause_on, over_on, help_on, perks_on;
static int    craft_open, build_open;
static double craft_scroll, help_scroll;
static int    perk_choices[3], nperk_choices, perk_night;
static double perks_t;
static int    over_best, over_best_nights;
static int    focus = -1;      /* the button with the keyboard's focus on the screen on top */
static double menu_ready_at;
static int    build_info = -1; /* the build card the pointer is over */
static creature_t *boss;
static int         boss_id;
static int         last_tip = -2;
static double      tip_since;
static int         inv_prev[N_ITEMS];
static double      inv_bump[N_ITEMS];
static int         title_save = -1, title_save_day;

static void ui_craft_reveal(int i);

/* -- messages --------------------------------------------------------------------------------- */

void ui_toast(const char *text_, int kind, const char *key)
{
    if (key != NULL) {
        for (int i = 0; i < ntoast_keys; i++) {
            if (strcmp(toast_keys[i].key, key) == 0) {
                if (now_t - toast_keys[i].at < 2.5) {
                    return;
                }
                toast_keys[i].at = now_t;
                goto add;
            }
        }
        if (ntoast_keys < 24) {
            snprintf(toast_keys[ntoast_keys].key, 16, "%s", key);
            toast_keys[ntoast_keys++].at = now_t;
        }
    }
add:
    if (ntoasts == 4) {
        memmove(&toasts[0], &toasts[1], sizeof(toast_t) * 3);
        ntoasts--;
    }
    toast_t *t = &toasts[ntoasts++];
    snprintf(t->text, sizeof(t->text), "%s", text_);
    t->kind = kind;
    t->t    = now_t;
}

void ui_banner(const char *title, const char *sub)
{
    snprintf(banner_title, sizeof(banner_title), "%s", title);
    snprintf(banner_sub, sizeof(banner_sub), "%s", sub != NULL ? sub : "");
    banner_t = now_t;
}

void ui_hurt(double k)
{
    hurt_v = mind(0.85, hurt_v + 0.35 + k * 0.5);
}

double ui_hurt_level(void)
{
    return hurt_v;
}

/* The low-health ring pulses between 65% and all of how low you are. */
double ui_low_pulse(void)
{
    if (low_v <= 0) {
        return 0;
    }
    const double ph = 0.5 - 0.5 * cos(now_t / 1.1 * TAU);
    return low_v * (0.65 + 0.35 * ph);
}

void ui_set_boss(creature_t *c)
{
    boss    = c;
    boss_id = c != NULL ? c->id : 0;
}

/* -- screens ---------------------------------------------------------------------------------- */

static void focus_menu(double wait)
{
    focus         = 0;
    menu_ready_at = now_t + wait;
}

void ui_show_title(void)
{
    title_save = -1;
    title_on   = 1;
    hud_on   = 0;
    over_on  = 0;
    pause_on = 0;
    perks_on = 0;
    focus_menu(0);
}

void ui_show_pause(int on)
{
    pause_on = on;
    if (on) {
        focus_menu(0);
    }
}

void ui_show_perks(const int *choices, int n, int night)
{
    ui_toggle_craft(0);
    game_set_build(-1);
    nperk_choices = n;
    for (int i = 0; i < n; i++) {
        perk_choices[i] = choices[i];
    }
    perk_night = night;
    perks_on   = 1;
    perks_t    = now_t;
    focus_menu(1.0);
}

void ui_hide_perks(void)
{
    perks_on      = 0;
    nperk_choices = 0;
}

void ui_show_game_over(int is_best, int best_nights)
{
    hud_on = 0;
    ui_toggle_craft(0);
    over_on          = 1;
    over_best        = is_best;
    over_best_nights = best_nights;
    focus_menu(1.0);
}

void ui_on_run_start(void)
{
    hud_on      = 1;
    pause_on    = 0;
    ntoasts     = 0;
    ntoast_keys = 0;
    ui_inv_dirty = 1;
    last_tip    = -2;
    ui_toggle_craft(0);
    ui_refresh_build();
    hurt_v = 0;
    for (int i = 0; i < N_ITEMS; i++) {
        inv_prev[i] = G.S->player.inv[i];
        inv_bump[i] = -9;
    }
}

int ui_title_on(void)
{
    return title_on;
}

int ui_craft_open(void)
{
    return craft_open;
}

int ui_build_open(void)
{
    return build_open;
}

int ui_help_open(void)
{
    return help_on;
}

void ui_toggle_craft(int force)
{
    const int open = force < 0 ? !craft_open : force;
    if (open && G.mode != MODE_PLAY) {
        return;
    }
    craft_open = open;
    if (open) {
        if (G.S != NULL && G.S->build >= 0) {
            game_set_build(-1);
        }
        ui_set_build_bar(0);
    }
}

void ui_set_build_bar(int on)
{
    build_open = on;
    if (!on && G.S != NULL && G.S->build >= 0) {
        game_set_build(-1);
    }
}

void ui_toggle_build(int force)
{
    const int open = force < 0 ? !build_open : force;
    if (open && G.mode != MODE_PLAY) {
        return;
    }
    if (open) {
        ui_toggle_craft(0);
    }
    ui_set_build_bar(open);
}

void ui_refresh_build(void)
{
    if (G.S != NULL && G.S->build >= 0 && !build_open) {
        ui_set_build_bar(1);
    }
}

void ui_toggle_mute(void)
{
    sfx_set_muted(!sfx_muted());
    PREFS.muted = sfx_muted();
    prefs_save();
    ui_toast(sfx_muted() ? "Sound off" : "Sound on", TOAST_INFO, "mute");
}

static void random_seed(uint32_t *s)
{
    *s = (uint32_t)(frand() * 1e9);
}

void ui_new_run(void)
{
    sfx_init();
    sfx_play("ui", 1, 1);
    if (G.mode != MODE_TITLE) {
        uint32_t s;
        random_seed(&s);
        game_new_world(s);
    }
    game_delete_save();
    title_on = 0;
    over_on  = 0;
    game_start_run();
}

static void continue_run(void)
{
    sfx_init();
    sfx_play("ui", 1, 1);
    if (!game_load()) {
        ui_toast("That save could not be loaded", TOAST_BAD, NULL);
        game_delete_save();
        uint32_t s;
        random_seed(&s);
        game_new_world(s);
        return;
    }
    title_on = 0;
    G.mode   = MODE_PLAY;
    game_update_camera(0, 1);
    ui_on_run_start();
    char t[24];
    snprintf(t, sizeof(t), "Day %d", G.S->day);
    ui_banner(t, "Welcome back.");
}

void ui_quit_to_title(void)
{
    game_save();
    help_on = 0;
    ui_toggle_craft(0);
    game_set_build(-1);
    uint32_t s;
    random_seed(&s);
    game_new_world(s);
    G.mode    = MODE_TITLE;
    G.title_t = 0;
    ui_set_boss(NULL);
    ui_show_title();
}

static void show_help(int on)
{
    if (on == help_on) {
        return;
    }
    help_on = on;
    if (on) {
        help_scroll = 0;
        focus_menu(0);
    } else {
        focus_menu(0);
    }
}

/* -- actions ---------------------------------------------------------------------------------- */

static void act(int action, int arg)
{
    switch (action) {
    case A_CRAFT_TOGGLE:
        sfx_play("ui", 1, 1);
        ui_toggle_craft(-1);
        break;
    case A_BUILD_TOGGLE:
        sfx_play("ui", 1, 1);
        ui_toggle_build(-1);
        break;
    case A_PAUSE: game_pause(); break;
    case A_CRAFT_CLOSE: ui_toggle_craft(0); break;
    case A_TIP_SKIP: game_skip_tips(); break;
    case A_CRAFT: game_craft(arg); break;
    case A_BUILD_PICK:
        sfx_play("ui", 1, 1);
        game_set_build(G.S->build == arg ? -1 : arg);
        break;
    case A_BUILD_DONE:
        game_set_build(-1);
        ui_set_build_bar(0);
        break;
    case A_NEW:
    case A_AGAIN: ui_new_run(); break;
    case A_CONTINUE: continue_run(); break;
    case A_HELP: show_help(1); break;
    case A_HELP_CLOSE: show_help(0); break;
    case A_RESUME: game_resume(); break;
    case A_SOUND: ui_toggle_mute(); break;
    case A_QUIT:
    case A_TITLE: ui_quit_to_title(); break;
    case A_PERK: game_pick_perk(arg); break;
    default: break;
    }
}

/* The topmost thing under the pointer, as last drawn. */
static const hit_t *hit_at(int x, int y)
{
    for (int i = nhits_prev - 1; i >= 0; i--) {
        const hit_t *h = &hits_prev[i];
        if (x >= h->x && y >= h->y && x < h->x + h->w && y < h->y + h->h) {
            return h;
        }
    }
    return NULL;
}

void ui_mouse_down(int x, int y, int button)
{
    (void)button;
    const hit_t *h = hit_at(x, y);
    if (h != NULL && h->action != A_BLOCK && button == MOUSE_LEFT) {
        act(h->action, h->arg);
    }
}

/* Whether the HUD or a screen is under the pointer, so the world does not
 * take the click. */
int ui_mouse_capture(int x, int y)
{
    mouse_x = x;
    mouse_y = y;
    return hit_at(x, y) != NULL;
}

void ui_mouse_wheel(int x, int y, int wheel)
{
    (void)x, (void)y;
    if (help_on) {
        help_scroll += wheel * 60;
    } else if (craft_open) {
        craft_scroll += wheel * 60;
    }
}

/* -- the keyboard ----------------------------------------------------------------------------- */

/* The buttons of the screen on top, in order, as the last frame drew them. */
static hit_t menu_prev[32];
static int   nmenu_prev;

static int menu_buttons(hit_t *out)
{
    memcpy(out, menu_prev, sizeof(hit_t) * (size_t)nmenu_prev);
    return nmenu_prev;
}

static void menu_keys(void)
{
    hit_t     b[32];
    const int n = menu_buttons(b);
    if (n == 0) {
        return;
    }
    const int shift = in_shift();
    const int back  = in_hit(KEY_UP) || in_hit(KEY_LEFT) || in_hit('w') || in_hit('a') || (in_hit('\t') && shift);
    const int fwd   = in_hit(KEY_DOWN) || in_hit(KEY_RIGHT) || in_hit('s') || in_hit('d') || (in_hit('\t') && !shift);
    if (help_on && (back || fwd) && !in_hit('\t')) {
        /* the help has one button, so up and down scroll it */
        help_scroll += fwd ? 120 : -120;
    } else if (back || fwd) {
        focus = focus < 0 ? 0 : (focus + (fwd ? 1 : -1) + n) % n;
    }
    if (focus >= n) {
        focus = n - 1;
    }
    if (in_hit('\n') && now_t >= menu_ready_at) {
        const hit_t *h = &b[focus < 0 ? 0 : focus];
        act(h->action, h->arg);
    }
}

void ui_keys(void)
{
    state_t *S = G.S;
    if (in_hit('m')) {
        ui_toggle_mute();
    }
    if (help_on) {
        if (in_hit(KEY_ESC)) {
            show_help(0);
        } else {
            menu_keys();
        }
        return;
    }
    if (G.mode == MODE_PLAY) {
        if (in_hit(KEY_ESC)) {
            if (craft_open) {
                ui_toggle_craft(0);
            } else if (build_open) {
                ui_set_build_bar(0);
            } else {
                game_pause();
            }
        } else if (in_hit('p')) {
            game_pause();
        }
        if (in_hit('c') || in_hit('\t')) {
            ui_toggle_craft(-1);
        }
        if (in_hit('b')) {
            ui_toggle_build(-1);
        }
        if (craft_open) {
            for (int i = 0; i < 10; i++) {
                if (in_hit('0' + (i + 1) % 10) && i < N_RECIPES) {
                    /* bring the row into view, so you see what you made */
                    ui_craft_reveal(i);
                    game_craft(i);
                }
            }
            if (in_hit(KEY_PGDN)) {
                craft_scroll += 200;
            }
            if (in_hit(KEY_PGUP)) {
                craft_scroll -= 200;
            }
        }
        if (build_open) {
            for (int i = 0; i < 10; i++) {
                if (in_hit('0' + (i + 1) % 10) && i < N_STRUCTS) {
                    game_set_build(S->build == i ? -1 : i);
                }
            }
            if (in_hit('x')) {
                game_set_build(S->build == BUILD_DEMOLISH ? -1 : BUILD_DEMOLISH);
            }
            if (IN.right_pressed && S->build >= 0) {
                game_set_build(-1);
            }
        }
    } else if (G.mode == MODE_PAUSED) {
        if (in_hit(KEY_ESC) || in_hit('p')) {
            game_resume();
        } else {
            menu_keys();
        }
    } else {
        menu_keys();
    }
    if (G.mode == MODE_PERK && perks_on) {
        for (int i = 0; i < nperk_choices; i++) {
            if (in_hit('1' + i)) {
                game_pick_perk(perk_choices[i]);
                break;
            }
        }
    }
}

/* -- per frame -------------------------------------------------------------------------------- */

void ui_update(double dt)
{
    now_t += dt;
    if (hurt_v > 0) {
        hurt_v = maxd(0, hurt_v - dt * 1.6);
    }
    state_t *S = G.S;
    if (S == NULL || G.mode == MODE_TITLE || !hud_on) {
        return;
    }
    const player_t *p = &S->player;
    low_v             = clampd(1 - p->hp / (p->max_hp * 0.35), 0, 1);
    if (boss != NULL && (!boss->used || boss->dead || boss->id != boss_id)) {
        ui_set_boss(NULL);
    }
    for (int i = 0; i < N_ITEMS; i++) {
        if (p->inv[i] > inv_prev[i]) {
            inv_bump[i] = now_t;
        }
        inv_prev[i] = p->inv[i];
    }
}

void ui_init(void)
{
    sfx_set_muted(PREFS.muted);
}

/* -- the HUD ---------------------------------------------------------------------------------- */

static surf_t   dial, dial_big;
static canvas_t cv_dial;
static double   dial_t = -1;

/* The 24-hour dial: daylight, dusk, night and dawn round a ring, a marker
 * for now, and the day - or at night how many are hunting you. Drawn at
 * twice its size and halved, as the page's 88-pixel canvas was shown at
 * 44. */
static void draw_dial(int x, int y)
{
    if (dial.px == NULL) {
        surf_init(&dial, 44, 44);
        surf_init(&dial_big, 88, 88);
        cv_init(&cv_dial, &dial_big);
    }
    if (now_t - dial_t >= 0.25 || dial_t < 0) {
        dial_t = now_t;
        surf_clear(&dial_big, 0);
        canvas_t *g = &cv_dial;
        cv_reset(g);
        cv_translate(g, 44, 44);
        const double R = 88 / 2.0 - 6;
#define TOA(m) ((m) / 1440.0 * TAU + M_PI / 2)
        g->st.cap = CAP_BUTT;
        cv_line_width(g, 7);
        static const double arcs[4][2] = { { 390, 1110 }, { 1110, 1185 }, { 1185, 1440 + 315 }, { 315, 390 } };
        static const uint32_t cols[4]  = { HEX(0xe9c46a), HEX(0xe07a3f), HEX(0x2c3e66), HEX(0xd98a8a) };
        for (int i = 0; i < 4; i++) {
            cv_stroke_style(g, cols[i]);
            cv_begin(g);
            cv_arc(g, 0, 0, R, TOA(arcs[i][0]), TOA(arcs[i][1]), 0);
            cv_stroke(g);
        }
        g->st.cap        = CAP_ROUND;
        const double now = game_clock_minutes();
        const double a   = TOA(now);
#undef TOA
        const int night = G.S->phase == PH_NIGHT || G.S->phase == PH_DUSK;
        cv_fill_style(g, night ? HEX(0xdfe7ff) : HEX(0xffd25e));
        cv_stroke_style(g, HEX(0x0e1714));
        cv_line_width(g, 3);
        cv_begin(g);
        cv_arc(g, cos(a) * R, sin(a) * R, 8, 0, TAU, 0);
        cv_stroke(g);
        cv_fill(g);
        if (night) {
            cv_fill_style(g, HEX(0x16231e));
            cv_circle(g, cos(a) * R + 3.5, sin(a) * R - 2.5, 6);
        }
        char      num[8];
        const int hunting = G.S->phase == PH_NIGHT;
        snprintf(num, sizeof(num), "%d", hunting ? game_count_night_predators() : G.S->day);
        const char *lab = hunting ? "HUNTING" : "DAY";
        int         w   = pf_width(TINY, 2, num, 0);
        pf_draw(&dial_big, TINY, 2, 44 - w / 2, 44 - 3 + 5, num, RGBA(236, 228, 210, 0.85), 0);
        w = pf_width(TINY, 1, lab, 0);
        pf_draw(&dial_big, TINY, 1, 44 - w / 2, 54 + 3, lab, RGBA(236, 228, 210, 0.6), 0);
        /* halve it: each pixel the mean of four */
        for (int j = 0; j < 44; j++) {
            for (int i = 0; i < 44; i++) {
                const uint32_t *s = dial_big.px + (size_t)(2 * j) * 88 + 2 * i;
                const uint32_t  p[4] = { s[0], s[1], s[88], s[89] };
                uint32_t        acc[4] = { 0, 0, 0, 0 };
                for (int k = 0; k < 4; k++) {
                    acc[0] += p[k] >> 24, acc[1] += p[k] >> 16 & 255, acc[2] += p[k] >> 8 & 255, acc[3] += p[k] & 255;
                }
                dial.px[j * 44 + i] = (acc[0] / 4) << 24 | (acc[1] / 4) << 16 | (acc[2] / 4) << 8 | acc[3] / 4;
            }
        }
    }
    surf_blit(&win, &dial, x, y, 44, 44, ua);
}

static void bar(int x, int y, int w, double v, double max, uint32_t fill, uint32_t num_col, int pulse)
{
    /* the track */
    box(x, y, w, 10, C_EDGE_DARK);
    box(x + 2, y + 2, w - 4, 6, HEX(0x1d2622));
    const double pct = clampd(v / max, 0, 1);
    /* the page eased the fill in six steps; it is drawn where it is */
    const int fw = (int)floor((w - 4) * pct + 0.5);
    double    a  = 1;
    if (pulse) {
        a = 0.65 + 0.35 * (0.5 - 0.5 * cos(now_t / 0.9 * TAU));
    }
    const double keep = ua;
    ua *= a;
    box(x + 2, y + 2, fw, 6, fill);
    box(x + 2, y + 2, fw, 2, RGBA(255, 255, 255, 0.28));
    box(x + 2, y + 6, fw, 2, RGBA(0, 0, 0, 0.25));
    ua = keep;
    for (int sx = x + 2 + 8; sx < x + w - 2; sx += 10) {
        box(sx, y + 2, sx + 2 <= x + w - 2 ? 2 : x + w - 2 - sx, 6, RGBA(0, 0, 0, 0.35));
    }
    char n[16];
    snprintf(n, sizeof(n), "%d", (int)ceil(maxd(0, v)));
    const int sc = ts(14);
    text(TINY, sc, x + w + 6 + 30 - tw(TINY, sc, n), y + 10, n, num_col);
}

static int status_card(int x, int y)
{
    const state_t  *S = G.S;
    const player_t *p = &S->player;
    const int       w = 232, h = 159;
    card(x, y, w, h, 1, C_EDGE);
    hit(x - 2, y - 2, w + 4, h + 4, A_BLOCK, 0);
    const int cx = x + 14, cy = y + 12;
    draw_dial(cx, cy);
    char day[24], clock[16], phase[32];
    snprintf(day, sizeof(day), "%s %d", S->phase == PH_NIGHT || S->phase == PH_DUSK ? "Night" : "Day", S->day);
    fmt_clock(clock, sizeof(clock), game_clock_minutes());
    const double left = game_phase_len(-1) - S->phase_t;
    char         dur[16];
    fmt_duration(dur, sizeof(dur), left);
    switch (S->phase) {
    case PH_DAY: snprintf(phase, sizeof(phase), "Dusk in %s", dur); break;
    case PH_DUSK: snprintf(phase, sizeof(phase), "Night in %s", dur); break;
    case PH_NIGHT: snprintf(phase, sizeof(phase), "Dawn in %s", dur); break;
    default: snprintf(phase, sizeof(phase), "Sunrise"); break;
    }
    const int tx = cx + 44 + 10;
    const int dw = text(TINY, ts(20), tx, y + 33, day, C_BIRCH);
    const int cw = tw(TINY, ts(15), clock), pw = tw(TINY, ts(13.5), phase);
    const int total = dw + 8 + cw > pw ? dw + 8 + cw : pw;
    text(TINY, ts(15), tx + total - cw, y + 33, clock, C_EMBER_HOT);
    text(TINY, ts(13.5), tx, y + 49, phase, C_LICHEN);
    /* the bars */
    const int by = cy + 44 + 8;
    icon_at(icon24(IC_HEART), cx, by, 1);
    bar(cx + 30, by + 7, 138, p->hp, p->max_hp, C_HEALTH, p->hp < p->max_hp * 0.3 ? C_BAD : C_BIRCH, p->hp < p->max_hp * 0.3);
    icon_at(icon24(IC_FOOD), cx, by + 29, 1);
    bar(cx + 30, by + 36, 138, p->hunger, 100, C_FOOD, p->hunger < 20 ? C_BAD : C_BIRCH, p->hunger < 20);
    icon_at(icon24(IC_WARMTH), cx, by + 58, 1);
    const int cold = p->warmth < 35;
    bar(cx + 30, by + 65, 138, p->warmth, 100, cold ? C_COLD : C_WARM, cold ? C_COLD : C_BIRCH, 0);
    return y + h;
}

static void tip_card(int x, int y)
{
    const state_t *S = G.S;
    if (S->tip_idx >= N_TIPS) {
        last_tip = -1;
        return;
    }
    if (S->tip_idx != last_tip) {
        last_tip = S->tip_idx;
        tip_since = now_t;
    }
    const tip_t *tip = &TIPS[S->tip_idx];
    char         lines[MAX_LINES][160];
    const int    sc = ts(16);
    const int    n  = wrap(TINY, sc, tip->text, 232 - 4 - 24, lines);
    const int    h  = 2 + 8 + 14 + 3 + n * 20 + 5 + 22 + 10 + 2;
    /* fresh: the border flares and the card slides in */
    const double age = now_t - tip_since;
    const int    dx  = age < 0.5 ? (int)(-6 * (1 - age / 0.5)) : 0;
    x += dx;
    card(x, y, 232, h, 1, age < 0.5 ? C_EMBER : C_EDGE);
    hit(x - 2, y - 2, 236, h + 4, A_BLOCK, 0);
    const int cx = x + 14;
    int       yy = y + 10;
    text_sp(TINY, 1, cx, yy + 9, "NEXT STEP", C_LICHEN, 1);
    const int hw = pf_width(TINY, 1, "HIDE TIPS", 1);
    const int hx = x + 232 - 14 - hw;
    text_sp(TINY, 1, hx, yy + 9, "HIDE TIPS", hovering(hx, yy, hw, 14) ? C_BIRCH : col_alpha(C_LICHEN, 0.8), 1);
    hit(hx - 2, yy - 2, hw + 4, 16, A_TIP_SKIP, 0);
    yy += 14 + 3;
    for (int i = 0; i < n; i++) {
        text(TINY, sc, cx, yy + 15, lines[i], C_BIRCH);
        yy += 20;
    }
    yy += 5;
    const int kw = tw(TINY, ts(12), tip->key) + 14 + 4;
    box(cx, yy, kw, 22, RGBA(255, 138, 61, 0.4));
    box(cx + 2, yy + 2, kw - 4, 18, C_EDGE_DARK);
    box(cx + 2, yy + 2, kw - 4, 18, RGBA(255, 138, 61, 0.14));
    text(TINY, ts(12), cx + 9, yy + 16, tip->key, C_EMBER_HOT);
}

/* The inventory: the gear you own, then what you carry. */
static void inventory(int x0, int x1, int y)
{
    const state_t  *S = G.S;
    const player_t *p = &S->player;
    typedef struct {
        int id, gear, n, w;
    } chip_t;
    chip_t chips[N_GEAR + N_ITEMS];
    int    nc = 0, ngear = 0;
    for (int i = 0; i < N_GEAR; i++) {
        const int g = GEAR_ORDER[i];
        if (p->gear[g]) {
            chips[nc++] = (chip_t){ g, 1, 0, 34 };
            ngear++;
        }
    }
    const int sc = ts(15);
    for (int i = 0; i < N_ITEMS; i++) {
        if (p->inv[i] > 0 || i == IT_WOOD || i == IT_STONE || i == IT_FIBER) {
            char n[12];
            snprintf(n, sizeof(n), "%d", p->inv[i]);
            chips[nc++] = (chip_t){ i, 0, p->inv[i], 2 + 3 + 24 + 3 + tw(TINY, sc, n) + 8 + 2 };
        }
    }
    /* rows, centred, wrapping as flex-wrap does */
    int i = 0, row_y = y + 2;
    while (i < nc) {
        int w = 0, j = i;
        while (j < nc) {
            const int extra = (j > i ? 6 : 0) + (ngear > 0 && j == ngear && j > i ? 11 : 0);
            if (j > i && w + extra + chips[j].w > x1 - x0) {
                break;
            }
            w += extra + chips[j].w;
            j++;
        }
        int x = x0 + (x1 - x0 - w) / 2;
        for (int k = i; k < j; k++) {
            if (k > i) {
                x += 6;
            }
            if (ngear > 0 && k == ngear && k > i) {
                box(x + 2, row_y + 3, 1, 28, C_LINE);
                x += 11;
            }
            const chip_t *c = &chips[k];
            int           cy = row_y;
            if (!c->gear) {
                const double age = now_t - inv_bump[c->id];
                if (age < 0.35) {
                    cy -= (int)(age < 0.14 ? 4 * age / 0.14 : 4 * (1 - (age - 0.14) / 0.21));
                }
            }
            const double keep = ua;
            if (!c->gear && c->n == 0) {
                ua *= 0.45;
            }
            box(x, cy + 3, c->w, 34, RGBA(0, 0, 0, 0.5));
            box(x + 2, cy + 2, c->w - 4, 30, c->gear ? HEX(0x2b2219) : C_PANEL);
            frame(x, cy, c->w, 34, 2, c->gear ? HEX(0x5a3a1c) : C_EDGE_DARK);
            box(x + 2, cy + 2, c->w - 4, 2, RGBA(255, 255, 255, 0.06));
            box(x + 2, cy + 30, c->w - 4, 2, RGBA(0, 0, 0, 0.3));
            icon_at(icon24(c->gear ? IC_GEAR + c->id : IC_ITEM + c->id), x + 5, cy + 5, 1);
            if (!c->gear) {
                char n[12];
                snprintf(n, sizeof(n), "%d", c->n);
                text(TINY, sc, x + 32, cy + 22, n, C_BIRCH);
            }
            ua = keep;
            hit(x, cy, c->w, 34, A_BLOCK, 0);
            x += c->w;
        }
        i = j;
        row_y += 34 + 10;
    }
}

static int hud_button(int x, int y, int ic, const char *label, const char *key, int on, int action)
{
    const int sc = ts(15);
    int       w  = 2 + (label ? 5 : 7) + 24 + (label ? 6 + tw(TINY, sc, label) + 6 + tw(TINY, 1, key) + 14 + 8 : 7) + 2;
    x -= w;
    const int hov = hovering(x, y, w, 36);
    box(x, y + 3, w, 36, RGBA(0, 0, 0, 0.5));
    box(x + 2, y + 2, w - 4, 32, on ? HEX(0x4a2a14) : hov ? HEX(0x22312a) : C_PANEL);
    frame(x, y, w, 36, 2, on ? C_EMBER : C_EDGE_DARK);
    box(x + 2, y + 2, w - 4, 2, RGBA(255, 255, 255, 0.06));
    box(x + 2, y + 32, w - 4, 2, RGBA(0, 0, 0, 0.3));
    int cx = x + 2 + (label ? 5 : 7);
    icon_at(icon24(ic), cx, y + 6, 1);
    if (label) {
        cx += 24 + 6;
        cx += text(TINY, sc, cx, y + 23, label, C_BIRCH) + 6;
        kbd_std(cx, y + 11, key, 1);
    }
    hit(x, y, w, 36, action, 0);
    return x;
}

static void minimap_box(int x, int y)
{
    box(x, y + 3, 164, 164, RGBA(0, 0, 0, 0.5));
    frame(x - 2, y - 2, 168, 168, 2, C_EDGE);
    frame(x, y, 164, 164, 2, C_EDGE_DARK);
    surf_blit(&win, &minimap, x + 2, y + 2, 160, 160, ua);
    hit(x - 2, y - 2, 168, 168, A_BLOCK, 0);
}

static void boss_bar(void)
{
    if (boss == NULL) {
        return;
    }
    const int w = (int)mind(420, V.W * 0.56), x = (V.W - w) / 2, y = 70;
    char      name[32];
    upper(name, sizeof(name), CREATURES[boss->type].name);
    const int sc = js(24);
    const int sp = (int)(24 * 0.06 + 0.5);
    const int nw = pf_width(JERSEY, sc, name, sp);
    text_shadow(JERSEY, sc, x + (w - nw) / 2, y + 22, name, HEX(0xffb4a8), HEX(0x000000), 2, sp);
    const int ty = y + 30;
    frame(x - 2, ty - 2, w + 4, 16, 2, HEX(0x6b2a22));
    frame(x, ty, w, 12, 2, HEX(0x000000));
    box(x + 2, ty + 2, w - 4, 8, HEX(0x1a0f0d));
    const int fw = (int)((w - 4) * clampd(boss->hp / boss->max_hp, 0, 1));
    for (int i = 0; i < fw; i++) {
        box(x + 2 + i, ty + 2, 1, 8, HEX(mix(0xb52d22, 0xe0524a, (int)(256.0 * i / (w - 4)))));
    }
}

static void toasts_draw(void)
{
    int       y  = 112;
    const int sc = ts(15);
    for (int i = 0; i < ntoasts; i++) {
        toast_t     *t   = &toasts[i];
        const double age = now_t - t->t;
        if (age > 3.0) {
            memmove(&toasts[i], &toasts[i + 1], sizeof(toast_t) * (size_t)(ntoasts - i - 1));
            ntoasts--;
            i--;
            continue;
        }
        double a = 1, dy = 0;
        if (age < 0.25) {
            a  = age / 0.25;
            dy = -8 * (1 - a);
        } else if (age > 2.6) {
            a  = 1 - (age - 2.6) / 0.4;
            dy = -6 * (1 - a);
        }
        char      lines[MAX_LINES][160];
        const int maxw = (int)mind(460, V.W - 32) - 6 - 2 - 26;
        const int n    = wrap(TINY, sc, t->text, maxw, lines);
        int       lw   = 0;
        for (int k = 0; k < n; k++) {
            const int w = tw(TINY, sc, lines[k]);
            lw          = w > lw ? w : lw;
        }
        const int    w = lw + 26 + 8, h = n * 19 + 12 + 4;
        const int    x = (V.W - w) / 2, yy = y + (int)dy;
        const double keep = ua;
        ua                = a;
        box(x, yy + 3, w, h, RGBA(0, 0, 0, 0.5));
        box(x + 2, yy + 2, w - 4, h - 4, C_PANEL);
        frame(x, yy, w, h, 2, C_EDGE_DARK);
        box(x, yy, 6, h, t->kind == TOAST_GOOD ? C_GOOD : t->kind == TOAST_BAD ? C_BAD : C_LICHEN);
        for (int k = 0; k < n; k++) {
            const int lx = x + 6 + (w - 8 - tw(TINY, sc, lines[k])) / 2;
            text(TINY, sc, lx, yy + 6 + 14 + k * 19, lines[k], C_BIRCH);
        }
        ua = keep;
        y += h + 6;
    }
}

static void banner_draw(void)
{
    if (banner_t < 0) {
        return;
    }
    const double age = now_t - banner_t, T = 4.2;
    if (age > T) {
        banner_t = -1;
        return;
    }
    const double k = age / T;
    double       a = 1, dy = 0;
    if (k < 0.1) {
        a  = k / 0.1;
        dy = 14 * (1 - a);
    } else if (k > 0.8) {
        const double q = (k - 0.8) / 0.2;
        a              = 1 - q;
        dy             = -8 * q;
    }
    const double keep = ua;
    ua                = a;
    char title[64];
    upper(title, sizeof(title), banner_title);
    const int sc = js(clampd(V.W * 0.084, 46, 92));
    const int sp = (int)(sc * 15 * 1350 / 750.0 * 0.05 + 0.5);
    const int w  = pf_width(JERSEY, sc, title, sp);
    const int y0 = (int)(V.H * 0.27 + dy);
    const int base = y0 + 15 * sc + 2 * sc;
    text_shadow(JERSEY, sc, (V.W - w) / 2, base, title, C_BIRCH, HEX(0x0b100d), 4, sp);
    const int ly = base + 12;
    box(V.W / 2 - 32 + 2, ly + 2, 64, 4, HEX(0x0b100d));
    box(V.W / 2 - 32, ly, 64, 4, C_EMBER);
    char      lines[MAX_LINES][160];
    const int ssc = ts(clampd(V.W * 0.022, 15, 19));
    const int n   = wrap(TINY, ssc, banner_sub, (int)mind(460, V.W - 32), lines);
    for (int i = 0; i < n; i++) {
        const int lw = tw(TINY, ssc, lines[i]);
        text_shadow(TINY, ssc, (V.W - lw) / 2, ly + 4 + 10 + 16 + i * 25, lines[i], C_BIRCH, HEX(0x0b100d), 2, 0);
    }
    ua = keep;
}

static void prompt_draw(void)
{
    const state_t    *S  = G.S;
    const interact_t *it = &G.it;
    if (!it->on || S->build >= 0 || S->player.dead || build_open) {
        return;
    }
    const int sc  = ts(16);
    const int kw  = tw(TINY, 2, "E") + 18 + 4;
    const int w   = 2 + 5 + kw + 9 + tw(TINY, sc, it->label) + 14 + 2;
    const int h   = 36;
    const int x   = (V.W - w) / 2, y = V.H - 28 - h;
    const int hot = it->hot;
    card(x, y, w, h, 1, hot ? C_EMBER : C_EDGE);
    if (hot) {
        frame(x, y, w, h, 2, HEX(0x7a3410));
    }
    if (it->disabled) {
        kbd(x + 7, y + 7, "E", 2, RGBA(236, 228, 210, 0.16), C_LICHEN, RGBA(0, 0, 0, 0), 9, 22);
    } else {
        kbd(x + 7, y + 7, "E", 2, C_EMBER, C_EMBER_INK, HEX(0x7a3410), 9, 22);
    }
    uint32_t c = it->disabled ? C_LICHEN : hot ? (fmod(now_t, 0.3) < 0.15 ? C_EMBER_HOT : C_BIRCH) : C_BIRCH;
    text(TINY, sc, x + 7 + kw + 9, y + 23, it->label, c);
    hit(x - 2, y - 2, w + 4, h + 4, A_BLOCK, 0);
}

/* -- the craft panel -------------------------------------------------------------------------- */

static int craft_row_y[N_RECIPES], craft_row_h[N_RECIPES];
static int craft_list_h, craft_reveal = -1;

static void ui_craft_reveal(int i)
{
    craft_reveal = i;
}

static void craft_panel(void)
{
    const state_t  *S   = G.S;
    const player_t *p   = &S->player;
    const int       w   = (int)mind(360, V.W - 32);
    const int       x   = V.W - 16 - w, y = 232, h = V.H - 232 - 16;
    if (h < 120) {
        return;
    }
    card(x, y, w, h, 1, C_EDGE);
    hit(x - 2, y - 2, w + 4, h + 4, A_BLOCK, 0);
    /* the head */
    const int hy = y + 2;
    text(TINY, ts(21), x + 2 + 16, hy + 12 + 20, "Craft", C_BIRCH);
    const int near = game_near_bench();
    const char *note = near ? "At workbench" : game_has_bench() ? "Workbench out of reach" : "";
    text(TINY, ts(13), x + 2 + 16 + tw(TINY, ts(21), "Craft") + 10, hy + 12 + 20, note, C_GOOD);
    const int xx = x + w - 2 - 12 - 22;
    text(TINY, 3, xx + 2, hy + 12 + 20, "\xc3\x97", hovering(xx, hy + 8, 24, 28) ? C_BIRCH : C_LICHEN);
    hit(xx - 4, hy + 6, 30, 32, A_CRAFT_CLOSE, 0);
    const int head_h = 12 + 28 + 8;
    box(x + 2, hy + head_h, w - 4, 2, C_EDGE_DARK);
    /* the list, clipped to the panel and scrolled */
    const int ly = hy + head_h + 2, lh = y + h - 2 - ly;
    const int lx = x + 2 + 8, lw = w - 4 - 16;
    surf_t    full = win;
    win.px += (size_t)ly * (size_t)win.stride;
    win.h = lh;
    /* rows' heights first, for scrolling */
    char      dl[N_RECIPES][MAX_LINES][160];
    int       dn[N_RECIPES];
    const int body_x = 48 + 10, btn_w = 70;
    int       yy = 4;
    for (int r = 0; r < N_RECIPES; r++) {
        dn[r]          = wrap(TINY, ts(13.5), RECIPES[r].desc, lw - 12 - body_x - 10 - btn_w, dl[r]);
        craft_row_y[r] = yy;
        craft_row_h[r] = 8 + 20 + 2 + dn[r] * 18 + 4 + 26 + 8;
        yy += craft_row_h[r] + 2;
    }
    craft_list_h = yy + 10;
    const double max_scroll = maxd(0, craft_list_h - lh);
    if (craft_reveal >= 0) {
        const int r = craft_reveal;
        if (craft_row_y[r] < craft_scroll) {
            craft_scroll = craft_row_y[r];
        } else if (craft_row_y[r] + craft_row_h[r] > craft_scroll + lh) {
            craft_scroll = craft_row_y[r] + craft_row_h[r] - lh;
        }
        craft_reveal = -1;
    }
    craft_scroll = clampd(craft_scroll, 0, max_scroll);
    const int sy = (int)craft_scroll;
    for (int r = 0; r < N_RECIPES; r++) {
        const recipe_t *rc = &RECIPES[r];
        const int       ry = craft_row_y[r] - sy;
        if (ry + craft_row_h[r] < 0 || ry > lh) {
            continue;
        }
        char        why_buf[64];
        const char *why   = game_craft_reason(r, why_buf, sizeof(why_buf));
        const int   owned = why != NULL && strcmp(why, "Owned") == 0;
        const int   locked = rc->bench && !near && !owned;
        const double keep = ua;
        if (owned) {
            ua *= 0.5;
        }
        const int rx = lx + 6;
        char      key[4];
        snprintf(key, sizeof(key), "%d", (r + 1) % 10);
        const int icon_id = rc->gear >= 0 ? IC_GEAR + rc->gear : IC_ITEM + rc->item;
        {
            const double k2 = ua;
            if (locked) {
                ua *= 0.5;
            }
            icon_at(icon24(icon_id), rx, ry + (craft_row_h[r] - 48) / 2, 2);
            ua = k2;
        }
        kbd(lx, ry + 5, key, 1, HEX(0x2a3630), C_BIRCH, HEX(0x0b110e), 4, 13);
        const int bx = rx + body_x;
        char      name[48];
        if (rc->gear >= 0) {
            snprintf(name, sizeof(name), "%s", GEAR[rc->gear].name);
        } else if (rc->n > 1) {
            snprintf(name, sizeof(name), "%s \xc3\x97%d", ITEMS[rc->item].name, rc->n);
        } else {
            snprintf(name, sizeof(name), "%s", ITEMS[rc->item].name);
        }
        int nx = bx + text(TINY, ts(16), bx, ry + 8 + 15, name, C_BIRCH);
        if (rc->bench) {
            nx += 6;
            const int rw = pf_width(TINY, 1, "WORKBENCH", 1) + 12 + 4;
            frame(nx, ry + 8 + 2, rw, 16, 2, C_LINE);
            text_sp(TINY, 1, nx + 8, ry + 8 + 2 + 12, "WORKBENCH", C_LICHEN, 1);
        }
        int dy = ry + 8 + 20 + 2;
        for (int k = 0; k < dn[r]; k++) {
            text(TINY, ts(13.5), bx, dy + 13, dl[r][k], C_LICHEN);
            dy += 18;
        }
        dy += 4;
        int cx = bx;
        for (int k = 0; k < rc->cost.n; k++) {
            const int it   = rc->cost.item[k];
            const int have = p->inv[it], need = rc->cost.amt[k];
            icon_at(icon24(IC_ITEM + it), cx, dy, 1);
            char amt[16];
            snprintf(amt, sizeof(amt), "%d/%d", have < need ? have : need, need);
            cx += 24 + 3;
            cx += text(TINY, ts(13), cx, dy + 17, amt, have < need && !owned ? C_BAD : C_BIRCH) + 10;
        }
        /* the button */
        const char *bl    = owned ? "Owned" : "Craft";
        const int   bw    = tw(TINY, ts(14), bl) + 24 + 4;
        const int   bxx   = lx + lw - bw - 6, byy = ry + (craft_row_h[r] - 32) / 2;
        const int   ready = why == NULL;
        if (ready) {
            box(bxx, byy, bw, 32, HEX(0x5a2408));
            box(bxx + 2, byy + 2, bw - 4, 28, C_EMBER);
            box(bxx + 2, byy + 27, bw - 4, 3, RGBA(0, 0, 0, 0.3));
            text(TINY, ts(14), bxx + 14, byy + 21, bl, C_EMBER_INK);
        } else {
            const double k2 = ua;
            ua *= 0.6;
            frame(bxx, byy, bw, 32, 2, C_LINE);
            text(TINY, ts(14), bxx + 14, byy + 21, bl, C_LICHEN);
            ua = k2;
        }
        if (byy + ly >= ly && byy + 32 <= lh) {
            hit(bxx, ly + byy, bw, 32, A_CRAFT, r);
        }
        ua = keep;
        if (r < N_RECIPES - 1) {
            box(lx, ry + craft_row_h[r], lw, 2, RGBA(0, 0, 0, 0.3));
        }
    }
    win = full;
}

/* -- the build bar ---------------------------------------------------------------------------- */

static void build_bar(void)
{
    const state_t *S   = G.S;
    const int      cur = S->build;
    const int      cw = 80, gap = 5, n = N_STRUCTS + 1;
    const int      done_w = tw(TINY, ts(15), "Done") + 32 + 4;
    const int      list_w = 6 + n * cw + (n) * gap + done_w + 6 + 4;
    const int      list_h = 4 + 12 + 96;
    const int      x = (V.W - list_w) / 2, y = V.H - 16 - list_h;
    /* the info line above */
    char        info[256];
    const int   id   = build_info >= 0 ? build_info : cur;
    const int   keys = in_auto_aim();
    if (id == BUILD_DEMOLISH) {
        snprintf(info, sizeof(info), "%s",
                 keys ? "Face something you built and press J to take it down. Esc to stop."
                      : "Click something you built to take it down. Right click or Esc to stop.");
    } else if (id >= 0) {
        const struct_def_t *def    = &STRUCTS[id];
        const char         *reason = NULL;
        if (cur == id && G.ghost.on && !G.ghost.ok) {
            reason = G.ghost.reason;
        } else if (def->bench && !game_has_bench()) {
            reason = "Build a workbench first";
        }
        snprintf(info, sizeof(info), "%s: %s%s%s", def->name, def->desc, reason ? " \xc2\xb7 " : keys && cur == id ? " \xc2\xb7 J to place" : "",
                 reason ? reason : "");
    } else {
        snprintf(info, sizeof(info), "%s",
                 keys ? "Pick something to build (1-0), then press J to place it in front of you. Hold J and walk sideways for a row of walls."
                      : "Pick something to build (1-0), then click the ground. Hold and drag for walls.");
    }
    char      lines[MAX_LINES][160];
    const int sc = ts(14);
    const int nl = wrap(TINY, sc, info, (int)mind(640, V.W - 32) - 28, lines);
    int       iw = 0;
    for (int i = 0; i < nl; i++) {
        const int w = tw(TINY, sc, lines[i]);
        iw          = w > iw ? w : iw;
    }
    const int ih = nl * 18 + 10 + 4, iwb = iw + 24 + 4;
    const int ix = (V.W - iwb) / 2, iy = y - 6 - ih;
    box(ix, iy + 3, iwb, ih, RGBA(0, 0, 0, 0.5));
    box(ix + 2, iy + 2, iwb - 4, ih - 4, C_PANEL);
    frame(ix, iy, iwb, ih, 2, C_EDGE_DARK);
    for (int i = 0; i < nl; i++) {
        const int lw = tw(TINY, sc, lines[i]);
        text(TINY, sc, (V.W - lw) / 2, iy + 2 + 5 + 13 + i * 18, lines[i], C_BIRCH);
    }
    hit(ix, iy, iwb, ih, A_BLOCK, 0);
    /* the cards */
    card(x, y, list_w, list_h, 1, C_EDGE);
    hit(x - 2, y - 2, list_w + 4, list_h + 4, A_BLOCK, 0);
    const int bench = game_has_bench();
    int       cx    = x + 2 + 6;
    const int cy    = y + 2 + 6;
    build_info      = -1;
    for (int i = 0; i < n; i++) {
        const int sid = i < N_STRUCTS ? i : BUILD_DEMOLISH;
        const int ch  = list_h - 4 - 12;
        const int on  = cur == sid;
        const int hov = hovering(cx, cy, cw, ch);
        if (hov) {
            build_info = sid;
        }
        box(cx, cy, cw, ch, on ? HEX(0x4a2a14) : hov ? RGBA(236, 228, 210, 0.09) : RGBA(236, 228, 210, 0.04));
        if (on) {
            frame(cx, cy, cw, ch, 2, C_EMBER);
        }
        char key[4];
        snprintf(key, sizeof(key), "%s", sid == BUILD_DEMOLISH ? "X" : (char[]){ (char)('0' + (i + 1) % 10), 0 });
        double keep = ua;
        if (sid != BUILD_DEMOLISH) {
            char buf[64];
            const struct_def_t *def = &STRUCTS[sid];
            if ((def->bench && !bench) || game_missing(&def->cost, buf, sizeof(buf)) != NULL) {
                ua *= 0.45;
            }
        }
        icon_at(icon24(sid == BUILD_DEMOLISH ? IC_DEMOLISH : IC_STRUCT + sid), cx + (cw - 48) / 2, cy + 7, 2);
        ua = keep;
        kbd(cx + 4, cy + 4, key, 1, HEX(0x2a3630), C_BIRCH, HEX(0x0b110e), 4, 13);
        const char *name = sid == BUILD_DEMOLISH ? "Remove" : STRUCTS[sid].name;
        char        nl2[MAX_LINES][160];
        const int   nn = wrap(TINY, ts(12), name, cw - 8, nl2);
        int         ty = cy + 7 + 48 + 2;
        for (int k = 0; k < nn; k++) {
            const int lw = tw(TINY, ts(12), nl2[k]);
            text(TINY, ts(12), cx + (cw - lw) / 2, ty + 11, nl2[k], C_BIRCH);
            ty += 13;
        }
        ty += 2;
        if (sid == BUILD_DEMOLISH) {
            const int lw = tw(TINY, 1, "Refunds half");
            text(TINY, 1, cx + (cw - lw) / 2, ty + 9, "Refunds half", C_LICHEN);
        } else {
            const cost_t *c = &STRUCTS[sid].cost;
            int           total = 0;
            char          amt[3][8];
            for (int k = 0; k < c->n; k++) {
                snprintf(amt[k], 8, "%d", c->amt[k]);
                total += 12 + 1 + tw(TINY, ts(12), amt[k]) + (k ? 4 : 0);
            }
            int ax = cx + (cw - total) / 2;
            if (total > cw - 4) {
                ax = cx + 2;
            }
            for (int k = 0; k < c->n; k++) {
                if (k) {
                    ax += 4;
                }
                icon_at(icon12(IC_ITEM + c->item[k]), ax, ty, 1);
                ax += 13;
                const int short_ = G.S->player.inv[c->item[k]] < c->amt[k];
                ax += text(TINY, ts(12), ax, ty + 11, amt[k], short_ ? C_BAD : C_BIRCH);
            }
        }
        hit(cx, cy, cw, ch, A_BUILD_PICK, sid);
        cx += cw + gap;
    }
    /* Done */
    const int dh = list_h - 4 - 12;
    box(cx, cy, done_w, dh, HEX(0x5a2408));
    box(cx + 2, cy + 2, done_w - 4, dh - 4, C_EMBER);
    box(cx + 2, cy + 2, done_w - 4, 2, RGBA(255, 255, 255, 0.25));
    box(cx + 2, cy + dh - 6, done_w - 4, 4, RGBA(0, 0, 0, 0.25));
    text(TINY, ts(15), cx + 18, cy + dh / 2 + 5, "Done", C_EMBER_INK);
    hit(cx, cy, done_w, dh, A_BUILD_DONE, 0);
}

/* -- buttons of the screens ------------------------------------------------------------------- */

static int nbuttons;  /* on the screen being drawn, for the focus */
static int top_screen; /* the screen being drawn is the one on top */

static hit_t menu_cur[32];
static int   nmenu_cur;

static void menu_start(void)
{
    nbuttons  = 0;
    nmenu_cur = 0;
}

static void menu_add(int x, int y, int w, int h, int action, int arg)
{
    if (nmenu_cur < 32) {
        menu_cur[nmenu_cur++] = (hit_t){ x, y, w, h, action, arg };
    }
    hit(x, y, w, h, action, arg);
}

static void button(int x, int y, int w, const char *label, int primary, int action, int arg)
{
    const int idx     = nbuttons++;
    const int focused = top_screen && idx == focus;
    const int hov     = hovering(x, y, w, 48);
    const int dx      = focused || hov ? 4 : 0;
    x += dx;
    box(x, y + 3, w, 48, RGBA(0, 0, 0, 0.5));
    box(x, y, w, 48, primary ? HEX(0x5a2408) : C_EDGE_DARK);
    box(x + 2, y + 2, w - 4, 44, primary ? (hov ? HEX(0xff9a55) : C_EMBER) : hov ? HEX(0x2e3c34) : HEX(0x24302a));
    box(x + 2, y + 2, w - 4, 2, primary ? RGBA(255, 255, 255, 0.3) : RGBA(255, 255, 255, 0.08));
    box(x + 2, y + 42, w - 4, 4, RGBA(0, 0, 0, primary ? 0.25 : 0.3));
    text(TINY, ts(18), x + 2 + 22, y + 29, label, primary ? C_EMBER_INK : C_BIRCH);
    if (focused) {
        frame(x - 5, y - 5, w + 10, 58, 3, C_EMBER_HOT);
    }
    menu_add(x - dx, y, w + dx, 48, action, arg);
}

static int button_w(const char *label)
{
    const int w = tw(TINY, ts(18), label) + 44 + 4;
    return w < 210 ? 210 : w;
}

static void dim(void)
{
    box(0, 0, V.W, V.H, RGBA(8, 12, 10, 0.66));
    hit(0, 0, V.W, V.H, A_BLOCK, 0);
    menu_start();
}

static int text_block(const pfont_t *f, int sc, int x, int y, int maxw, const char *s, uint32_t c, int line_h)
{
    char      lines[MAX_LINES][160];
    const int n = wrap(f, sc, s, maxw, lines);
    for (int i = 0; i < n; i++) {
        text(f, sc, x, y + i * line_h, lines[i], c);
    }
    return n * line_h;
}

/* -- the screens ------------------------------------------------------------------------------ */

/* The glow behind the title's EMBER: the word's shape blurred - three box
 * blurs each way, near enough a gaussian - in the ember colour at 45%.
 * Made once for a size, since a blur of a word this big every frame would
 * cost more than the whole world does. */
#define GLOW_PAD 44

static const surf_t *ember_glow(int sc, int sp)
{
    static surf_t glow;
    static int    made_sc = -1;
    if (made_sc == sc) {
        return &glow;
    }
    made_sc = sc;
    surf_free(&glow);
    const int tw_ = pf_width(JERSEY, sc, "EMBER", sp), th = JERSEY->height * sc;
    const int w = tw_ + 2 * GLOW_PAD, h = th + 2 * GLOW_PAD;
    surf_init(&glow, w, h);
    pf_draw(&glow, JERSEY, sc, GLOW_PAD, GLOW_PAD + JERSEY->ascent * sc, "EMBER", HEX(0xffffff), sp);
    float *a = malloc(sizeof(float) * (size_t)w * (size_t)h), *b = malloc(sizeof(float) * (size_t)w * (size_t)h);
    for (int i = 0; i < w * h; i++) {
        a[i] = (float)(glow.px[i] >> 24) / 255;
    }
    const int r = 12; /* three passes of this: a blur of about 12 pixels */
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < h; y++) {
            float s = 0;
            for (int x = -r; x <= r; x++) {
                s += x >= 0 && x < w ? a[y * w + x] : 0;
            }
            for (int x = 0; x < w; x++) {
                b[y * w + x] = s / (2 * r + 1);
                const int out = x - r, in = x + r + 1;
                s += (in < w ? a[y * w + in] : 0) - (out >= 0 ? a[y * w + out] : 0);
            }
        }
        for (int x = 0; x < w; x++) {
            float s = 0;
            for (int y = -r; y <= r; y++) {
                s += y >= 0 && y < h ? b[y * w + x] : 0;
            }
            for (int y = 0; y < h; y++) {
                a[y * w + x] = s / (2 * r + 1);
                const int out = y - r, in = y + r + 1;
                s += (in < h ? b[in * w + x] : 0) - (out >= 0 ? b[out * w + x] : 0);
            }
        }
    }
    for (int i = 0; i < w * h; i++) {
        const uint32_t al = (uint32_t)(a[i] * 0.45f * 255 + 0.5f);
        glow.px[i]        = al << 24 | (255 * al / 255) << 16 | (138 * al / 255) << 8 | (61 * al / 255);
    }
    free(a);
    free(b);
    return &glow;
}

static void title_screen(void)
{
    /* (the gradient behind the title is the compositor's: render.c) */
    hit(0, 0, V.W, V.H, A_BLOCK, 0);
    menu_start();
    const int px = (int)clampd(V.W * 0.06, 20, 80);
    const int pb = (int)clampd(V.H * 0.08, 28, 88);
    /* whether there is a run to continue: read once a showing, as the
     * page's refreshTitle() did, not every frame */
    if (title_save < 0) {
        title_save = game_has_save(&title_save_day);
    }
    const int has_save = title_save, has_save_day = title_save_day;
    /* From the bottom up, as the page aligned it. The page scrolled when a
     * short window could not hold it all; here the logo, sized by the
     * width, comes down a step at a time until the block fits. */
    char      lede[MAX_LINES][160];
    const int lede_n = wrap(TINY, ts(19), "Gather by day, keep your fire burning, and hold out against the predators that come each night. Every night brings more of them.", 42 * 10, lede);
    const int nb  = has_save ? 3 : 2;
    int       lsc = js(clampd(V.W * 0.14, 72, 160)), logo_line, h;
    for (;;) {
        logo_line = (int)(lsc * 15 * 1350 / 750.0 * 0.82);
        h         = 20 + 10 + logo_line * 2 + 18 + lede_n * 28 + 22 + nb * 48 + (nb - 1) * 10 + 6 + 14 + 22;
        if (h <= V.H - pb - 24 || lsc <= 2) {
            break;
        }
        lsc--;
    }
    int y = V.H - pb - h;
    if (y < 24) {
        y = 24;
    }
    text_sp(TINY, ts(13), px, y + 14, "HUNT \xc2\xb7 CAMP \xc2\xb7 BUILD \xc2\xb7 SURVIVE THE NIGHT", C_LICHEN, 2);
    y += 20 + 10;
    const int sp    = (int)(lsc * 15 * 1350 / 750.0 * 0.02 + 0.5);
    const int base1 = y + (int)(0.688 * lsc * 27);
    text_shadow(JERSEY, lsc, px, base1, "LAST", C_BIRCH, HEX(0x0b100d), 6, sp);
    /* EMBER flickers, now and then */
    const double ft = fmod(now_t, 3.4) / 3.4;
    const double fl = ft >= 0.45 && ft < 0.48 ? 0.86 : ft >= 0.72 && ft < 0.74 ? 0.93 : 1;
    const double keep = ua;
    ua *= fl;
    /* a soft glow behind it, as the page's text-shadow: 0 0 34px */
    const surf_t *glow = ember_glow(lsc, sp);
    surf_blit(&win, glow, px - GLOW_PAD, base1 + logo_line - JERSEY->ascent * lsc - GLOW_PAD, glow->w, glow->h, ua);
    text_shadow(JERSEY, lsc, px, base1 + logo_line, "EMBER", C_EMBER, HEX(0x3a1606), 6, sp);
    ua = keep;
    y += logo_line * 2 + 18;
    for (int i = 0; i < lede_n; i++) {
        text(TINY, ts(19), px, y + 20 + i * 28, lede[i], RGBA(236, 228, 210, 0.88));
    }
    y += lede_n * 28 + 22;
    if (has_save) {
        char c[32];
        snprintf(c, sizeof(c), "Continue \xc2\xb7 Day %d", has_save_day);
        button(px, y, button_w(c), c, 1, A_CONTINUE, 0);
        y += 58;
    }
    button(px, y, button_w("New run"), "New run", 1, A_NEW, 0);
    y += 58;
    button(px, y, button_w("How to play"), "How to play", 0, A_HELP, 0);
    y += 48 + 6 + 14;
    char best[96];
    if (PREFS.best_nights > 0) {
        snprintf(best, sizeof(best), "Longest run: %d %s \xc2\xb7 %d predators", PREFS.best_nights,
                 PREFS.best_nights == 1 ? "night" : "nights", PREFS.best_kills);
    } else {
        snprintf(best, sizeof(best), "No runs yet. The first night is the hardest.");
    }
    text(TINY, ts(14), px, y + 14, best, C_LICHEN);
}

static int modal(int w, int h, int *x, int *y)
{
    w  = (int)mind(w, V.W - 32);
    *x = (V.W - w) / 2;
    *y = (V.H - h) / 2;
    if (*y < 16) {
        *y = 16;
    }
    card(*x, *y, w, h, 1, C_EDGE);
    return w;
}

static void pause_screen(void)
{
    dim();
    const int h = 4 + 24 + 54 + 8 + 24 + 22 + 4 * 48 + 3 * 10 + 6 + 24 + 4;
    int       x, y;
    modal(540, h, &x, &y);
    const int cx = x + 2 + 26;
    int       yy = y + 2 + 24;
    text_shadow(JERSEY, js(50), cx, yy + 4 + 2 * 21, "Paused", C_BIRCH, HEX(0x0b100d), 3, 0);
    yy += 54 + 8;
    char sub[96], clock[16];
    fmt_clock(clock, sizeof(clock), game_clock_minutes());
    snprintf(sub, sizeof(sub), "Day %d \xc2\xb7 %s \xc2\xb7 progress is saved", G.S->day, clock);
    text(TINY, ts(16), cx, yy + 16, sub, C_LICHEN);
    yy += 24 + 22;
    const char *labels[4]  = { "Resume", "How to play", sfx_muted() ? "Sound: off" : "Sound: on", "Save and quit" };
    const int   actions[4] = { A_RESUME, A_HELP, A_SOUND, A_QUIT };
    for (int i = 0; i < 4; i++) {
        button(cx, yy, button_w(labels[i]), labels[i], i == 0, actions[i], 0);
        yy += 58;
    }
}

static void over_screen(void)
{
    const state_t *S = G.S;
    dim();
    /* the perks taken, as tags */
    int counts[N_PERKS];
    memset(counts, 0, sizeof(counts));
    for (int i = 0; i < S->nperk_log; i++) {
        counts[S->perk_log[i]]++;
    }
    int ntags = 0;
    for (int i = 0; i < N_PERKS; i++) {
        ntags += counts[i] > 0;
    }
    char title[48];
    if (S->nights == 0) {
        snprintf(title, sizeof(title), "You did not see the dawn");
    } else {
        snprintf(title, sizeof(title), "You lasted %d %s", S->nights, S->nights == 1 ? "night" : "nights");
    }
    /* the title wraps, as the page's text-wrap: balance did */
    char      tl[MAX_LINES][160];
    const int wmax = (int)mind(540, V.W - 32) - 4 - 52;
    const int ntl  = wrap(JERSEY, js(50), title, wmax, tl);
    const int h    = 4 + 24 + 18 + ntl * 54 + 24 + 18 + 2 * 62 + 8 + (ntags ? 14 + 40 : 0) + 22 + 48 + 6 + 24 + 4;
    int       x, y;
    const int w  = modal(540, h, &x, &y);
    const int cx = x + 2 + 26, cw = w - 4 - 52;
    int       yy = y + 2 + 24;
    text_sp(TINY, ts(13), cx, yy + 12, "THE FIRE WENT OUT", C_LICHEN, 2);
    yy += 18;
    for (int i = 0; i < ntl; i++) {
        text_shadow(JERSEY, js(50), cx, yy + 4 + 2 * 21, tl[i], C_BIRCH, HEX(0x0b100d), 3, 0);
        yy += 54;
    }
    char best[64];
    const int bn = over_best_nights;
    if (over_best && S->nights > 0) {
        snprintf(best, sizeof(best), "A new personal best.");
    } else if (bn > 0) {
        snprintf(best, sizeof(best), "Your best is %d %s.", bn, bn == 1 ? "night" : "nights");
    } else {
        snprintf(best, sizeof(best), "Make it to the first dawn to set a record.");
    }
    text(TINY, ts(16), cx, yy + 16, best, C_LICHEN);
    yy += 24 + 18;
    const char *labels[6] = { "PREDATORS KILLED", "ANIMALS HUNTED", "FISH CAUGHT", "THINGS BUILT", "ITEMS CRAFTED",
                              "RESOURCES GATHERED" };
    const int   vals[6]   = { S->stats.predators, S->stats.hunted, S->stats.fish, S->stats.built, S->stats.crafted,
                              S->stats.gathered };
    const int   sw        = (cw - 16) / 3;
    for (int i = 0; i < 6; i++) {
        const int sx = cx + (i % 3) * (sw + 8), sy = yy + (i / 3) * 62;
        box(sx, sy, sw, 54, RGBA(0, 0, 0, 0.35));
        box(sx + 2, sy + 2, sw - 4, 50, RGBA(236, 228, 210, 0.05));
        text_sp(TINY, 1, sx + 11, sy + 8 + 9, labels[i], C_LICHEN, 1);
        char v[16];
        snprintf(v, sizeof(v), "%d", vals[i]);
        text(JERSEY, js(32), sx + 11, sy + 8 + 12 + 21, v, C_BIRCH);
    }
    yy += 2 * 62 + 8;
    int tx = cx;
    for (int i = 0; i < N_PERKS; i++) {
        if (!counts[i]) {
            continue;
        }
        char tag[48];
        if (counts[i] > 1) {
            snprintf(tag, sizeof(tag), "%s \xc3\x97%d", PERKS[i].name, counts[i]);
        } else {
            snprintf(tag, sizeof(tag), "%s", PERKS[i].name);
        }
        const int tw_ = tw(TINY, ts(13), tag) + 18 + 4;
        if (tx + tw_ > cx + cw) {
            tx = cx;
            yy += 28;
        }
        box(tx, yy, tw_, 24, RGBA(255, 138, 61, 0.35));
        box(tx + 2, yy + 2, tw_ - 4, 20, C_PANEL_SOL);
        box(tx + 2, yy + 2, tw_ - 4, 20, RGBA(255, 138, 61, 0.12));
        text(TINY, ts(13), tx + 11, yy + 17, tag, C_EMBER_HOT);
        tx += tw_ + 6;
    }
    yy += (ntags ? 40 : 0) + 22 - 18;
    button(cx, yy, button_w("New run"), "New run", 1, A_AGAIN, 0);
    button(cx + button_w("New run") + 10, yy, button_w("Title screen"), "Title screen", 0, A_TITLE, 0);
}

static void perks_screen(void)
{
    dim();
    const int w = (int)mind(880, V.W - 32);
    const int x = (V.W - w) / 2;
    const int card_h = 170;
    const int h      = 18 + 54 + 26 + 20 + card_h;
    int       y      = (V.H - h) / 2;
    text_sp(TINY, ts(13), x, y + 12, "DAWN", C_LICHEN, 2);
    y += 18;
    char title[48];
    snprintf(title, sizeof(title), "You survived night %d", perk_night);
    text_shadow(JERSEY, js(50), x, y + 4 + 2 * 21, title, C_BIRCH, HEX(0x0b100d), 3, 0);
    y += 54;
    text(TINY, ts(16), x, y + 16, "Pick one. It lasts for the rest of the run.", C_LICHEN);
    y += 26 + 20;
    static const char *const roman[4] = { "I", "II", "III", "IV" };
    const int                n        = nperk_choices;
    const int                cw       = (w - 14 * (n - 1)) / (n > 0 ? n : 1);
    for (int i = 0; i < n; i++) {
        const perk_def_t *pk  = &PERKS[perk_choices[i]];
        const int         lvl = G.S->perks[perk_choices[i]] + 1;
        /* in, a step at a time, one after another */
        const double age  = now_t - perks_t - i * 0.07;
        const double k    = age <= 0 ? 0 : age >= 0.4 ? 1 : floor(age / 0.1 + 1) / 4;
        const int    idx  = nbuttons++;
        const int    px   = x + i * (cw + 14);
        const int    hov  = hovering(px, y, cw, card_h);
        const int    lift = ((top_screen && idx == focus) || hov) ? -4 : 0;
        const int    py   = y + (int)(12 * (1 - k)) + lift;
        const double keep = ua;
        ua *= k;
        card(px, py, cw, card_h, 1, (top_screen && idx == focus) || hov ? C_EMBER : C_EDGE);
        const int cx = px + 2 + 18;
        int       yy = py + 2 + 18;
        int rx = cx + text(JERSEY, 2, cx, yy + 30, roman[lvl - 1 < 3 ? lvl - 1 : 3], C_EMBER) + 6;
        char of[16];
        snprintf(of, sizeof(of), "OF %s", roman[pk->max - 1 < 3 ? pk->max - 1 : 3]);
        text_sp(TINY, ts(12), rx, yy + 30, of, C_LICHEN, 1);
        yy += 32 + 6;
        text(TINY, ts(20), cx, yy + 21, pk->name, C_BIRCH);
        yy += 24 + 6;
        text_block(TINY, ts(16), cx, yy + 16, cw - 4 - 36, pk->desc, C_LICHEN, 22);
        char key[4];
        snprintf(key, sizeof(key), "%d", i + 1);
        kbd_std(px + cw - 2 - 14 - 20, py + 2 + 14, key, 2);
        ua = keep;
        menu_add(px, py, cw, card_h, A_PERK, perk_choices[i]);
    }
}

static void help_screen(void)
{
    dim();
    const int w  = (int)mind(960, V.W - 32);
    const int x  = (V.W - w) / 2;
    const int cw = w - 4 - 52;
    /* the content's height, then the card as tall as fits */
    static const char *const keys[][2] = {
        { "W A S D", "Move" },
        { "Shift", "Sprint" },
        { "Space", "Roll (dodges attacks)" },
        { "J", "Swing: chop, mine, fight" },
        { "K", "Shoot your bow" },
        { "E", "Feed fire, repair, load" },
        { "E", "At the shore: cast, reel in on a bite" },
        { "F  Q", "Eat \xc2\xb7 use a bandage" },
        { "C then 1-0", "Craft" },
        { "B then 1-0", "Build, then J places it" },
        { "M", "Sound on or off" },
        { "Esc", "Close panel \xc2\xb7 pause" },
    };
    static const char *const notes[] = {
        "A full campfire burns for about 3 minutes at night. Each log adds about 20 seconds.",
        "Stand next to a lit fire to warm up and to cook raw meat and fish.",
        "Wolves circle outside bright firelight for a few seconds before they attack.",
        "A lynx crouches before it pounces. Roll to the side.",
        "Bears ignore the light and tear through wood walls. Stone walls hold about three times longer.",
        "Raw food fills you a little but costs 4 health.",
        "With a fishing rod, press E at the shore to cast. Reel in the moment the float dips. Now and then you haul up a crate of supplies.",
        "A tent brings you back once if you fall.",
        "Snow starts on night 4. From day 7 it is winter, and even the days are cold.",
    };
    const int nkeys  = (int)(sizeof(keys) / sizeof(keys[0]));
    const int nnotes = (int)(sizeof(notes) / sizeof(notes[0]));
    const int two    = cw >= 2 * 250 + 26;
    const int colw   = two ? (cw - 26) / 2 : cw;
    char      intro[MAX_LINES][160];
    const int ni     = wrap(TINY, ts(16), "Each run is one stretch of days and nights. Gather and hunt while it is light. When night falls, predators come for you. Each night there are more of them. See how many dawns you can reach.", cw, intro);
    int       notes_h = 0;
    for (int i = 0; i < nnotes; i++) {
        char l[MAX_LINES][160];
        notes_h += wrap(TINY, ts(15), notes[i], colw - 18, l) * 21 + 7;
    }
    char      kn[MAX_LINES][160];
    const int nkn    = wrap(TINY, ts(14), "Swings and arrows aim for you. With a mouse, left click swings, right click shoots and you click the ground to build.", colw, kn);
    const int keys_h = nkeys * 34 + 10 + nkn * 20;
    const int body_h = two ? (keys_h > notes_h ? keys_h : notes_h) + 30 : keys_h + notes_h + 60;
    /* the content scrolls above a bar that keeps the button in reach */
    const int bar_h  = 22 + 48 + 24;
    const int full_h = 24 + 54 + 8 + ni * 23 + 18 + body_h;
    const int h      = full_h + bar_h < V.H - 32 ? full_h + bar_h : V.H - 32;
    const int y      = (V.H - h) / 2;
    const int view_h = h - 4 - bar_h;
    card(x, y, w, h, 1, C_EDGE);
    help_scroll = clampd(help_scroll, 0, maxd(0, full_h - view_h));
    surf_t full = win;
    win.px += (size_t)(y + 2) * (size_t)win.stride;
    win.h = view_h;
    const int cx = x + 2 + 26;
    int       yy = 24 - (int)help_scroll;
    text_shadow(JERSEY, js(50), cx, yy + 4 + 2 * 21, "How to play", C_BIRCH, HEX(0x0b100d), 3, 0);
    yy += 54 + 8;
    for (int i = 0; i < ni; i++) {
        text(TINY, ts(16), cx, yy + 16 + i * 23, intro[i], C_LICHEN);
    }
    yy += ni * 23 + 18;
    const int top = yy;
    text(TINY, ts(18), cx, yy + 16, "Keyboard", C_EMBER_HOT);
    yy += 26;
    for (int i = 0; i < nkeys; i++) {
        /* the keys as caps, the action to the right */
        int  kx = cx;
        char part[32];
        const char *k = keys[i][0];
        while (*k) {
            int n = 0;
            while (k[n] && k[n] != ' ') {
                n++;
            }
            snprintf(part, sizeof(part), "%.*s", n, k);
            if (strcmp(part, "then") == 0) {
                kx += text(TINY, ts(15), kx + 3, yy + 18, part, C_BIRCH) + 9;
            } else if (part[0]) {
                kx += kbd_std(kx, yy + 2, part, 2) + 3;
            }
            k += n;
            while (*k == ' ') {
                k++;
            }
        }
        const int aw = tw(TINY, ts(15), keys[i][1]);
        text(TINY, ts(15), cx + colw - aw, yy + 18, keys[i][1], C_LICHEN);
        box(cx, yy + 30, colw, 2, RGBA(0, 0, 0, 0.3));
        yy += 34;
    }
    yy += 10;
    for (int i = 0; i < nkn; i++) {
        text(TINY, ts(14), cx, yy + 14 + i * 20, kn[i], C_LICHEN);
    }
    int nx = two ? cx + colw + 26 : cx;
    yy     = two ? top : yy + nkn * 20 + 24;
    text(TINY, ts(18), nx, yy + 16, "Field notes", C_EMBER_HOT);
    yy += 26;
    for (int i = 0; i < nnotes; i++) {
        char      l[MAX_LINES][160];
        const int n = wrap(TINY, ts(15), notes[i], colw - 18, l);
        box(nx + 4, yy + 8, 4, 4, RGBA(236, 228, 210, 0.9));
        for (int k = 0; k < n; k++) {
            text(TINY, ts(15), nx + 18, yy + 15 + k * 21, l[k], RGBA(236, 228, 210, 0.9));
        }
        yy += n * 21 + 7;
    }
    win = full;
    if (full_h > view_h) {
        /* a thin rule where the content is cut, and how far down it is */
        box(x + 2, y + 2 + view_h, w - 4, 2, C_EDGE_DARK);
        const int track = view_h - 16, knob = (int)(track * (double)view_h / full_h);
        const int ky    = y + 2 + 8 + (int)((track - knob) * help_scroll / maxd(1, full_h - view_h));
        box(x + w - 2 - 8, y + 2 + 8, 3, track, RGBA(236, 228, 210, 0.08));
        box(x + w - 2 - 8, ky, 3, knob, RGBA(236, 228, 210, 0.35));
    }
    button(cx, y + 2 + view_h + 22, button_w("Got it"), "Got it", 1, A_HELP_CLOSE, 0);
}

/* -- the frame -------------------------------------------------------------------------------- */

static void hud(void)
{
    const state_t *S = G.S;
    const int      x = 16, y = 14;
    const int      bottom = status_card(x, y);
    tip_card(x, bottom + 8);
    /* the map and the buttons on the right */
    const int mx = V.W - 16 - 164;
    minimap_box(mx, y);
    int bx = V.W - 16;
    bx     = hud_button(bx, y + 164 + 8, IC_PAUSE, NULL, NULL, 0, A_PAUSE) - 6;
    bx     = hud_button(bx, y + 164 + 8, IC_BUILD, "Build", "B", build_open, A_BUILD_TOGGLE) - 6;
    bx     = hud_button(bx, y + 164 + 8, IC_CRAFT, "Craft", "C", craft_open, A_CRAFT_TOGGLE);
    inventory(x + 232 + 14, bx - 14, y);
    boss_bar();
    toasts_draw();
    banner_draw();
    prompt_draw();
    if (craft_open) {
        craft_panel();
    }
    if (build_open) {
        build_bar();
    }
    (void)S;
}

void ui_draw(gwin_t *w)
{

    win       = (surf_t){ w->px, w->w, w->h, w->stride };
    ua        = 1;
    nhits     = 0;
    nmenu_cur = 0;
    /* the screen on top has the keyboard: help, the perks, pause, the end,
     * the title - the page's activeScreen() */
    const int top = help_on ? 5 : perks_on ? 1 : pause_on && G.mode == MODE_PAUSED ? 3 : over_on ? 4 : title_on ? 2 : 0;
    if (hud_on && G.S != NULL) {
        hud();
    }
    if (perks_on) {
        top_screen = top == 1;
        perks_screen();
    }
    if (title_on) {
        top_screen = top == 2;
        title_screen();
    }
    if (pause_on && G.mode == MODE_PAUSED) {
        top_screen = top == 3;
        pause_screen();
    }
    if (over_on) {
        top_screen = top == 4;
        over_screen();
    }
    if (help_on) {
        top_screen = top == 5;
        help_screen();
    }
    memcpy(hits_prev, hits, sizeof(hit_t) * (size_t)nhits);
    nhits_prev = nhits;
    memcpy(menu_prev, menu_cur, sizeof(hit_t) * (size_t)nmenu_cur);
    nmenu_prev = nmenu_cur;
}
