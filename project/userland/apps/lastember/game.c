/* The state of a run and the simulation over it - game.js.
 *
 * One frame does what the original's did, in its order: the day's clock
 * and the night's waves, the player, fishing, building, the structures,
 * the predators' path field, the creatures, arrows, drops, regrowth,
 * hunger and cold, new animals, effects, the camera and the tips. Every
 * constant is the original's, from data.c.
 *
 * Predators find their way with a field rather than a path each: from the
 * player's tile outwards, Dijkstra over the map with walls costed by how
 * much health they have left, so a pack walks round a camp while there is
 * a way round and breaks the weakest wall when there is not. A predator
 * steps to its cheapest neighbour, or attacks the structure there.
 *
 * A run is saved at each dawn and when the game is paused, as text in the
 * home directory (CONFIG_DIR/save): the terrain is not saved, since the
 * seed makes it again, only what has changed on it. */

#include "le.h"

game_t G;
static state_t state;
static world_t world;

static void sfx(const char *name)
{
    sfx_play(name, 1, 1);
}

/* -- structures ------------------------------------------------------------------------------ */

static strct_t *add_struct(int type, int tx, int ty)
{
    strct_t *s = NULL;
    for (int i = 0; i < MAX_STRUCTS; i++) {
        if (!G.S->st[i].used) {
            s = &G.S->st[i];
            break;
        }
    }
    if (s == NULL) {
        return NULL;
    }
    const struct_def_t *def    = &STRUCTS[type];
    const double        hp_mul = 1 + 0.4 * G.S->perks[P_CARPENTER];
    memset(s, 0, sizeof(*s));
    s->used   = 1;
    s->id     = G.uid++;
    s->type   = type;
    s->tx     = tx;
    s->ty     = ty;
    s->x      = tx * TILE + TILE / 2;
    s->y      = ty * TILE + TILE / 2;
    s->hp     = def->hp * hp_mul;
    s->max_hp = def->hp * hp_mul;
    if (type == ST_CAMPFIRE) {
        s->fuel = 40;
    }
    if (type == ST_SPRINGBOW) {
        s->aim = -M_PI / 2;
    }
    if (type == ST_SNARE) {
        s->armed = 1;
    }
    node_t *n = world_node(tx, ty);
    if (n != NULL && (n->kind == NK_GRASS || n->kind == NK_BUSH || n->kind == NK_STUMP)) {
        world_remove_node(n);
    }
    W->structs[ty * WORLD_N + tx] = s;
    W->version++;
    return s;
}

void game_debug_place(int type, int tx, int ty)
{
    if (!world_in(tx, ty) || world_struct(tx, ty) != NULL || world_water(tx, ty)) {
        return;
    }
    node_t *n = world_node(tx, ty);
    if (n != NULL && (n->kind == NK_TREE || n->kind == NK_ROCK)) {
        world_remove_node(n);
    }
    add_struct(type, tx, ty);
}

static void remove_struct(strct_t *s)
{
    const int i = s->ty * WORLD_N + s->tx;
    if (W->structs[i] == s) {
        W->structs[i] = NULL;
    }
    s->used = 0;
    W->version++;
}

static int struct_alive(const strct_t *s, int id)
{
    return s != NULL && s->used && s->id == id;
}

static fxopt_t FX(int type, int r, int g, int b)
{
    fxopt_t o;
    memset(&o, 0, sizeof(o));
    o.type = type;
    o.c[0] = (uint8_t)r, o.c[1] = (uint8_t)g, o.c[2] = (uint8_t)b;
    return o;
}

static void damage_struct(strct_t *s, double dmg)
{
    const struct_def_t *def = &STRUCTS[s->type];
    if (def->indestructible) {
        return;
    }
    s->hp -= dmg;
    s->flash   = 0.12;
    s->show_hp = 4;
    const int stone = s->type == ST_STONEWALL;
    fxopt_t   o     = stone ? FX(PT_CHIP, 160, 164, 168) : FX(PT_CHIP, 150, 100, 55);
    o.s0 = 60, o.s1 = 160, o.vz = 160, o.life = 0.6, o.size = 2.5;
    game_fx(s->x, s->y, 6, &o);
    sfx_play(stone ? "stone" : "chop", 0.6, 0.8);
    if (s->hp <= 0) {
        remove_struct(s);
        o.s0 = 80, o.s1 = 220, o.vz = 220, o.life = 0.9, o.size = 3;
        game_fx(s->x, s->y, 16, &o);
        fxopt_t sm = FX(PT_SMOKE, 120, 110, 100);
        sm.s0 = 10, sm.s1 = 40, sm.life = 1, sm.size = 12;
        game_fx(s->x, s->y, 6, &sm);
        sfx("crumble");
        if (dist2(s->x, s->y, G.S->player.x, G.S->player.y) < 900 * 900) {
            char buf[64];
            char name[32];
            snprintf(name, sizeof(name), "%s", def->name);
            for (char *c = name; *c; c++) {
                if (*c >= 'A' && *c <= 'Z') {
                    *c += 32;
                }
            }
            snprintf(buf, sizeof(buf), "Your %s was destroyed", name);
            ui_toast(buf, TOAST_BAD, NULL);
        }
    }
}

double game_fire_light(const strct_t *s)
{
    return (FIRE_LIGHTBASE + s->fuel * FIRE_LIGHTPER) * (1 + 0.15 * G.S->perks[P_HEARTH]);
}

static double fire_heat(const strct_t *s)
{
    return (FIRE_HEATBASE + s->fuel * FIRE_HEATPER) * (1 + 0.25 * G.S->perks[P_HEARTH]);
}

static double heat_at(double x, double y)
{
    double best = 0;
    for (int i = 0; i < MAX_STRUCTS; i++) {
        const strct_t *s = &G.S->st[i];
        if (!s->used || s->type != ST_CAMPFIRE || s->fuel <= 0) {
            continue;
        }
        const double r = fire_heat(s), d = distd(x, y, s->x, s->y);
        if (d < r) {
            best = maxd(best, 1 - d / r * 0.6);
        }
    }
    return best;
}

static double light_level(double x, double y)
{
    double best = 0;
    G.light_src = 0;
    for (int i = 0; i < MAX_STRUCTS; i++) {
        const strct_t *s = &G.S->st[i];
        if (!s->used) {
            continue;
        }
        double r = 0;
        if (s->type == ST_CAMPFIRE && s->fuel > 0) {
            r = game_fire_light(s);
        } else if (s->type == ST_TORCH) {
            r = STRUCTS[ST_TORCH].light;
        }
        if (r == 0) {
            continue;
        }
        const double l = 1 - distd(x, y, s->x, s->y) / r;
        if (l > best) {
            best        = l;
            G.light_src = 1;
            G.light_x   = s->x;
            G.light_y   = s->y;
            G.light_r   = r;
        }
    }
    return best;
}

/* -- effects, text, drops -------------------------------------------------------------------- */

void game_fx(double x, double y, int n, const fxopt_t *o)
{
    state_t *S = G.S;
    for (int i = 0; i < n; i++) {
        particle_t *q;
        if (S->npt < MAX_PARTICLES) {
            q = &S->pt[S->npt++];
        } else {
            /* full: an old one makes way, as the original's shift() did */
            q = &S->pt[S->pt_cursor];
            S->pt_cursor = (S->pt_cursor + 1) % MAX_PARTICLES;
        }
        const double spread = o->spread != 0 ? o->spread : 0.5;
        const double a      = o->has_ang ? o->ang + randf(-spread, spread) : frand() * TAU;
        const double sp     = randf(o->s0 != 0 ? o->s0 : 20, o->s1 != 0 ? o->s1 : 80);
        const double life   = (o->life != 0 ? o->life : 0.6) * randf(0.7, 1.2);
        const double jit    = o->jit != 0 ? o->jit : 3;
        q->type  = o->type;
        q->x     = x + randf(-jit, jit);
        q->y     = y + randf(-jit, jit);
        q->vx    = cos(a) * sp + o->vx;
        q->vy    = sin(a) * sp + o->vy;
        q->z     = o->z;
        q->vz    = o->vz != 0 ? randf(o->vz * 0.5, o->vz) : 0;
        q->grav  = o->vz != 0;
        q->life  = life;
        q->max   = life;
        q->size  = (o->size != 0 ? o->size : 2) * randf(0.7, 1.3);
        q->c[0]  = o->c[0], q->c[1] = o->c[1], q->c[2] = o->c[2];
        q->glow  = o->glow;
        q->drag  = o->drag != 0 ? o->drag : 0.9;
        q->rot   = frand() * TAU;
        q->vr    = randf(-12, 12);
    }
}

static void text_push(const ftext_t *t)
{
    state_t *S = G.S;
    if (S->ntx >= 60) {
        memmove(&S->tx[0], &S->tx[1], sizeof(ftext_t) * (size_t)(S->ntx - 1));
        S->ntx--;
    }
    S->tx[S->ntx++] = *t;
}

void game_text(double x, double y, const char *text, uint32_t color, int size, const char *key)
{
    state_t *S = G.S;
    if (key != NULL) {
        for (int i = 0; i < S->ntx; i++) {
            ftext_t *t = &S->tx[i];
            if (strcmp(t->key, key) == 0) {
                t->life = t->max;
                t->x    = x;
                t->y    = y;
                return;
            }
        }
    }
    ftext_t t;
    memset(&t, 0, sizeof(t));
    t.x = x, t.y = y;
    snprintf(t.text, sizeof(t.text), "%s", text);
    t.color = color;
    t.size  = size;
    t.life = t.max = 1.1;
    if (key != NULL) {
        snprintf(t.key, sizeof(t.key), "%s", key);
    }
    text_push(&t);
}

static void pickup_text(int item, int n)
{
    state_t        *S = G.S;
    const player_t *p = &S->player;
    char            key[16];
    snprintf(key, sizeof(key), "pick_%s", ITEMS[item].id);
    for (int i = 0; i < S->ntx; i++) {
        ftext_t *t = &S->tx[i];
        if (strcmp(t->key, key) == 0 && t->max - t->life < 0.8) {
            t->n += n;
            snprintf(t->text, sizeof(t->text), "+%d %s", t->n, ITEMS[item].name);
            t->life = t->max;
            t->x    = p->x;
            t->y    = p->y - 30;
            return;
        }
    }
    ftext_t t;
    memset(&t, 0, sizeof(t));
    t.x = p->x, t.y = p->y - 30;
    snprintf(t.text, sizeof(t.text), "+%d %s", n, ITEMS[item].name);
    t.color = 0xf6e7c1;
    t.size  = 14;
    t.life = t.max = 1.1;
    snprintf(t.key, sizeof(t.key), "%s", key);
    t.n = n;
    text_push(&t);
}

static void spawn_drops(int item, int n, double x, double y)
{
    state_t *S = G.S;
    for (int i = 0; i < n; i++) {
        if (S->ndrops >= MAX_DROPS) {
            return;
        }
        const double a = frand() * TAU, sp = randf(30, 110);
        drop_t      *d = &S->drops[S->ndrops++];
        d->item        = item;
        d->x           = x + randf(-5, 5);
        d->y           = y + randf(-5, 5);
        d->vx          = cos(a) * sp;
        d->vy          = sin(a) * sp;
        d->z           = 4;
        d->vz          = randf(150, 230);
        d->t           = 0;
        d->seed        = frand() * 10;
    }
}

/* -- creatures ------------------------------------------------------------------------------- */

static creature_t *make_creature(int type, double x, double y)
{
    creature_t *c = NULL;
    for (int i = 0; i < MAX_CREATURES; i++) {
        if (!G.S->cr[i].used) {
            c = &G.S->cr[i];
            break;
        }
    }
    if (c == NULL) {
        return NULL;
    }
    const creature_def_t *def = &CREATURES[type];
    memset(c, 0, sizeof(*c));
    c->used    = 1;
    c->id      = G.uid++;
    c->type    = type;
    c->x       = x;
    c->y       = y;
    c->angle   = frand() * TAU;
    c->hp      = def->hp;
    c->max_hp  = def->hp;
    c->state   = CS_IDLE;
    c->wdir    = frand() * TAU;
    c->atk_cd  = randf(0.4, 1.2);
    c->seed    = frand() * 100;
    c->orbit   = chance(0.5) ? 1 : -1;
    c->howl_t  = 6;
    if (type == CR_DEER) {
        c->antlers = chance(0.45);
    }
    return c;
}

static int count_type(int type)
{
    int n = 0;
    for (int i = 0; i < MAX_CREATURES; i++) {
        n += G.S->cr[i].used && G.S->cr[i].type == type;
    }
    return n;
}

static void populate(int initial)
{
    state_t        *S = G.S;
    const player_t *p = &S->player;
    static const int types[4] = { CR_RABBIT, CR_DEER, CR_BOAR, CR_FISH };
    static const int want[4]  = { 16, 8, 5, 18 };
    const double     nx = initial ? WORLD_PX / 2 : p->x, ny = initial ? WORLD_PX / 2 : p->y;
    const double     nmin = initial ? 320 : 700, nmax = initial ? 2400 : 1500;
    int              spawned = 0;
    for (int k = 0; k < 4; k++) {
        const int type  = types[k];
        int       have  = count_type(type);
        int       guard = 0;
        while (have < want[k] && guard++ < 40 && (initial || spawned < 2)) {
            if (type == CR_FISH) {
                const int tx = randi(2, WORLD_N - 3), ty = randi(2, WORLD_N - 3);
                if (!world_water(tx, ty) || !world_water(tx + 1, ty) || !world_water(tx - 1, ty) ||
                    !world_water(tx, ty + 1) || !world_water(tx, ty - 1)) {
                    continue;
                }
                if (!initial && dist2(tx * TILE, ty * TILE, p->x, p->y) < 500 * 500) {
                    continue;
                }
                make_creature(CR_FISH, tx * TILE + TILE / 2, ty * TILE + TILE / 2);
                have++, spawned++;
                continue;
            }
            const int tmask = type == CR_BOAR   ? (1 << T_FOREST | 1 << T_GRASS)
                              : type == CR_DEER ? (1 << T_GRASS | 1 << T_FOREST)
                                                : (1 << T_GRASS | 1 << T_SAND);
            double sx, sy;
            if (!world_random_spot(tmask, nx, ny, nmin, nmax, &sx, &sy)) {
                continue;
            }
            const int herd = type == CR_DEER ? randi(2, 3) : type == CR_RABBIT ? randi(1, 2) : 1;
            for (int i = 0; i < herd && have < want[k]; i++) {
                make_creature(type, sx + randf(-20, 20), sy + randf(-20, 20));
                have++, spawned++;
            }
        }
    }
}

static creature_t *spawn_predator(int type, double x, double y, int night)
{
    const creature_def_t *def = &CREATURES[type];
    const double          hp  = round(def->hp * night_hp_scale(G.S->day));
    creature_t           *c   = make_creature(type, x, y);
    if (c == NULL) {
        return NULL;
    }
    c->hp      = hp;
    c->max_hp  = hp;
    c->state   = CS_HUNT;
    c->night   = night;
    c->spawn_t = 1;
    c->stalk_t = def->brave ? 0 : randf(2.5, 6) * (G.S->day >= 6 ? 0.5 : 1);
    if (type == CR_BEAR) {
        sfx_play("growl", 0.9, 1);
    }
    if (type == CR_ALPHA) {
        ui_set_boss(c);
        sfx_play("howl", 1.3, 0.8);
    }
    return c;
}

static void kill_creature(creature_t *c, double ang);

static const int FUR[N_CREATURES][3] = {
    [CR_RABBIT] = { 168, 138, 106 }, [CR_DEER] = { 160, 110, 60 }, [CR_BOAR] = { 77, 59, 49 },
    [CR_WOLF] = { 127, 135, 146 },   [CR_ALPHA] = { 75, 80, 88 },  [CR_LYNX] = { 196, 154, 98 },
    [CR_BEAR] = { 91, 59, 38 },      [CR_FISH] = { 120, 170, 190 },
};

static void hurt_creature(creature_t *c, double dmg, double ang, double kb, int by_player)
{
    if (c->dead) {
        return;
    }
    const creature_def_t *def = &CREATURES[c->type];
    dmg                       = maxd(1, round(dmg));
    c->hp -= dmg;
    c->flash   = 0.1;
    c->hp_show = 3;
    const double kbm = c->type == CR_BEAR ? 0.25 : c->type == CR_ALPHA ? 0.45 : 1;
    c->kx += cos(ang) * kb * kbm;
    c->ky += sin(ang) * kb * kbm;
    char num[16];
    snprintf(num, sizeof(num), "%d", (int)dmg);
    game_text(c->x + randf(-6, 6), c->y - def->r - 6, num, by_player ? 0xfff4d6 : 0xffd38a, 15, NULL);
    fxopt_t o = FX(PT_DOT, FUR[c->type][0], FUR[c->type][1], FUR[c->type][2]);
    o.s0 = 40, o.s1 = 140, o.vz = 120, o.life = 0.5, o.size = 2.2, o.ang = ang, o.has_ang = 1, o.spread = 0.9;
    game_fx(c->x, c->y, 5, &o);
    fxopt_t b = FX(PT_DOT, 150, 32, 36);
    b.s0 = 30, b.s1 = 90, b.vz = 90, b.life = 0.5, b.size = 1.8, b.ang = ang, b.has_ang = 1, b.spread = 0.8;
    game_fx(c->x, c->y, 3, &b);
    sfx_play("hit", 1, def->r > 20 ? 0.7 : 1);
    if (def->kind == K_PREY) {
        c->fear = 5;
        if (c->type == CR_RABBIT) {
            sfx_play("squeal", 1, 1.2);
        }
        for (int i = 0; i < MAX_CREATURES; i++) {
            creature_t *o2 = &G.S->cr[i];
            if (o2->used && o2->type == c->type && o2 != c && dist2(o2->x, o2->y, c->x, c->y) < 260 * 260) {
                o2->fear = 4;
            }
        }
    } else if (def->kind == K_BOAR) {
        c->aggro = 9;
        sfx_play("squeal", 1, 0.6);
    } else if (def->kind == K_PREDATOR) {
        if (c->state == CS_STALK || c->stalk_t > 0) {
            c->stalk_t = 0;
            c->brave   = 1;
        }
        if (c->type == CR_BEAR && chance(0.3)) {
            sfx_play("growl", 0.6, 1);
        }
    }
    if (by_player) {
        G.hitstop = maxd(G.hitstop, 0.035);
        render_shake(2.5);
    }
    if (c->hp <= 0) {
        kill_creature(c, ang);
    }
}

