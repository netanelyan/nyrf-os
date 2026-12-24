/* HID report descriptors. See include/kernel/hid.h.
 *
 * Items are one prefix byte - size in bits 1:0 (0, 1, 2 or 4 bytes),
 * type in 3:2 (main, global, local), tag in 7:4 - and their data, little
 * endian. Long items (0xFE) are skipped. Global state can be pushed and
 * popped; local state is cleared after each main item. Usages given as
 * four bytes carry their own page in the high half. */

#include <kernel/hid.h>
#include <kernel/string.h>

#define USAGES_MAX 32
#define STACK_MAX  4
#define DEPTH_MAX  16

typedef struct {
    uint16_t page;
    int32_t  min, max, phys_min, phys_max;
    uint8_t  size, id;
    uint16_t count;
    int      min_negative;
    int8_t   unit_exp;
    uint16_t unit;
} globals_t;

static uint32_t udata(const uint8_t *p, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        v |= (uint32_t)p[i] << (8 * i);
    }
    return v;
}

static int32_t sdata(const uint8_t *p, int n)
{
    const uint32_t v = udata(p, n);
    if (n == 1) {
        return (int8_t)v;
    }
    if (n == 2) {
        return (int16_t)v;
    }
    return (int32_t)v;
}

int hid_parse(const uint8_t *d, size_t len, hid_desc_t *h)
{
    memset(h, 0, sizeof(*h));
    globals_t g, stack[STACK_MAX];
    memset(&g, 0, sizeof(g));
    int      sp = 0;
    uint32_t usages[USAGES_MAX];
    int      nusages = 0;
    uint32_t umin = 0, umax = 0;
    int      have_range = 0;
    struct {
        uint8_t  type;
        uint16_t page, usage;
    } col[DEPTH_MAX];
    int      depth = 0, finger = 0;
    uint16_t app_page = 0, app_usage = 0;

    for (size_t at = 0; at < len;) {
        const uint8_t b = d[at];
        if (b == 0xFE) { /* a long item: its size is the next byte */
            if (at + 2 >= len) {
                return 0;
            }
            at += 3 + (size_t)d[at + 1];
            continue;
        }
        const int n = (b & 3) == 3 ? 4 : (b & 3);
        if (at + 1 + (size_t)n > len) {
            return 0;
        }
        const uint8_t *p = d + at + 1;
        const int      type = (b >> 2) & 3, tag = b >> 4;
        at += 1 + (size_t)n;
        const uint32_t u = udata(p, n);

        if (type == 1) { /* global */
            switch (tag) {
            case 0x0: g.page = (uint16_t)u; break;
            case 0x1: g.min = sdata(p, n), g.min_negative = g.min < 0; break;
            case 0x2: g.max = g.min_negative ? sdata(p, n) : (int32_t)u; break;
            case 0x3: g.phys_min = sdata(p, n); break;
            case 0x4: g.phys_max = sdata(p, n); break;
            case 0x5: /* a nibble, signed, as the spec has it; some write a whole byte */
                g.unit_exp = (int8_t)(n == 1 && u < 16 ? (u >= 8 ? (int)u - 16 : (int)u) : sdata(p, n));
                break;
            case 0x6: g.unit = (uint16_t)u; break;
            case 0x7: g.size = (uint8_t)(u > 32 ? 32 : u); break;
            case 0x8:
                g.id        = (uint8_t)u;
                h->uses_ids = 1;
                break;
            case 0x9: g.count = (uint16_t)(u > 4096 ? 4096 : u); break;
            case 0xA:
                if (sp < STACK_MAX) {
                    stack[sp++] = g;
                }
                break;
            case 0xB:
                if (sp > 0) {
                    g = stack[--sp];
                }
                break;
            default: break;
            }
            continue;
        }
        if (type == 2) { /* local */
            const uint32_t full = n == 4 ? u : ((uint32_t)g.page << 16) | u;
            if (tag == 0x0 && nusages < USAGES_MAX) {
                usages[nusages++] = full;
            } else if (tag == 0x1) {
                umin = full, have_range = 1;
            } else if (tag == 0x2) {
                umax = full, have_range = 1;
            }
            continue;
        }
        if (type != 0) {
            continue; /* reserved */
        }
        /* main */
        if (tag == 0xA) { /* collection */
            const uint32_t cu = nusages > 0 ? usages[0] : have_range ? umin : 0;
            if (depth < DEPTH_MAX) {
                col[depth].type  = (uint8_t)u;
                col[depth].page  = (uint16_t)(cu >> 16);
                col[depth].usage = (uint16_t)cu;
            }
            depth++;
            if (u == 1) { /* application: a device of its own */
                app_page  = (uint16_t)(cu >> 16);
                app_usage = (uint16_t)cu;
                finger    = 0;
            } else if (cu == ((uint32_t)HID_PAGE_DIGITIZER << 16 | 0x22) && app_page == HID_PAGE_DIGITIZER &&
                       (u == 0 || u == 2)) {
                finger++; /* a finger's collection in a touch pad */
                if (finger > h->fingers && app_usage == 0x05) {
                    h->fingers = finger;
                }
            }
        } else if (tag == 0xC) { /* end collection */
            if (depth > 0) {
                depth--;
            }
            if (depth == 0) {
                app_page = app_usage = 0;
            }
        } else if (tag == 0x8 || tag == 0x9 || tag == 0xB) { /* input, output, feature */
            const int      kind  = tag == 0x8 ? HID_INPUT : tag == 0x9 ? HID_OUTPUT : HID_FEATURE;
            uint16_t      *bits  = &h->bits[kind][g.id];
            const uint32_t start = *bits;
            *bits                = (uint16_t)(start + (uint32_t)g.size * g.count);
            /* Which finger, if inside one now: the innermost finger
             * collection still open. */
            int in_finger = 0;
            for (int k = depth - 1; k >= 0 && k < DEPTH_MAX; k--) {
                if ((col[k].type == 0 || col[k].type == 2) && col[k].page == HID_PAGE_DIGITIZER && col[k].usage == 0x22) {
                    in_finger = finger;
                    break;
                }
            }
            if (!(u & HID_CONSTANT) && g.size > 0 && g.count > 0) {
                const int split = (u & HID_VARIABLE) && g.count <= 16;
                const int parts = split ? g.count : 1;
                for (int i = 0; i < parts; i++) {
                    if (h->nfields == HID_FIELDS_MAX) {
                        h->dropped++;
                        break;
                    }
                    hid_field_t *f = &h->field[h->nfields++];
                    uint32_t     us;
                    if (nusages > 0) {
                        us = usages[i < nusages ? i : nusages - 1];
                    } else if (have_range) {
                        us = umin + (uint32_t)i <= umax ? umin + (uint32_t)i : umax;
                    } else {
                        us = (uint32_t)g.page << 16;
                    }
                    f->type      = (uint8_t)kind;
                    f->report_id = g.id;
                    f->flags     = (uint8_t)u;
                    f->size      = g.size;
                    f->count     = split ? 1 : g.count;
                    f->page      = (uint16_t)(us >> 16);
                    f->usage     = (uint16_t)us;
                    f->usage_max = !split && have_range ? (uint16_t)umax : f->usage;
                    f->bit       = start + (uint32_t)(split ? i * g.size : 0);
                    f->min       = g.min;
                    f->max       = g.max;
                    f->phys_min  = g.phys_min;
                    f->phys_max  = g.phys_max;
                    f->unit      = g.unit;
                    f->unit_exp  = g.unit_exp;
                    f->app_page  = app_page;
                    f->app_usage = app_usage;
                    f->finger    = (uint8_t)in_finger;
                }
            }
        }
        nusages = 0, have_range = 0, umin = umax = 0; /* local items last one main item */
    }
    return depth == 0;
}

