/* The world: terrain, the trees, rocks, bushes and grass on it, and the
 * collision of round things against tiles - world.js.
 *
 * Generation is the original's step for step: the same noise, the same
 * order of draws from the seeded generator, the same carving of paths so
 * that every open pocket of land joins the camp's. Given a seed, it makes
 * the same island the browser does.
 *
 * A tile holds at most one node and a node never moves, so the node of
 * tile i lives in pool[i]; "the list of nodes" is the pool's used slots,
 * walked in tile order. */

#include "le.h"

world_t *W;

static const int DIRS8[8][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 } };

int world_in(int tx, int ty)
{
    return tx >= 0 && ty >= 0 && tx < WORLD_N && ty < WORLD_N;
}

int world_tile(int tx, int ty)
{
    return world_in(tx, ty) ? W->tiles[ty * WORLD_N + tx] : T_WATER;
}

int world_water(int tx, int ty)
{
    return world_tile(tx, ty) == T_WATER;
}

node_t *world_node(int tx, int ty)
{
    return world_in(tx, ty) ? W->nodes[ty * WORLD_N + tx] : NULL;
}

strct_t *world_struct(int tx, int ty)
{
    return world_in(tx, ty) ? W->structs[ty * WORLD_N + tx] : NULL;
}

int world_edge(int tx, int ty)
{
    return tx < 2 || ty < 2 || tx >= WORLD_N - 2 || ty >= WORLD_N - 2;
}

int world_solid_node(const node_t *n)
{
    return n != NULL && (n->kind == NK_TREE || n->kind == NK_ROCK);
}

/* Can a predator stand on this tile, or see through it? Breakable
 * structures are not asked about. */
int world_tile_open(int tx, int ty)
{
    if (!world_in(tx, ty)) {
        return 0;
    }
    const int i = ty * WORLD_N + tx;
    return W->tiles[i] != T_WATER && !world_solid_node(W->nodes[i]);
}

node_t *world_add_node(int kind, int tx, int ty, rng_t *rng, int species)
{
    const int i = ty * WORLD_N + tx;
    node_t   *n = &W->pool[i];
    memset(n, 0, sizeof(*n));
    n->used = 1;
    n->kind = kind;
    n->tx   = tx;
    n->ty   = ty;
#define R() (rng != NULL ? rng_next(rng) : frand())
    n->x   = tx * TILE + TILE / 2 + (R() - 0.5) * 8;
    n->y   = ty * TILE + TILE / 2 + (R() - 0.5) * 8;
    n->v   = (int)floor(R() * 3);
    n->rot = R() * TAU;
    if (kind == NK_TREE) {
        n->species = species;
        n->amt     = species == SP_PINE ? 8 : 6;
        n->r       = TREE_R;
        n->autumn  = species != SP_PINE && R() < 0.18;
    } else if (kind == NK_ROCK) {
        n->size = 0.8 + R() * 0.4;
        n->amt  = (int)round(9 * n->size);
        n->r    = 19 * n->size;
    } else if (kind == NK_BUSH) {
        n->ripe = R() < 0.85;
        n->r    = 0;
    } else if (kind == NK_GRASS) {
        n->amt = 2;
        n->r   = 0;
    }
#undef R
    W->nodes[i] = n;
    if (kind == NK_TREE || kind == NK_ROCK) {
        W->version++;
    }
    return n;
}

void world_remove_node(node_t *n)
{
    const int i = n->ty * WORLD_N + n->tx;
    if (W->nodes[i] == n) {
        W->nodes[i] = NULL;
    }
    n->used = 0;
    W->version++;
}

/* Tiles that stop a diagonal squeeze: water, rocks and the structures that
 * block. Trees leave a gap. */
static int diag_blocked(int tx, int ty)
{
    if (!world_in(tx, ty)) {
        return 1;
    }
    const int i = ty * WORLD_N + tx;
    if (W->tiles[i] == T_WATER) {
        return 1;
    }
    const node_t *n = W->nodes[i];
    if (n != NULL && n->kind == NK_ROCK) {
        return 1;
    }
    const strct_t *s = W->structs[i];
    return s != NULL && STRUCTS[s->type].block;
}