static void kill_creature(creature_t *c, double ang)
{
    (void)ang;
    state_t              *S   = G.S;
    const creature_def_t *def = &CREATURES[c->type];
    c->dead                   = 1;
    for (int i = 0; i < def->ndrops; i++) {
        spawn_drops(def->drop_item[i], def->drop_n[i], c->x, c->y);
    }
    if (def->fang > 0 && chance(def->fang)) {
        spawn_drops(IT_FANG, 1, c->x, c->y);
    }
    if (def->kind == K_PREDATOR) {
        S->stats.kills++;
        S->stats.predators++;
        const int heal = 4 * S->perks[P_BLOOD];
        if (heal) {
            S->player.hp = mind(S->player.max_hp, S->player.hp + heal);
            char buf[16];
            snprintf(buf, sizeof(buf), "+%d", heal);
            game_text(S->player.x, S->player.y - 26, buf, 0x9fe08a, 14, NULL);
        }
        if (S->wave_on) {
            S->wave_killed++;
        }
    } else if (def->kind == K_FISH) {
        S->stats.fish++;
    } else {
        S->stats.hunted++;
    }
    fxopt_t o = FX(PT_DOT, 200, 190, 170);
    o.s0 = 60, o.s1 = 200, o.vz = 160, o.life = 0.7, o.size = 2.4;
    game_fx(c->x, c->y, 12, &o);
    fxopt_t sm = FX(PT_SMOKE, 200, 200, 190);
    sm.s0 = 10, sm.s1 = 40, sm.life = 0.8, sm.size = def->r * 0.8;
    game_fx(c->x, c->y, 4, &sm);
    sfx_play("kill", 1, def->r > 20 ? 0.6 : def->r < 10 ? 1.5 : 1);
    if (def->boss) {
        ui_set_boss(NULL);
        ui_banner("Alpha down", "The pack scatters for now.");
        render_shake(10);
    }
}

/* -- the player ------------------------------------------------------------------------------ */

int game_weapon_id(void)
{
    const int *g = G.S->player.gear;
    return g[G_BLADE] ? TOOL_BLADE : g[G_SPEAR] ? TOOL_SPEAR : g[G_AXE] ? TOOL_AXE : TOOL_FIST;
}

static int  hurt_player(double dmg, double sx, double sy);
static void player_down(void);
static void player_swing(void);
static void player_shoot(void);
static void find_interact(void);
static void do_interact(void);
static void reel(void);
static void end_fishing(void);
static void eat(void);
static void use_bandage(void);

static void update_player(double dt)
{
    state_t  *S = G.S;
    player_t *p = &S->player;
    p->swing_cd -= dt, p->swing_t -= dt, p->shoot_cd -= dt, p->bow_t -= dt, p->iframes -= dt, p->hurt_t -= dt;
    p->dodge_cd -= dt, p->stamina_delay -= dt, p->interact_cd -= dt, p->eat_cd -= dt;
    if (p->dead) {
        p->vx *= 0.9;
        p->vy *= 0.9;
        return;
    }
    /* which way you mean to go */
    double mx = 0, my = 0;
    if (in_down('w') || in_down(KEY_UP)) {
        my -= 1;
    }
    if (in_down('s') || in_down(KEY_DOWN)) {
        my += 1;
    }
    if (in_down('a') || in_down(KEY_LEFT)) {
        mx -= 1;
    }
    if (in_down('d') || in_down(KEY_RIGHT)) {
        mx += 1;
    }
    double ml = hypotd(mx, my);
    if (ml > 1) {
        mx /= ml, my /= ml, ml = 1;
    }
    /* Aiming: the cursor, or else the way you walk. Walking with the mouse
     * left alone hands aiming to the keyboard. */
    if (!IN.kb_aim && ml > 0 && S->build < 0 && !IN.left && !IN.right && in_mouse_idle() > 3) {
        in_set_kb_aim(1);
    }
    /* Holding J while building keeps you facing one way, so you can walk
     * sideways along a row of walls. */
    const int lock_aim = S->build >= 0 && in_down('j');
    if (!in_auto_aim()) {
        double wx, wy;
        render_screen_to_world(IN.mx, IN.my, &wx, &wy);
        p->aim = atan2(wy - p->y, wx - p->x);
    } else if (ml > 0.2 && p->swing_t <= 0 && p->bow_t <= 0 && !lock_aim) {
        p->aim = approach_angle(p->aim, atan2(my, mx), 12 * dt);
    }
    /* sprint and stamina */
    const int sprint_key = in_shift();
    double    speed      = PLAYER_SPEED * (1 + 0.08 * S->perks[P_SWIFT]);
    if (p->stamina <= 0.5) {
        p->exhausted = 1;
    }
    if (p->exhausted && p->stamina > 30) {
        p->exhausted = 0;
    }
    const int sprinting = sprint_key && ml > 0.1 && !p->exhausted;
    if (sprinting) {
        speed *= PLAYER_SPRINT;
        p->stamina       = maxd(0, p->stamina - 21 * dt);
        p->stamina_delay = 0.6;
        S->fx_t -= dt;
        if (S->fx_t <= 0) {
            S->fx_t   = 0.09;
            fxopt_t o = FX(PT_SMOKE, 170, 150, 120);
            o.s0 = 5, o.s1 = 20, o.life = 0.5, o.size = 5;
            game_fx(p->x, p->y + 6, 1, &o);
        }
    }
    if (p->stamina_delay <= 0) {
        p->stamina = mind(100, p->stamina + 26 * (1 + 0.4 * S->perks[P_WIND]) * dt);
    }
    /* the dodge roll */
    const double dodge_cost = PLAYER_DODGECOST * (1 - 0.2 * S->perks[P_WIND]);
    if (in_hit(' ') && p->dodge_cd <= 0 && p->dodge_t == 0) {
        if (p->stamina >= dodge_cost) {
            p->dodge_dir     = ml > 0.1 ? atan2(my, mx) : p->aim;
            p->dodge_t       = PLAYER_DODGET;
            p->iframes       = maxd(p->iframes, 0.3);
            p->stamina      -= dodge_cost;
            p->stamina_delay = 0.7;
            p->dodge_cd      = 0.42;
            sfx("dodge");
            fxopt_t o = FX(PT_SMOKE, 190, 175, 150);
            o.s0 = 20, o.s1 = 60, o.life = 0.5, o.size = 6;
            game_fx(p->x, p->y, 6, &o);
        } else {
            game_text(p->x, p->y - 30, "Too tired", 0xffb0a0, 13, "tired");
        }
    }
    if (p->dodge_t > 0) {
        p->dodge_t -= dt;
        if (p->dodge_t <= 0) {
            p->dodge_t = 0;
        }
        p->vx = cos(p->dodge_dir) * PLAYER_DODGESPD;
        p->vy = sin(p->dodge_dir) * PLAYER_DODGESPD;
    } else {
        const double k = damp(ml > 0.05 ? 14 : 18, dt);
        p->vx          = lerpd(p->vx, mx * speed, k);
        p->vy          = lerpd(p->vy, my * speed, k);
    }
    p->x += (p->vx + p->kx) * dt;
    p->y += (p->vy + p->ky) * dt;
    p->kx *= exp(-dt * 10);
    p->ky *= exp(-dt * 10);
    world_collide(&p->x, &p->y, p->r, 1);
    p->x            = clampd(p->x, TILE * 1.5, WORLD_PX - TILE * 1.5);
    p->y            = clampd(p->y, TILE * 1.5, WORLD_PX - TILE * 1.5);
    const double sp = hypotd(p->vx, p->vy);
    if (sp > 20) {
        p->walk += sp * dt * 0.075;
    }
    p->idle_tool = S->fishing.on ? TOOL_ROD : game_weapon_id();

    /* actions */
    if (S->fishing.on) {
        /* walking off or rolling reels the line in; the swing does too */
        if (p->dodge_t > 0 || distd(p->x, p->y, S->fishing.ax, S->fishing.ay) > 26) {
            end_fishing();
        } else if (in_hit('j') || IN.left_pressed) {
            reel();
        }
    } else if (S->build < 0) {
        const int swing_held = IN.left || in_down('j') || in_hit('j');
        const int shoot_held = IN.right || in_down('k') || in_hit('k');
        if (swing_held && p->swing_cd <= 0 && p->dodge_t <= 0) {
            player_swing();
        }
        if (shoot_held && p->shoot_cd <= 0 && p->dodge_t <= 0) {
            player_shoot();
        }
    }
    /* E: casting and reeling go off once a press, the rest repeat while
     * it is held */
    find_interact();
    const interact_t *it        = &G.it;
    const int         use_press = in_hit('e');
    const int         use_held  = in_down('e');
    if (it->on && it->once) {
        if (use_press) {
            do_interact();
        }
    } else if (use_held && p->interact_cd <= 0 && it->on && !it->disabled) {
        do_interact();
        p->interact_cd = 0.17;
    } else if (use_press && it->on && it->disabled) {
        ui_toast(it->label, TOAST_INFO, NULL);
        sfx("deny");
    }
    if (in_hit('f')) {
        eat();
    }
    if (in_hit('q')) {
        use_bandage();
    }
}

static node_t *find_node(double aim, double reach, double half_arc)
{
    const player_t *p   = &G.S->player;
    const int       ptx = (int)floor(p->x / TILE), pty = (int)floor(p->y / TILE);
    node_t         *best  = NULL;
    double          bestd = 1e30;
    for (int ty = pty - 2; ty <= pty + 2; ty++) {
        for (int tx = ptx - 2; tx <= ptx + 2; tx++) {
            node_t *n = world_node(tx, ty);
            if (n == NULL || n->kind == NK_STUMP) {
                continue;
            }
            if (n->kind == NK_GRASS && n->amt <= 0) {
                continue;
            }
            const double nr = n->kind == NK_TREE ? 15 : n->kind == NK_ROCK ? 19 * n->size : 13;
            const double d  = distd(p->x, p->y, n->x, n->y) - nr;
            if (d > reach) {
                continue;
            }
            const double ad = fabs(angle_diff(aim, atan2(n->y - p->y, n->x - p->x)));
            if (ad > half_arc && d > 8) {
                continue;
            }
            const double score = d + ad * 20;
            if (score < bestd) {
                bestd = score;
                best  = n;
            }
        }
    }
    return best;
}

static void harvest(node_t *n, double aim)
{
    state_t      *S     = G.S;
    player_t     *p     = &S->player;
    const int    *perks = S->perks;
    const double  back  = aim + M_PI;
    n->shake            = 0.22;
    if (n->kind == NK_TREE) {
        int got = (p->gear[G_AXE] ? 2 : 1) + perks[P_WOODS];
        got     = got < n->amt ? got : n->amt;
        n->amt -= got;
        spawn_drops(IT_WOOD, got, n->x + cos(back) * 10, n->y + sin(back) * 10);
        S->stats.gathered += got;
        fxopt_t o = FX(PT_CHIP, 196, 140, 80);
        o.s0 = 60, o.s1 = 160, o.vz = 180, o.life = 0.6, o.size = 2.6, o.ang = back, o.has_ang = 1, o.spread = 1;
        game_fx(n->x + cos(back) * 14, n->y + sin(back) * 14, 6, &o);
        fxopt_t lf = n->species == SP_PINE ? FX(PT_CHIP, 50, 100, 70) : n->autumn ? FX(PT_CHIP, 210, 130, 50)
                                                                                  : FX(PT_CHIP, 90, 150, 60);
        lf.s0 = 20, lf.s1 = 70, lf.vz = 60, lf.life = 1.2, lf.size = 2.4, lf.jit = 22;
        game_fx(n->x, n->y, 3, &lf);
        sfx_play("chop", 1, randf(0.9, 1.1));
        if (n->amt <= 0) {
            n->kind = NK_STUMP;
            n->r    = 0;
            n->t    = randf(80, 130);
            W->version++;
            fxopt_t fall = n->species == SP_PINE ? FX(PT_CHIP, 45, 95, 65)
                           : n->autumn           ? FX(PT_CHIP, 210, 130, 50)
                                                 : FX(PT_CHIP, 85, 145, 58);
            fall.s0 = 40, fall.s1 = 160, fall.vz = 120, fall.life = 1.4, fall.size = 3, fall.jit = 26;
            game_fx(n->x, n->y, 18, &fall);
            spawn_drops(IT_WOOD, 1, n->x, n->y);
            sfx("fell");
            render_shake(3);
        }
    } else if (n->kind == NK_ROCK) {
        int got = (p->gear[G_PICK] ? 2 : 1) + perks[P_MASON];
        got     = got < n->amt ? got : n->amt;
        n->amt -= got;
        spawn_drops(IT_STONE, got, n->x + cos(back) * 12, n->y + sin(back) * 12);
        S->stats.gathered += got;
        fxopt_t o = FX(PT_CHIP, 175, 180, 184);
        o.s0 = 60, o.s1 = 180, o.vz = 160, o.life = 0.55, o.size = 2.2, o.ang = back, o.has_ang = 1, o.spread = 1;
        game_fx(n->x + cos(back) * 16, n->y + sin(back) * 16, 7, &o);
        fxopt_t sp = FX(PT_DOT, 255, 230, 160);
        sp.s0 = 80, sp.s1 = 200, sp.life = 0.25, sp.size = 1.6, sp.glow = 1, sp.ang = back, sp.has_ang = 1,
        sp.spread = 0.8;
        game_fx(n->x + cos(back) * 16, n->y + sin(back) * 16, 3, &sp);
        sfx_play("stone", 1, randf(0.9, 1.15));
        if (n->amt <= 0) {
            const double x = n->x, y = n->y;
            world_remove_node(n);
            fxopt_t b = FX(PT_CHIP, 150, 154, 158);
            b.s0 = 60, b.s1 = 200, b.vz = 200, b.life = 0.9, b.size = 3.2;
            game_fx(x, y, 14, &b);
            fxopt_t sm = FX(PT_SMOKE, 170, 170, 165);
            sm.s0 = 10, sm.s1 = 40, sm.life = 0.9, sm.size = 12;
            game_fx(x, y, 4, &sm);
            sfx("crumble");
        }
    } else if (n->kind == NK_BUSH) {
        sfx("rustle");
        fxopt_t o = FX(PT_CHIP, 80, 140, 60);
        o.s0 = 30, o.s1 = 90, o.vz = 80, o.life = 0.8, o.size = 2.3, o.jit = 10;
        game_fx(n->x, n->y, 5, &o);
        if (n->ripe) {
            n->ripe     = 0;
            n->t        = randf(40, 55);
            const int b = randi(2, 3) + perks[P_FORAGER];
            spawn_drops(IT_BERRIES, b, n->x, n->y);
            spawn_drops(IT_FIBER, 1 + perks[P_FORAGER], n->x, n->y);
            S->stats.gathered += b;
        } else if (chance(0.5)) {
            spawn_drops(IT_FIBER, 1, n->x, n->y);
        }
    } else if (n->kind == NK_GRASS) {
        const int got = 2 + perks[P_FORAGER];
        n->amt        = 0;
        n->t          = randf(45, 60);
        spawn_drops(IT_FIBER, got, n->x, n->y);
        S->stats.gathered += got;
        sfx_play("rustle", 1, 1.3);
        fxopt_t o = FX(PT_CHIP, 150, 190, 90);
        o.s0 = 30, o.s1 = 100, o.vz = 90, o.life = 0.8, o.size = 2, o.jit = 8;
        game_fx(n->x, n->y, 6, &o);
    }
}

static void player_swing(void)
{
    state_t       *S   = G.S;
    player_t      *p   = &S->player;
    const int      wid = game_weapon_id();
    const melee_t *W_  = &MELEE[wid];
    const double   assist = in_auto_aim() ? 1.3 : 0.3;
    double         aim    = p->aim;
    /* aim assist, towards the likeliest target */
    creature_t *best_c = NULL;
    double      best_s = 1e30;
    for (int i = 0; i < MAX_CREATURES; i++) {
        creature_t *c = &S->cr[i];
        if (!c->used || c->dead) {
            continue;
        }
        const double r = CREATURES[c->type].r, d = distd(p->x, p->y, c->x, c->y);
        if (d > W_->reach + r + 10) {
            continue;
        }
        const double ad = fabs(angle_diff(aim, atan2(c->y - p->y, c->x - p->x)));
        if (ad > W_->arc / 2 + assist) {
            continue;
        }
        const double score = ad * 40 + d * 0.4 - (CREATURES[c->type].kind == K_PREDATOR ? 30 : 0);
        if (score < best_s) {
            best_s = score;
            best_c = c;
        }
    }
    node_t *node = NULL;
    if (best_c != NULL) {
        const double a = atan2(best_c->y - p->y, best_c->x - p->x);
        if (fabs(angle_diff(aim, a)) > W_->arc / 2 * 0.6) {
            aim = a;
        }
    } else {
        node = find_node(aim, W_->reach, W_->arc / 2 + assist);
        if (node != NULL) {
            const double a = atan2(node->y - p->y, node->x - p->x);
            if (fabs(angle_diff(aim, a)) > W_->arc / 2 * 0.6) {
                aim = a;
            }
        }
    }
    if (in_auto_aim() || best_c != NULL || node != NULL) {
        p->aim = aim;
    }
    p->swing_side   = -p->swing_side;
    p->swing_t      = 0.18;
    p->swing_cd     = W_->cd;
    p->swing_weapon = wid;
    p->swing_tool   = wid;
    sfx_play("swing", 1, wid == TOOL_FIST ? 1.3 : 1);

    const double dmg_mul = (1 + 0.2 * S->perks[P_BRUTE]) * randf(0.9, 1.1);
    int          hit     = 0;
    for (int i = 0; i < MAX_CREATURES; i++) {
        creature_t *c = &S->cr[i];
        if (!c->used || c->dead) {
            continue;
        }
        const double r = CREATURES[c->type].r, d = distd(p->x, p->y, c->x, c->y);
        if (d > W_->reach + r) {
            continue;
        }
        const double a = atan2(c->y - p->y, c->x - p->x);
        if (fabs(angle_diff(aim, a)) > W_->arc / 2 && d > r + p->r + 6) {
            continue;
        }
        if (c->type == CR_FISH && d > W_->reach + r - 4) {
            continue;
        }
        hurt_creature(c, W_->dmg * dmg_mul, a, W_->kb, 1);
        hit = 1;
    }
    if (!hit) {
        if (node == NULL) {
            node = find_node(aim, W_->reach, W_->arc / 2 + 0.15);
        }
        if (node != NULL) {
            if (node->kind == NK_TREE && p->gear[G_AXE]) {
                p->swing_tool = TOOL_AXE;
            } else if (node->kind == NK_ROCK && p->gear[G_PICK]) {
                p->swing_tool = TOOL_PICK;
            }
            harvest(node, aim);
        }
    }
}

