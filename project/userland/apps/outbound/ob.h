/* Outbound: an endless road and a manual gearbox you can stall.
 *
 * A port of the student's browser game (github.com/netanelyan/outbound) to
 * nyrf, where there is no GPU and no three.js: everything the original asked
 * WebGL for - the camera, the triangles, the depth test, the fog, the sky -
 * is done here in C, a pixel at a time, at a reduced resolution that is
 * scaled up to the window.
 *
 * The simulation is the original's, constant for constant: the road is the
 * same heading function, the terrain the same rings, the engine the same
 * rotating inertia against the same clutch, the traffic and the autopilot the
 * same rules. What changed is everything below the scene graph. The world is
 * still streamed in chunks of 180 m, but each chunk is baked into meshes
 * whose vertices already carry their lit, tone-mapped colour, because the sun
 * does not move and lighting a vertex once is far cheaper than lighting a
 * pixel sixty times a second. Only fog, which depends on where the camera
 * is, is applied per frame.
 *
 * This header is what the files share: the world's constants, a few inline
 * helpers, the state the original kept in module-level variables (one struct,
 * G, so a port of a line of JavaScript reads like the line), and each file's
 * functions. */
#ifndef OB_H
#define OB_H

#include <gui.h>

/* -- the world ---------------------------------------------------------------------- */

#define SEG      3     /* metres between road points */
#define CHUNK    60    /* road points per chunk: 180 m */
#define LANE_W   4.2   /* everything across the road is in lane widths */
#define LANE_BLK 620   /* how far apart the road decides to be a different road */
#define BEHIND   2     /* chunks kept behind the car */
#define AHEAD_MAX 5    /* and ahead, at the highest quality */
#define NOFFS    13    /* terrain rings */

#define RPM2RAD  (M_PI / 30.0)
#define WHEEL_R  0.38

/* -- small maths -------------------------------------------------------------------- */

static inline double clampd(double v, double a, double b)
{
    return v < a ? a : v > b ? b : v;
}

static inline float clampf(float v, float a, float b)
{
    return v < a ? a : v > b ? b : v;
}

static inline double mind(double a, double b)
{
    return a < b ? a : b;
}

static inline double maxd(double a, double b)
{
    return a > b ? a : b;
}

static inline double absd(double a)
{
    return a < 0 ? -a : a;
}

/* Math.sign: zero is zero, which several of the original's forces rely on. */
static inline double signd(double a)
{
    return a > 0 ? 1.0 : a < 0 ? -1.0 : 0.0;
}

/* A floor that is an instruction or two rather than a call, for |x| < 2^62. */
static inline double ffloor(double x)
{
    const double t = (double)(long long)x;
    return t > x ? t - 1.0 : t;
}

static inline double fract(double x)
{
    return x - ffloor(x);
}

static inline double smoothstep(double a, double b, double x)
{
    const double t = clampd((x - a) / (b - a), 0, 1);
    return t * t * (3 - 2 * t);
}

static inline float fsqrt(float x)
{
    return __builtin_sqrtf(x);
}

static inline double dsqrt(double x)
{
    return __builtin_sqrt(x);
}

/* -- noise.c ------------------------------------------------------------------------ */

double hash2(double x, double z);
double vnoise(double x, double z);
double tile_noise(double u, double v, int f);
uint32_t mulberry_seed(double seed);
double   mulberry(uint32_t *state);   /* mulberry32: the original's seeded rnd() */
double   frand(void);                 /* Math.random() */
void     frand_seed(uint32_t s);
/* three.js colours: hex and HSL are sRGB, held linear. */
void hex_lin(uint32_t hex, float out[3]);
void hsl_lin(double h, double s, double l, float out[3]);
float srgb_to_lin(float c);

/* -- road.c ------------------------------------------------------------------------- */

typedef struct {
    double x, y, z, heading;
} pose_t;

typedef struct {
    double l, r; /* lanes per direction: l oncoming, r yours */
} lanes_t;

typedef struct {
    double y, d, s, el, er;
} probe_t;

extern const double OFFS[NOFFS];
extern double       BEND, RELIEF;

void    road_reset(void); /* the spline's shape changed: build it again from s = 0 */
void    road_ensure(int n);
int     road_count(void);
const pose_t *road_pt(int i);
double  road_heading(double s);
double  road_curve(double s);
double  elevation(double s);
pose_t  get_pose(double s);
lanes_t lanes_at(double s);
int     divided(double s);
double  edge_at(double s, int side);
double  terrain_y(double road_y, double x, double z, double absd, double edge);
void    rebuild_fan(void);
double  fan_heading(double s, int j);
double  ground_at(double s, int side, double dist);
void    fan_point(double s, int side, double dist, double out[3]);
probe_t probe(double x, double z, double s_hint);
double  built_up(double s);
double  farm_at(double band);
int     centre_dashed(double s);
double  field_of(double s, int side, int j);
int     boundary_at(double s, int side, int j);