/* A flood fill of the walkable tiles from (sx, sy), by the rule predators
 * move by. */
static void reachable(int sx, int sy, uint8_t *seen, int *stack)
{
    const int N = WORLD_N;
    memset(seen, 0, N * N);
    int sp      = 0;
    stack[sp++] = sy * N + sx;
    seen[sy * N + sx] = 1;
    while (sp > 0) {
        const int i = stack[--sp];
        const int x = i % N, y = i / N;
        for (int k = 0; k < 8; k++) {
            const int dx = DIRS8[k][0], dy = DIRS8[k][1];
            const int nx = x + dx, ny = y + dy;
            if (!world_tile_open(nx, ny) || world_edge(nx, ny)) {
                continue;
            }
            const int j = ny * N + nx;
            if (seen[j]) {
                continue;
            }
            if (dx && dy && (diag_blocked(x + dx, y) || diag_blocked(x, y + dy))) {
                continue;
            }
            seen[j]     = 1;
            stack[sp++] = j;
        }
    }
}

/* A growing array of ints, for the carving's queues. */
typedef struct {
    int *a;
    int  n, cap;
} ivec_t;

static void ivec_push(ivec_t *v, int x)
{
    if (v->n == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 1024;
        v->a   = realloc(v->a, (size_t)v->cap * sizeof(int));
    }
    v->a[v->n++] = x;
}

/* Carve through trees and rocks until every open pocket joins the camp's
 * region; a pocket the water seals is filled with trees, so nothing
 * spawns where it cannot leave. */
static void connect(void)
{
    const int N = WORLD_N, NN = N * N, c = N / 2;
    int      *order = malloc(NN * sizeof(int));
    int      *dist  = malloc(NN * sizeof(int));
    int      *prev  = malloc(NN * sizeof(int));
    int      *stack = malloc(NN * 8 * sizeof(int));
    uint8_t  *reach = malloc(NN);
    uint8_t  *seen  = malloc(NN);
    for (int i = 0; i < NN; i++) {
        order[i] = i;
    }
    rng_t rng = rng_make(W->seed ^ 0xC0FFEEu);
    for (int i = NN - 1; i > 0; i--) {
        const int j = (int)floor(rng_next(&rng) * (i + 1));
        const int t = order[i];
        order[i]    = order[j];
        order[j]    = t;
    }
    ivec_t front = { 0 }, back = { 0 };
    for (int iter = 0; iter < 200; iter++) {
        reachable(c, c, reach, stack);
        int start = -1;
        for (int k = 0; k < NN; k++) {
            const int i = order[k];
            const int x = i % N, y = i / N;
            if (!reach[i] && world_tile_open(x, y) && !world_edge(x, y)) {
                start = i;
                break;
            }
        }
        if (start < 0) {
            break;
        }
        /* 0-1 BFS, the original's way: open tiles cost nothing, trees and
         * rocks one, water is not crossed. It stops at the camp's region. */
        for (int i = 0; i < NN; i++) {
            dist[i] = 1000000000;
            prev[i] = -1;
        }
        front.n = 0;
        back.n  = 0;
        ivec_push(&back, start);
        int head    = 0;
        dist[start] = 0;
        int goal    = -1;
        while (front.n > 0 || head < back.n) {
            const int i = front.n > 0 ? front.a[--front.n] : back.a[head++];
            if (reach[i]) {
                goal = i;
                break;
            }
            const int x = i % N, y = i / N;
            for (int k = 0; k < 4; k++) {
                const int nx = x + DIRS8[k][0], ny = y + DIRS8[k][1];
                if (!world_in(nx, ny) || world_edge(nx, ny)) {
                    continue;
                }
                const int j = ny * N + nx;
                if (W->tiles[j] == T_WATER) {
                    continue;
                }
                const int w = world_solid_node(W->nodes[j]) ? 1 : 0;
                if (dist[i] + w < dist[j]) {
                    dist[j] = dist[i] + w;
                    prev[j] = i;
                    ivec_push(w ? &back : &front, j);
                }
            }
        }
        if (goal < 0) {
            memset(seen, 0, NN);
            int sp      = 0;
            stack[sp++] = start;
            seen[start] = 1;
            while (sp > 0) {
                const int i = stack[--sp];
                const int x = i % N, y = i / N;
                if (W->nodes[i] != NULL && !world_solid_node(W->nodes[i])) {
                    world_remove_node(W->nodes[i]);
                }
                if (W->nodes[i] == NULL) {
                    world_add_node(NK_TREE, x, y, &rng, SP_PINE);
                }
                for (int k = 0; k < 4; k++) {
                    const int nx = x + DIRS8[k][0], ny = y + DIRS8[k][1];
                    const int j  = ny * N + nx;
                    if (!world_tile_open(nx, ny) || world_edge(nx, ny) || seen[j]) {
                        continue;
                    }
                    seen[j]     = 1;
                    stack[sp++] = j;
                }
            }
            continue;
        }
        for (int i = goal; i >= 0; i = prev[i]) {
            if (world_solid_node(W->nodes[i])) {
                world_remove_node(W->nodes[i]);
            }
        }
    }
    free(front.a);
    free(back.a);
    free(order);
    free(dist);
    free(prev);
    free(stack);
    free(reach);
    free(seen);
}

