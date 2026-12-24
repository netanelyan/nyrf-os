/* lastember: the game's window, its input and its loop - main.js and
 * input.js.
 *
 * One frame, as the original's requestAnimationFrame did it: the window's
 * events become the keys and buttons held and pressed (input.js kept the
 * same two sets), the menus and panels take their keys, the run steps
 * forward, the world is drawn, then the HUD over it, the sound is topped
 * up, and the frame is shown. Frames are paced to 60 a second; a slow one
 * passes at most 50 ms of game time, as the original's did.
 *
 * Keys are kept by what they are rather than by what Shift made of them -
 * 'a' for A, '1' for ! - so a held key reads the same with Shift down, as
 * the original's physical key codes did. A key the keyboard repeats is
 * held, not pressed again.
 *
 * What is kept between runs - the best run, whether the tutorial is done,
 * whether the sound is off - is a few lines in the home directory, next
 * to the saved run (game.c).
 *
 * For testing, the command line can start a run at once and move it on:
 *
 *   lastember --start          a new run, no title screen
 *   lastember --dusk           ...as the day ends
 *   lastember --night          ...with night about to fall
 *   lastember --dawn           ...with the night nearly over
 *   lastember --day N          ...on day N
 *   lastember --camp           ...with a camp built and a pack to use
 *   lastember --shore          ...standing at the water with a rod
 *   lastember --seed N         the same world, and the same luck, each time
 *   lastember --god            nothing hurts
 *   lastember --speed X        time runs X times as fast
 *   lastember --fps            the frame rate, on screen and on the serial line
 *
 * and `lastember --icon PATH` writes the launcher's icon (icon.c). */

#include "gfx.h"

input_t   IN;
prefs_t   PREFS;
options_t OPT;
double    PROF[PR_N];
uint64_t  PROF_T;

/* -- input ------------------------------------------------------------------------------------ */

static int shift_now;

/* A key as it is kept: the small letter, the digit under a shifted one
 * (a US keyboard, the PS/2 driver's map). */
static int fold(int key)
{
    static const char shifted[] = ")!@#$%^&*(";
    if (key >= 'A' && key <= 'Z') {
        return key + 32;
    }
    if (key > 0 && key < 0x80) {
        for (int i = 0; i < 10; i++) {
            if (key == shifted[i]) {
                return '0' + i;
            }
        }
    }
    return key & 0x1FF;
}

int in_down(int key)
{
    return IN.down[fold(key)];
}

int in_hit(int key)
{
    return IN.hit[fold(key)];
}

int in_shift(void)
{
    return shift_now;
}

uint64_t now_ns(void)
{
    return uptime_ns();
}

/* The game aims for the player (the keyboard, or no mouse yet) instead of
 * following the pointer. */
int in_auto_aim(void)
{
    return IN.kb_aim || !IN.has_mouse;
}

double in_mouse_idle(void)
{
    return (double)(uptime_ns() - IN.moved_at) / 1e9;
}

void in_set_kb_aim(int on)
{
    if (on && !IN.kb_aim) {
        IN.has_anchor = IN.has_mouse;
        IN.anchor_x   = IN.mx;
        IN.anchor_y   = IN.my;
    }
    IN.kb_aim = on;
}

void in_release_all(void)
{
    memset(IN.down, 0, sizeof(IN.down));
    IN.left  = 0;
    IN.right = 0;
}

/* -- files ------------------------------------------------------------------------------------ */

int file_write_all(const char *path, const char *data, size_t n)
{
    const int fd = open(path, O_WRITE);
    if (fd < 0) {
        return 0;
    }
    size_t done = 0;
    while (done < n) {
        const long w = write(fd, data + done, n - done);
        if (w <= 0) {
            break;
        }
        done += (size_t)w;
    }
    close(fd);
    return done == n;
}

char *file_read_all(const char *path, size_t *n)
{
    stat_t st;
    if (stat(path, &st) != 0 || st.type != 1) {
        return NULL;
    }
    const int fd = open(path, O_READ);
    if (fd < 0) {
        return NULL;
    }
    char  *buf  = malloc((size_t)st.size + 1);
    size_t done = 0;
    while (buf != NULL && done < st.size) {
        const long r = read(fd, buf + done, (size_t)st.size - done);
        if (r <= 0) {
            break;
        }
        done += (size_t)r;
    }
    close(fd);
    if (buf != NULL) {
        buf[done] = '\0';
    }
    *n = done;
    return buf;
}