static void spawn_arrow(double x, double y, double ang, double speed, double dmg, int from_player)
{
    state_t *S = G.S;
    if (S->narrows >= MAX_ARROWS) {
        return;
    }
    S->arrows[S->narrows++] = (arrow_t){ x, y, cos(ang) * speed, sin(ang) * speed, 0.62, dmg, from_player };
}

static void player_shoot(void)
{
    state_t  *S = G.S;
    player_t *p = &S->player;
    if (!p->gear[G_BOW]) {
        return;
    }
    if (p->inv[IT_ARROW] <= 0) {
        p->shoot_cd = 0.6;
        ui_toast("Out of arrows. Craft more with wood and stone.", TOAST_INFO, "arrows");
        sfx("deny");
        return;
    }
    double       aim    = p->aim;
    const double range  = 460;
    const double window = in_auto_aim() ? 1.2 : 0.12;
    creature_t  *best   = NULL;
    double       bests  = 1e30;
    for (int i = 0; i < MAX_CREATURES; i++) {
        creature_t *c = &S->cr[i];
        if (!c->used || c->dead || c->type == CR_FISH) {
            continue;
        }
        const double d = distd(p->x, p->y, c->x, c->y);
        if (d > range) {
            continue;
        }
        const double ad = fabs(angle_diff(aim, atan2(c->y - p->y, c->x - p->x)));
        if (ad > window) {
            continue;
        }
        const double s = ad * 300 + d - (CREATURES[c->type].kind == K_PREDATOR ? 200 : 0);
        if (s < bests) {
            bests = s;
            best  = c;
        }
    }
    if (best != NULL) {
        const double lead = distd(p->x, p->y, best->x, best->y) / 800;
        aim               = atan2(best->y + best->vy * lead - p->y, best->x + best->vx * lead - p->x);
        if (in_auto_aim()) {
            p->aim = aim;
        }
    }
    p->inv[IT_ARROW]--;
    const int    lvl = S->perks[P_AIM];
    const double spd = 780 * (1 + 0.12 * lvl);
    spawn_arrow(p->x + cos(aim) * 16, p->y + sin(aim) * 16, aim, spd, 20 * (1 + 0.3 * lvl), 1);
    p->shoot_cd = 0.42;
    p->bow_t    = 0.28;
    sfx("shoot");
    ui_inv_dirty = 1;
}

/* -- costs ----------------------------------------------------------------------------------- */

static void repair_cost(const strct_t *s, cost_t *out)
{
    out->n = 0;
    if (G.S->perks[P_CARPENTER]) {
        return;
    }
    const cost_t *c = &STRUCTS[s->type].cost;
    int           has_stone = 0, has_wood = 0;
    for (int i = 0; i < c->n; i++) {
        has_stone |= c->item[i] == IT_STONE;
        has_wood |= c->item[i] == IT_WOOD;
    }
    const int main = has_stone && s->type != ST_SPIKES ? IT_STONE : has_wood ? IT_WOOD : IT_FIBER;
    out->n         = 1;
    out->item[0]   = main;
    out->amt[0]    = 1;
}

static void lower(char *d, size_t cap, const char *s)
{
    size_t i = 0;
    for (; s[i] && i + 1 < cap; i++) {
        d[i] = s[i] >= 'A' && s[i] <= 'Z' ? (char)(s[i] + 32) : s[i];
    }
    d[i] = '\0';
}

static void cost_text(const cost_t *c, char *buf, size_t cap)
{
    buf[0] = '\0';
    if (c->n == 0) {
        return;
    }
    size_t at = (size_t)snprintf(buf, cap, " \xc2\xb7 ");
    for (int i = 0; i < c->n && at < cap; i++) {
        char name[24];
        lower(name, sizeof(name), ITEMS[c->item[i]].name);
        at += (size_t)snprintf(buf + at, cap - at, "%s%d %s", i ? ", " : "", c->amt[i], name);
    }
}

static int affordable(const cost_t *c)
{
    for (int i = 0; i < c->n; i++) {
        if (G.S->player.inv[c->item[i]] < c->amt[i]) {
            return 0;
        }
    }
    return 1;
}

static void pay(const cost_t *c)
{
    for (int i = 0; i < c->n; i++) {
        G.S->player.inv[c->item[i]] -= c->amt[i];
    }
    ui_inv_dirty = 1;
}

const char *game_missing(const cost_t *c, char *buf, size_t cap)
{
    for (int i = 0; i < c->n; i++) {
        const int lack = c->amt[i] - G.S->player.inv[c->item[i]];
        if (lack > 0) {
            char name[24];
            lower(name, sizeof(name), ITEMS[c->item[i]].name);
            snprintf(buf, cap, "Need %d more %s", lack, name);
            return buf;
        }
    }
    return NULL;
}

/* -- E: what it would do --------------------------------------------------------------------- */

static int find_fish_spot(double *ox, double *oy)
{
    const player_t *p   = &G.S->player;
    const int       ptx = (int)floor(p->x / TILE), pty = (int)floor(p->y / TILE);
    int             found = 0;
    double          bests = 1e30;
    for (int ty = pty - 3; ty <= pty + 3; ty++) {
        for (int tx = ptx - 3; tx <= ptx + 3; tx++) {
            if (!world_water(tx, ty)) {
                continue;
            }
            const double x = tx * TILE + TILE / 2, y = ty * TILE + TILE / 2;
            const double d = distd(p->x, p->y, x, y);
            if (d > FISH_REACH) {
                continue;
            }
            const double sc = d + fabs(angle_diff(p->aim, atan2(y - p->y, x - p->x))) * 70;
            if (sc < bests) {
                bests = sc;
                *ox   = x;
                *oy   = y;
                found = 1;
            }
        }
    }
    return found;
}

static void find_interact(void)
{
    state_t        *S  = G.S;
    const player_t *p  = &S->player;
    interact_t     *it = &G.it;
    memset(it, 0, sizeof(*it));
    if (S->fishing.on) {
        const fishing_t *f = &S->fishing;
        if (f->phase == FP_BITE) {
            *it = (interact_t){ 1, IK_REEL, 1, 0, 1, "Reel in now!", f->x, f->y, NULL, 0, 0 };
        } else if (f->phase == FP_WAIT || f->phase == FP_NIBBLE) {
            *it = (interact_t){ 1, IK_REEL, 1, 0, 0, "Wait for the float to dip", f->x, f->y, NULL, 0, 0 };
        }
        return;
    }
    double best_d = PLAYER_REACH;
    for (int i = 0; i < MAX_STRUCTS; i++) {
        strct_t *s = &S->st[i];
        if (!s->used) {
            continue;
        }
        const double d = distd(p->x, p->y, s->x, s->y) - (STRUCTS[s->type].circle > 0 ? STRUCTS[s->type].circle : 18);
        if (d > best_d) {
            continue;
        }
        interact_t a;
        memset(&a, 0, sizeof(a));
        if (s->type == ST_CAMPFIRE) {
            if (s->fuel < FIRE_MAXFUEL - 3) {
                a.on = 1;
                if (p->inv[IT_WOOD] > 0) {
                    a.kind = IK_FUEL;
                    if (s->fuel > 0) {
                        snprintf(a.label, sizeof(a.label), "Add wood \xc2\xb7 fire %d%%", (int)round(s->fuel));
                    } else {
                        snprintf(a.label, sizeof(a.label), "Relight the fire");
                    }
                } else {
                    a.disabled = 1;
                    snprintf(a.label, sizeof(a.label), "You need wood for the fire");
                }
            }
        } else if (s->type == ST_SPRINGBOW) {
            const int max = STRUCTS[ST_SPRINGBOW].ammo_max;
            if (s->ammo < max) {
                a.on = 1;
                if (p->inv[IT_ARROW] > 0) {
                    a.kind = IK_LOAD;
                    snprintf(a.label, sizeof(a.label), "Load arrows \xc2\xb7 %d/%d", s->ammo, max);
                } else {
                    a.disabled = 1;
                    snprintf(a.label, sizeof(a.label), "You need arrows to load it");
                }
            }
        }
        if (!a.on && s->hp < s->max_hp * 0.98 && !STRUCTS[s->type].indestructible) {
            cost_t cost;
            char   ct[64];
            repair_cost(s, &cost);
            cost_text(&cost, ct, sizeof(ct));
            a.on = 1;
            if (affordable(&cost)) {
                a.kind = IK_REPAIR;
                snprintf(a.label, sizeof(a.label), "Repair %s%s", STRUCTS[s->type].name, ct);
            } else {
                a.disabled = 1;
                snprintf(a.label, sizeof(a.label), "Repairing needs%s", ct);
            }
        }
        if (a.on) {
            a.s    = s;
            a.x    = s->x;
            a.y    = s->y;
            *it    = a;
            best_d = d;
        }
    }
    if (!it->on && p->gear[G_ROD] && !p->dead) {
        double x, y;
        if (find_fish_spot(&x, &y)) {
            *it = (interact_t){ 1, IK_CAST, 1, 0, 0, "Cast your line", x, y, NULL, x, y };
        }
    }
}

static void cast(double sx, double sy);

static void do_interact(void)
{
    state_t    *S  = G.S;
    player_t   *p  = &S->player;
    interact_t *it = &G.it;
    strct_t    *s  = it->s;
    if (it->kind == IK_CAST) {
        cast(it->spot_x, it->spot_y);
        return;
    }
    if (it->kind == IK_REEL) {
        reel();
        return;
    }
    if (it->kind == IK_FUEL) {
        p->inv[IT_WOOD]--;
        const double was = s->fuel;
        s->fuel          = mind(FIRE_MAXFUEL, s->fuel + FIRE_WOODFUEL);
        S->fed           = 1;
        sfx("fuel");
        fxopt_t o = FX(PT_DOT, 255, 190, 90);
        o.s0 = 40, o.s1 = 140, o.vy = -40, o.life = 0.7, o.size = 2, o.glow = 1;
        game_fx(s->x, s->y - 4, 8, &o);
        if (was <= 0) {
            fxopt_t r = FX(PT_RING, 255, 190, 90);
            r.life = 0.5, r.size = 50;
            game_fx(s->x, s->y, 1, &r);
            ui_toast("The fire is burning again", TOAST_GOOD, NULL);
        }
    } else if (it->kind == IK_LOAD) {
        const int max = STRUCTS[ST_SPRINGBOW].ammo_max;
        int       n   = p->inv[IT_ARROW];
        n             = n < max - s->ammo ? n : max - s->ammo;
        n             = n < 5 ? n : 5;
        p->inv[IT_ARROW] -= n;
        s->ammo += n;
        sfx("thunk");
    } else if (it->kind == IK_REPAIR) {
        cost_t cost;
        repair_cost(s, &cost);
        pay(&cost);
        s->hp      = mind(s->max_hp, s->hp + s->max_hp * 0.3);
        s->show_hp = 2;
        sfx_play("build", 0.6, 1);
        fxopt_t o = FX(PT_CHIP, 200, 160, 100);
        o.s0 = 30, o.s1 = 80, o.vz = 100, o.life = 0.5, o.size = 2;
        game_fx(s->x, s->y, 5, &o);
    }
    ui_inv_dirty = 1;
}

/* -- fishing --------------------------------------------------------------------------------- *
 * Cast from the shore, wait while the float bobs (a nibble or two is a
 * fake-out), then reel in the moment it goes under. Fish come up most of
 * the time, sometimes a big one, now and then a crate. */

static void splash(double x, double y, int n, double size)
{
    fxopt_t r = FX(PT_RING, 225, 242, 248);
    r.life = 0.6, r.size = size;
    game_fx(x, y, 1, &r);
    fxopt_t d = FX(PT_DOT, 214, 236, 242);
    d.s0 = 30, d.s1 = 100, d.vz = 120, d.life = 0.5, d.size = 1.8;
    game_fx(x, y, n, &d);
}

static void cast(double sx, double sy)
{
    state_t     *S = G.S;
    player_t    *p = &S->player;
    const double tx = sx + randf(-9, 9), ty = sy + randf(-9, 9);
    p->aim          = atan2(ty - p->y, tx - p->x);
    fishing_t *f    = &S->fishing;
    memset(f, 0, sizeof(*f));
    f->on      = 1;
    f->phase   = FP_CAST;
    f->ax = f->sx = f->x = p->x;
    f->ay = f->sy = f->y = p->y;
    f->tx      = tx;
    f->ty      = ty;
    f->wait    = randf(FISH_WAIT0, FISH_WAIT1) / (1 + 0.5 * S->perks[P_ANGLER]);
    f->nibbles = randi(0, 2);
    sfx("cast");
}

static void end_fishing(void)
{
    fishing_t *f = &G.S->fishing;
    if (!f->on) {
        return;
    }
    if (f->phase != FP_CAST) {
        fxopt_t r = FX(PT_RING, 220, 240, 245);
        r.life = 0.4, r.size = 8;
        game_fx(f->x, f->y, 1, &r);
    }
    f->on = 0;
}

static void land_catch(const fishing_t *f)
{
    state_t  *S = G.S;
    player_t *p = &S->player;
    if (f->catch_kind == CATCH_CRATE) {
        /* two or three kinds of loot, picked at random */
        int order[N_CRATELOOT];
        for (int i = 0; i < N_CRATELOOT; i++) {
            order[i] = i;
        }
        for (int i = N_CRATELOOT - 1; i > 0; i--) {
            const int j = randi(0, i), t = order[i];
            order[i]    = order[j];
            order[j]    = t;
        }
        const int kinds = randi(2, 3);
        char      msg[160];
        size_t    at = (size_t)snprintf(msg, sizeof(msg), "A crate! ");
        for (int k = 0; k < kinds; k++) {
            const loot_t *l = &CRATE_LOOT[order[k]];
            const int     n = randi(l->a, l->b);
            p->inv[l->item] += n;
            S->stats.gathered += n;
            char name[24];
            lower(name, sizeof(name), ITEMS[l->item].name);
            at += (size_t)snprintf(msg + at, sizeof(msg) - at, "%s%d %s", k ? ", " : "", n, name);
        }
        ui_toast(msg, TOAST_GOOD, NULL);
        game_text(p->x, p->y - 30, "Crate!", 0xffd98a, 15, NULL);
    } else {
        const int n = f->catch_kind == CATCH_BIG ? 2 : 1;
        p->inv[IT_FISH] += n;
        S->stats.fish += n;
        game_text(p->x, p->y - 30, f->catch_kind == CATCH_BIG ? "Big catch! +2 Raw Fish" : "+1 Raw Fish", 0xcfe9f2,
                  f->catch_kind == CATCH_BIG ? 15 : 14, NULL);
    }
    sfx("catch");
    ui_inv_dirty = 1;
}

static void update_fishing(double dt)
{
    state_t   *S = G.S;
    fishing_t *f = &S->fishing;
    if (!f->on) {
        return;
    }
    if (S->player.dead) {
        end_fishing();
        return;
    }
    f->t += dt;
    if (f->phase == FP_CAST) {
        const double k = mind(1, f->t / 0.32);
        f->x           = lerpd(f->sx, f->tx, k);
        f->y           = lerpd(f->sy, f->ty, k) - sin(k * M_PI) * 26;
        if (k >= 1) {
            f->x     = f->tx;
            f->y     = f->ty;
            f->phase = FP_WAIT;
            f->t     = 0;
            sfx_play("splash", 0.5, 1);
            splash(f->x, f->y, 4, 16);
        }
    } else if (f->phase == FP_WAIT) {
        f->ripple -= dt;
        if (f->ripple <= 0) {
            f->ripple = randf(1.1, 1.8);
            fxopt_t r = FX(PT_RING, 220, 240, 245);
            r.life = 0.9, r.size = 12;
            game_fx(f->x, f->y + 2, 1, &r);
        }
        if (f->t >= f->wait) {
            f->t = 0;
            if (f->nibbles > 0) {
                f->nibbles--;
                f->phase = FP_NIBBLE;
                sfx_play("plip", 1, randf(0.9, 1.15));
                fxopt_t r = FX(PT_RING, 230, 245, 250);
                r.life = 0.4, r.size = 9;
                game_fx(f->x, f->y + 2, 1, &r);
            } else {
                f->phase = FP_BITE;
                sfx("bite");
                splash(f->x, f->y, 6, 20);
            }
        }
    } else if (f->phase == FP_NIBBLE) {
        if (f->t > 0.35) {
            f->phase = FP_WAIT;
            f->t     = 0;
            f->wait  = randf(0.5, 1.3);
        }
    } else if (f->phase == FP_BITE) {
        if (f->t > FISH_BITEWINDOW + 0.1 * S->perks[P_ANGLER]) {
            game_text(f->x, f->y - 20, "It got away", 0xffd2b0, 13, "fishmiss");
            end_fishing();
        }
    } else if (f->phase == FP_CATCH) {
        if (f->t >= 0.45) {
            land_catch(f);
            f->on = 0;
        }
    }
}

static void reel(void)
{
    state_t   *S = G.S;
    fishing_t *f = &S->fishing;
    if (!f->on || f->phase == FP_CAST || f->phase == FP_CATCH) {
        return;
    }
    if (f->phase != FP_BITE) {
        end_fishing(); /* too early: the line just comes back in */
        return;
    }
    const int    angler = S->perks[P_ANGLER];
    const double crate = FISH_CRATE + 0.05 * angler, big = FISH_BIG + 0.12 * angler;
    const double r     = frand();
    f->catch_kind      = r < crate ? CATCH_CRATE : r < crate + big ? CATCH_BIG : CATCH_FISH;
    f->phase           = FP_CATCH;
    f->t               = 0;
    f->cx              = f->x;
    f->cy              = f->y;
    sfx("splash");
    splash(f->x, f->y, 9, 24);
}

/* -- food and health ------------------------------------------------------------------------- */