void world_init(world_t *w, uint32_t seed)
{
    memset(w, 0, sizeof(*w));
    W       = w;
    w->seed = seed;
    w->n    = WORLD_N;
    const int N = WORLD_N;
    rng_t     rng = rng_make(seed);
    const int sE = (int)(seed ^ 0xA5A5A5u), sM = (int)(seed ^ 0x5A5A5Au), sT = (int)(seed ^ 0x123457u);
    const double c = N / 2.0;
    for (int ty = 0; ty < N; ty++) {
        for (int tx = 0; tx < N; tx++) {
            const double dx = (tx + 0.5 - c) / c, dy = (ty + 0.5 - c) / c;
            const double d  = sqrt(dx * dx + dy * dy);
            double       e  = fbm(sE, tx * 0.075, ty * 0.075, 4);
            const double m  = fbm(sM, tx * 0.055 + 31.7, ty * 0.055 + 17.3, 3);
            if (d < 0.2) {
                e = maxd(e, lerpd(0.52, e, d / 0.2)); /* dry ground around the camp */
            }
            int t;
            if (e < 0.33) {
                t = T_WATER;
            } else if (e > 0.665) {
                t = T_ROCKY;
            } else if (m > 0.53) {
                t = T_FOREST;
            } else {
                t = T_GRASS;
            }
            const int i  = ty * N + tx;
            w->tiles[i] = (uint8_t)t;
            w->tone[i]  = (float)fbm(sT, tx * 0.21, ty * 0.21, 2);
        }
    }
    /* Beaches around the water. */
    static uint8_t sand[WORLD_N * WORLD_N];
    memset(sand, 0, sizeof(sand));
    for (int ty = 0; ty < N; ty++) {
        for (int tx = 0; tx < N; tx++) {
            const int t = w->tiles[ty * N + tx];
            if (t == T_WATER || t == T_ROCKY) {
                continue;
            }
            int near = 0;
            for (int oy = -1; oy <= 1 && !near; oy++) {
                for (int ox = -1; ox <= 1; ox++) {
                    const int nx = tx + ox, ny = ty + oy;
                    if (world_in(nx, ny) && w->tiles[ny * N + nx] == T_WATER) {
                        near = 1;
                        break;
                    }
                }
            }
            sand[ty * N + tx] = (uint8_t)near;
        }
    }
    for (int i = 0; i < N * N; i++) {
        if (sand[i]) {
            w->tiles[i] = T_SAND;
        }
    }

    /* The resource nodes. */
    for (int ty = 0; ty < N; ty++) {
        for (int tx = 0; tx < N; tx++) {
            const int t = w->tiles[ty * N + tx];
            if (t == T_WATER) {
                continue;
            }
            const double cd = hypotd(tx + 0.5 - c, ty + 0.5 - c);
            if (cd < 4.6) {
                continue;
            }
            if (world_edge(tx, ty)) {
                if (rng_next(&rng) < 0.92) {
                    world_add_node(NK_TREE, tx, ty, &rng, SP_PINE);
                }
                continue;
            }
            const double r = rng_next(&rng);
            if (t == T_FOREST) {
                if (r < 0.36) {
                    const int sp = rng_next(&rng) < 0.75 ? SP_PINE : SP_OAK;
                    world_add_node(NK_TREE, tx, ty, &rng, sp);
                } else if (r < 0.4) {
                    world_add_node(NK_BUSH, tx, ty, &rng, 0);
                } else if (r < 0.44) {
                    world_add_node(NK_GRASS, tx, ty, &rng, 0);
                } else if (r < 0.452) {
                    world_add_node(NK_ROCK, tx, ty, &rng, 0);
                }
            } else if (t == T_GRASS) {
                if (r < 0.06) {
                    const int sp = rng_next(&rng) < 0.6 ? SP_OAK : SP_BIRCH;
                    world_add_node(NK_TREE, tx, ty, &rng, sp);
                } else if (r < 0.11) {
                    world_add_node(NK_BUSH, tx, ty, &rng, 0);
                } else if (r < 0.2) {
                    world_add_node(NK_GRASS, tx, ty, &rng, 0);
                } else if (r < 0.213) {
                    world_add_node(NK_ROCK, tx, ty, &rng, 0);
                }
            } else if (t == T_ROCKY) {
                if (r < 0.19) {
                    world_add_node(NK_ROCK, tx, ty, &rng, 0);
                } else if (r < 0.23) {
                    world_add_node(NK_TREE, tx, ty, &rng, SP_PINE);
                } else if (r < 0.27) {
                    world_add_node(NK_GRASS, tx, ty, &rng, 0);
                }
            } else if (t == T_SAND) {
                if (r < 0.04) {
                    world_add_node(NK_GRASS, tx, ty, &rng, 0);
                } else if (r < 0.06) {
                    world_add_node(NK_ROCK, tx, ty, &rng, 0);
                }
            }
        }
    }
    /* The first minutes always have something to hit nearby. */
    static const int kinds[4] = { NK_TREE, NK_ROCK, NK_BUSH, NK_GRASS };
    static const int want[4]  = { 9, 4, 3, 4 };
    int              have[4]  = { 0, 0, 0, 0 };
    for (int i = 0; i < N * N; i++) {
        const node_t *n = &w->pool[i];
        if (!n->used || hypotd(n->tx + 0.5 - c, n->ty + 0.5 - c) >= 11) {
            continue;
        }
        for (int k = 0; k < 4; k++) {
            have[k] += n->kind == kinds[k];
        }
    }
    for (int k = 0; k < 4; k++) {
        int guard = 0;
        while (have[k] < want[k] && guard++ < 400) {
            const double a = rng_next(&rng) * TAU, rr = 5.5 + rng_next(&rng) * 5;
            const int    tx = (int)floor(c + cos(a) * rr), ty = (int)floor(c + sin(a) * rr);
            if (!world_in(tx, ty) || world_water(tx, ty) || world_node(tx, ty) != NULL) {
                continue;
            }
            int sp = 0;
            if (kinds[k] == NK_TREE) {
                sp = rng_next(&rng) < 0.5 ? SP_OAK : SP_PINE;
            }
            world_add_node(kinds[k], tx, ty, &rng, sp);
            have[k]++;
        }
    }
    connect();
    w->rock_target = 0;
    for (int i = 0; i < N * N; i++) {
        w->rock_target += w->pool[i].used && w->pool[i].kind == NK_ROCK;
    }
}

