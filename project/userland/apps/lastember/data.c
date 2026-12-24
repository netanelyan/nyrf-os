/* The balance tables: items, recipes, structures, creatures, perks and the
 * waves of each night - data.js, number for number. Tune a value here and
 * the game changes the same way the browser version would. */

#include "le.h"

static double day_len(int d)
{
    return d == 1 ? 140 : 105;
}

static double night_len(int n)
{
    return mind(100, 64 + n * 4);
}

const cycle_t CYCLE = { day_len, 12, night_len, 7 };

#define C1(a, x)             { 1, { a }, { x } }
#define C2(a, x, b, y)       { 2, { a, b }, { x, y } }
#define C3(a, x, b, y, c, z) { 3, { a, b, c }, { x, y, z } }

const item_def_t ITEMS[N_ITEMS] = {
    [IT_WOOD]    = { "wood", "Wood", 0xb07a45, 0, 0, 0, 0, -1, 0 },
    [IT_STONE]   = { "stone", "Stone", 0xa9adb0, 0, 0, 0, 0, -1, 0 },
    [IT_FIBER]   = { "fiber", "Fiber", 0x9bc46a, 0, 0, 0, 0, -1, 0 },
    [IT_HIDE]    = { "hide", "Hide", 0xc69a6a, 0, 0, 0, 0, -1, 0 },
    [IT_PELT]    = { "pelt", "Pelt", 0x8c939c, 0, 0, 0, 0, -1, 0 },
    [IT_FANG]    = { "fang", "Fang", 0xefe7d2, 0, 0, 0, 0, -1, 0 },
    [IT_ARROW]   = { "arrow", "Arrows", 0xd8c49a, 0, 0, 0, 0, -1, 0 },
    [IT_BERRIES] = { "berries", "Berries", 0xd8435a, 1, 9, 0, 0, -1, 0 },
    [IT_MEAT]    = { "meat", "Raw Meat", 0xe0727a, 1, 12, 0, 1, IT_STEAK, 0 },
    [IT_FISH]    = { "fish", "Raw Fish", 0x8fb8c9, 1, 10, 0, 1, IT_GRILLED, 0 },
    [IT_STEAK]   = { "steak", "Cooked Meat", 0xa8623a, 1, 34, 14, 0, -1, 0 },
    [IT_GRILLED] = { "grilled", "Grilled Fish", 0xd39a5a, 1, 28, 18, 0, -1, 0 },
    [IT_BANDAGE] = { "bandage", "Bandage", 0xefe9dc, 0, 0, 0, 0, -1, 35 },
};

const gear_def_t GEAR[N_GEAR] = {
    [G_AXE] = { "axe", "Stone Axe" },     [G_PICK] = { "pick", "Stone Pickaxe" },
    [G_SPEAR] = { "spear", "Spear" },     [G_BOW] = { "bow", "Hunting Bow" },
    [G_BLADE] = { "blade", "Fang Blade" }, [G_ARMOR] = { "armor", "Hide Armor" },
    [G_CLOAK] = { "cloak", "Fur Cloak" }, [G_ROD] = { "rod", "Fishing Rod" },
};
const int GEAR_ORDER[N_GEAR] = { G_AXE, G_PICK, G_SPEAR, G_BLADE, G_BOW, G_ROD, G_ARMOR, G_CLOAK };

/* The best weapon you own is used on its own. */
const melee_t MELEE[4] = {
    [TOOL_FIST]  = { 6, 44, 1.8, 0.30, 120 },
    [TOOL_AXE]   = { 10, 56, 1.9, 0.34, 170 },
    [TOOL_SPEAR] = { 16, 80, 1.15, 0.40, 210 },
    [TOOL_BLADE] = { 26, 66, 2.2, 0.33, 240 },
};

const recipe_t RECIPES[N_RECIPES] = {
    { "axe", G_AXE, -1, 0, C2(IT_WOOD, 4, IT_STONE, 2), 0, "Chop twice the wood per hit. Hits for 10." },
    { "pick", G_PICK, -1, 0, C2(IT_WOOD, 4, IT_STONE, 3), 0, "Break twice the stone per hit." },
    { "spear", G_SPEAR, -1, 0, C3(IT_WOOD, 6, IT_STONE, 3, IT_FIBER, 3), 0,
      "Long reach, hits for 16. Good for spearing fish." },
    { "rod", G_ROD, -1, 0, C2(IT_WOOD, 3, IT_FIBER, 5), 0,
      "Cast from the shore with E. Reel in the moment the float dips." },
    { "bandage", -1, IT_BANDAGE, 1, C1(IT_FIBER, 4), 0, "Heals 35 health instantly." },
    { "arrows", -1, IT_ARROW, 6, C2(IT_WOOD, 2, IT_STONE, 1), 0, "Ammo for your bow and for spring bows." },
    { "bow", G_BOW, -1, 0, C2(IT_WOOD, 6, IT_FIBER, 6), 1, "Shoot arrows at range." },
    { "armor", G_ARMOR, -1, 0, C2(IT_HIDE, 5, IT_FIBER, 4), 1, "Take 35% less damage." },
    { "cloak", G_CLOAK, -1, 0, C2(IT_PELT, 3, IT_FIBER, 3), 1, "Lose warmth half as fast at night." },
    { "blade", G_BLADE, -1, 0, C3(IT_FANG, 4, IT_STONE, 4, IT_WOOD, 2), 1, "Wide, vicious swings. Hits for 26." },
};