/* -- the choices -------------------------------------------------------------------- */

typedef struct {
    const char *name, *blurb, *stats;
    int         city, forest, one_way, straight;
} terrain_t;

typedef struct {
    const char *name, *blurb, *stats;
    int         lights;
    uint32_t    top, mid, haze, tint;
    float       dir[3];
    uint32_t    sun_col;
    float       sun_power;
    uint32_t    hemi_sky, hemi_ground;
    float       hemi_int;
    float       fog, exposure, cloud_amt;
    uint32_t    cloud_dark;
    float       sun_sharp;
    uint32_t    env[5];
    float       grip;
    int         wet; /* 1 rain, 2 snow */
    uint32_t    ground;
    uint32_t    vignette;
    float       vignette_a;
    float       fog_shade; /* how much darker than the horizon the fog is (see weather.c) */
} condition_t;

typedef struct {
    const char *name, *blurb, *stats;
    int         n;
} traffic_level_t;

typedef struct {
    const char *name, *blurb, *stats;
} choice_t;

#define NTERRAIN 4
#define NCOND    4
#define NTRAFFIC 4
#define NQUALITY 3
extern const terrain_t       TERRAIN[NTERRAIN];
extern const condition_t     CONDITIONS[NCOND];
extern const traffic_level_t TRAFFIC_LEVELS[NTRAFFIC];
extern const choice_t        GEARBOXES[2];
extern const choice_t        QUALITY[NQUALITY];

/* -- cars (car.c) ------------------------------------------------------------------- */

#define NCARS     8
#define MAX_GEARS 7

typedef struct car_spec car_spec_t;
extern const car_spec_t *const CARS[NCARS];
const char *car_name(int i);
const char *car_blurb(int i);
const char *car_stats(int i);
int         car_top_kmh(int i);
int         car_gears(int i);
int         car_mass(int i);
int         car_is_ev(int i);

/* -- the state the original kept at module level ------------------------------------ */

typedef struct {
    /* what was chosen */
    int car, terrain, traffic, cond, quality;
    int manual;
    int picking;

    /* the car's numbers, from its spec (selectCar) */
    double car_wb, car_track, car_axle;
    int    is_ev;
    double mass, peak_tq, tq_peak, tq_span, drive;
    double ratios[MAX_GEARS];
    int    nratios;
    double final, reverse;
    double idle, redline, limiter, burst, rev_crit;
    double cruise;

    /* conditions */
    double condition_grip;
    int    snowing;
    int    lights_on;

    /* drivetrain */
    int    gear;
    double omega_e, rpm, clutch, clutch_target;
    int    engine_on, blown;
    double seize, grind, starter, shift_cut, no_rev, auto_shift_lock;

    /* the car */
    double px, py, pz;
    double yaw, v_long, v_lat, yaw_rate, vy;
    int    airborne;
    double s_est, d_est, ground_y;
    int    barrier_side;
    double steer_angle, wheel_spin, slip_amount;
    double cruise_set, cruise_i;
    double body_pitch, body_roll, susp_pitch, susp_roll;
    double cam_shake, skid_timer;
    double odo, trip_time;
    int    milestone;
    double toast_for;
    double wheel_rot; /* the wheels' turn, for drawing */

    /* this frame's controls and what came of them */
    double gas, brake_in, steer_in;
    int    handbrake, sliding;
    int    clutch_key; /* Shift, held: the clutch pedal down */
    double tc, accel;

    /* input */
    int cam_mode, muted;
    int auto_drive, auto_lane;
    double auto_hold, auto_pass, auto_stuck, auto_back;
    double auto_back_dir;

    /* camera */
    double cam_x, cam_y, cam_z, look_x, look_y, look_z;
    double cam_off[3];
    int    cam_init;
    double fov_now, show_turn;
    double fwd_x, fwd_z, right_x, right_z;

    /* bookkeeping */
    double t;          /* seconds since the start, for the road buzz */
    int    frames;
    double frame_ms;   /* averaged */
    double sim_ms, render_ms, present_ms;
    int    show_debug;
} game_t;

extern game_t G;

/* -- drivetrain.c ------------------------------------------------------------------- */

double ratio(int g);
void   shift_to(int g);
void   set_manual(int on);
double engine_torque(double r, double throttle);
double engine_drag(double r);
void   gearbox_update(double dt, int fwd_key, int back_key);
int    shift_flash(void); /* frames left of the gear's flash */

/* -- physics.c ---------------------------------------------------------------------- */

void select_car(int i);
void on_road_at(double s);
void respawn(void);
void sim_step(double dt, int fwd_key, int back_key, int left, int right, int hb, int clutch_key);