/* A straight line for the eyes: breakable structures block it. */
int world_line_clear(double x0, double y0, double x1, double y1)
{
    const double d     = distd(x0, y0, x1, y1);
    const int    steps = (int)ceil(d / 18);
    int          last  = -1;
    for (int s = 1; s < steps; s++) {
        const double k  = (double)s / steps;
        const int    tx = (int)floor(lerpd(x0, x1, k) / TILE), ty = (int)floor(lerpd(y0, y1, k) / TILE);
        const int    i  = ty * WORLD_N + tx;
        if (i == last) {
            continue;
        }
        last = i;
        if (!world_tile_open(tx, ty)) {
            return 0;
        }
        const strct_t *st = W->structs[i];
        if (st != NULL && STRUCTS[st->type].block) {
            return 0;
        }
    }
    return 1;
}

static int push_circle_circle(double *x, double *y, double r, double cx, double cy, double cr)
{
    const double dx = *x - cx, dy = *y - cy;
    const double min = r + cr;
    const double d2  = dx * dx + dy * dy;
    if (d2 >= min * min) {
        return 0;
    }
    double d = sqrt(d2);
    if (d == 0) {
        d = 0.001;
    }
    const double push = min - d;
    *x += dx / d * push;
    *y += dy / d * push;
    return 1;
}

