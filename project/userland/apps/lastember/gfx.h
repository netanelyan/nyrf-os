/* What the drawing files share: the sprites (sprites.c) and the drawing of
 * things that both the world and the icons show (render.c). */
#ifndef LASTEMBER_GFX_H
#define LASTEMBER_GFX_H

#include "canvas.h"
#include "font.h"
#include "le.h"
#include "pixel.h"

/* sprites.js's palette */
#define PAL_SKIN       0xe2b38a
#define PAL_JACKET     0x2f6d8a
#define PAL_PACK       0x6b4f33
#define PAL_HAT        0x7a5532
#define PAL_WOOD       0x9a6a3c
#define PAL_WOODDARK   0x6e4726
#define PAL_WOODLIGHT  0xc08a52
#define PAL_STONE      0x8a8f93
#define PAL_STONELIGHT 0xaeb3b6
#define PAL_STONEDARK  0x5f6468
#define PAL_FIBER      0x8fb85a
#define PAL_ROPE       0xd9c08a

/* The icons: an item, a gear, a structure, or one of the rest. */
enum {
    IC_ITEM   = 0,
    IC_GEAR   = N_ITEMS,
    IC_STRUCT = N_ITEMS + N_GEAR,
    IC_HEART  = N_ITEMS + N_GEAR + N_STRUCTS,
    IC_FOOD,
    IC_WARMTH,
    IC_STAMINA,
    IC_SWING,
    IC_DODGE,
    IC_USE,
    IC_CRAFT,
    IC_BUILD,
    IC_DEMOLISH,
    IC_PAUSE,
    IC_SOUND,
    IC_MUTED,
    IC_CRATE,
    N_ICONS
};

/* Static sprites, painted once at the art resolution and cached. */
enum { TS_PINE, TS_OAK, TS_BIRCH, TS_AUTUMN };
void    sprites_init(void);
void    sprites_set_scale(double k); /* art pixels per world pixel; a new k forgets the cache */
surf_t *spr_tree(int sp, int v, int s);
surf_t *spr_rock(int v, int mossy, int s, double size);
surf_t *spr_bush(int v, int ripe, int s);
surf_t *spr_grass(int v, int cut, int s);
surf_t *spr_stump(int s);
surf_t *spr_world_icon(int icon);
surf_t *icon24(int icon);
surf_t *icon12(int icon);
int     tree_size(int sp, int v);
void    icon_draw(canvas_t *g, int icon); /* into a 56x56 box round the origin */

/* render.c: the minimap, redrawn a few times a second; a structure, as the
 * world and its icon show it. */
extern surf_t minimap;
void draw_structure(canvas_t *c, const strct_t *s, double t, int in_world, int icon);
void draw_flame(canvas_t *c, double x, double y, double size, double t, double seed);

/* icon.c: the launcher icon, as a 128-pixel PNG. */
int icon_write(const char *path);

#endif /* LASTEMBER_GFX_H */