/* solid blocks the player; block blocks predators, who have to break it. */
const struct_def_t STRUCTS[N_STRUCTS] = {
    [ST_CAMPFIRE] = { "campfire", "Campfire", C2(IT_WOOD, 6, IT_STONE, 3), 999, 1, 1, 19, 0, 1, 0, 0,
                      "Warmth, light and cooking. Feed it wood." },
    [ST_WALL] = { "wall", "Wood Wall", C1(IT_WOOD, 4), 160, 1, 1, 0, 0, 0, 0, 0,
                  "Predators have to break through it." },
    [ST_GATE] = { "gate", "Gate", C2(IT_WOOD, 6, IT_FIBER, 2), 200, 0, 1, 0, 0, 0, 0, 0,
                  "A wall you can walk through. Predators cannot." },
    [ST_TORCH] = { "torch", "Torch", C2(IT_WOOD, 2, IT_FIBER, 1), 40, 1, 0, 7, 175, 0, 0, 0,
                   "Lights the dark. Wolves hang back from bright light." },
    [ST_SPIKES] = { "spikes", "Spikes", C2(IT_WOOD, 3, IT_STONE, 2), 120, 0, 0, 0, 0, 0, 0, 0,
                    "Hurts anything that walks over it, except you." },
    [ST_SNARE] = { "snare", "Snare", C2(IT_FIBER, 3, IT_WOOD, 1), 30, 0, 0, 0, 0, 0, 0, 0,
                   "Catches rabbits while you are busy elsewhere." },
    [ST_WORKBENCH] = { "workbench", "Workbench", C2(IT_WOOD, 10, IT_STONE, 5), 150, 1, 1, 0, 0, 0, 0, 0,
                       "Craft bows, armor and cloaks next to it. Unlocks stone walls." },
    [ST_TENT] = { "tent", "Tent", C3(IT_WOOD, 5, IT_FIBER, 6, IT_HIDE, 3), 150, 1, 1, 0, 0, 0, 0, 0,
                  "If you fall, you wake up here once. The tent is used up." },
    [ST_STONEWALL] = { "stonewall", "Stone Wall", C2(IT_STONE, 5, IT_WOOD, 1), 450, 1, 1, 0, 0, 0, 1, 0,
                       "Nearly three times as tough as wood." },
    [ST_SPRINGBOW] = { "springbow", "Spring Bow", C3(IT_WOOD, 8, IT_FIBER, 6, IT_STONE, 2), 120, 1, 1, 0, 0, 0,
                       1, 30, "Shoots predators in range. Load it with arrows." },
};

const creature_def_t CREATURES[N_CREATURES] = {
    [CR_RABBIT] = { "rabbit", "Rabbit", K_PREY, 10, 9, 55, 225, 140, 0, 0, 0, 0, 0, 0, 1, { IT_MEAT }, { 1 }, 0, 0, 0, 0 },
    [CR_DEER]   = { "deer", "Deer", K_PREY, 42, 17, 50, 245, 195, 0, 0, 0, 0, 0, 0, 2, { IT_MEAT, IT_HIDE },
                    { 3, 2 }, 0, 0, 0, 0 },
    [CR_BOAR]   = { "boar", "Boar", K_BOAR, 70, 17, 48, 0, 0, 340, 14, 0, 0, 0, 0, 2, { IT_MEAT, IT_HIDE },
                    { 3, 1 }, 0, 0, 0, 0 },
    [CR_FISH]   = { "fish", "Fish", K_FISH, 1, 8, 38, 150, 0, 0, 0, 0, 0, 0, 0, 1, { IT_FISH }, { 1 }, 0, 0, 0, 0 },
    [CR_WOLF]   = { "wolf", "Wolf", K_PREDATOR, 45, 15, 200, 0, 0, 0, 10, 30, 0.32, 1.0, 14, 2,
                    { IT_MEAT, IT_PELT }, { 1, 1 }, 0.5, 0, 0, 0 },
    [CR_LYNX]   = { "lynx", "Lynx", K_PREDATOR, 36, 14, 165, 0, 0, 0, 15, 26, 0.3, 1.2, 10, 2,
                    { IT_MEAT, IT_PELT }, { 1, 1 }, 0.6, 1, 1, 0 },
    [CR_BEAR]   = { "bear", "Bear", K_PREDATOR, 240, 27, 98, 0, 0, 0, 24, 46, 0.55, 1.6, 55, 3,
                    { IT_MEAT, IT_PELT, IT_FANG }, { 5, 2, 2 }, 0, 0, 1, 0 },
    [CR_ALPHA]  = { "alpha", "Alpha Wolf", K_PREDATOR, 420, 22, 190, 0, 0, 0, 17, 36, 0.3, 0.85, 30, 3,
                    { IT_MEAT, IT_PELT, IT_FANG }, { 4, 3, 5 }, 0, 0, 1, 1 },
};