static void eat(void)
{
    state_t  *S = G.S;
    player_t *p = &S->player;
    if (p->eat_cd > 0 || p->dead) {
        return;
    }
    if (p->hunger >= 97 && p->hp >= p->max_hp - 0.5) {
        ui_toast("You are full", TOAST_INFO, "full");
        return;
    }
    static const int hungry[5] = { IT_STEAK, IT_GRILLED, IT_BERRIES, IT_FISH, IT_MEAT };
    static const int fed[5]    = { IT_BERRIES, IT_GRILLED, IT_STEAK, IT_FISH, IT_MEAT };
    const int       *order     = p->hp < p->max_hp * 0.6 || p->hunger < 65 ? hungry : fed;
    int              choice    = -1;
    for (int i = 0; i < 5; i++) {
        if (p->inv[order[i]] > 0) {
            choice = order[i];
            break;
        }
    }
    if (choice < 0) {
        ui_toast("No food. Pick berries or hunt something.", TOAST_INFO, "nofood");
        sfx("deny");
        return;
    }
    const item_def_t *f = &ITEMS[choice];
    p->inv[choice]--;
    p->hunger = mind(100, p->hunger + f->hunger);
    if (f->heal) {
        p->hp = mind(p->max_hp, p->hp + f->heal);
    }
    char msg[48];
    snprintf(msg, sizeof(msg), "+%d food", f->hunger);
    const int hurts = f->raw && !S->perks[P_STOMACH];
    if (hurts) {
        p->hp -= 4;
        strcat(msg, " \xc2\xb7 raw!");
    }
    if (!f->raw && choice != IT_BERRIES) {
        S->ate_cooked = 1;
    }
    game_text(p->x, p->y - 30, msg, hurts ? 0xffb0a0 : 0xffd98a, 14, NULL);
    sfx("eat");
    p->eat_cd    = 0.35;
    ui_inv_dirty = 1;
    if (p->hp <= 0) {
        player_down();
    }
}

static void use_bandage(void)
{
    player_t *p = &G.S->player;
    if (p->dead || p->eat_cd > 0) {
        return;
    }
    if (p->inv[IT_BANDAGE] <= 0) {
        ui_toast("No bandages. Craft them from fiber.", TOAST_INFO, "noband");
        sfx("deny");
        return;
    }
    if (p->hp >= p->max_hp) {
        ui_toast("You are not hurt", TOAST_INFO, "nothurt");
        return;
    }
    p->inv[IT_BANDAGE]--;
    p->hp     = mind(p->max_hp, p->hp + ITEMS[IT_BANDAGE].heal_item);
    p->eat_cd = 0.35;
    char msg[24];
    snprintf(msg, sizeof(msg), "+%d health", ITEMS[IT_BANDAGE].heal_item);
    game_text(p->x, p->y - 30, msg, 0x9fe08a, 14, NULL);
    fxopt_t o = FX(PT_DOT, 160, 240, 140);
    o.s0 = 10, o.s1 = 40, o.vy = -50, o.life = 0.9, o.size = 2, o.glow = 1, o.jit = 14;
    game_fx(p->x, p->y, 10, &o);
    sfx("heal");
    ui_inv_dirty = 1;
}

static int hurt_player(double dmg, double sx, double sy)
{
    state_t  *S = G.S;
    player_t *p = &S->player;
    if (p->iframes > 0 || p->dead || G.mode != MODE_PLAY || OPT.god) {
        return 0;
    }
    if (S->fishing.on) {
        end_fishing();
    }
    if (p->gear[G_ARMOR]) {
        dmg *= 0.65;
    }
    dmg = maxd(1, round(dmg));
    p->hp -= dmg;
    p->iframes     = 0.6;
    p->hurt_t      = 0.35;
    const double a = atan2(p->y - sy, p->x - sx);
    p->kx += cos(a) * 280;
    p->ky += sin(a) * 280;
    render_shake(7);
    G.hitstop = maxd(G.hitstop, 0.06);
    ui_hurt(dmg / 30);
    sfx("hurt");
    char msg[16];
    snprintf(msg, sizeof(msg), "-%d", (int)dmg);
    game_text(p->x, p->y - 28, msg, 0xff7a6a, 17, NULL);
    fxopt_t o = FX(PT_DOT, 170, 40, 40);
    o.s0 = 40, o.s1 = 140, o.vz = 100, o.life = 0.5, o.size = 2.2, o.ang = a, o.has_ang = 1, o.spread = 0.8;
    game_fx(p->x, p->y, 6, &o);
    if (p->hp <= 0) {
        player_down();
    }
    return 1;
}

static void player_down(void)
{
    state_t  *S = G.S;
    player_t *p = &S->player;
    if (p->dead) {
        return;
    }
    strct_t *tent = NULL;
    for (int i = 0; i < MAX_STRUCTS; i++) {
        if (S->st[i].used && S->st[i].type == ST_TENT) {
            tent = &S->st[i];
            break;
        }
    }
    if (tent != NULL) {
        remove_struct(tent);
        p->x = tent->x, p->y = tent->y;
        p->vx = p->vy = p->kx = p->ky = 0;
        p->hp      = round(p->max_hp * 0.6);
        p->hunger  = maxd(p->hunger, 45);
        p->warmth  = maxd(p->warmth, 65);
        p->iframes = 3;
        for (int i = 0; i < MAX_CREATURES; i++) {
            creature_t *c = &S->cr[i];
            if (!c->used || CREATURES[c->type].kind != K_PREDATOR) {
                continue;
            }
            if (distd(c->x, c->y, p->x, p->y) < 320) {
                const double a = atan2(c->y - p->y, c->x - p->x);
                c->kx += cos(a) * 500;
                c->ky += sin(a) * 500;
                c->state = CS_RECOVER;
                c->st    = 2.2;
            }
        }
        fxopt_t r = FX(PT_RING, 255, 236, 190);
        r.life = 0.8, r.size = 160;
        game_fx(p->x, p->y, 1, &r);
        sfx("revive");
        ui_banner("Back on your feet", "Your tent is gone. Build another for a second chance.");
        ui_hurt(0);
        return;
    }
    p->dead    = 1;
    p->hp      = 0;
    S->death_t = 1.8;
    render_shake(12);
    sfx("over");
}

/* -- building and crafting ------------------------------------------------------------------- */

void game_set_build(int id)
{
    state_t *S = G.S;
    if (id < 0) {
        S->build      = -1;
        G.ghost.on    = 0;
        ui_refresh_build();
        return;
    }
    S->build      = id;
    G.last_placed = 0;
    ui_refresh_build();
}

int game_has_bench(void)
{
    for (int i = 0; i < MAX_STRUCTS; i++) {
        if (G.S->st[i].used && G.S->st[i].type == ST_WORKBENCH) {
            return 1;
        }
    }
    return 0;
}

int game_near_bench(void)
{
    const player_t *p = &G.S->player;
    for (int i = 0; i < MAX_STRUCTS; i++) {
        const strct_t *s = &G.S->st[i];
        if (s->used && s->type == ST_WORKBENCH && dist2(s->x, s->y, p->x, p->y) < 175 * 175) {
            return 1;
        }
    }
    return 0;
}

static const char *place_reason(int id, int tx, int ty, char *buf, size_t cap)
{
    const player_t     *p   = &G.S->player;
    const struct_def_t *def = &STRUCTS[id];
    if (!world_in(tx, ty) || world_edge(tx, ty)) {
        return "Too close to the edge of the world";
    }
    if (world_water(tx, ty)) {
        return "You cannot build on water";
    }
    const node_t *n = world_node(tx, ty);
    if (n != NULL && (n->kind == NK_TREE || n->kind == NK_ROCK)) {
        return "Something is in the way";
    }
    if (world_struct(tx, ty) != NULL) {
        return "Something is already built here";
    }
    const double cx = tx * TILE + TILE / 2, cy = ty * TILE + TILE / 2;
    if (distd(cx, cy, p->x, p->y) > PLAYER_BUILDR) {
        return "Too far away";
    }
    if (def->solid || def->block) {
        const double x0 = tx * TILE, y0 = ty * TILE;
        if (circle_overlaps_aabb(p->x, p->y, p->r - 2, x0, y0, x0 + TILE, y0 + TILE)) {
            return "You are standing there";
        }
        for (int i = 0; i < MAX_CREATURES; i++) {
            const creature_t *c = &G.S->cr[i];
            if (!c->used || c->type == CR_FISH) {
                continue;
            }
            if (circle_overlaps_aabb(c->x, c->y, CREATURES[c->type].r - 2, x0, y0, x0 + TILE, y0 + TILE)) {
                return "Something is standing there";
            }
        }
    }
    if (def->bench && !game_has_bench()) {
        return "Build a workbench first";
    }
    return game_missing(&def->cost, buf, cap);
}

static void place(int id, int tx, int ty)
{
    state_t            *S   = G.S;
    const struct_def_t *def = &STRUCTS[id];
    pay(&def->cost);
    strct_t *s = add_struct(id, tx, ty);
    if (s == NULL) {
        return;
    }
    S->stats.built++;
    s->flash = 0.15;
    sfx("build");
    fxopt_t o = FX(PT_SMOKE, 190, 170, 140);
    o.s0 = 20, o.s1 = 60, o.life = 0.6, o.size = 8, o.jit = 16;
    game_fx(s->x, s->y, 8, &o);
    if (id == ST_WORKBENCH) {
        ui_toast("Workbench ready. New recipes unlocked nearby.", TOAST_GOOD, NULL);
    }
    if (id == ST_TENT) {
        ui_toast("Tent pitched. If you fall, you wake up here.", TOAST_GOOD, NULL);
    }
    if (id == ST_SPRINGBOW) {
        ui_toast("Load the spring bow with arrows (E)", TOAST_INFO, NULL);
    }
    if (id == ST_CAMPFIRE) {
        s->fuel = 50;
    }
    char      buf[64];
    const int keeps = id == ST_WALL || id == ST_STONEWALL || id == ST_SPIKES || id == ST_TORCH || id == ST_GATE ||
                      id == ST_SNARE;
    if (game_missing(&def->cost, buf, sizeof(buf)) != NULL || !keeps) {
        game_set_build(-1);
    }
    ui_refresh_build();
}

static void demolish(strct_t *s)
{
    const cost_t *cost = &STRUCTS[s->type].cost;
    for (int i = 0; i < cost->n; i++) {
        const int back = (int)floor(cost->amt[i] * 0.5 * clampd(s->hp / s->max_hp, 0, 1) + 0.0001);
        if (back > 0) {
            spawn_drops(cost->item[i], back, s->x, s->y);
        }
    }
    remove_struct(s);
    fxopt_t o = FX(PT_CHIP, 160, 120, 80);
    o.s0 = 60, o.s1 = 180, o.vz = 160, o.life = 0.7, o.size = 2.6;
    game_fx(s->x, s->y, 12, &o);
    sfx("demolish");
}

static void update_build(double dt)
{
    (void)dt;
    state_t        *S = G.S;
    const player_t *p = &S->player;
    if (S->build < 0 || p->dead) {
        G.ghost.on = 0;
        return;
    }
    int tx, ty, pressed, held;
    if (in_auto_aim()) {
        /* the keyboard: the tile in front of you; J places, and holding J
         * lays a row as you walk */
        tx      = (int)floor((p->x + cos(p->aim) * TILE * 1.3) / TILE);
        ty      = (int)floor((p->y + sin(p->aim) * TILE * 1.3) / TILE);
        pressed = in_hit('j');
        held    = pressed || in_down('j');
    } else {
        double wx, wy;
        render_screen_to_world(IN.mx, IN.my, &wx, &wy);
        tx      = (int)floor(wx / TILE);
        ty      = (int)floor(wy / TILE);
        pressed = IN.left_pressed;
        held    = IN.left;
    }
    const int id = S->build;
    ghost_t  *gh = &G.ghost;
    gh->on       = 1;
    gh->tx       = tx;
    gh->ty       = ty;
    if (id == BUILD_DEMOLISH) {
        strct_t  *st  = world_struct(tx, ty);
        const int far = distd(tx * TILE + TILE / 2, ty * TILE + TILE / 2, p->x, p->y) > PLAYER_BUILDR;
        gh->ok        = st != NULL && !far;
        snprintf(gh->reason, sizeof(gh->reason), "%s", st == NULL ? "Nothing to remove here" : far ? "Too far away" : "");
        if (pressed) {
            if (gh->ok) {
                demolish(st);
            } else {
                ui_toast(gh->reason, TOAST_INFO, "place");
            }
        }
        return;
    }
    char        buf[64];
    const char *reason = place_reason(id, tx, ty, buf, sizeof(buf));
    gh->ok             = reason == NULL;
    snprintf(gh->reason, sizeof(gh->reason), "%s", reason != NULL ? reason : "");
    const int drag     = id == ST_WALL || id == ST_STONEWALL || id == ST_SPIKES || id == ST_GATE;
    const int new_tile = !G.last_placed || G.last_tx != tx || G.last_ty != ty;
    if (pressed || (held && drag && new_tile && G.last_placed)) {
        if (reason == NULL) {
            place(id, tx, ty);
        } else if (pressed) {
            ui_toast(reason, TOAST_INFO, "place");
            sfx("deny");
        }
        /* keep laying from here even if this tile was taken - the end of a
         * wall, say */
        G.last_placed = 1;
        G.last_tx     = tx;
        G.last_ty     = ty;
    }
    if (!held) {
        G.last_placed = 0;
    }
}

const char *game_craft_reason(int r, char *buf, size_t cap)
{
    const recipe_t *rc = &RECIPES[r];
    const player_t *p  = &G.S->player;
    if (rc->gear >= 0 && p->gear[rc->gear]) {
        return "Owned";
    }
    if (rc->bench && !game_near_bench()) {
        return "Stand next to a workbench";
    }
    return game_missing(&rc->cost, buf, cap);
}

void game_craft(int r)
{
    state_t        *S  = G.S;
    player_t       *p  = &S->player;
    const recipe_t *rc = &RECIPES[r];
    char            buf[64];
    const char     *why = game_craft_reason(r, buf, sizeof(buf));
    if (why != NULL) {
        ui_toast(why, TOAST_INFO, "craft");
        sfx("deny");
        return;
    }
    pay(&rc->cost);
    if (rc->gear >= 0) {
        p->gear[rc->gear] = 1;
        char msg[48];
        snprintf(msg, sizeof(msg), "Crafted %s", GEAR[rc->gear].name);
        ui_toast(msg, TOAST_GOOD, NULL);
    } else {
        int n = rc->n;
        if (rc->item == IT_ARROW) {
            n += 3 * S->perks[P_FLETCHER];
        }
        p->inv[rc->item] += n;
        char msg[48];
        snprintf(msg, sizeof(msg), "+%d %s", n, ITEMS[rc->item].name);
        game_text(p->x, p->y - 30, msg, 0xf6e7c1, 14, NULL);
    }
    S->stats.crafted++;
    sfx("craft");
    fxopt_t o = FX(PT_DOT, 255, 230, 170);
    o.s0 = 30, o.s1 = 90, o.vy = -30, o.life = 0.6, o.size = 2, o.glow = 1, o.jit = 10;
    game_fx(p->x, p->y, 10, &o);
    ui_inv_dirty = 1;
}

/* -- structures, each frame ------------------------------------------------------------------ */

int game_on_screen(double x, double y)
{
    return x > V.vx0 && x < V.vx1 && y > V.vy0 && y < V.vy1;
}

static void fire_fx(const strct_t *s, double dt)
{
    if (!game_on_screen(s->x, s->y)) {
        return;
    }
    const double k = s->fuel / FIRE_MAXFUEL;
    if (chance(dt * (2 + k * 5))) {
        fxopt_t o = FX(PT_SMOKE, 70, 66, 62);
        o.s0 = 3, o.s1 = 12, o.vy = -28, o.vx = 6, o.life = 2.2, o.size = 6 + k * 6, o.drag = 0.98;
        game_fx(s->x + randf(-6, 6), s->y - 8, 1, &o);
    }
    if (chance(dt * (3 + k * 9))) {
        fxopt_t o = FX(PT_DOT, 255, 180, 80);
        o.s0 = 10, o.s1 = 40, o.vy = -60, o.life = 1.1, o.size = 1.8, o.glow = 1, o.drag = 0.97;
        game_fx(s->x + randf(-5, 5), s->y - 6, 1, &o);
    }
}

