/* Last Ember: a port of the browser game to nyrf, in C. What every file of
 * it shares: the balance tables (data.c), the world (world.c), the state
 * of a run and the simulation over it (game.c), and the calls between the
 * simulation and what shows it - the renderer (render.c), the HUD and its
 * menus (ui.c) and the sound (audio.c).
 *
 * The original is JavaScript (github.com/netanelyan/lastember). The port
 * keeps its shape on purpose: the same names for the same things, the same
 * constants, the same order of updates in a frame, so that a number tuned
 * there means the same here. Where JavaScript had an object with keys, C
 * has an enum and a table; where it had a growing array, C has a pool of a
 * fixed size with a "used" flag, big enough that nothing in a run fills it.
 *
 * Distances are world pixels (a tile is 48), times are seconds and angles
 * radians, as in the original. */
#ifndef LASTEMBER_H
#define LASTEMBER_H

#include <gui.h>

#define TAU      (2 * M_PI)
#define TILE     48
#define WORLD_N  80
#define WORLD_PX (TILE * WORLD_N)

/* -- small maths (util.c) -------------------------------------------------------------------- */

static inline double clampd(double v, double a, double b)
{
    return v < a ? a : v > b ? b : v;
}
static inline double lerpd(double a, double b, double t)
{
    return a + (b - a) * t;
}
static inline double inv_lerp(double a, double b, double v)
{
    return clampd((v - a) / (b - a), 0, 1);
}
static inline double dist2(double ax, double ay, double bx, double by)
{
    const double dx = ax - bx, dy = ay - by;
    return dx * dx + dy * dy;
}
static inline double distd(double ax, double ay, double bx, double by)
{
    return sqrt(dist2(ax, ay, bx, by));
}
static inline double maxd(double a, double b)
{
    return a > b ? a : b;
}
static inline double mind(double a, double b)
{
    return a < b ? a : b;
}

double   frand(void);                 /* Math.random(): [0, 1) */
void     frand_seed(uint64_t seed);
double   randf(double a, double b);   /* rand(a, b) */
int      randi(int a, int b);         /* a to b, both included */
int      chance(double p);
double   angle_diff(double a, double b);
double   approach_angle(double a, double b, double max_step);
double   damp(double rate, double dt);
double   ease_out_cubic(double t);
double   ease_in_out_sine(double t);
double   hypotd(double x, double y);

/* mulberry32, exactly as util.js has it, so a seed makes the same world. */
typedef struct {
    uint32_t s;
} rng_t;
static inline rng_t rng_make(uint32_t seed)
{
    return (rng_t){ seed };
}
double rng_next(rng_t *r);
double hash2(int x, int y, int seed);
double noise2(int seed, double x, double y);
double fbm(int seed, double x, double y, int oct);

void fmt_clock(char *out, size_t cap, double minutes);
void fmt_duration(char *out, size_t cap, double sec);

/* -- balance tables (data.c) ----------------------------------------------------------------- */

typedef struct {
    double (*day_len)(int day);
    double dusk_len;
    double (*night_len)(int night);
    double dawn_len;
} cycle_t;
extern const cycle_t CYCLE;

#define PLAYER_R        13
#define PLAYER_SPEED    170.0
#define PLAYER_SPRINT   1.55
#define PLAYER_DODGESPD 450.0
#define PLAYER_DODGET   0.2
#define PLAYER_DODGECOST 26.0
#define PLAYER_HUNGER   0.45
#define PLAYER_MAGNET   110.0
#define PLAYER_REACH    78.0
#define PLAYER_BUILDR   260.0

#define FIRE_MAXFUEL    100.0
#define FIRE_WOODFUEL   11.0
#define FIRE_BURNNIGHT  0.55
#define FIRE_BURNDAY    0.32
#define FIRE_STARTFUEL  70.0
#define FIRE_LIGHTBASE  90.0
#define FIRE_LIGHTPER   2.3
#define FIRE_HEATBASE   62.0
#define FIRE_HEATPER    1.0
#define FIRE_COOKR      96.0
#define FIRE_COOKTIME   1.1