void ensure_config_dir(void)
{
    mkdir("/home/root/.config");
    mkdir(CONFIG_DIR);
}

#define PREFS_PATH CONFIG_DIR "/prefs"

void prefs_save(void)
{
    char buf[160];
    const int n = snprintf(buf, sizeof(buf), "best %d %d %d\ntutorial %d\nmuted %d\n", PREFS.best_nights,
                           PREFS.best_kills, PREFS.best_day, PREFS.tutorial_done, PREFS.muted);
    ensure_config_dir();
    file_write_all(PREFS_PATH, buf, (size_t)n);
}

static void prefs_load(void)
{
    size_t n;
    char  *d = file_read_all(PREFS_PATH, &n);
    if (d == NULL) {
        return;
    }
    for (char *line = d; *line;) {
        char *end = strchr(line, '\n');
        if (end != NULL) {
            *end = '\0';
        }
        if (strncmp(line, "best ", 5) == 0) {
            char *p           = line + 5;
            PREFS.best_nights = atoi(p);
            p                 = strchr(p, ' ');
            PREFS.best_kills  = p != NULL ? atoi(p + 1) : 0;
            p                 = p != NULL ? strchr(p + 1, ' ') : NULL;
            PREFS.best_day    = p != NULL ? atoi(p + 1) : 0;
        } else if (strncmp(line, "tutorial ", 9) == 0) {
            PREFS.tutorial_done = atoi(line + 9);
        } else if (strncmp(line, "muted ", 6) == 0) {
            PREFS.muted = atoi(line + 6);
        }
        if (end == NULL) {
            break;
        }
        line = end + 1;
    }
    free(d);
}

/* -- test set-ups ----------------------------------------------------------------------------- */

static void place(int type, int tx, int ty)
{
    game_debug_place(type, tx, ty);
}

/* A camp like the one in the original's screenshots: a wall round two
 * sides, a gate, a tent and a workbench by the fire, a torch, spikes, and
 * a pack of everything. */
static void make_camp(void)
{
    state_t  *S = G.S;
    player_t *p = &S->player;
    const int c = WORLD_N / 2;
    for (int x = c - 4; x <= c + 2; x++) {
        place(x == c - 1 ? ST_GATE : ST_WALL, x, c - 3);
    }
    for (int y = c - 2; y <= c + 2; y++) {
        place(y == c + 1 ? ST_STONEWALL : ST_WALL, c - 4, y);
    }
    place(ST_TENT, c - 2, c - 1);
    place(ST_WORKBENCH, c - 2, c + 1);
    place(ST_TORCH, c + 1, c - 2);
    for (int x = c - 3; x <= c; x++) {
        place(ST_SPIKES, x, c + 3);
    }
    place(ST_SPRINGBOW, c + 2, c + 2);
    static const int stock[N_ITEMS] = { 27, 14, 9, 2, 0, 0, 16, 5, 0, 3, 2, 0, 1 };
    for (int i = 0; i < N_ITEMS; i++) {
        p->inv[i] += stock[i];
    }
    p->gear[G_AXE] = p->gear[G_PICK] = p->gear[G_SPEAR] = p->gear[G_BOW] = p->gear[G_ROD] = 1;
    for (int i = 0; i < MAX_STRUCTS; i++) {
        if (S->st[i].used && S->st[i].type == ST_SPRINGBOW) {
            S->st[i].ammo = 12;
        }
    }
    p->hunger = 37;
    ui_inv_dirty = 1;
}