static void update_structures(double dt)
{
    state_t      *S     = G.S;
    player_t     *p     = &S->player;
    const int     night = S->phase == PH_NIGHT || S->phase == PH_DUSK;
    const double  burn  = (night ? FIRE_BURNNIGHT : FIRE_BURNDAY) * pow(0.7, S->perks[P_HEARTH]);
    strct_t      *cook_fire = NULL;
    double        cook_d    = FIRE_COOKR;
    const int     raw = p->inv[IT_MEAT] > 0 ? IT_MEAT : p->inv[IT_FISH] > 0 ? IT_FISH : -1;
    for (int i = MAX_STRUCTS - 1; i >= 0; i--) {
        strct_t *s = &S->st[i];
        if (!s->used) {
            continue;
        }
        s->flash -= dt;
        s->show_hp -= dt;
        if (s->type == ST_CAMPFIRE) {
            if (s->fuel > 0) {
                s->fuel = maxd(0, s->fuel - burn * dt);
                if (s->fuel == 0) {
                    fxopt_t o = FX(PT_SMOKE, 90, 90, 90);
                    o.s0 = 10, o.s1 = 30, o.vy = -20, o.life = 1.5, o.size = 10;
                    game_fx(s->x, s->y, 8, &o);
                    if (dist2(s->x, s->y, p->x, p->y) < 700 * 700) {
                        ui_toast("A fire went out", TOAST_BAD, NULL);
                    }
                }
                if (raw >= 0 && !p->dead) {
                    const double d = distd(s->x, s->y, p->x, p->y);
                    if (d < cook_d) {
                        cook_d    = d;
                        cook_fire = s;
                    }
                }
                fire_fx(s, dt);
            }
        } else if (s->type == ST_TORCH) {
            if (game_on_screen(s->x, s->y) && chance(dt * 3)) {
                fxopt_t o = FX(PT_DOT, 255, 170, 70);
                o.s0 = 5, o.s1 = 20, o.vy = -35, o.life = 0.8, o.size = 1.6, o.glow = 1;
                game_fx(s->x, s->y - 6, 1, &o);
            }
        } else if (s->type == ST_SPIKES) {
            for (int j = 0; j < MAX_CREATURES; j++) {
                creature_t *c = &S->cr[j];
                if (!c->used || c->dead || c->type == CR_FISH || c->spike_cd > 0) {
                    continue;
                }
                const double r = CREATURES[c->type].r;
                if (!circle_overlaps_aabb(c->x, c->y, r * 0.8, s->x - TILE / 2, s->y - TILE / 2, s->x + TILE / 2,
                                          s->y + TILE / 2)) {
                    continue;
                }
                c->spike_cd = 0.6;
                hurt_creature(c, 22, atan2(c->y - s->y, c->x - s->x), 80, 0);
                s->hp -= 6;
                s->show_hp = 3;
                if (s->hp <= 0) {
                    damage_struct(s, 1);
                    break;
                }
            }
        } else if (s->type == ST_SNARE) {
            if (!s->armed) {
                s->t -= dt;
                if (s->t <= 0) {
                    s->armed = 1;
                }
                continue;
            }
            for (int j = 0; j < MAX_CREATURES; j++) {
                creature_t *c = &S->cr[j];
                if (!c->used || c->dead || c->type != CR_RABBIT) {
                    continue;
                }
                if (dist2(c->x, c->y, s->x, s->y) > 24 * 24) {
                    continue;
                }
                s->armed = 0;
                s->t     = 9;
                kill_creature(c, 0);
                sfx("trap");
                if (dist2(s->x, s->y, p->x, p->y) > 500 * 500) {
                    ui_toast("A snare caught a rabbit", TOAST_GOOD, NULL);
                }
                break;
            }
        } else if (s->type == ST_SPRINGBOW) {
            s->cd -= dt;
            creature_t *target = NULL;
            double      td     = 340 * 340;
            for (int j = 0; j < MAX_CREATURES; j++) {
                creature_t *c = &S->cr[j];
                if (!c->used || c->dead || CREATURES[c->type].kind != K_PREDATOR || c->flee) {
                    continue;
                }
                const double d = dist2(c->x, c->y, s->x, s->y);
                if (d < td) {
                    td     = d;
                    target = c;
                }
            }
            if (target != NULL) {
                const double lead = sqrt(td) / 700;
                const double a    = atan2(target->y + target->vy * lead - s->y, target->x + target->vx * lead - s->x);
                s->aim            = approach_angle(s->aim, a, 8 * dt);
                if (s->ammo > 0 && s->cd <= 0 && fabs(angle_diff(s->aim, a)) < 0.2) {
                    s->ammo--;
                    s->cd = 0.95;
                    spawn_arrow(s->x + cos(s->aim) * 18, s->y + sin(s->aim) * 18, s->aim, 700, 18, 0);
                    if (game_on_screen(s->x, s->y)) {
                        sfx_play("shoot", 0.6, 1);
                    }
                }
            }
        }
    }
    /* cooking */
    if (cook_fire != NULL && raw >= 0) {
        if (S->cook.fire != cook_fire || S->cook.item != raw) {
            S->cook.fire = cook_fire;
            S->cook.item = raw;
            S->cook.t    = 0;
        }
        S->cook.t += dt;
        if (S->cook.t >= FIRE_COOKTIME) {
            S->cook.t = 0;
            p->inv[raw]--;
            const int out = ITEMS[raw].cooks_to;
            p->inv[out]++;
            char msg[40];
            snprintf(msg, sizeof(msg), "+1 %s", ITEMS[out].name);
            game_text(cook_fire->x, cook_fire->y - 50, msg, 0xffd98a, 14, NULL);
            sfx("sizzle");
            fxopt_t o = FX(PT_SMOKE, 220, 220, 220);
            o.s0 = 5, o.s1 = 20, o.vy = -30, o.life = 1, o.size = 7;
            game_fx(cook_fire->x, cook_fire->y - 20, 4, &o);
            ui_inv_dirty = 1;
        }
    } else {
        S->cook.t    = 0;
        S->cook.fire = NULL;
        S->cook.item = -1;
    }
}

/* -- the predators' path field --------------------------------------------------------------- */

#define NN (WORLD_N * WORLD_N)
static double  flow[NN], flow_cost[NN];
static uint8_t flow_diag[NN];
static int     flow_ready;
static double  flow_t;
static int     flow_key_x = -1, flow_key_y = -1;
static uint32_t flow_key_v;

static const int D8[8][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 } };

/* A binary min-heap of tiles by priority, as util.js's MinHeap. */
static int    heap_id[NN * 8];
static double heap_pri[NN * 8];
static int    heap_n;
static double heap_last;

static void heap_push(int id, double p)
{
    int n = heap_n++;
    while (n > 0) {
        const int parent = (n - 1) >> 1;
        if (heap_pri[parent] <= p) {
            break;
        }
        heap_id[n]  = heap_id[parent];
        heap_pri[n] = heap_pri[parent];
        n           = parent;
    }
    heap_id[n]  = id;
    heap_pri[n] = p;
}

static int heap_pop(void)
{
    const int top = heap_id[0];
    heap_last     = heap_pri[0];
    const int    last_id = heap_id[heap_n - 1];
    const double last_p  = heap_pri[heap_n - 1];
    const int    len     = --heap_n;
    if (len > 0) {
        int n = 0;
        for (;;) {
            const int l = 2 * n + 1;
            if (l >= len) {
                break;
            }
            const int r = l + 1;
            const int m = r < len && heap_pri[r] < heap_pri[l] ? r : l;
            if (heap_pri[m] >= last_p) {
                break;
            }
            heap_id[n]  = heap_id[m];
            heap_pri[n] = heap_pri[m];
            n           = m;
        }
        heap_id[n]  = last_id;
        heap_pri[n] = last_p;
    }
    return top;
}

static void compute_flow(int gx, int gy)
{
    const int N = WORLD_N;
    for (int i = 0; i < NN; i++) {
        flow[i]      = INFINITY;
        flow_diag[i] = 0;
        if (W->tiles[i] == T_WATER) {
            flow_cost[i] = INFINITY;
            flow_diag[i] = 1;
            continue;
        }
        const node_t *n = W->nodes[i];
        if (n != NULL && (n->kind == NK_TREE || n->kind == NK_ROCK)) {
            flow_cost[i] = INFINITY;
            flow_diag[i] = n->kind == NK_ROCK;
            continue;
        }
        const strct_t *s = W->structs[i];
        if (s != NULL && STRUCTS[s->type].block) {
            flow_cost[i] = STRUCTS[s->type].indestructible ? INFINITY : 1 + s->hp / 28;
            flow_diag[i] = 1;
            continue;
        }
        flow_cost[i] = 1;
    }
    flow_ready = 1;
    if (!world_in(gx, gy)) {
        return;
    }
    heap_n      = 0;
    const int g = gy * N + gx;
    flow[g]     = 0;
    heap_push(g, 0);
    while (heap_n > 0 && heap_n < NN * 8 - 8) {
        const int    i = heap_pop();
        const double d = heap_last;
        if (d > flow[i]) {
            continue;
        }
        const int    x = i % N, y = i / N;
        const double ci = i == g ? 1 : flow_cost[i];
        for (int k = 0; k < 8; k++) {
            const int dx = D8[k][0], dy = D8[k][1];
            const int nx = x + dx, ny = y + dy;
            if (nx < 0 || ny < 0 || nx >= N || ny >= N) {
                continue;
            }
            const int j = ny * N + nx;
            if (isinf(flow_cost[j])) {
                continue;
            }
            double step = 1;
            if (dx && dy) {
                if (flow_diag[y * N + nx] || flow_diag[ny * N + x] || ci != 1 || flow_cost[j] != 1) {
                    continue;
                }
                step = 1.414;
            }
            const double nd = d + step * ci;
            if (nd < flow[j]) {
                flow[j] = nd;
                heap_push(j, nd);
            }
        }
    }
}

static void update_flow(double dt)
{
    state_t *S    = G.S;
    int      need = 0;
    for (int i = 0; i < MAX_CREATURES && !need; i++) {
        const creature_t *c = &S->cr[i];
        need                = c->used && !c->flee && CREATURES[c->type].kind == K_PREDATOR;
    }
    if (!need) {
        return;
    }
    flow_t -= dt;
    const player_t *p   = &S->player;
    const int       ptx = (int)floor(p->x / TILE), pty = (int)floor(p->y / TILE);
    const int       changed = ptx != flow_key_x || pty != flow_key_y || W->version != flow_key_v;
    if ((changed && flow_t <= 0) || flow_t < -1.2) {
        compute_flow(ptx, pty);
        flow_key_x = ptx;
        flow_key_y = pty;
        flow_key_v = W->version;
        flow_t     = 0.25;
    }
}

/* The next step for a predator on the field: a point, or a structure to
 * break. 0 if there is none. */
static int flow_step(const creature_t *c, double *x, double *y, strct_t **st)
{
    *st = NULL;
    if (!flow_ready) {
        return 0;
    }
    const int N  = WORLD_N;
    const int tx = (int)floor(c->x / TILE), ty = (int)floor(c->y / TILE);
    if (!world_in(tx, ty)) {
        return 0;
    }
    const int i = ty * N + tx;
    if (!(flow[i] < INFINITY)) {
        return 0;
    }
    int    best   = -1;
    double best_v = flow[i] + 0.0001;
    for (int k = 0; k < 8; k++) {
        const int dx = D8[k][0], dy = D8[k][1];
        const int nx = tx + dx, ny = ty + dy;
        if (nx < 0 || ny < 0 || nx >= N || ny >= N) {
            continue;
        }
        const int j = ny * N + nx;
        if (isinf(flow_cost[j])) {
            continue;
        }
        double step = 1;
        if (dx && dy) {
            if (flow_diag[ty * N + nx] || flow_diag[ny * N + tx] || flow_cost[j] != 1) {
                continue;
            }
            step = 1.414;
        }
        const double v = flow[j] + step * flow_cost[j];
        if (v < best_v) {
            best_v = v;
            best   = j;
        }
    }
    if (best < 0) {
        return 0;
    }
    strct_t *s = W->structs[best];
    if (s != NULL && STRUCTS[s->type].block) {
        *st = s;
        return 1;
    }
    *x = (best % N) * TILE + TILE / 2;
    *y = (best / N) * TILE + TILE / 2;
    return 1;
}

/* -- creatures, each frame ------------------------------------------------------------------- */

static void wander(creature_t *c, double speed, double dt, double *vx, double *vy)
{
    c->wt -= dt;
    if (c->wt <= 0) {
        c->wt   = randf(1.5, 4.5);
        c->idle = chance(0.4);
        c->wdir += randf(-1.6, 1.6);
    }
    if (c->idle) {
        *vx = *vy = 0;
        return;
    }
    if (c->progress_set && c->progress < 0.25 && !c->moving) {
        c->wdir += M_PI * 0.5;
    }
    *vx = cos(c->wdir) * speed;
    *vy = sin(c->wdir) * speed;
}

static int alive_creature(const creature_t *c, int id)
{
    return c != NULL && c->used && !c->dead && c->id == id;
}

static void ai_prey(creature_t *c, const creature_def_t *def, double dt, double *vx, double *vy)
{
    state_t        *S = G.S;
    const player_t *p = &S->player;
    c->state          = CS_IDLE;
    const double d        = p->hidden || p->dead ? 9999 : distd(c->x, c->y, p->x, p->y);
    const int    sneaking = hypotd(p->vx, p->vy) < 60;
    const double flee     = def->flee * (sneaking ? 0.6 : 1);
    if (d < flee) {
        c->fear = maxd(c->fear, 1.4);
    }
    /* predators scare prey too */
    if (S->phase == PH_NIGHT && chance(dt * 2)) {
        for (int i = 0; i < MAX_CREATURES; i++) {
            creature_t *o = &S->cr[i];
            if (o->used && CREATURES[o->type].kind == K_PREDATOR && dist2(o->x, o->y, c->x, c->y) < 200 * 200) {
                c->fear         = 3;
                c->fear_from    = o;
                c->fear_from_id = o->id;
                break;
            }
        }
    }
    if (c->fear > 0) {
        c->fear -= dt;
        c->state = CS_FLEE;
        c->run_t += dt;
        double sx = p->x, sy = p->y;
        if (alive_creature(c->fear_from, c->fear_from_id) && c->fear_from->type != CR_RABBIT) {
            sx = c->fear_from->x;
            sy = c->fear_from->y;
        }
        double a = atan2(c->y - sy, c->x - sx);
        if (c->type == CR_RABBIT) {
            a += sin(S->time * 7 + c->seed) * 0.7;
        }
        if (c->progress_set && c->progress < 0.35) {
            c->dodge += dt;
        }
        if (c->dodge > 0) {
            a += c->orbit * 1.4;
            c->dodge -= dt * 0.5;
        }
        if (c->fear <= 0) {
            c->fear_from = NULL;
        }
        /* prey tires after a few seconds of running, so a sprinting hunter
         * can close in */
        const double tired = c->run_t > 3 ? 0.62 : 1;
        if (tired < 1 && chance(dt * 2)) {
            fxopt_t o = FX(PT_SMOKE, 170, 150, 120);
            o.s0 = 5, o.s1 = 15, o.life = 0.4, o.size = 4;
            game_fx(c->x, c->y + 4, 1, &o);
        }
        *vx = cos(a) * def->run * tired;
        *vy = sin(a) * def->run * tired;
        return;
    }
    c->run_t = maxd(0, c->run_t - dt * 0.5);
    /* rabbits drift towards armed snares */
    if (c->type == CR_RABBIT && c->wt <= dt) {
        for (int i = 0; i < MAX_STRUCTS; i++) {
            const strct_t *s = &S->st[i];
            if (s->used && s->type == ST_SNARE && s->armed && dist2(s->x, s->y, c->x, c->y) < 280 * 280) {
                c->wdir = atan2(s->y - c->y, s->x - c->x);
                c->wt   = randf(2, 4);
                c->idle = 0;
                *vx     = cos(c->wdir) * def->speed;
                *vy     = sin(c->wdir) * def->speed;
                return;
            }
        }
    }
    wander(c, def->speed, dt, vx, vy);
}

static void ai_boar(creature_t *c, const creature_def_t *def, double dt, double *vx, double *vy)
{
    const player_t *p = &G.S->player;
    const double    d = p->dead || p->hidden ? 9999 : distd(c->x, c->y, p->x, p->y);
    *vx = *vy = 0;
    c->aggro -= dt;
    if (d < 70 && c->aggro <= 0) {
        c->annoy += dt;
        if (c->annoy > 1.8) {
            c->aggro = 6;
            c->annoy = 0;
            sfx_play("snarl", 1, 0.7);
        }
    } else {
        c->annoy = maxd(0, c->annoy - dt);
    }
    switch (c->state) {
    case CS_WINDUP:
        c->st -= dt;
        c->angle = approach_angle(c->angle, atan2(p->y - c->y, p->x - c->x), 10 * dt);
        if (chance(dt * 12)) {
            fxopt_t o = FX(PT_SMOKE, 150, 130, 100);
            o.s0 = 10, o.s1 = 30, o.life = 0.5, o.size = 5;
            game_fx(c->x - cos(c->angle) * 14, c->y - sin(c->angle) * 14, 1, &o);
        }
        if (c->st <= 0) {
            c->state      = CS_CHARGE;
            c->st         = 0.75;
            c->charge_ang = c->angle;
            c->hit_done   = 0;
        }
        return;
    case CS_CHARGE:
        c->st -= dt;
        if (!c->hit_done && d < def->r + PLAYER_R + 6) {
            hurt_player(def->dmg, c->x, c->y);
            c->hit_done = 1;
        }
        if (c->progress_set && c->progress < 0.3 && c->st < 0.6) {
            c->stun  = 1.4;
            c->state = CS_RECOVER;
            c->st    = 0;
            render_shake(2);
            sfx("thunk");
            return;
        }
        if (c->st <= 0) {
            c->state = CS_RECOVER;
            c->st    = 0.9;
        }
        *vx = cos(c->charge_ang) * def->charge;
        *vy = sin(c->charge_ang) * def->charge;
        return;
    case CS_RECOVER:
        c->st -= dt;
        if (c->st <= 0) {
            c->state = CS_IDLE;
        }
        return;
    default:
        if (c->aggro > 0 && d < 320) {
            c->state = CS_WINDUP;
            c->st    = 0.6;
            return;
        }
        c->state = CS_IDLE;
        wander(c, def->speed, dt, vx, vy);
    }
}

static void ai_fish(creature_t *c, const creature_def_t *def, double dt, double *vx, double *vy)
{
    const player_t *p = &G.S->player;
    const double    d = distd(c->x, c->y, p->x, p->y);
    if (d < 70 && !p->hidden) {
        c->fear = 1;
    }
    if (c->fear > 0) {
        c->fear -= dt;
        const double a = atan2(c->y - p->y, c->x - p->x);
        c->wdir        = a;
        *vx            = cos(a) * def->run;
        *vy            = sin(a) * def->run;
        return;
    }
    c->wt -= dt;
    if (c->wt <= 0) {
        c->wt = randf(1, 3);
        c->wdir += randf(-1.2, 1.2);
    }
    *vx = cos(c->wdir) * def->speed;
    *vy = sin(c->wdir) * def->speed;
}