const perk_def_t PERKS[N_PERKS] = {
    [P_SWIFT]     = { "swift", "Light Feet", 3, "Move 8% faster.", -1 },
    [P_VIGOR]     = { "vigor", "Thick Blood", 3, "+20 max health and a full heal right now.", -1 },
    [P_WOODS]     = { "woods", "Woodsman", 2, "+1 wood from every chop.", -1 },
    [P_MASON]     = { "mason", "Stonecutter", 2, "+1 stone from every strike.", -1 },
    [P_HEARTH]    = { "hearth", "Hearth Keeper", 2, "Fires burn 30% longer and warm a wider ring.", -1 },
    [P_STOMACH]   = { "stomach", "Iron Stomach", 2, "Hunger drains 20% slower. Raw food stops hurting.", -1 },
    [P_AIM]       = { "aim", "Steady Aim", 3, "Arrows hit 30% harder and fly faster.", G_BOW },
    [P_BRUTE]     = { "brute", "Brute Strength", 3, "Melee hits 20% harder.", -1 },
    [P_COAT]      = { "coat", "Thick Coat", 2, "Lose warmth 25% slower.", -1 },
    [P_WIND]      = { "wind", "Second Wind", 2, "Stamina refills 40% faster. Dodging costs less.", -1 },
    [P_FORAGER]   = { "forager", "Forager", 2, "+1 berries and fiber from every harvest.", -1 },
    [P_CARPENTER] = { "carpenter", "Carpenter", 2, "New structures get 40% more health. Repairs are free.", -1 },
    [P_FLETCHER]  = { "fletcher", "Fletcher", 2, "+3 arrows every time you craft them.", G_BOW },
    [P_BLOOD]     = { "blood", "Bloodthirst", 3, "Heal 4 health for every predator you kill.", -1 },
    [P_OWL]       = { "owl", "Night Eyes", 2, "See farther in the dark.", -1 },
    [P_ANGLER]    = { "angler", "Angler", 2,
                      "Fish bite sooner, and big catches and crates come up more often.", G_ROD },
};

/* What a crate can hold: an item, and how many of it, from a to b. */
const loot_t CRATE_LOOT[N_CRATELOOT] = {
    { IT_WOOD, 3, 5 },  { IT_STONE, 2, 4 }, { IT_FIBER, 3, 5 }, { IT_ARROW, 4, 8 },
    { IT_BANDAGE, 1, 1 }, { IT_HIDE, 1, 2 }, { IT_FANG, 1, 1 },
};

/* The predators that come for you on night n. */
wave_def_t wave_for(int n)
{
    wave_def_t w;
    w.wolves = 2 + n < 14 ? 2 + n : 14;
    w.lynx   = n >= 3 ? ((n - 1) / 2 < 6 ? (n - 1) / 2 : 6) : 0;
    w.bears  = n >= 4 ? (1 + (n - 4) / 3 < 4 ? 1 + (n - 4) / 3 : 4) : 0;
    w.alpha  = n % 5 == 0;
    return w;
}

/* Predators get tougher every night. */
double night_hp_scale(int n)
{
    return 1 + 0.08 * (n - 1);
}

const tip_t TIPS[N_TIPS] = {
    { "Hit trees to gather wood", "J or left click" },
    { "Break rocks for stone", "J or left click" },
    { "Craft a Stone Axe", "C, then 1" },
    { "Feed the campfire some wood", "E near the fire" },
    { "Hunt an animal or spear a fish", "J or left click" },
    { "Stand by the fire to cook, then eat", "F" },
    { "Build walls around your camp", "B, then 2" },
};