enum {
    IT_WOOD, IT_STONE, IT_FIBER, IT_HIDE, IT_PELT, IT_FANG, IT_ARROW, IT_BERRIES, IT_MEAT, IT_FISH,
    IT_STEAK, IT_GRILLED, IT_BANDAGE, N_ITEMS
};
typedef struct {
    const char *id, *name;
    uint32_t    tint;
    int         is_food, hunger, heal, raw;
    int         cooks_to; /* or -1 */
    int         heal_item; /* a bandage's health */
} item_def_t;
extern const item_def_t ITEMS[N_ITEMS];

enum { G_AXE, G_PICK, G_SPEAR, G_BOW, G_BLADE, G_ARMOR, G_CLOAK, G_ROD, N_GEAR };
typedef struct {
    const char *id, *name;
} gear_def_t;
extern const gear_def_t GEAR[N_GEAR];
extern const int        GEAR_ORDER[N_GEAR];

/* The tools a hand can hold, for the melee table and the drawing. */
enum { TOOL_FIST, TOOL_AXE, TOOL_SPEAR, TOOL_BLADE, TOOL_PICK, TOOL_ROD };
typedef struct {
    double dmg, reach, arc, cd, kb;
} melee_t;
extern const melee_t MELEE[4]; /* fist, axe, spear, blade */

/* A cost, in the order the original lists it (which is the order it is
 * shown and the order "Need ..." looks at it). */
typedef struct {
    int n;
    int item[3];
    int amt[3];
} cost_t;

typedef struct {
    const char *id;
    int         gear;  /* or -1 */
    int         item;  /* or -1 */
    int         n;
    cost_t      cost;
    int         bench;
    const char *desc;
} recipe_t;
#define N_RECIPES 10
extern const recipe_t RECIPES[N_RECIPES];

enum {
    ST_CAMPFIRE, ST_WALL, ST_GATE, ST_TORCH, ST_SPIKES, ST_SNARE, ST_WORKBENCH, ST_TENT, ST_STONEWALL,
    ST_SPRINGBOW, N_STRUCTS
};
#define BUILD_DEMOLISH 100
typedef struct {
    const char *id, *name;
    cost_t      cost;
    double      hp;
    int         solid, block;
    double      circle; /* a round footprint's radius, or 0 for the whole tile */
    double      light;
    int         indestructible, bench, ammo_max;
    const char *desc;
} struct_def_t;
extern const struct_def_t STRUCTS[N_STRUCTS];

enum { CR_RABBIT, CR_DEER, CR_BOAR, CR_FISH, CR_WOLF, CR_LYNX, CR_BEAR, CR_ALPHA, N_CREATURES };
enum { K_PREY, K_BOAR, K_FISH, K_PREDATOR };
typedef struct {
    const char *id, *name;
    int         kind;
    double      hp, r, speed, run, flee, charge, dmg, range, windup, cd, struct_dmg;
    int         ndrops;
    int         drop_item[3], drop_n[3];
    double      fang;
    int         pounce, brave, boss;
} creature_def_t;
extern const creature_def_t CREATURES[N_CREATURES];

enum {
    P_SWIFT, P_VIGOR, P_WOODS, P_MASON, P_HEARTH, P_STOMACH, P_AIM, P_BRUTE, P_COAT, P_WIND, P_FORAGER,
    P_CARPENTER, P_FLETCHER, P_BLOOD, P_OWL, P_ANGLER, N_PERKS
};
typedef struct {
    const char *id, *name;
    int         max;
    const char *desc;
    int         needs; /* a gear, or -1 */
} perk_def_t;
extern const perk_def_t PERKS[N_PERKS];