static void ai_predator(creature_t *c, const creature_def_t *def, double dt, double *vx, double *vy)
{
    state_t        *S = G.S;
    const player_t *p = &S->player;
    const double    d = distd(c->x, c->y, p->x, p->y);
    *vx = *vy = 0;
    c->atk_cd -= dt;
    c->pounce_cd -= dt;
    const double speed = def->speed * (c->buff_t > 0 ? 1.2 : 1) * (c->spawn_t > 0 ? 0.6 : 1);

    if (c->flee) {
        c->state = CS_FLEE;
        c->flee_t += dt;
        if ((d > 1000 && !game_on_screen(c->x, c->y)) || c->flee_t > 14) {
            c->remove = 1;
        }
        const double a = atan2(c->y - p->y, c->x - p->x);
        *vx            = cos(a) * speed;
        *vy            = sin(a) * speed;
        return;
    }
    if (p->dead || p->hidden) {
        c->state = CS_IDLE;
        wander(c, def->speed * 0.4, dt, vx, vy);
        return;
    }
    /* the alpha howls and calls the pack */
    if (c->type == CR_ALPHA) {
        c->howl_t -= dt;
        if (c->howl_t <= 0) {
            c->howl_t = 10;
            sfx_play("howl", 1.1, 0.75);
            int preds = 0;
            for (int i = 0; i < MAX_CREATURES; i++) {
                preds += S->cr[i].used && CREATURES[S->cr[i].type].kind == K_PREDATOR;
            }
            if (preds < 16) {
                for (int i = 0; i < 2; i++) {
                    const double a  = frand() * TAU;
                    const double sx = c->x + cos(a) * 60, sy = c->y + sin(a) * 60;
                    if (world_tile_open((int)floor(sx / TILE), (int)floor(sy / TILE))) {
                        spawn_predator(CR_WOLF, sx, sy, c->night);
                    }
                }
            }
            for (int i = 0; i < MAX_CREATURES; i++) {
                creature_t *o = &S->cr[i];
                if (o->used && o->type == CR_WOLF && dist2(o->x, o->y, c->x, c->y) < 320 * 320) {
                    o->buff_t = 5;
                    o->brave  = 1;
                }
            }
            fxopt_t r = FX(PT_RING, 255, 120, 90);
            r.life = 0.7, r.size = 120;
            game_fx(c->x, c->y, 1, &r);
        }
    }
    c->los_t -= dt;
    if (c->los_t <= 0) {
        c->los_t = randf(0.2, 0.32);
        c->los   = d < 560 && world_line_clear(c->x, c->y, p->x, p->y);
    }
    const double to_p = atan2(p->y - c->y, p->x - c->x);

    switch (c->state) {
    case CS_WINDUP:
        c->st -= dt;
        if (c->atk_struct == NULL) {
            c->angle = approach_angle(c->angle, to_p, 8 * dt);
        }
        if (c->st <= 0) {
            if (c->atk_struct != NULL) {
                if (struct_alive(c->atk_struct, c->atk_struct_id)) {
                    damage_struct(c->atk_struct, def->struct_dmg);
                }
                c->atk_struct = NULL;
                c->atk_cd     = def->cd * 0.8;
                c->state      = CS_HUNT;
            } else {
                c->state      = CS_STRIKE;
                c->st         = 0.13;
                c->strike_ang = c->angle;
                c->hit_done   = 0;
                if (c->type == CR_BEAR) {
                    sfx_play("growl", 0.5, 1.3);
                } else {
                    sfx_play("snarl", 1, c->type == CR_ALPHA ? 0.7 : 1);
                }
            }
        }
        return;
    case CS_STRIKE: {
        c->st -= dt;
        const double reach = def->range + PLAYER_R + def->r * 0.5 + 8;
        if (!c->hit_done && d < reach && fabs(angle_diff(c->strike_ang, to_p)) < 1.2) {
            c->hit_done = 1;
            hurt_player(def->dmg, c->x, c->y);
        }
        if (c->st <= 0) {
            c->atk_cd = def->cd;
            c->state  = CS_RECOVER;
            c->st     = c->type == CR_WOLF || c->type == CR_ALPHA ? 0.4 : 0.25;
        }
        const double ls = c->type == CR_BEAR ? 120 : 330;
        *vx             = cos(c->strike_ang) * ls;
        *vy             = sin(c->strike_ang) * ls;
        return;
    }
    case CS_RECOVER: {
        c->st -= dt;
        if (c->st <= 0) {
            c->state = CS_HUNT;
        }
        const double back = c->type == CR_BEAR ? 0 : -speed * 0.7;
        *vx               = cos(to_p) * back;
        *vy               = sin(to_p) * back;
        return;
    }
    case CS_CROUCH:
        c->st -= dt;
        c->angle = approach_angle(c->angle, to_p, 10 * dt);
        if (c->st <= 0) {
            c->state      = CS_POUNCE;
            c->st         = 0.32;
            c->strike_ang = c->angle;
            c->hit_done   = 0;
            sfx_play("snarl", 1, 1.4);
        }
        return;
    case CS_POUNCE:
        c->st -= dt;
        if (!c->hit_done && d < def->r + PLAYER_R + 6) {
            c->hit_done = 1;
            hurt_player(def->dmg, c->x, c->y);
        }
        if (c->st <= 0) {
            c->state     = CS_RECOVER;
            c->st        = 0.6;
            c->pounce_cd = 2.4;
            c->atk_cd    = 0.5;
        }
        *vx = cos(c->strike_ang) * 560;
        *vy = sin(c->strike_ang) * 560;
        return;
    default: break;
    }

    /* hunting */
    double       tx = p->x, ty = p->y;
    strct_t     *st  = NULL;
    const double lit = light_level(p->x, p->y);
    if (!def->brave && !c->brave && c->stalk_t > 0 && lit > 0.42 && G.light_src && d < 520) {
        c->state = CS_STALK;
        c->stalk_t -= dt;
        if (c->stalk_t <= 0) {
            c->brave = 1;
            sfx("snarl");
        }
        const double R = G.light_r * 0.78 + 20;
        const double a = atan2(c->y - G.light_y, c->x - G.light_x) + c->orbit * 0.5;
        tx             = G.light_x + cos(a) * R;
        ty             = G.light_y + sin(a) * R;
        if (chance(dt * 0.3)) {
            sfx_play("snarl", 0.4, 0.9);
        }
        const double a2 = atan2(ty - c->y, tx - c->x);
        *vx             = cos(a2) * speed * 0.6;
        *vy             = sin(a2) * speed * 0.6;
        return;
    }
    c->state = CS_HUNT;
    if (!(c->los && d < 420)) {
        double sx, sy;
        strct_t *ss;
        if (flow_step(c, &sx, &sy, &ss)) {
            if (ss != NULL) {
                st = ss;
            } else {
                tx = sx;
                ty = sy;
            }
        }
    }
    /* stuck against a structure in the chase: go through it */
    if (st == NULL && c->bump != NULL && c->bump->used && STRUCTS[c->bump->type].block &&
        !STRUCTS[c->bump->type].indestructible && c->progress < 0.4) {
        st = c->bump;
    }
    if (def->pounce && c->los && d < 210 && d > 55 && c->pounce_cd <= 0) {
        c->state = CS_CROUCH;
        c->st    = 0.45;
        return;
    }
    if (d < def->range + PLAYER_R + def->r * 0.6 && c->atk_cd <= 0) {
        c->state      = CS_WINDUP;
        c->st         = def->windup;
        c->atk_struct = NULL;
        return;
    }
    if (st != NULL) {
        const double sd = distd(c->x, c->y, st->x, st->y);
        if (sd < def->r + TILE * 0.5 + 12 && c->atk_cd <= 0) {
            c->state         = CS_WINDUP;
            c->st            = def->windup * 1.2;
            c->atk_struct    = st;
            c->atk_struct_id = st->id;
            c->angle         = atan2(st->y - c->y, st->x - c->x);
            return;
        }
        tx = st->x;
        ty = st->y;
    }
    const double a    = atan2(ty - c->y, tx - c->x);
    const double slow = d < def->range + PLAYER_R + def->r ? 0.4 : 1;
    *vx               = cos(a) * speed * slow;
    *vy               = sin(a) * speed * slow;
}

static void update_creatures(double dt)
{
    state_t  *S = G.S;
    player_t *p = &S->player;
    for (int i = 0; i < MAX_CREATURES; i++) {
        creature_t *c = &S->cr[i];
        if (!c->used || c->dead) {
            continue;
        }
        const creature_def_t *def = &CREATURES[c->type];
        c->flash -= dt, c->hp_show -= dt, c->spike_cd -= dt, c->stun -= dt, c->buff_t -= dt;
        if (c->spawn_t > 0) {
            c->spawn_t -= dt * 1.5;
        }
        double dvx = 0, dvy = 0;
        if (c->stun > 0) {
            c->state = CS_STUNNED;
        } else if (def->kind == K_PREY) {
            ai_prey(c, def, dt, &dvx, &dvy);
        } else if (def->kind == K_BOAR) {
            ai_boar(c, def, dt, &dvx, &dvy);
        } else if (def->kind == K_FISH) {
            ai_fish(c, def, dt, &dvx, &dvy);
        } else {
            ai_predator(c, def, dt, &dvx, &dvy);
        }
        if (c->stun > 0) {
            dvx = dvy = 0;
        }
        const int rigid = c->state == CS_STRIKE || c->state == CS_POUNCE || c->state == CS_CHARGE;
        if (rigid) {
            c->vx = dvx;
            c->vy = dvy;
        } else {
            const double k = damp(def->kind == K_PREDATOR ? 9 : 6, dt);
            c->vx          = lerpd(c->vx, dvx, k);
            c->vy          = lerpd(c->vy, dvy, k);
        }
        const double ox = c->x, oy = c->y;
        c->x += (c->vx + c->kx) * dt;
        c->y += (c->vy + c->ky) * dt;
        c->kx *= exp(-dt * 9);
        c->ky *= exp(-dt * 9);
        if (c->type == CR_FISH) {
            if (!world_water((int)floor(c->x / TILE), (int)floor(c->y / TILE))) {
                c->x = ox;
                c->y = oy;
                c->wdir += M_PI * randf(0.6, 1.4);
                c->vx *= -0.5;
                c->vy *= -0.5;
            }
        } else {
            c->bump = world_collide(&c->x, &c->y, mind(def->r, 14), 0);
            c->x    = clampd(c->x, TILE, WORLD_PX - TILE);
            c->y    = clampd(c->y, TILE, WORLD_PX - TILE);
        }
        const double moved = hypotd(c->x - ox, c->y - oy);
        c->moving          = moved > 0.5;
        c->walk += moved * 0.16;
        c->progress = lerpd(c->progress_set ? c->progress : 1, moved / maxd(0.001, hypotd(dvx, dvy) * dt), damp(4, dt));
        c->progress_set = 1;
        if (c->state != CS_WINDUP && c->state != CS_CROUCH && c->state != CS_STUNNED) {
            const double sp = hypotd(c->vx, c->vy);
            if (sp > 12) {
                c->angle = approach_angle(c->angle, atan2(c->vy, c->vx), (def->kind == K_PREDATOR ? 12 : 8) * dt);
            }
        }
    }
    /* keeping apart, and pushing the player */
    for (int i = 0; i < MAX_CREATURES; i++) {
        creature_t *a = &S->cr[i];
        if (!a->used || a->dead || a->type == CR_FISH) {
            continue;
        }
        const double ra = CREATURES[a->type].r;
        for (int j = i + 1; j < MAX_CREATURES; j++) {
            creature_t *b = &S->cr[j];
            if (!b->used || b->dead || b->type == CR_FISH) {
                continue;
            }
            const double rb = CREATURES[b->type].r;
            const double dx = b->x - a->x, dy = b->y - a->y;
            const double min = (ra + rb) * 0.85;
            const double d2  = dx * dx + dy * dy;
            if (d2 >= min * min || d2 < 0.0001) {
                continue;
            }
            const double d = sqrt(d2), push = (min - d) * 0.5;
            a->x -= dx / d * push, a->y -= dy / d * push;
            b->x += dx / d * push, b->y += dy / d * push;
        }
        if (!p->dead && !p->hidden) {
            const double dx = a->x - p->x, dy = a->y - p->y;
            const double min = ra + p->r - 2;
            const double d2  = dx * dx + dy * dy;
            if (d2 < min * min && d2 > 0.0001) {
                const double d = sqrt(d2), push = min - d;
                a->x += dx / d * push * 0.7, a->y += dy / d * push * 0.7;
                p->x -= dx / d * push * 0.3, p->y -= dy / d * push * 0.3;
            }
        }
    }
    for (int i = 0; i < MAX_CREATURES; i++) {
        creature_t *c = &S->cr[i];
        if (c->used && (c->dead || c->remove)) {
            c->used = 0;
        }
    }
}

/* -- arrows and drops ------------------------------------------------------------------------ */

static void update_arrows(double dt)
{
    state_t *S = G.S;
    for (int i = S->narrows - 1; i >= 0; i--) {
        arrow_t *a    = &S->arrows[i];
        int      done = 0;
        for (int sub = 0; sub < 2 && !done; sub++) {
            a->x += a->vx * dt * 0.5;
            a->y += a->vy * dt * 0.5;
            for (int j = 0; j < MAX_CREATURES; j++) {
                creature_t *c = &S->cr[j];
                if (!c->used || c->dead) {
                    continue;
                }
                if (!a->from_player && CREATURES[c->type].kind != K_PREDATOR) {
                    continue;
                }
                const double r = CREATURES[c->type].r + 3;
                if (dist2(a->x, a->y, c->x, c->y) < r * r) {
                    hurt_creature(c, a->dmg, atan2(a->vy, a->vx), 150, a->from_player);
                    sfx("thunk");
                    done = 1;
                    break;
                }
            }
            if (done) {
                break;
            }
            node_t *n = world_node((int)floor(a->x / TILE), (int)floor(a->y / TILE));
            if (n != NULL && (n->kind == NK_TREE || n->kind == NK_ROCK) && dist2(a->x, a->y, n->x, n->y) < n->r * n->r) {
                done = 1;
                sfx_play("thunk", 0.5, 1);
                n->shake = 0.12;
                if (chance(0.5)) {
                    spawn_drops(IT_ARROW, 1, a->x - a->vx * 0.02, a->y - a->vy * 0.02);
                }
            }
        }
        a->life -= dt;
        if (!done && a->life <= 0) {
            done = 1;
            if (world_water((int)floor(a->x / TILE), (int)floor(a->y / TILE))) {
                fxopt_t o = FX(PT_DOT, 200, 230, 240);
                o.s0 = 20, o.s1 = 60, o.life = 0.4, o.size = 1.8;
                game_fx(a->x, a->y, 5, &o);
            } else if (chance(0.6)) {
                spawn_drops(IT_ARROW, 1, a->x, a->y);
            }
        }
        if (done) {
            S->arrows[i] = S->arrows[--S->narrows];
        }
    }
}

static void update_drops(double dt)
{
    state_t  *S = G.S;
    player_t *p = &S->player;
    for (int i = S->ndrops - 1; i >= 0; i--) {
        drop_t *d = &S->drops[i];
        d->t += dt;
        if (d->z > 0 || d->vz != 0) {
            d->vz -= 700 * dt;
            d->z += d->vz * dt;
            if (d->z <= 0) {
                d->z  = 0;
                d->vz = fabs(d->vz) > 60 ? -d->vz * 0.35 : 0;
                d->vx *= 0.6;
                d->vy *= 0.6;
            }
        }
        d->vx *= exp(-dt * 3);
        d->vy *= exp(-dt * 3);
        if (d->t > 0.35 && !p->dead && !p->hidden) {
            const double dd = distd(d->x, d->y, p->x, p->y);
            if (dd < PLAYER_MAGNET) {
                const double a  = atan2(p->y - d->y, p->x - d->x);
                const double sp = 240 + (PLAYER_MAGNET - dd) * 9;
                d->vx           = cos(a) * sp;
                d->vy           = sin(a) * sp;
                if (dd < 16) {
                    p->inv[d->item]++;
                    pickup_text(d->item, 1);
                    S->combo   = S->combo_t > 0 ? S->combo + 1 : 0;
                    S->combo_t = 0.4;
                    sfx_play_gap("pickup", 1, 1 + (S->combo < 10 ? S->combo : 10) * 0.05, 0.02);
                    S->drops[i]  = S->drops[--S->ndrops];
                    ui_inv_dirty = 1;
                    continue;
                }
            }
        }
        d->x += d->vx * dt;
        d->y += d->vy * dt;
        if (d->t > 150) {
            S->drops[i] = S->drops[--S->ndrops];
        }
    }
    S->combo_t -= dt;
}

/* -- hunger and cold ------------------------------------------------------------------------- */

static void update_survival(double dt)
{
    state_t   *S     = G.S;
    player_t  *p     = &S->player;
    const int *perks = S->perks;
    if (p->dead) {
        return;
    }
    p->hunger            = maxd(0, p->hunger - PLAYER_HUNGER * pow(0.8, perks[P_STOMACH]) * dt);
    const double heat    = heat_at(p->x, p->y);
    const double cold_nt = S->phase == PH_NIGHT  ? 1
                           : S->phase == PH_DUSK ? S->phase_t / CYCLE.dusk_len
                           : S->phase == PH_DAWN ? 1 - S->phase_t / CYCLE.dawn_len
                                                 : 0;
    const double winter    = S->day >= 7 ? 0.35 : 0;
    const double cold      = maxd(cold_nt, winter);
    const double cold_rate = 1.4 * (1 + 0.06 * (S->day - 1)) * (p->gear[G_CLOAK] ? 0.5 : 1) * pow(0.75, perks[P_COAT]);
    if (heat > 0) {
        p->warmth = mind(100, p->warmth + 14 * heat * dt);
    } else if (cold > 0.05) {
        p->warmth = maxd(0, p->warmth - cold_rate * cold * dt);
    } else {
        p->warmth = mind(100, p->warmth + 2.5 * dt);
    }
    if (OPT.god) {
        p->hunger = maxd(p->hunger, 60);
        p->warmth = maxd(p->warmth, 60);
    }
    if (p->hunger <= 0) {
        p->hp -= 1.5 * dt;
    }
    if (p->warmth <= 0) {
        p->hp -= 2.2 * dt;
    }
    if (p->hunger > 50 && p->warmth > 30 && p->hp < p->max_hp) {
        p->hp = mind(p->max_hp, p->hp + 0.8 * dt);
    }
    p->warn_t -= dt;
    if (p->warn_t <= 0) {
        if (p->hunger <= 0) {
            ui_toast("You are starving. Eat something (F).", TOAST_BAD, "starve");
            p->warn_t = 8;
        } else if (p->warmth <= 0) {
            ui_toast("You are freezing. Get to a fire.", TOAST_BAD, "freeze");
            p->warn_t = 8;
        } else if (p->hunger < 20) {
            ui_toast("You are getting hungry", TOAST_INFO, "hungry");
            p->warn_t = 20;
        } else if (p->warmth < 25) {
            ui_toast("You are getting cold", TOAST_INFO, "cold");
            p->warn_t = 20;
        }
    }
    if (p->hp <= 0) {
        player_down();
    }
}

/* -- day and night --------------------------------------------------------------------------- */