/* -- traffic.c ---------------------------------------------------------------------- */

#define TRAFFIC_MAX 22

typedef struct {
    double s, speed, cruise, cool, steer, lane_f;
    int    dir, lane;
    /* where it is drawn, this frame */
    double x, y, z, yaw, pitch;
} tcar_t;

extern tcar_t traffic[TRAFFIC_MAX];
extern int    ntraffic;
void place_traffic_car(tcar_t *t, int first);
void update_traffic(double dt, double fx, double fz, double rx, double rz);

/* -- autopilot.c -------------------------------------------------------------------- */

typedef struct {
    double gas, brake, steer;
} auto_out_t;
extern auto_out_t auto_out;
void autopilot(double dt);

/* -- weather.c: light, tone, conditions, rain --------------------------------------- */

typedef struct {
    float sun_dir[3];
    float sun[3];      /* colour * power, linear */
    float hemi_sky[3], hemi_ground[3];
    float exposure;
    float env[5][3];   /* the reflection gradient's stops, linear */
    float env_up[3], env_side[3], env_down[3]; /* its diffuse irradiance */
    float haze[3], mid[3], top[3], tint[3], cloud_dark[3];
    float cloud_amt, sun_sharp;
    uint32_t fog_rgb;  /* display colour */
    uint32_t horizon_rgb;
    float fog_density;
} light_t;

extern light_t L;

uint32_t tonemap(float r, float g, float b); /* linear, pre-exposure -> display 0xRRGGBB */
void     tonemap3(const float in[3], float out[3]);
/* Lambert: albedo and emissive linear, n a unit normal. */
uint32_t light_lambert(const float albedo[3], const float n[3], const float emissive[3]);
void     env_at(float dir_y, float out[3]);
void     env_irr(float ny, float out[3]); /* the gradient's diffuse light on a normal of this height */
/* The road's surface: its diffuse light (linear) plus what it reflects of the
 * sky and the sun from where the camera is, shown. k scales the reflection. */
uint32_t sheen_shade(const float lin[3], double wx, double wy, double wz, float k);
float    road_rough(void);
/* A physical surface (MeshStandard, and MeshPhysical's clearcoat), seen along
 * v (unit, toward the eye), with normal n: shown. */
typedef struct {
    float albedo[3];
    float rough, metal, env, clearcoat;
    float emissive[3];
} pbr_t;
uint32_t shade_pbr(const pbr_t *m, const float n[3], const float v[3]);
void     apply_conditions(int i);
void     rain_update(double dt, double vx, double vz);
void     rain_draw(void);

/* -- engine_sound.c ----------------------------------------------------------------- */

void sound_init(void);
void sound_update(double dt);
void sound_close(void);

/* -- camera.c ----------------------------------------------------------------------- */

void camera_update(double dt);

/* -- chunk.c ------------------------------------------------------------------------ */

typedef struct {
    double x, z, r;     /* a circle ... */
    double hw, hl, ax, az; /* ... or, when hw > 0, an oriented box */
    int    soft;
} solid_t;

void world_reset(void);            /* every chunk thrown away, to be built again */
void world_stream(int urgent);     /* build what is missing near the car */
void world_draw(void);       /* the solid pass */
void world_draw_paint(void); /* after it: the markings */
void world_set_ahead(int n);
void world_debug(void);
int  world_solids(int ci, const solid_t **out);
int  world_ahead(void);            /* chunks ahead, for the quality */
extern int world_last_chunk;

/* -- hud.c, menu.c ------------------------------------------------------------------ */

typedef struct {
    int x, y, w, h;   /* the picture's place in the window */
    float k;          /* the HUD's scale: 1 at 900 lines */
} view_t;
extern view_t V;

void hud_draw(gwin_t *w);
void hud_toast(const char *big, const char *small, double secs);
void menu_open(void);
void menu_close(void);
int  menu_key(int key); /* 1 if it took the key */
void menu_draw(gwin_t *w);
int  menu_click(int x, int y); /* 1 if it hit something */
void menu_shade(void);         /* the overlay's darkening, on the picture */

/* -- text.c: the kernel's text, with each character's width kept ---------------------- */

int text_w(gwin_t *w, const char *s, int size, int face, int spacing);
int text_at(gwin_t *w, int x, int y, const char *s, int size, uint32_t col, int face, int spacing, int anchor);

/* -- png.c: a picture written out, for the icon and for screenshots ----------------- */

/* alpha: px's top byte is opacity */
int png_write(const char *path, const uint32_t *px, int w, int h, int stride, int alpha);

/* -- main.c ------------------------------------------------------------------------- */

void apply_terrain(int i);
void apply_quality(int q);
uint64_t now_ns(void);   /* the simulation's clock */
uint64_t clock_ns(void); /* the profile's: the machine's own, even in the host build */

#endif /* OB_H */