#define FISH_WAIT0      2.4
#define FISH_WAIT1      5.5
#define FISH_BITEWINDOW 0.7
#define FISH_REACH      150.0
#define FISH_BIG        0.22
#define FISH_CRATE      0.1
typedef struct {
    int item, a, b;
} loot_t;
#define N_CRATELOOT 7
extern const loot_t CRATE_LOOT[N_CRATELOOT];

typedef struct {
    int wolves, lynx, bears, alpha;
} wave_def_t;
wave_def_t wave_for(int n);
double     night_hp_scale(int n);

/* -- the world (world.c) --------------------------------------------------------------------- */

enum { T_GRASS, T_FOREST, T_ROCKY, T_SAND, T_WATER };
enum { NK_TREE, NK_STUMP, NK_ROCK, NK_BUSH, NK_GRASS };
enum { SP_PINE, SP_OAK, SP_BIRCH };
#define TREE_R 12

typedef struct node {
    int    used;
    int    kind, tx, ty;
    double x, y;
    int    v;
    double rot;
    int    amt;
    double t, shake;
    int    species, autumn, ripe;
    double r, size;
    double grow, fade;
    int    fade_set;
} node_t;

struct strct;

typedef struct {
    uint32_t      seed;
    int           n;
    uint8_t       tiles[WORLD_N * WORLD_N];
    float         tone[WORLD_N * WORLD_N];
    node_t       *nodes[WORLD_N * WORLD_N];
    struct strct *structs[WORLD_N * WORLD_N];
    node_t        pool[WORLD_N * WORLD_N];
    int           rock_target;
    double        regrow_t, rock_t;
    uint32_t      version; /* bumps when what blocks changes: the path field and the minimap */
} world_t;

extern world_t *W;

void    world_init(world_t *w, uint32_t seed);
int     world_in(int tx, int ty);
int     world_tile(int tx, int ty);
int     world_water(int tx, int ty);
node_t *world_node(int tx, int ty);
struct strct *world_struct(int tx, int ty);
int     world_edge(int tx, int ty);
int     world_tile_open(int tx, int ty);
int     world_solid_node(const node_t *n);
int     world_line_clear(double x0, double y0, double x1, double y1);
node_t *world_add_node(int kind, int tx, int ty, rng_t *rng, int species);
void    world_remove_node(node_t *n);
/* Pushes a circle out of what is solid; the first structure it bumped. */
struct strct *world_collide(double *x, double *y, double r, int player);
void    world_update(double dt, int have_player, double px, double py);
/* A walkable spot on one of the terrains in types (a bit mask), or 0. */
int     world_random_spot(int types, double ax, double ay, double min_d, double max_d, double *x, double *y);
int     circle_overlaps_aabb(double x, double y, double r, double x0, double y0, double x1, double y1);

/* -- a run (game.c) -------------------------------------------------------------------------- */

enum { MODE_TITLE, MODE_PLAY, MODE_PAUSED, MODE_PERK, MODE_OVER };
enum { PH_DAY, PH_DUSK, PH_NIGHT, PH_DAWN };
enum {
    CS_IDLE, CS_FLEE, CS_HUNT, CS_STALK, CS_WINDUP, CS_STRIKE, CS_RECOVER, CS_CROUCH, CS_POUNCE, CS_CHARGE,
    CS_STUNNED
};

typedef struct strct {
    int    used, id, type, tx, ty;
    double x, y, hp, max_hp, flash, show_hp, t, cd;
    double fuel;
    int    ammo, armed;
    double aim;
} strct_t;

typedef struct creature {
    int      used, id, type;
    double   x, y, vx, vy, kx, ky, angle, hp, max_hp;
    int      state;
    double   st, wt, wdir, walk;
    int      moving, idle;
    double   flash, hp_show, atk_cd, seed, fear, stun, spawn_t, spike_cd, los_t;
    int      los;
    double   stalk_t;
    int      orbit;
    double   aggro, annoy, pounce_cd, buff_t, howl_t, flee_t;
    int      flee, night, brave, antlers;
    double   run_t, dodge;
    struct creature *fear_from;
    int      fear_from_id;
    int      dead, remove;
    strct_t *bump;
    double   progress;
    int      progress_set;
    double   charge_ang, strike_ang;
    int      hit_done;
    strct_t *atk_struct;
    int      atk_struct_id;
} creature_t;