double game_phase_len(int phase)
{
    const state_t *S = G.S;
    switch (phase < 0 ? S->phase : phase) {
    case PH_DAY: return CYCLE.day_len(S->day);
    case PH_DUSK: return CYCLE.dusk_len;
    case PH_NIGHT: return CYCLE.night_len(S->day);
    default: return CYCLE.dawn_len;
    }
}

static void start_wave(char *desc, size_t cap)
{
    state_t         *S = G.S;
    const int        n = S->day;
    const wave_def_t w = wave_for(n);
    wave_group_t     groups[MAX_QUEUE];
    int              ng     = 0;
    int              wolves = w.wolves;
    if (w.alpha) {
        wolves = wolves - 2 > 0 ? wolves - 2 : 0;
    }
    while (wolves > 0 && ng < MAX_QUEUE - 1) {
        int k = randi(2, 3);
        k     = k < wolves ? k : wolves;
        groups[ng].n = k;
        for (int i = 0; i < k; i++) {
            groups[ng].types[i] = CR_WOLF;
        }
        ng++;
        wolves -= k;
    }
    for (int i = 0; i < w.lynx && ng < MAX_QUEUE - 1; i++) {
        groups[ng++] = (wave_group_t){ 0, 1, { CR_LYNX } };
    }
    for (int i = 0; i < w.bears && ng < MAX_QUEUE - 1; i++) {
        groups[ng++] = (wave_group_t){ 0, 1, { CR_BEAR } };
    }
    for (int i = ng - 1; i > 0; i--) {
        const int          j = randi(0, i);
        const wave_group_t t = groups[i];
        groups[i]            = groups[j];
        groups[j]            = t;
    }
    const double len = game_phase_len(PH_NIGHT);
    for (int i = 0; i < ng; i++) {
        groups[i].t = 3 + (double)i / (ng > 1 ? ng : 1) * len * 0.55 + randf(0, 4);
    }
    if (w.alpha) {
        groups[ng++] = (wave_group_t){ len * 0.35, 3, { CR_ALPHA, CR_WOLF, CR_WOLF } };
    }
    /* by time; ties keep their order, as JavaScript's sort does */
    for (int i = 1; i < ng; i++) {
        const wave_group_t e = groups[i];
        int                j = i;
        while (j > 0 && groups[j - 1].t > e.t) {
            groups[j] = groups[j - 1];
            j--;
        }
        groups[j] = e;
    }
    memcpy(S->queue, groups, sizeof(wave_group_t) * (size_t)ng);
    S->nqueue      = ng;
    S->wave_on     = 1;
    S->wave_killed = 0;
    char parts[3][24];
    int  np = 0;
    snprintf(parts[np++], 24, "%d wolves", w.wolves);
    if (w.lynx) {
        if (w.lynx == 1) {
            snprintf(parts[np++], 24, "a lynx");
        } else {
            snprintf(parts[np++], 24, "%d lynx", w.lynx);
        }
    }
    if (w.bears) {
        if (w.bears == 1) {
            snprintf(parts[np++], 24, "a bear");
        } else {
            snprintf(parts[np++], 24, "%d bears", w.bears);
        }
    }
    char txt[128];
    if (np == 1) {
        snprintf(txt, sizeof(txt), "%s", parts[0]);
    } else if (np == 2) {
        snprintf(txt, sizeof(txt), "%s and %s", parts[0], parts[1]);
    } else {
        snprintf(txt, sizeof(txt), "%s, %s and %s", parts[0], parts[1], parts[2]);
    }
    if (w.alpha) {
        strcat(txt, ", led by an alpha");
    }
    if (txt[0] >= 'a' && txt[0] <= 'z') {
        txt[0] -= 32;
    }
    snprintf(desc, cap, "%s are coming. Survive until dawn.", txt);
}

static void spawn_group(const wave_group_t *g)
{
    state_t        *S = G.S;
    const player_t *p = &S->player;
    double          sx = 0, sy = 0;
    int             found = 0;
    for (int tries = 0; tries < 30 && !found; tries++) {
        const double a = frand() * TAU, d = randf(760, 980);
        const double x = p->x + cos(a) * d, y = p->y + sin(a) * d;
        const int    tx = (int)floor(x / TILE), ty = (int)floor(y / TILE);
        if (!world_in(tx, ty) || world_edge(tx, ty) || !world_tile_open(tx, ty) || world_struct(tx, ty) != NULL) {
            continue;
        }
        if (flow_ready && !(flow[ty * WORLD_N + tx] < INFINITY)) {
            continue;
        }
        sx    = tx * TILE + TILE / 2;
        sy    = ty * TILE + TILE / 2;
        found = 1;
    }
    if (!found && !world_random_spot(0, p->x, p->y, 600, 1100, &sx, &sy)) {
        return;
    }
    for (int i = 0; i < g->n; i++) {
        spawn_predator(g->types[i], sx + randf(-18, 18), sy + randf(-18, 18), 1);
    }
    if (g->types[0] == CR_WOLF && chance(0.6)) {
        sfx_play("howl", 0.5, randf(0.9, 1.1));
    }
}

static void end_wave(void)
{
    state_t *S = G.S;
    S->wave_on = 0;
    S->nqueue  = 0;
    for (int i = 0; i < MAX_CREATURES; i++) {
        creature_t *c = &S->cr[i];
        if (c->used && c->night && CREATURES[c->type].kind == K_PREDATOR) {
            c->flee  = 1;
            c->state = CS_FLEE;
        }
    }
    ui_set_boss(NULL);
}

static void after_perk(void)
{
    const state_t *S = G.S;
    G.mode           = MODE_PLAY;
    const char *tip  = S->day == 4   ? "Snow is coming. Nights will be colder."
                       : S->day == 7 ? "Winter is here. Even days are cold now."
                                     : "Gather, hunt and build before dark.";
    char title[24];
    snprintf(title, sizeof(title), "Day %d", S->day);
    ui_banner(title, tip);
    game_save();
}

static void offer_perks(void)
{
    state_t        *S = G.S;
    const player_t *p = &S->player;
    int             avail[N_PERKS], n = 0;
    for (int i = 0; i < N_PERKS; i++) {
        if (S->perks[i] < PERKS[i].max && (PERKS[i].needs < 0 || p->gear[PERKS[i].needs])) {
            avail[n++] = i;
        }
    }
    for (int i = n - 1; i > 0; i--) {
        const int j = randi(0, i), t = avail[i];
        avail[i]    = avail[j];
        avail[j]    = t;
    }
    if (n == 0) {
        after_perk();
        return;
    }
    G.mode = MODE_PERK;
    in_release_all();
    ui_show_perks(avail, n < 3 ? n : 3, S->day - 1);
}

void game_pick_perk(int id)
{
    state_t  *S = G.S;
    player_t *p = &S->player;
    S->perks[id]++;
    if (S->nperk_log < MAX_PERKLOG) {
        S->perk_log[S->nperk_log++] = id;
    }
    if (id == P_VIGOR) {
        p->max_hp += 20;
        p->hp = p->max_hp;
    }
    sfx("perk");
    ui_hide_perks();
    after_perk();
}

static void next_phase(void)
{
    state_t *S = G.S;
    if (S->phase == PH_DAY) {
        S->phase = PH_DUSK;
        ui_banner("Dusk", "Predators wake at nightfall. Feed your fire.");
        sfx_play("howl", 0.5, 0.95);
    } else if (S->phase == PH_DUSK) {
        S->phase = PH_NIGHT;
        char desc[128];
        start_wave(desc, sizeof(desc));
        char title[24];
        snprintf(title, sizeof(title), "Night %d", S->day);
        ui_banner(title, desc);
        sfx("night");
    } else if (S->phase == PH_NIGHT) {
        S->phase  = PH_DAWN;
        S->nights = S->day;
        end_wave();
        char sub[48];
        snprintf(sub, sizeof(sub), "You survived night %d.", S->day);
        ui_banner("Dawn", sub);
        sfx("dawn");
    } else {
        S->phase = PH_DAY;
        S->day++;
        offer_perks();
    }
}

static void update_cycle(double dt)
{
    state_t *S = G.S;
    S->phase_t += dt;
    if (S->phase_t >= game_phase_len(-1)) {
        S->phase_t = 0;
        next_phase();
    }
    if (S->phase == PH_NIGHT && S->wave_on) {
        while (S->nqueue > 0 && S->phase_t >= S->queue[0].t) {
            const wave_group_t g = S->queue[0];
            memmove(&S->queue[0], &S->queue[1], sizeof(wave_group_t) * (size_t)(S->nqueue - 1));
            S->nqueue--;
            spawn_group(&g);
        }
    }
    const double snow_target = S->day >= 7                                                  ? 0.75
                               : S->day >= 4 && (S->phase == PH_NIGHT || S->phase == PH_DUSK) ? 0.4
                                                                                            : 0;
    S->snow = lerpd(S->snow, snow_target, damp(0.3, dt));
}

double game_darkness(void)
{
    const state_t *S = G.S;
    if (S == NULL) {
        return 0;
    }
    if (G.mode == MODE_TITLE) {
        return 0.42;
    }
    const double k = clampd(S->phase_t / game_phase_len(-1), 0, 1);
    switch (S->phase) {
    case PH_DUSK: return lerpd(0, 0.86, ease_in_out_sine(k));
    case PH_NIGHT: return 0.86;
    case PH_DAWN: return lerpd(0.86, 0, ease_in_out_sine(k));
    default: return 0;
    }
}

void game_ambient_tint(int out[3])
{
    const state_t *S = G.S;
    if (G.mode == MODE_TITLE) {
        out[0] = 44, out[1] = 24, out[2] = 44;
        return;
    }
    const double k = clampd(S->phase_t / game_phase_len(-1), 0, 1);
    out[0] = 6, out[1] = 12, out[2] = 32;
    if (S->phase == PH_DUSK) {
        out[0] = (int)round(lerpd(70, 6, k));
        out[1] = (int)round(lerpd(34, 12, k));
        out[2] = (int)round(lerpd(50, 32, k));
    } else if (S->phase == PH_DAWN) {
        out[0] = (int)round(lerpd(6, 80, k));
        out[1] = (int)round(lerpd(12, 46, k));
        out[2] = (int)round(lerpd(32, 64, k));
    }
}

int game_sky_wash(double out[4])
{
    const state_t *S = G.S;
    if (S == NULL) {
        return 0;
    }
    if (G.mode == MODE_TITLE) {
        out[0] = 255, out[1] = 128, out[2] = 60, out[3] = 0.10;
        return 1;
    }
    const double k = clampd(S->phase_t / game_phase_len(-1), 0, 1);
    if (S->phase == PH_DUSK) {
        out[0] = 255, out[1] = 120, out[2] = 50, out[3] = 0.16 * sin(k * M_PI);
        return 1;
    }
    if (S->phase == PH_DAWN) {
        out[0] = 255, out[1] = 170, out[2] = 140, out[3] = 0.14 * sin(k * M_PI);
        return 1;
    }
    if (S->phase == PH_DAY) {
        const double late = inv_lerp(0.8, 1, k) * 0.08;
        if (S->day >= 7) {
            out[0] = 205, out[1] = 225, out[2] = 255, out[3] = 0.09 + late;
            return 1;
        }
        if (late > 0) {
            out[0] = 255, out[1] = 170, out[2] = 90, out[3] = late;
            return 1;
        }
    }
    return 0;
}

/* The HUD's clock: day 06:30-18:30, dusk to 19:45, night to 05:15, dawn to
 * 06:30. */
double game_clock_minutes(void)
{
    const state_t *S = G.S;
    const double   k = clampd(S->phase_t / game_phase_len(-1), 0, 1);
    switch (S->phase) {
    case PH_DAY: return 390 + k * 720;
    case PH_DUSK: return 1110 + k * 75;
    case PH_NIGHT: return 1185 + k * 570;
    default: return 315 + k * 75;
    }
}

int game_count_night_predators(void)
{
    int n = 0;
    for (int i = 0; i < MAX_CREATURES; i++) {
        const creature_t *c = &G.S->cr[i];
        n += c->used && c->night && !c->flee && CREATURES[c->type].kind == K_PREDATOR;
    }
    return n;
}

/* -- the rest of a frame --------------------------------------------------------------------- */

static void update_spawns(double dt)
{
    state_t        *S = G.S;
    const player_t *p = &S->player;
    S->pop_t -= dt;
    if (S->pop_t > 0) {
        return;
    }
    S->pop_t = 3;
    populate(0);
    /* predators by day, from the third */
    if (S->day >= 3 && S->phase == PH_DAY) {
        S->day_pred_t -= 3;
        if (S->day_pred_t <= 0) {
            S->day_pred_t = randf(45, 75);
            int day_preds = 0;
            for (int i = 0; i < MAX_CREATURES; i++) {
                const creature_t *c = &S->cr[i];
                day_preds += c->used && CREATURES[c->type].kind == K_PREDATOR && !c->night;
            }
            if (day_preds < 2) {
                double sx, sy;
                if (world_random_spot(1 << T_FOREST | 1 << T_GRASS, p->x, p->y, 750, 950, &sx, &sy)) {
                    const int   type = S->day >= 5 && chance(0.3) ? CR_LYNX : CR_WOLF;
                    creature_t *c    = spawn_predator(type, sx, sy, 0);
                    if (c != NULL) {
                        c->brave = 1;
                    }
                    sfx_play("howl", 0.35, 1.1);
                }
            }
        }
    }
}

static void update_fx(double dt)
{
    state_t *S = G.S;
    for (int i = S->npt - 1; i >= 0; i--) {
        particle_t *q = &S->pt[i];
        q->life -= dt;
        if (q->life <= 0) {
            S->pt[i] = S->pt[--S->npt];
            continue;
        }
        q->x += q->vx * dt;
        q->y += q->vy * dt;
        const double dr = pow(q->drag, dt * 60);
        q->vx *= dr;
        q->vy *= dr;
        if (q->grav) {
            q->vz -= 520 * dt;
            q->z += q->vz * dt;
            if (q->z < 0) {
                q->z = 0;
                q->vz *= -0.3;
                q->vx *= 0.5;
                q->vy *= 0.5;
                if (fabs(q->vz) < 20) {
                    q->grav = 0;
                }
            }
        }
        q->rot += q->vr * dt;
    }
    if (S->pt_cursor >= S->npt) {
        S->pt_cursor = 0;
    }
    for (int i = S->ntx - 1; i >= 0; i--) {
        ftext_t *t = &S->tx[i];
        t->life -= dt;
        t->y -= 24 * dt;
        if (t->life <= 0) {
            memmove(&S->tx[i], &S->tx[i + 1], sizeof(ftext_t) * (size_t)(S->ntx - i - 1));
            S->ntx--;
        }
    }
    /* fireflies on warm nights */
    const double night = game_darkness();
    if (night > 0.5 && S->snow < 0.2 && chance(dt * 3)) {
        const player_t *p   = &S->player;
        int             fly = 0;
        for (int i = 0; i < S->npt; i++) {
            fly += S->pt[i].type == PT_FLY;
        }
        if (fly < 22) {
            const double a = frand() * TAU, d = randf(80, 420);
            const double x = p->x + cos(a) * d, y = p->y + sin(a) * d;
            const int    t = world_tile((int)floor(x / TILE), (int)floor(y / TILE));
            if (t == T_GRASS || t == T_FOREST) {
                fxopt_t o = FX(PT_FLY, 220, 255, 140);
                o.s0 = 5, o.s1 = 18, o.life = 6, o.size = 2, o.glow = 1, o.drag = 0.995;
                game_fx(x, y, 1, &o);
            }
        }
    }
    for (int i = 0; i < MAX_STRUCTS; i++) {
        if (S->st[i].used) {
            S->st[i].t += dt;
        }
    }
    for (int i = 0; i < WORLD_N * WORLD_N; i++) {
        node_t *n = &W->pool[i];
        if (n->used && n->shake > 0) {
            n->shake -= dt;
        }
    }
}

static void clamp_camera(void)
{
    const double hw = V.W / 2.0 / V.scale, hh = V.H / 2.0 / V.scale;
    V.cam_x = hw * 2 >= WORLD_PX ? WORLD_PX / 2 : clampd(V.cam_x, hw, WORLD_PX - hw);
    V.cam_y = hh * 2 >= WORLD_PX ? WORLD_PX / 2 : clampd(V.cam_y, hh, WORLD_PX - hh);
}

void game_update_camera(double dt, int instant)
{
    const player_t *p = &G.S->player;
    double          tx = p->x, ty = p->y;
    if (!in_auto_aim() && G.mode == MODE_PLAY) {
        tx += clampd((IN.mx - V.W / 2.0) / V.scale * 0.16, -80, 80);
        ty += clampd((IN.my - V.H / 2.0) / V.scale * 0.16, -60, 60);
    } else {
        tx += p->vx * 0.22;
        ty += p->vy * 0.22;
    }
    const double k = instant ? 1 : damp(6, dt);
    V.cam_x        = lerpd(V.cam_x, tx, k);
    V.cam_y        = lerpd(V.cam_y, ty, k);
    clamp_camera();
}

static int tip_done(int i)
{
    const state_t  *S = G.S;
    const player_t *p = &S->player;
    switch (i) {
    case 0: return p->inv[IT_WOOD] >= 6 || p->gear[G_AXE];
    case 1: return p->inv[IT_STONE] >= 3 || p->gear[G_AXE];
    case 2: return p->gear[G_AXE];
    case 3: return S->fed;
    case 4: return S->stats.hunted + S->stats.fish + S->stats.predators >= 1;
    case 5: return S->ate_cooked;
    case 6: return S->stats.built >= 3;
    default: return 1;
    }
}

static void update_tips(void)
{
    state_t *S = G.S;
    while (S->tip_idx < N_TIPS && tip_done(S->tip_idx)) {
        S->tip_idx++;
        if (S->tip_idx >= N_TIPS) {
            PREFS.tutorial_done = 1;
            prefs_save();
            ui_toast("You know the basics. Good luck out there.", TOAST_GOOD, NULL);
        } else {
            sfx("ui");
        }
    }
}

void game_skip_tips(void)
{
    G.S->tip_idx        = N_TIPS;
    PREFS.tutorial_done = 1;
    prefs_save();
}