static int push_circle_aabb(double *x, double *y, double r, double x0, double y0, double x1, double y1)
{
    const double cx = clampd(*x, x0, x1), cy = clampd(*y, y0, y1);
    const double dx = *x - cx, dy = *y - cy;
    const double d2 = dx * dx + dy * dy;
    if (d2 >= r * r) {
        return 0;
    }
    if (d2 > 1e-6) {
        const double d = sqrt(d2), push = r - d;
        *x += dx / d * push;
        *y += dy / d * push;
    } else {
        const double l = *x - x0, rr = x1 - *x, t = *y - y0, b = y1 - *y;
        const double m = mind(mind(l, rr), mind(t, b));
        if (m == l) {
            *x = x0 - r;
        } else if (m == rr) {
            *x = x1 + r;
        } else if (m == t) {
            *y = y0 - r;
        } else {
            *y = y1 + r;
        }
    }
    return 1;
}

int circle_overlaps_aabb(double x, double y, double r, double x0, double y0, double x1, double y1)
{
    const double cx = clampd(x, x0, x1), cy = clampd(y, y0, y1);
    return dist2(x, y, cx, cy) < r * r;
}

strct_t *world_collide(double *x, double *y, double r, int player)
{
    strct_t  *bumped = NULL;
    const int tx0 = (int)floor((*x - r) / TILE) - 1, tx1 = (int)floor((*x + r) / TILE) + 1;
    const int ty0 = (int)floor((*y - r) / TILE) - 1, ty1 = (int)floor((*y + r) / TILE) + 1;
    for (int ty = ty0; ty <= ty1; ty++) {
        for (int tx = tx0; tx <= tx1; tx++) {
            const double x0 = tx * TILE, y0 = ty * TILE;
            if (!world_in(tx, ty) || W->tiles[ty * WORLD_N + tx] == T_WATER) {
                push_circle_aabb(x, y, r, x0, y0, x0 + TILE, y0 + TILE);
                continue;
            }
            const int     i = ty * WORLD_N + tx;
            const node_t *n = W->nodes[i];
            if (n != NULL && n->r > 0 && (n->kind == NK_TREE || n->kind == NK_ROCK)) {
                push_circle_circle(x, y, r, n->x, n->y, n->r);
            }
            strct_t *s = W->structs[i];
            if (s != NULL) {
                const struct_def_t *def    = &STRUCTS[s->type];
                const int           blocks = player ? def->solid : (def->block || def->solid);
                if (!blocks) {
                    continue;
                }
                int hit;
                if (def->circle > 0) {
                    hit = push_circle_circle(x, y, r, s->x, s->y, def->circle);
                } else {
                    hit = push_circle_aabb(x, y, r, x0 + 1, y0 + 1, x0 + TILE - 1, y0 + TILE - 1);
                }
                if (hit && bumped == NULL) {
                    bumped = s;
                }
            }
        }
    }
    return bumped;
}