typedef struct {
    double x, y, vx, vy, kx, ky, r, aim;
    double hp, max_hp, hunger, warmth, stamina;
    int    inv[N_ITEMS];
    int    gear[N_GEAR];
    double swing_cd, swing_t;
    int    swing_side, swing_tool, idle_tool, swing_weapon;
    double shoot_cd, bow_t, iframes, hurt_t, dodge_t, dodge_cd, dodge_dir, stamina_delay;
    int    exhausted;
    double walk;
    int    dead, hidden;
    double interact_cd, eat_cd, warn_t;
} player_t;

enum { PT_DOT, PT_CHIP, PT_SMOKE, PT_RING, PT_FLY };
typedef struct {
    int     type;
    double  x, y, vx, vy, z, vz;
    int     grav;
    double  life, max, size;
    uint8_t c[3];
    int     glow;
    double  drag, rot, vr;
} particle_t;

/* Options to fx(), as the original's object literal: zero is "not given". */
typedef struct {
    int     type;
    uint8_t c[3];
    double  s0, s1, vz, life, size, ang, spread, jit, vx, vy, z, drag;
    int     has_ang, glow;
} fxopt_t;

typedef struct {
    double   x, y;
    char     text[48];
    uint32_t color;
    int      size;
    double   life, max;
    char     key[16];
    int      n;
} ftext_t;

typedef struct {
    int    item;
    double x, y, vx, vy, z, vz, t, seed;
} drop_t;

typedef struct {
    double x, y, vx, vy, life, dmg;
    int    from_player; /* 0: a spring bow's */
} arrow_t;

enum { FP_CAST, FP_WAIT, FP_NIBBLE, FP_BITE, FP_CATCH };
enum { CATCH_FISH, CATCH_BIG, CATCH_CRATE };
typedef struct {
    int    on, phase;
    double t, ax, ay, sx, sy, tx, ty, x, y, wait;
    int    nibbles;
    double ripple;
    int    catch_kind;
    double cx, cy;
} fishing_t;

#define MAX_QUEUE 32
typedef struct {
    double t;
    int    n;
    int    types[3];
} wave_group_t;

#define MAX_CREATURES 320
#define MAX_STRUCTS   2048
#define MAX_PARTICLES 760
#define MAX_TEXTS     64
#define MAX_DROPS     900
#define MAX_ARROWS    160
#define MAX_PERKLOG   64

typedef struct {
    uint32_t   seed;
    int        day, phase;
    double     phase_t, time;
    int        nights;
    player_t   player;
    creature_t cr[MAX_CREATURES];
    strct_t    st[MAX_STRUCTS];
    particle_t pt[MAX_PARTICLES];
    int        npt, pt_cursor;
    ftext_t    tx[MAX_TEXTS];
    int        ntx;
    drop_t     drops[MAX_DROPS];
    int        ndrops;
    arrow_t    arrows[MAX_ARROWS];
    int        narrows;
    int        perks[N_PERKS];
    int        perk_log[MAX_PERKLOG];
    int        nperk_log;
    struct {
        int kills, hunted, built, crafted, gathered, predators, fish;
    } stats;
    int          fed, ate_cooked;
    int          tip_idx;
    int          wave_on, wave_killed;
    wave_group_t queue[MAX_QUEUE];
    int          nqueue;
    int          build; /* a structure, BUILD_DEMOLISH, or -1 */
    struct {
        double   t;
        strct_t *fire;
        int      item;
    } cook;
    fishing_t fishing;
    double    snow, pop_t, day_pred_t, death_t, fx_t;
    int       combo;
    double    combo_t;
} state_t;