/* The player at the water nearest the camp, facing it, a rod in hand. */
static void to_shore(void)
{
    player_t *p    = &G.S->player;
    const int c    = WORLD_N / 2;
    double    best = 1e30;
    int       bx = c, by = c;
    for (int ty = 3; ty < WORLD_N - 3; ty++) {
        for (int tx = 3; tx < WORLD_N - 3; tx++) {
            if (world_tile(tx, ty) != T_SAND || world_node(tx, ty) != NULL) {
                continue;
            }
            /* sand with water one tile away and open water two away */
            for (int k = 0; k < 4; k++) {
                static const int d[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
                if (world_water(tx + d[k][0], ty + d[k][1]) && world_water(tx + 2 * d[k][0], ty + 2 * d[k][1])) {
                    const double dd = dist2(tx, ty, c, c);
                    if (dd < best) {
                        best = dd;
                        bx = tx, by = ty;
                        p->aim = atan2(d[k][1], d[k][0]);
                    }
                }
            }
        }
    }
    p->x            = bx * TILE + TILE / 2;
    p->y            = by * TILE + TILE / 2;
    p->gear[G_ROD]  = 1;
    game_update_camera(0, 1);
}

static void setup_options(void)
{
    if (!OPT.start) {
        return;
    }
    ui_new_run();
    state_t *S = G.S;
    if (OPT.day > 1) {
        S->day = OPT.day;
    }
    if (OPT.camp) {
        make_camp();
    }
    if (OPT.shore) {
        to_shore();
    }
    if (OPT.dusk) {
        S->phase_t = CYCLE.day_len(S->day) - 2;
    }
    if (OPT.night) {
        S->phase   = PH_DUSK;
        S->phase_t = CYCLE.dusk_len - 1;
    }
    if (OPT.dawn) {
        S->phase   = PH_NIGHT;
        S->phase_t = CYCLE.night_len(S->day) - 3;
        S->wave_on = 1;
    }
}

static void parse_args(int argc, char **argv)
{
    OPT.speed = 1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--seed") == 0 && i + 1 < argc) {
            OPT.seed_set = 1;
            OPT.seed     = (uint32_t)atol(argv[++i]);
        } else if (strcmp(a, "--start") == 0) {
            OPT.start = 1;
        } else if (strcmp(a, "--dusk") == 0) {
            OPT.start = OPT.dusk = 1;
        } else if (strcmp(a, "--night") == 0) {
            OPT.start = OPT.night = 1;
        } else if (strcmp(a, "--dawn") == 0) {
            OPT.start = OPT.dawn = 1;
        } else if (strcmp(a, "--day") == 0 && i + 1 < argc) {
            OPT.start = 1;
            OPT.day   = atoi(argv[++i]);
        } else if (strcmp(a, "--camp") == 0) {
            OPT.start = OPT.camp = 1;
        } else if (strcmp(a, "--shore") == 0) {
            OPT.start = OPT.shore = 1;
        } else if (strcmp(a, "--god") == 0) {
            OPT.god = 1;
        } else if (strcmp(a, "--speed") == 0 && i + 1 < argc) {
            OPT.speed = atof(argv[++i]);
        } else if (strcmp(a, "--fps") == 0) {
            OPT.fps = 1;
        } else {
            printf("lastember: unknown option %s\n", a);
        }
    }
}

/* -- the loop --------------------------------------------------------------------------------- */

#define FRAME_NS 16666667ULL

static void on_event(gwin_t *w, const gevent_t *e)
{
    switch (e->type) {
    case EV_RESIZE: render_resize(w->w, w->h); break;
    case EV_KEY_DOWN: {
        if (e->mods & (MOD_CTRL | MOD_ALT)) {
            break;
        }
        const int k = fold((int)e->key);
        if (!IN.down[k]) {
            IN.hit[k] = 1;
        }
        IN.down[k] = 1;
        if (k == 'j' || k == 'k') {
            in_set_kb_aim(1);
        }
        break;
    }
    case EV_KEY_UP: IN.down[fold((int)e->key)] = 0; break;
    case EV_MOUSE_MOVE:
        if (e->x != IN.mx || e->y != IN.my) {
            IN.moved_at = uptime_ns();
        }
        IN.mx        = e->x;
        IN.my        = e->y;
        IN.has_mouse = 1;
        /* moving the mouse a little hands aiming back to it */
        if (IN.kb_aim && (!IN.has_anchor || hypotd(e->x - IN.anchor_x, e->y - IN.anchor_y) > 12)) {
            IN.kb_aim = 0;
        }
        ui_mouse_capture(e->x, e->y);
        break;
    case EV_MOUSE_DOWN:
        IN.mx        = e->x;
        IN.my        = e->y;
        IN.has_mouse = 1;
        if (ui_mouse_capture(e->x, e->y)) {
            ui_mouse_down(e->x, e->y, (int)e->button);
            break;
        }
        IN.kb_aim = 0;
        if (e->button == MOUSE_LEFT) {
            IN.left = IN.left_pressed = 1;
        }
        if (e->button == MOUSE_RIGHT) {
            IN.right = IN.right_pressed = 1;
        }
        break;
    case EV_MOUSE_UP:
        if (e->button == MOUSE_LEFT) {
            IN.left = 0;
        }
        if (e->button == MOUSE_RIGHT) {
            IN.right = 0;
        }
        break;
    case EV_WHEEL: ui_mouse_wheel(e->x, e->y, e->wheel); break;
    case EV_BLUR:
        /* away from the window, as away from the tab: let go, and pause */
        in_release_all();
        game_pause();
        break;
    default: break;
    }
}