const hid_field_t *hid_find(const hid_desc_t *h, int type, uint16_t app_page, uint16_t app_usage, uint16_t page,
                            uint16_t usage, int finger)
{
    for (int i = 0; i < h->nfields; i++) {
        const hid_field_t *f = &h->field[i];
        if (f->type == type && f->app_page == app_page && f->app_usage == app_usage && f->page == page &&
            usage >= f->usage && usage <= f->usage_max && (finger < 0 || f->finger == finger)) {
            return f;
        }
    }
    return NULL;
}

int32_t hid_get(const hid_field_t *f, const uint8_t *data, size_t len, int element)
{
    if (f == NULL) {
        return 0;
    }
    const uint32_t bit = f->bit + (uint32_t)element * f->size;
    if ((bit + f->size + 7) / 8 > len) {
        return 0;
    }
    uint64_t v = 0;
    for (uint32_t i = 0; i < f->size; i++) {
        const uint32_t at = bit + i;
        v |= (uint64_t)((data[at / 8] >> (at % 8)) & 1) << i;
    }
    if (f->min < 0 && f->size < 32 && (v >> (f->size - 1)) & 1) {
        v |= ~0ULL << f->size; /* negative: sign-extended */
    }
    return (int32_t)v;
}

void hid_put(const hid_field_t *f, uint8_t *data, size_t len, uint32_t value)
{
    if (f == NULL || (f->bit + f->size + 7) / 8 > len) {
        return;
    }
    for (uint32_t i = 0; i < f->size; i++) {
        const uint32_t at = f->bit + i;
        if ((value >> i) & 1) {
            data[at / 8] |= (uint8_t)(1u << (at % 8));
        } else {
            data[at / 8] &= (uint8_t)~(1u << (at % 8));
        }
    }
}

size_t hid_report_size(const hid_desc_t *h, int type, int id)
{
    return (h->bits[type][id & 0xFF] + 7u) / 8u;
}