/* What E would do now, for the prompt and the dashed ring. */
enum { IK_NONE, IK_FUEL, IK_LOAD, IK_REPAIR, IK_CAST, IK_REEL };
typedef struct {
    int      on, kind, once, disabled, hot;
    char     label[80];
    double   x, y;
    strct_t *s;
    double   spot_x, spot_y;
} interact_t;

typedef struct {
    int  on, tx, ty, ok;
    char reason[64];
} ghost_t;

typedef struct {
    int       mode;
    state_t  *S;
    double    hitstop;
    interact_t it;
    ghost_t   ghost;
    double    title_t;
    int       last_placed, last_tx, last_ty;
    int       uid;
    /* the light that lit the player last, for the stalking wolves */
    int       light_src;
    double    light_x, light_y, light_r;
} game_t;

extern game_t G;

void   game_new_world(uint32_t seed);
void   game_start_run(void);
void   game_update(double dt);
void   game_pause(void);
void   game_resume(void);
void   game_pick_perk(int id);
void   game_set_build(int id);
void   game_craft(int recipe);
void   game_skip_tips(void);
void   game_debug_place(int type, int tx, int ty); /* a structure for nothing, for tests */
int    game_save(void);
int    game_has_save(int *day);
int    game_load(void);
void   game_delete_save(void);
double game_darkness(void);
void   game_ambient_tint(int out[3]);
int    game_sky_wash(double out[4]); /* 1 if there is one */
double game_clock_minutes(void);
double game_phase_len(int phase);
double game_fire_light(const strct_t *s);
int    game_weapon_id(void); /* TOOL_FIST, TOOL_AXE, TOOL_SPEAR or TOOL_BLADE */
int    game_has_bench(void);
int    game_near_bench(void);
const char *game_craft_reason(int recipe, char *buf, size_t cap); /* NULL if it can be made */
const char *game_missing(const cost_t *c, char *buf, size_t cap);
void   game_ambient_info(double *night, double *fire, double *snow);
int    game_on_screen(double x, double y);
void   game_update_camera(double dt, int instant);
int    game_count_night_predators(void);
void   game_fx(double x, double y, int n, const fxopt_t *o);
void   game_text(double x, double y, const char *text, uint32_t color, int size, const char *key);

typedef struct {
    const char *text;
    const char *key;
} tip_t;
#define N_TIPS 7
extern const tip_t TIPS[N_TIPS];

/* -- input (main.c) -------------------------------------------------------------------------- */

typedef struct {
    uint8_t  down[0x200];
    uint8_t  hit[0x200];
    double   mx, my;
    int      has_mouse, left, right, left_pressed, right_pressed;
    uint64_t moved_at;
    int      kb_aim;
    double   anchor_x, anchor_y;
    int      has_anchor;
} input_t;

extern input_t IN;
int    in_down(int key);  /* letters by their small form */
int    in_hit(int key);
int    in_shift(void);
int    in_auto_aim(void);
double in_mouse_idle(void);
void   in_set_kb_aim(int on);
void   in_release_all(void);
uint64_t now_ns(void);

/* -- the view (render.c) --------------------------------------------------------------------- */

typedef struct {
    int    W, H;      /* the window's content */
    int    pix;       /* window pixels per art pixel */
    int    T;         /* art pixels per tile */
    double k;         /* art pixels per world pixel */
    double scale;     /* window pixels per world pixel */
    int    LW, LH;    /* the layers, in art pixels */
    int    ox, oy;    /* world to art pixels, whole pixels */
    double cam_x, cam_y;
    double shake_mag, shake_x, shake_y;
    double vx0, vy0, vx1, vy1; /* the view, in world pixels */
    double t;
} view_t;

extern view_t V;