static void fps_line(gwin_t *w, double fps, double ms)
{
    char line[64];
    snprintf(line, sizeof(line), "%.0f fps  %.1f ms", fps, ms);
    draw_fill_alpha(w, w->w - 170, w->h - 30, 160, 22, 0x000000, 160);
    draw_text(w, w->w - 162, w->h - 14, line, 14, 0x9fe08a, FACE_REGULAR);
}

int main(int argc, char **argv)
{
    /* the launcher's icon, and nothing else */
    if (argc == 3 && strcmp(argv[1], "--icon") == 0) {
        return icon_write(argv[2]) ? 0 : 1;
    }
    parse_args(argc, argv);
    gwin_t *w = win_open("Last Ember", 1280, 720, WIN_RESIZABLE, "/usr/share/icons/lastember.png");
    if (w == NULL) {
        printf("lastember: no window - is the desktop running?\n");
        return 1;
    }
    frand_seed(OPT.seed_set ? OPT.seed * 2654435761ULL + 1 : uptime_ns() * 6364136223846793005ULL + 1);
    prefs_load();
    sprites_init();
    render_init();
    render_resize(w->w, w->h);
    ui_init();
    sfx_init();
    game_new_world(OPT.seed_set ? OPT.seed : (uint32_t)(frand() * 1e9));
    G.mode = MODE_TITLE;
    ui_show_title();
    setup_options();

    uint64_t last = uptime_ns(), next = last, fps_at = last;
    int      frames = 0;
    double   work   = 0;
    double   shown_fps = 0, shown_ms = 0;
    for (;;) {
        gevent_t e;
        while (win_event(w, &e, 0)) {
            if (e.type == EV_CLOSE) {
                game_save();
                sfx_close();
                return 0;
            }
            on_event(w, &e);
        }
        const uint64_t t0 = uptime_ns();
        PROF_T            = t0;
        shift_now         = (win_mods() & MOD_SHIFT) != 0;
        double dt         = (double)(t0 - last) / 1e9;
        dt                = dt < 0 ? 0 : dt > 0.05 ? 0.05 : dt;
        last              = t0;
        dt *= OPT.speed;

        ui_keys();
        game_update(dt);
        prof(PR_UPDATE);
        render_frame(w, G.mode == MODE_PLAY || G.mode == MODE_TITLE ? dt : 0);
        render_minimap(dt);
        ui_update(dt);
        ui_draw(w);
        prof(PR_UI);
        double night, fire, snow;
        game_ambient_info(&night, &fire, &snow);
        sfx_ambient(dt, night, fire, snow);
        sfx_pump();
        prof(PR_SOUND);
        if (OPT.fps) {
            fps_line(w, shown_fps, shown_ms);
        }
        win_present(w);
        prof(PR_SHOW);
        memset(IN.hit, 0, sizeof(IN.hit));
        IN.left_pressed = IN.right_pressed = 0;

        /* the frame rate, and the time a frame's work took */
        const uint64_t t1 = uptime_ns();
        work += (double)(t1 - t0) / 1e6;
        frames++;
        if (t1 - fps_at >= 1000000000ULL) {
            shown_fps = frames * 1e9 / (double)(t1 - fps_at);
            shown_ms  = work / frames;
            if (OPT.fps) {
                static const char *const names[PR_N] = { "update", "ground", "objects", "light", "present",
                                                         "ui", "sound", "show" };
                char   line[256];
                size_t at = (size_t)snprintf(line, sizeof(line), "lastember: %.1f fps, %.2f ms a frame:", shown_fps,
                                             shown_ms);
                for (int i = 0; i < PR_N; i++) {
                    at += (size_t)snprintf(line + at, sizeof(line) - at, " %s %.2f", names[i], PROF[i] / frames);
                    PROF[i] = 0;
                }
                printf("%s\n", line);
            }
            fps_at = t1;
            frames = 0;
            work   = 0;
        }
        sfx_pump();
        next += FRAME_NS;
        const uint64_t now = uptime_ns();
        if (next > now) {
            sleep_ms((next - now) / 1000000);
        } else {
            next = now;
        }
    }
}