void game_ambient_info(double *night, double *fire, double *snow)
{
    const state_t *S = G.S;
    *night = *fire = *snow = 0;
    if (S == NULL) {
        return;
    }
    const double rx = G.mode == MODE_TITLE ? V.cam_x : S->player.x;
    const double ry = G.mode == MODE_TITLE ? V.cam_y : S->player.y;
    double       f  = 0;
    for (int i = 0; i < MAX_STRUCTS; i++) {
        const strct_t *s = &S->st[i];
        if (!s->used || s->type != ST_CAMPFIRE || s->fuel <= 0) {
            continue;
        }
        f = maxd(f, clampd(1 - distd(rx, ry, s->x, s->y) / 420, 0, 1) * (0.4 + s->fuel / 160));
    }
    *night = game_darkness();
    *fire  = f;
    *snow  = S->snow;
}

static void game_over(void)
{
    state_t *S = G.S;
    G.mode     = MODE_OVER;
    game_delete_save();
    const int is_best = S->nights > PREFS.best_nights || (S->nights == PREFS.best_nights && S->stats.kills > PREFS.best_kills);
    if (is_best) {
        PREFS.best_nights = S->nights;
        PREFS.best_kills  = S->stats.kills;
        PREFS.best_day    = S->day;
        prefs_save();
    }
    ui_show_game_over(is_best, PREFS.best_nights);
}

static void update_title(double dt)
{
    state_t *S = G.S;
    G.title_t += dt;
    const double c = WORLD_PX / 2, a = G.title_t * 0.05;
    V.cam_x        = c + cos(a) * 140;
    V.cam_y        = c + sin(a) * 90 + 20;
    clamp_camera();
    for (int i = 0; i < MAX_STRUCTS; i++) {
        if (S->st[i].used && S->st[i].type == ST_CAMPFIRE) {
            fire_fx(&S->st[i], dt);
        }
    }
    update_creatures(dt);
    update_fx(dt);
}

void game_update(double dt)
{
    state_t *S = G.S;
    if (S == NULL) {
        return;
    }
    if (G.mode == MODE_TITLE) {
        update_title(dt);
        return;
    }
    if (G.mode != MODE_PLAY) {
        return;
    }
    const double raw = dt;
    if (G.hitstop > 0) {
        G.hitstop -= raw;
        dt *= 0.1;
    }
    S->time += dt;
    update_cycle(dt);
    update_player(dt);
    update_fishing(dt);
    update_build(dt);
    update_structures(dt);
    update_flow(dt);
    update_creatures(dt);
    update_arrows(dt);
    update_drops(dt);
    world_update(dt, !S->player.hidden, S->player.x, S->player.y);
    update_survival(dt);
    update_spawns(dt);
    update_fx(dt);
    game_update_camera(raw, 0);
    update_tips();
    if (S->player.dead) {
        S->death_t -= raw;
        if (S->death_t <= 0) {
            game_over();
        }
    }
}

/* -- setting up ------------------------------------------------------------------------------ */

static void fresh_state(uint32_t seed)
{
    state_t *S = &state;
    memset(S, 0, sizeof(*S));
    G.S        = S;
    S->seed    = seed;
    S->day     = 1;
    S->phase   = PH_DAY;
    player_t *p = &S->player;
    p->x        = WORLD_PX / 2 + 4;
    p->y        = WORLD_PX / 2 + 58;
    p->r        = PLAYER_R;
    p->aim      = -M_PI / 2;
    p->hp = p->max_hp = 100;
    p->hunger = p->warmth = p->stamina = 100;
    p->swing_side = 1;
    S->build      = -1;
    S->cook.item  = -1;
    S->day_pred_t = 45;
}

void game_new_world(uint32_t seed)
{
    world_init(&world, seed);
    fresh_state(seed);
    render_set_world();
    flow_ready = 0;
    flow_key_x = -1;
    const int c   = WORLD_N / 2;
    strct_t  *fire = add_struct(ST_CAMPFIRE, c, c);
    if (fire != NULL) {
        fire->fuel = FIRE_STARTFUEL;
    }
    populate(1);
    G.S->player.hidden = 1;
    G.ghost.on         = 0;
    G.it.on            = 0;
}

void game_start_run(void)
{
    state_t *S       = G.S;
    S->player.hidden = 0;
    if (PREFS.tutorial_done) {
        S->tip_idx = N_TIPS;
    }
    G.mode = MODE_PLAY;
    game_update_camera(0, 1);
    ui_on_run_start();
    ui_banner("Day 1", "Gather wood and stone. Night comes in a little over two minutes.");
}

void game_pause(void)
{
    if (G.mode != MODE_PLAY) {
        return;
    }
    G.mode = MODE_PAUSED;
    in_release_all();
    game_save();
    ui_show_pause(1);
}

void game_resume(void)
{
    if (G.mode != MODE_PAUSED) {
        return;
    }
    G.mode = MODE_PLAY;
    ui_show_pause(0);
}

/* -- saving ---------------------------------------------------------------------------------- */

#define SAVE_PATH CONFIG_DIR "/save"

typedef struct {
    char  *buf;
    size_t n, cap;
} out_t;

static void out(out_t *o, const char *fmt, ...)
{
    if (o->cap - o->n < 256) {
        o->cap = o->cap * 2 + 4096;
        o->buf = realloc(o->buf, o->cap);
    }
    va_list ap;
    va_start(ap, fmt);
    o->n += (size_t)vsnprintf(o->buf + o->n, o->cap - o->n, fmt, ap);
    va_end(ap);
}

int game_save(void)
{
    state_t *S = G.S;
    if (S == NULL || G.mode == MODE_OVER || G.mode == MODE_TITLE || S->player.dead) {
        return 0;
    }
    const player_t *p = &S->player;
    out_t           o = { NULL, 0, 0 };
    out(&o, "lastember 1\nseed %u\n", S->seed);
    out(&o, "time %d %d %.4f %.3f %d\n", S->day, S->phase, S->phase_t, S->time, S->nights);
    out(&o, "player %.2f %.2f %.3f %.1f %.3f %.3f %.3f %.4f\n", p->x, p->y, p->hp, p->max_hp, p->hunger, p->warmth,
        p->stamina, p->aim);
    out(&o, "inv");
    for (int i = 0; i < N_ITEMS; i++) {
        out(&o, " %d", p->inv[i]);
    }
    out(&o, "\ngear");
    for (int i = 0; i < N_GEAR; i++) {
        out(&o, " %d", p->gear[i]);
    }
    out(&o, "\nperks");
    for (int i = 0; i < N_PERKS; i++) {
        out(&o, " %d", S->perks[i]);
    }
    out(&o, "\nperklog %d", S->nperk_log);
    for (int i = 0; i < S->nperk_log; i++) {
        out(&o, " %d", S->perk_log[i]);
    }
    out(&o, "\nstats %d %d %d %d %d %d %d\n", S->stats.kills, S->stats.hunted, S->stats.built, S->stats.crafted,
        S->stats.gathered, S->stats.predators, S->stats.fish);
    out(&o, "flags %d %d %d %.3f\n", S->fed, S->ate_cooked, S->tip_idx, S->snow);
    int ns = 0;
    for (int i = 0; i < MAX_STRUCTS; i++) {
        ns += S->st[i].used;
    }
    out(&o, "structs %d\n", ns);
    for (int i = 0; i < MAX_STRUCTS; i++) {
        const strct_t *s = &S->st[i];
        if (s->used) {
            out(&o, "%d %d %d %.2f %.2f %.3f %d %d\n", s->type, s->tx, s->ty, s->hp, s->max_hp, s->fuel, s->ammo, s->armed);
        }
    }
    int nn = 0;
    for (int i = 0; i < WORLD_N * WORLD_N; i++) {
        nn += W->pool[i].used;
    }
    out(&o, "nodes %d\n", nn);
    for (int i = 0; i < WORLD_N * WORLD_N; i++) {
        const node_t *n = &W->pool[i];
        if (n->used) {
            out(&o, "%d %d %d %d %.1f %d %d %d\n", n->kind, n->tx, n->ty, n->amt, round(n->t * 10) / 10,
                n->kind == NK_TREE || n->kind == NK_STUMP ? n->species : -1, n->ripe, n->size > 0 ? (int)round(n->size * 100) : 0);
        }
    }
    int nc = 0;
    for (int i = 0; i < MAX_CREATURES; i++) {
        nc += S->cr[i].used && !S->cr[i].dead;
    }
    out(&o, "creatures %d\n", nc);
    for (int i = 0; i < MAX_CREATURES; i++) {
        const creature_t *c = &S->cr[i];
        if (c->used && !c->dead) {
            out(&o, "%d %.2f %.2f %.2f %.2f %d %d %d %d\n", c->type, c->x, c->y, c->hp, c->max_hp, c->night, c->flee,
                c->antlers, c->brave);
        }
    }
    out(&o, "wave %d %d\n", S->wave_on, S->wave_on ? S->nqueue : 0);
    for (int i = 0; S->wave_on && i < S->nqueue; i++) {
        const wave_group_t *g = &S->queue[i];
        out(&o, "%.3f %d", g->t, g->n);
        for (int k = 0; k < g->n; k++) {
            out(&o, " %d", g->types[k]);
        }
        out(&o, "\n");
    }
    out(&o, "drops %d\n", S->ndrops);
    for (int i = 0; i < S->ndrops; i++) {
        out(&o, "%d %d %d\n", S->drops[i].item, (int)round(S->drops[i].x), (int)round(S->drops[i].y));
    }
    out(&o, "end\n");
    ensure_config_dir();
    const int ok = file_write_all(SAVE_PATH, o.buf, o.n);
    free(o.buf);
    return ok;
}

void game_delete_save(void)
{
    unlink(SAVE_PATH);
}

/* Words of a save, read one at a time. */
typedef struct {
    char *p;
    int   bad;
} in_t;

static char *word(in_t *r)
{
    while (*r->p == ' ' || *r->p == '\n' || *r->p == '\r' || *r->p == '\t') {
        r->p++;
    }
    if (*r->p == '\0') {
        r->bad = 1;
        return NULL;
    }
    char *w = r->p;
    while (*r->p && *r->p != ' ' && *r->p != '\n' && *r->p != '\r' && *r->p != '\t') {
        r->p++;
    }
    if (*r->p) {
        *r->p++ = '\0';
    }
    return w;
}

static double num(in_t *r)
{
    const char *w = word(r);
    return w != NULL ? strtod(w, NULL) : 0;
}

static int inum(in_t *r)
{
    const char *w = word(r);
    return w != NULL ? atoi(w) : 0;
}

static int expect(in_t *r, const char *key)
{
    const char *w = word(r);
    if (w == NULL || strcmp(w, key) != 0) {
        r->bad = 1;
        return 0;
    }
    return 1;
}

int game_has_save(int *day)
{
    size_t n;
    char  *d = file_read_all(SAVE_PATH, &n);
    if (d == NULL) {
        return 0;
    }
    in_t r = { d, 0 };
    int  ok = expect(&r, "lastember") && inum(&r) == 1 && expect(&r, "seed");
    if (ok) {
        num(&r);
        ok = expect(&r, "time");
        if (ok && day != NULL) {
            *day = inum(&r);
        }
    }
    free(d);
    return ok && !r.bad;
}

int game_load(void)
{
    size_t n;
    char  *d = file_read_all(SAVE_PATH, &n);
    if (d == NULL) {
        return 0;
    }
    in_t r = { d, 0 };
    if (!expect(&r, "lastember") || inum(&r) != 1 || !expect(&r, "seed")) {
        free(d);
        return 0;
    }
    /* the seed is unsigned and may not fit an int */
    const char *sw = word(&r);
    uint32_t    sd = 0;
    for (const char *c = sw; c != NULL && *c >= '0' && *c <= '9'; c++) {
        sd = sd * 10 + (uint32_t)(*c - '0');
    }
    world_init(&world, sd);
    fresh_state(sd);
    render_set_world();
    state_t  *S = G.S;
    player_t *p = &S->player;
    expect(&r, "time");
    S->day     = inum(&r);
    S->phase   = inum(&r);
    S->phase_t = num(&r);
    S->time    = num(&r);
    S->nights  = inum(&r);
    expect(&r, "player");
    p->x       = num(&r);
    p->y       = num(&r);
    p->hp      = num(&r);
    p->max_hp  = num(&r);
    p->hunger  = num(&r);
    p->warmth  = num(&r);
    p->stamina = num(&r);
    p->aim     = num(&r);
    expect(&r, "inv");
    for (int i = 0; i < N_ITEMS; i++) {
        p->inv[i] = inum(&r);
    }
    expect(&r, "gear");
    for (int i = 0; i < N_GEAR; i++) {
        p->gear[i] = inum(&r);
    }
    expect(&r, "perks");
    for (int i = 0; i < N_PERKS; i++) {
        S->perks[i] = inum(&r);
    }
    expect(&r, "perklog");
    S->nperk_log = inum(&r);
    S->nperk_log = S->nperk_log < 0 ? 0 : S->nperk_log > MAX_PERKLOG ? MAX_PERKLOG : S->nperk_log;
    for (int i = 0; i < S->nperk_log; i++) {
        S->perk_log[i] = inum(&r);
    }
    expect(&r, "stats");
    S->stats.kills     = inum(&r);
    S->stats.hunted    = inum(&r);
    S->stats.built     = inum(&r);
    S->stats.crafted   = inum(&r);
    S->stats.gathered  = inum(&r);
    S->stats.predators = inum(&r);
    S->stats.fish      = inum(&r);
    expect(&r, "flags");
    S->fed        = inum(&r);
    S->ate_cooked = inum(&r);
    S->tip_idx    = inum(&r);
    S->snow       = num(&r);

    /* The structures are read first but built after the nodes, as
     * game.js's load builds them. */
    typedef struct {
        int    type, tx, ty, ammo, armed;
        double hp, max_hp, fuel;
    } saved_struct_t;
    expect(&r, "structs");
    const int       ns = inum(&r);
    saved_struct_t *ss = malloc(sizeof(saved_struct_t) * (size_t)(ns > 0 ? ns : 1));
    for (int i = 0; i < ns && !r.bad; i++) {
        saved_struct_t *e = &ss[i];
        e->type           = inum(&r);
        e->tx             = inum(&r);
        e->ty             = inum(&r);
        e->hp             = num(&r);
        e->max_hp         = num(&r);
        e->fuel           = num(&r);
        e->ammo           = inum(&r);
        e->armed          = inum(&r);
    }

    /* the nodes as they were: each made again from its tile's own
     * generator, as world.js's loadNodes does, then set as saved */
    expect(&r, "nodes");
    const int nn = inum(&r);
    for (int i = 0; i < WORLD_N * WORLD_N; i++) {
        W->pool[i].used = 0;
        W->nodes[i]     = NULL;
    }
    for (int i = 0; i < nn && !r.bad; i++) {
        const int    kind = inum(&r), tx = inum(&r), ty = inum(&r), amt = inum(&r);
        const double t = num(&r);
        const int    sp = inum(&r), ripe = inum(&r), size = inum(&r);
        if (!world_in(tx, ty) || kind < 0 || kind > NK_GRASS) {
            continue;
        }
        rng_t   rng  = rng_make((uint32_t)(tx * 977 + ty * 131) + sd);
        const int base = kind == NK_STUMP ? NK_TREE : kind;
        node_t *nd   = world_add_node(base, tx, ty, &rng, sp >= 0 ? sp : SP_OAK);
        nd->kind     = kind;
        nd->amt      = amt;
        nd->t        = t;
        if (kind == NK_BUSH) {
            nd->ripe = ripe;
        }
        if (kind == NK_ROCK && size) {
            nd->size = size / 100.0;
            nd->r    = 19 * nd->size;
        }
        if (kind == NK_STUMP) {
            nd->r = 0;
        }
    }
    W->version++;
    /* without the carpenter's bonus a second time */
    const int carpenter   = S->perks[P_CARPENTER];
    S->perks[P_CARPENTER] = 0;
    for (int i = 0; i < ns; i++) {
        const saved_struct_t *e = &ss[i];
        if (e->type < 0 || e->type >= N_STRUCTS || !world_in(e->tx, e->ty) || world_struct(e->tx, e->ty) != NULL) {
            continue;
        }
        strct_t *st = add_struct(e->type, e->tx, e->ty);
        if (st != NULL) {
            st->hp     = e->hp;
            st->max_hp = e->max_hp;
            st->fuel   = e->fuel;
            st->ammo   = e->ammo;
            st->armed  = e->armed;
        }
    }
    S->perks[P_CARPENTER] = carpenter;
    free(ss);

    expect(&r, "creatures");
    const int nc = inum(&r);
    for (int i = 0; i < nc && !r.bad; i++) {
        const int    type = inum(&r);
        const double x = num(&r), y = num(&r), hp = num(&r), max_hp = num(&r);
        const int    night = inum(&r), flee = inum(&r), antlers = inum(&r), brave = inum(&r);
        if (type < 0 || type >= N_CREATURES) {
            continue;
        }
        creature_t *c = make_creature(type, x, y);
        if (c == NULL) {
            continue;
        }
        c->hp      = hp;
        c->max_hp  = max_hp;
        c->night   = night;
        c->flee    = flee;
        c->antlers = antlers;
        c->brave   = brave;
        c->state   = flee ? CS_FLEE : CREATURES[type].kind == K_PREDATOR ? CS_HUNT : CS_IDLE;
        if (type == CR_ALPHA && !flee) {
            ui_set_boss(c);
        }
    }
    expect(&r, "wave");
    S->wave_on   = inum(&r);
    const int nq = inum(&r);
    S->nqueue    = 0;
    for (int i = 0; i < nq && !r.bad; i++) {
        wave_group_t g;
        g.t = num(&r);
        g.n = inum(&r);
        g.n = g.n < 0 ? 0 : g.n > 3 ? 3 : g.n;
        for (int k = 0; k < g.n; k++) {
            g.types[k] = inum(&r);
        }
        if (S->nqueue < MAX_QUEUE) {
            S->queue[S->nqueue++] = g;
        }
    }
    expect(&r, "drops");
    const int nd = inum(&r);
    for (int i = 0; i < nd && !r.bad; i++) {
        const int item = inum(&r), x = inum(&r), y = inum(&r);
        if (item < 0 || item >= N_ITEMS || S->ndrops >= MAX_DROPS) {
            continue;
        }
        S->drops[S->ndrops++] = (drop_t){ item, x, y, 0, 0, 0, 0, 1, frand() * 10 };
    }
    const int ok = !r.bad;
    free(d);
    flow_ready = 0;
    flow_key_x = -1;
    return ok;
}