void render_init(void);
void render_resize(int w, int h);
void render_set_world(void);
void render_frame(gwin_t *w, double dt);
void render_shake(double mag);
void render_minimap(double dt);
void render_world_to_screen(double x, double y, double *sx, double *sy);
void render_screen_to_world(double sx, double sy, double *x, double *y);
void render_world_changed(void); /* nodes reloaded: the sprite queue again */

/* -- the HUD and menus (ui.c) ---------------------------------------------------------------- */

enum { TOAST_INFO, TOAST_GOOD, TOAST_BAD };
void ui_init(void);
void ui_update(double dt);
void ui_draw(gwin_t *w);
void ui_keys(void);       /* the keys of the menus and panels, once a frame */
void ui_mouse_down(int x, int y, int button); /* 1 if the HUD took it */
int  ui_mouse_capture(int x, int y);
void ui_mouse_wheel(int x, int y, int wheel);
void ui_toast(const char *text, int kind, const char *key);
void ui_banner(const char *title, const char *sub);
void ui_hurt(double k);
void ui_set_boss(creature_t *c);
void ui_show_title(void);
void ui_show_pause(int on);
void ui_show_perks(const int *choices, int n, int night);
void ui_hide_perks(void);
void ui_show_game_over(int is_best, int best_nights);
void ui_on_run_start(void);
void ui_refresh_build(void);
void ui_toggle_craft(int force);   /* -1 toggles */
void ui_toggle_build(int force);
void ui_set_build_bar(int on);
int  ui_craft_open(void);
int  ui_build_open(void);
int  ui_help_open(void);
int  ui_title_on(void);
void ui_quit_to_title(void);
void ui_new_run(void);
void ui_toggle_mute(void);
double ui_low_pulse(void);  /* the low-health ring's opacity now */
double ui_hurt_level(void); /* the red flash's */
extern int ui_inv_dirty;

/* -- sound (audio.c) ------------------------------------------------------------------------- */

typedef struct {
    double vol, pitch, gap, delay;
} sfxopt_t;
void sfx_init(void);
void sfx_play(const char *name, double vol, double pitch);
void sfx_play_gap(const char *name, double vol, double pitch, double gap);
void sfx_ambient(double dt, double night, double fire, double snow);
void sfx_pump(void);
void sfx_set_muted(int m);
int  sfx_muted(void);
void sfx_close(void);

/* -- what is kept between runs (main.c) ------------------------------------------------------ */

typedef struct {
    int best_nights, best_kills, best_day;
    int tutorial_done;
    int muted;
} prefs_t;
extern prefs_t PREFS;
void prefs_save(void);
int  file_write_all(const char *path, const char *data, size_t n);
char *file_read_all(const char *path, size_t *n); /* malloc'd, NUL ended, or NULL */
void ensure_config_dir(void);
#define CONFIG_DIR "/home/root/.config/lastember"

/* Options from the command line, for testing. */
typedef struct {
    int      seed_set;
    uint32_t seed;
    int      start;    /* go straight into a run */
    int      dusk;     /* ...as the day ends */
    int      night;    /* ...at dusk of the first night */
    int      dawn;     /* ...just before dawn */
    int      day;      /* start on this day */
    int      fps;      /* show the frame rate */
    int      camp;     /* a camp built, a pack to use */
    int      shore;    /* standing at the water */
    int      god;      /* nothing hurts */
    double   speed;    /* time runs this much faster */
} options_t;
extern options_t OPT;

/* Where a frame's time goes, for --fps: milliseconds summed by stage. */
enum { PR_UPDATE, PR_GROUND, PR_OBJECTS, PR_LIGHT, PR_PRESENT, PR_UI, PR_SOUND, PR_SHOW, PR_N };
extern double   PROF[PR_N];
extern uint64_t PROF_T;
static inline void prof(int stage)
{
    const uint64_t t = uptime_ns();
    PROF[stage] += (double)(t - PROF_T) / 1e6;
    PROF_T = t;
}

#endif /* LASTEMBER_H */