/* Slow regrowth, so the map never runs dry. */
void world_update(double dt, int have_player, double px, double py)
{
    W->regrow_t -= dt;
    if (W->regrow_t > 0) {
        return;
    }
    W->regrow_t       = 0.5;
    const double step = 0.5;
    for (int i = 0; i < WORLD_N * WORLD_N; i++) {
        node_t *n = &W->pool[i];
        if (!n->used) {
            continue;
        }
        if (n->kind == NK_STUMP) {
            n->t -= step;
            if (n->t <= 0) {
                const int blocked = W->structs[i] != NULL || (have_player && dist2(px, py, n->x, n->y) < 40 * 40);
                if (blocked) {
                    n->t = 5;
                    continue;
                }
                n->kind = NK_TREE;
                n->amt  = n->species == SP_PINE ? 8 : 6;
                n->r    = TREE_R;
                n->grow = 1;
                W->version++;
            }
        } else if (n->kind == NK_BUSH && !n->ripe) {
            n->t -= step;
            if (n->t <= 0) {
                n->ripe = 1;
            }
        } else if (n->kind == NK_GRASS && n->amt <= 0) {
            n->t -= step;
            if (n->t <= 0) {
                n->amt = 2;
            }
        }
    }
    /* Rocks do not grow back where they were; new ones turn up somewhere
     * out of sight. */
    W->rock_t -= step;
    if (W->rock_t <= 0) {
        W->rock_t = 14;
        int rocks = 0;
        for (int i = 0; i < WORLD_N * WORLD_N; i++) {
            rocks += W->pool[i].used && W->pool[i].kind == NK_ROCK;
        }
        if (rocks < W->rock_target) {
            for (int tries = 0; tries < 40; tries++) {
                const int tx = randi(3, WORLD_N - 4), ty = randi(3, WORLD_N - 4);
                const int t  = world_tile(tx, ty);
                if (t == T_WATER || world_node(tx, ty) != NULL || world_struct(tx, ty) != NULL) {
                    continue;
                }
                if (t != T_ROCKY && frand() < 0.7) {
                    continue;
                }
                if (have_player && dist2(px, py, tx * TILE, ty * TILE) < 700 * 700) {
                    continue;
                }
                world_add_node(NK_ROCK, tx, ty, NULL, 0);
                render_world_changed();
                break;
            }
        }
    }
}

int world_random_spot(int types, double ax, double ay, double min_d, double max_d, double *x, double *y)
{
    for (int tries = 0; tries < 60; tries++) {
        int tx, ty;
        if (max_d > 0) {
            const double a = frand() * TAU, d = randf(min_d, max_d);
            tx = (int)floor((ax + cos(a) * d) / TILE);
            ty = (int)floor((ay + sin(a) * d) / TILE);
        } else {
            tx = randi(3, WORLD_N - 4);
            ty = randi(3, WORLD_N - 4);
        }
        if (!world_in(tx, ty) || world_edge(tx, ty)) {
            continue;
        }
        const int t = world_tile(tx, ty);
        if (t == T_WATER || (types != 0 && !(types & (1 << t)))) {
            continue;
        }
        if (world_solid_node(world_node(tx, ty)) || world_struct(tx, ty) != NULL) {
            continue;
        }
        const double cx = tx * TILE + TILE / 2, cy = ty * TILE + TILE / 2;
        if (min_d > 0 && dist2(cx, cy, ax, ay) < min_d * min_d) {
            continue;
        }
        *x = cx;
        *y = cy;
        return 1;
    }
    return 0;
}
