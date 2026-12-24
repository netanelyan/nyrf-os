/* Calculator. Numbers are fixed point - six decimal places in a 64-bit
 * integer - since the kernel has no floating point: exact for the sums a
 * calculator is for, and "Overflow" rather than a wrong answer past about
 * nine trillion. Keys work too: digits, + - * / %, Enter or =, Backspace,
 * Escape.
 *
 * Down the left is the tape: every sum worked out, newest at the foot, and
 * a click on one carries its answer on. The keypad is Facet's: chamfered
 * keys, the operators in a row across the top marked with the accent, and
 * = a wide primary key along the bottom (DESIGN.md 6). */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/string.h>

#define SCALE    1000000LL
#define DIGITS   6
#define TAPE_MAX 32

struct tape_entry {
    char    expr[48];
    int64_t result;
};

typedef struct {
    int64_t acc;        /* the left operand */
    char    entry[24];  /* what is being typed, as text */
    int     typing;     /* entry is live */
    int     op;         /* pending: + - * / or 0 */
    int     error;
    char    history[48];
    int     pressed, hover; /* key indexes */
    struct tape_entry tape[TAPE_MAX];
    int     ntape, tape_hover; /* tape_hover: a line, -2 for Clear, -1 for none */
} calc_t;

static calc_t *C(window_t *w)
{
    return (calc_t *)w->priv;
}

/* -- arithmetic ------------------------------------------------------------------------------ */

static int parse(const char *s, int64_t *out)
{
    int     neg = 0;
    int64_t ip = 0, fp = 0, scale = SCALE;
    if (*s == '-') {
        neg = 1;
        s++;
    }
    for (; *s >= '0' && *s <= '9'; s++) {
        if (__builtin_mul_overflow(ip, 10, &ip) || __builtin_add_overflow(ip, *s - '0', &ip)) {
            return 0;
        }
    }
    if (*s == '.') {
        for (s++; *s >= '0' && *s <= '9' && scale > 1; s++) {
            scale /= 10;
            fp += (*s - '0') * scale;
        }
    }
    int64_t v;
    if (__builtin_mul_overflow(ip, SCALE, &v) || __builtin_add_overflow(v, fp, &v)) {
        return 0;
    }
    *out = neg ? -v : v;
    return 1;
}

/* a x b / SCALE, in parts so no step overflows that need not. */
static int mul(int64_t a, int64_t b, int64_t *out)
{
    const int neg = (a < 0) != (b < 0);
    a             = a < 0 ? -a : a;
    b             = b < 0 ? -b : b;
    const int64_t ai = a / SCALE, af = a % SCALE, bi = b / SCALE, bf = b % SCALE;
    int64_t       r, t;
    if (__builtin_mul_overflow(ai, bi, &r) || __builtin_mul_overflow(r, SCALE, &r)) {
        return 0;
    }
    if (__builtin_mul_overflow(ai, bf, &t) || __builtin_add_overflow(r, t, &r)) {
        return 0;
    }
    if (__builtin_mul_overflow(af, bi, &t) || __builtin_add_overflow(r, t, &r)) {
        return 0;
    }
    r += af * bf / SCALE;
    *out = neg ? -r : r;
    return 1;
}

/* a / b: whole part, then the decimals one digit at a time. */
static int divide(int64_t a, int64_t b, int64_t *out)
{
    if (b == 0) {
        return 0;
    }
    const int neg = (a < 0) != (b < 0);
    a             = a < 0 ? -a : a;
    b             = b < 0 ? -b : b;
    int64_t q = a / b, rem = a % b, r;
    if (__builtin_mul_overflow(q, SCALE, &r)) {
        return 0;
    }
    int64_t frac = 0;
    for (int d = 0; d < DIGITS; d++) {
        if (rem > INT64_MAX / 10) {
            return 0;
        }
        rem *= 10;
        frac = frac * 10 + rem / b;
        rem %= b;
    }
    r += frac;
    *out = neg ? -r : r;
    return 1;
}

/* 1,234,567.25: grouped, and no trailing zeros. */
static void format(int64_t v, char *out, size_t cap)
{
    const int neg = v < 0;
    uint64_t  u   = neg ? (uint64_t)(-(v + 1)) + 1 : (uint64_t)v;
    uint64_t  ip = u / SCALE, fp = u % SCALE;
    char      digits[32];
    int       n = 0;
    do {
        if (n % 4 == 3) {
            digits[n++] = ',';
        }
        digits[n++] = (char)('0' + ip % 10);
        ip /= 10;
    } while (ip > 0 && n < 30);
    size_t o = 0;
    if (neg && o + 1 < cap) {
        out[o++] = '-';
    }
    while (n > 0 && o + 1 < cap) {
        out[o++] = digits[--n];
    }
    if (fp != 0) {
        char f[8];
        ksnprintf(f, sizeof(f), "%06lu", fp);
        for (int k = 5; k >= 0 && f[k] == '0'; k--) {
            f[k] = '\0';
        }
        if (o + 1 < cap) {
            out[o++] = '.';
        }
        for (int i = 0; f[i] != '\0' && o + 1 < cap; i++) {
            out[o++] = f[i];
        }
    }
    out[o] = '\0';
}

static int64_t current(const calc_t *c)
{
    int64_t v = 0;
    if (c->typing) {
        parse(c->entry, &v);
    } else {
        v = c->acc;
    }
    return v;
}

static void apply(calc_t *c)
{
    if (!c->op || !c->typing) {
        return;
    }
    int64_t b = current(c), r = 0;
    int     ok = 1;
    switch (c->op) {
    case '+': ok = !__builtin_add_overflow(c->acc, b, &r); break;
    case '-': ok = !__builtin_sub_overflow(c->acc, b, &r); break;
    case '*': ok = mul(c->acc, b, &r); break;
    case '/': ok = divide(c->acc, b, &r); break;
    default: break;
    }
    if (!ok) {
        c->error = 1;
    }
    c->acc    = r;
    c->typing = 0;
}

/* -- keys ---------------------------------------------------------------------------------------- */

/* The keypad is laid out as nyrf's own, not as a phone's: the four
 * operators in a row across the top, marked with the accent; the digits
 * under them with clear, rub out, percent and the sign down their right;
 * 0 two keys wide; and = a wide primary key along the bottom. Each key is
 * what it does: a digit, '.', an operator, '=', or C (all clear), B (rub
 * out the last digit), S (the sign), '%'. */
static const struct {
    const char *label;
    char        act;
    int8_t      col, row, span;
} keys[] = {
    { "\xC3\xB7", '/', 0, 0, 1 }, { "\xC3\x97", '*', 1, 0, 1 }, { "\xE2\x88\x92", '-', 2, 0, 1 }, { "+", '+', 3, 0, 1 },
    { "7", '7', 0, 1, 1 },        { "8", '8', 1, 1, 1 },        { "9", '9', 2, 1, 1 },            { "AC", 'C', 3, 1, 1 },
    { "4", '4', 0, 2, 1 },        { "5", '5', 1, 2, 1 },        { "6", '6', 2, 2, 1 },            { "", 'B', 3, 2, 1 },
    { "1", '1', 0, 3, 1 },        { "2", '2', 1, 3, 1 },        { "3", '3', 2, 3, 1 },            { "%", '%', 3, 3, 1 },
    { "0", '0', 0, 4, 2 },        { ".", '.', 2, 4, 1 },        { "\xC2\xB1", 'S', 3, 4, 1 },
    { "=", '=', 0, 5, 4 },
};
#define KEYS ((int)(sizeof(keys) / sizeof(keys[0])))

static const char *op_symbol(int op)
{
    return op == '+' ? "+" : op == '-' ? "\xE2\x88\x92" : op == '*' ? "\xC3\x97" : op == '/' ? "\xC3\xB7" : "";
}

/* What was worked out, onto the tape: the oldest goes when it is full. */
static void tape_add(calc_t *c, const char *expr, int64_t result)
{
    if (c->ntape == TAPE_MAX) {
        memmove(&c->tape[0], &c->tape[1], sizeof(c->tape[0]) * (TAPE_MAX - 1));
        c->ntape--;
    }
    ksnprintf(c->tape[c->ntape].expr, sizeof(c->tape[0].expr), "%s", expr);
    c->tape[c->ntape].result = result;
    c->ntape++;
}

static void set_entry(calc_t *c, int64_t v)
{
    char t[32];
    format(v, t, sizeof(t));
    int j = 0;
    for (int i = 0; t[i] != '\0' && j + 1 < (int)sizeof(c->entry); i++) {
        if (t[i] != ',') {
            c->entry[j++] = t[i];
        }
    }
    c->entry[j] = '\0';
    c->typing   = 1;
}

static void press(calc_t *c, char act)
{
    if (act == 'C') {
        /* All clear - but the tape stays: it is the record. */
        struct tape_entry tape[TAPE_MAX];
        const int         n = c->ntape;
        memcpy(tape, c->tape, sizeof(tape));
        memset(c, 0, sizeof(*c));
        memcpy(c->tape, tape, sizeof(tape));
        c->ntape   = n;
        c->hover   = c->pressed = c->tape_hover = -1;
        return;
    }
    if (c->error) {
        return; /* until AC */
    }
    if ((act >= '0' && act <= '9') || act == '.') {
        if (!c->typing) {
            c->entry[0] = '\0';
            c->typing   = 1;
        }
        const size_t n = strlen(c->entry);
        if (n + 1 >= 16 || (act == '.' && strchr(c->entry, '.') != NULL)) {
            return;
        }
        if (n == 0 && act == '.') {
            ksnprintf(c->entry, sizeof(c->entry), "0.");
        } else if (!(n == 1 && c->entry[0] == '0' && act != '.')) {
            c->entry[n]     = act;
            c->entry[n + 1] = '\0';
        } else {
            c->entry[0] = act;
        }
        return;
    }
    if (act == 'B') {
        if (c->typing && c->entry[0] != '\0') {
            c->entry[strlen(c->entry) - 1] = '\0';
        }
        return;
    }
    if (act == 'S') {
        if (c->typing) {
            if (c->entry[0] == '-') {
                memmove(c->entry, c->entry + 1, strlen(c->entry));
            } else if (strlen(c->entry) + 1 < sizeof(c->entry)) {
                memmove(c->entry + 1, c->entry, strlen(c->entry) + 1);
                c->entry[0] = '-';
            }
        } else {
            c->acc = -c->acc;
        }
        return;
    }
    if (act == '%') { /* of the left operand, for + and -; else a hundredth */
        int64_t v = current(c), r;
        if ((c->op == '+' || c->op == '-') && mul(c->acc, v, &r)) {
            v = r / 100;
        } else {
            v /= 100;
        }
        set_entry(c, v);
        return;
    }
    char a[32], b[32];
    format(c->acc, a, sizeof(a));
    format(current(c), b, sizeof(b));
    if (c->op && c->typing) {
        ksnprintf(c->history, sizeof(c->history), "%s %s %s", a, op_symbol(c->op), b);
        apply(c);
        if (!c->error) {
            tape_add(c, c->history, c->acc);
        }
    } else if (c->typing) {
        c->acc        = current(c);
        c->typing     = 0;
        c->history[0] = '\0';
    }
    c->op = act == '=' ? 0 : act;
}

/* -- drawing ------------------------------------------------------------------------------------- */

#define TAPE_W   200
#define PAD      24
#define KEY_W    58
#define KEY_H    44
#define KEY_GAP  8
#define DISPLAY  108
#define TAPE_ROW 46
#define PAD_W    (4 * KEY_W + 3 * KEY_GAP)
#define PAD_H    (6 * KEY_H + 5 * KEY_GAP)

#define ON_ACCENT (ui_light ? UI_TEXT : UI_GLASS)

static rect_t key_rect(int k)
{
    const int x0 = TAPE_W + PAD, y0 = DISPLAY;
    return rect_make(x0 + keys[k].col * (KEY_W + KEY_GAP), y0 + keys[k].row * (KEY_H + KEY_GAP),
                     keys[k].span * KEY_W + (keys[k].span - 1) * KEY_GAP, KEY_H);
}

static rect_t tape_row(const window_t *w, const calc_t *s, int i)
{
    /* The newest at the foot, as on a till roll; the rest above it. */
    const int bottom = w->content->h - 20;
    return rect_make(0, bottom - (s->ntape - i) * TAPE_ROW, TAPE_W - 1, TAPE_ROW);
}

/* Rub out: a key-cap arrow pointing left, with a cross in it. */
static void glyph_rubout(canvas_t *c, int cx, int cy, uint32_t color)
{
    static int32_t segs[96][4];
    path_t         p;
    path_init(&p, segs, 96);
    const int32_t w = 300;
    path_stroke(&p, FX(cx - 10), FX(cy), FX(cx - 4), FX(cy - 6), w);
    path_stroke(&p, FX(cx - 4), FX(cy - 6), FX(cx + 9), FX(cy - 6), w);
    path_stroke(&p, FX(cx + 9), FX(cy - 6), FX(cx + 9), FX(cy + 6), w);
    path_stroke(&p, FX(cx + 9), FX(cy + 6), FX(cx - 4), FX(cy + 6), w);
    path_stroke(&p, FX(cx - 4), FX(cy + 6), FX(cx - 10), FX(cy), w);
    path_stroke(&p, FX(cx), FX(cy - 3), FX(cx + 5), FX(cy + 3), w);
    path_stroke(&p, FX(cx + 5), FX(cy - 3), FX(cx), FX(cy + 3), w);
    path_fill(c, &p, color);
}

static void c_draw(window_t *w, canvas_t *c)
{
    calc_t   *s  = C(w);
    const int cw = w->content->w, ch = w->content->h;
    if (s == NULL) {
        return;
    }
    gfx_fill(c, 0, 0, cw, ch, GFX_RGB(UI_WINDOW));

    /* The tape, down the left: every sum worked out, newest last. */
    gfx_fill(c, 0, 0, TAPE_W, ch, GFX_RGB(UI_BAR));
    gfx_fill(c, TAPE_W - 1, 0, 1, ch, GFX_RGB(UI_LINE));
    text_draw(c, face_bold, 11, 20, 30, GFX_RGB(UI_TEXT3), "TAPE");
    if (s->ntape > 0) {
        text_draw_right(c, face_regular, 12, TAPE_W - 20, 30, GFX_RGB(s->tape_hover == -2 ? ui_accent : UI_TEXT3),
                        "Clear");
    }
    canvas_t tc = canvas_sub(c, 0, 44, TAPE_W, ch - 44);
    tc.oy -= 44;
    for (int i = 0; i < s->ntape; i++) {
        const rect_t r = tape_row(w, s, i);
        if (r.y + r.h < 44) {
            continue;
        }
        if (s->tape_hover == i) {
            gfx_fill(&tc, r.x, r.y, r.w, r.h, GFX_RGB(UI_CARD));
        }
        const int last = i == s->ntape - 1;
        gfx_diamond_stroke(&tc, 22, r.y + 31, 3, GFX_RGB(last ? ui_accent : UI_TEXT3));
        text_draw_ex(&tc, face_regular, 12, 34, r.y + 17, GFX_RGB(UI_TEXT3), s->tape[i].expr, 0, TAPE_W - 54);
        char res[40];
        format(s->tape[i].result, res, sizeof(res));
        char line[48];
        ksnprintf(line, sizeof(line), "= %s", res);
        text_draw_ex(&tc, face_bold, 15, 34, r.y + 36, GFX_RGB(UI_TEXT), line, TEXT_TABULAR, TAPE_W - 54);
    }
    if (s->ntape == 0) {
        text_draw(c, face_regular, 12, 20, 62, GFX_RGB(UI_TEXT3), "What you work out is");
        text_draw(c, face_regular, 12, 20, 80, GFX_RGB(UI_TEXT3), "kept here; a click on a");
        text_draw(c, face_regular, 12, 20, 98, GFX_RGB(UI_TEXT3), "line takes its answer.");
    }

    /* The display: what is being worked out, small, and the number, as
     * large as fits; the pending operator in the accent at its left. */
    const int x0 = TAPE_W + PAD, right = x0 + PAD_W;
    char      shown[40];
    if (s->error) {
        ksnprintf(shown, sizeof(shown), "Overflow");
    } else if (s->typing) {
        /* The entry, grouped as it is typed. */
        int64_t v = 0;
        parse(s->entry, &v);
        const char *dot = strchr(s->entry, '.');
        format(v - (dot != NULL ? v % SCALE : 0), shown, sizeof(shown));
        if (dot != NULL) {
            const size_t n = strlen(shown);
            ksnprintf(shown + n, sizeof(shown) - n, "%s", dot);
        }
        if (s->entry[0] == '-' && shown[0] != '-') {
            memmove(shown + 1, shown, strlen(shown) + 1);
            shown[0] = '-';
        }
    } else {
        format(s->acc, shown, sizeof(shown));
    }
    char above[64];
    if (s->op != 0) {
        char a[32];
        format(s->acc, a, sizeof(a));
        ksnprintf(above, sizeof(above), "%s %s", a, op_symbol(s->op));
    } else {
        ksnprintf(above, sizeof(above), "%s", s->history);
    }
    text_draw_right(c, face_regular, 14, right, 36, GFX_RGB(UI_TEXT3), above);
    if (s->op != 0) {
        gfx_diamond(c, x0 + 5, 76, 5, GFX_RGB(ui_accent));
        text_draw(c, face_regular, 20, x0 + 16, 83, GFX_RGB(ui_accent), op_symbol(s->op));
    }
    int size = 44;
    while (size > 20 && text_width(face_light, size, shown) > PAD_W - 40) {
        size -= 4;
    }
    text_draw_right(c, face_light, size, right, 86, GFX_RGB(s->error ? UI_EMBER : UI_TEXT), shown);

    for (int k = 0; k < KEYS; k++) {
        const rect_t r    = key_rect(k);
        const char   act  = keys[k].act;
        const int    op   = act == '+' || act == '-' || act == '*' || act == '/';
        const int    eq   = act == '=';
        const int    func = act == 'C' || act == 'B' || act == '%' || act == 'S';
        const int    lit  = op && s->op == act && !s->typing;
        uint32_t     bg   = eq ? GFX_RGB(ui_accent) : func ? GFX_RGB(UI_BAR) : GFX_RGB(UI_CARD);
        if (lit) {
            bg = gfx_rgba(ui_accent, 60);
        }
        if (k == s->pressed) {
            bg = eq ? gfx_lerp(GFX_RGB(ui_accent), GFX_RGB(UI_TEXT), 70) : GFX_RGB(UI_HOVER);
        } else if (k == s->hover) {
            bg = gfx_lerp(bg | 0xFF000000u, GFX_RGB(UI_TEXT), 22);
        }
        gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, bg);
        if (!eq) {
            gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL,
                               lit ? GFX_RGB(ui_accent) : GFX_RGB(UI_LINE));
        }
        if (op && !lit) {
            gfx_fill(c, r.x + FACET_BUTTON, r.y + r.h - 3, r.w - 2 * FACET_BUTTON, 2, GFX_RGB(ui_accent));
        }
        const uint32_t ink = eq ? GFX_RGB(ON_ACCENT) : op ? GFX_RGB(ui_accent) : act == 'C' ? GFX_RGB(UI_EMBER)
                           : func ? GFX_RGB(UI_TEXT2) : GFX_RGB(UI_TEXT);
        if (act == 'B') {
            glyph_rubout(c, r.x + r.w / 2, r.y + r.h / 2, ink);
            continue;
        }
        face_t   *f    = func ? face_bold : face_regular;
        const int size = func ? 15 : 22;
        text_metrics_t m;
        text_metrics(f, size, &m);
        /* 0 sits over its first half, as a digit in a column does. */
        const int tx = act == '0' ? r.x + KEY_W / 2 : r.x + r.w / 2;
        text_draw_centered(c, f, size, tx, r.y + (r.h + m.cap) / 2, ink, keys[k].label);
    }
}

static int key_at(int x, int y)
{
    for (int k = 0; k < KEYS; k++) {
        if (rect_contains(key_rect(k), x, y)) {
            return k;
        }
    }
    return -1;
}

static int tape_at(const window_t *w, const calc_t *s, int x, int y)
{
    if (x >= TAPE_W) {
        return -1;
    }
    if (s->ntape > 0 && y < 44 && x > TAPE_W - 70) {
        return -2; /* Clear */
    }
    for (int i = 0; i < s->ntape; i++) {
        const rect_t r = tape_row(w, s, i);
        if (r.y >= 44 && rect_contains(r, x, y)) {
            return i;
        }
    }
    return -1;
}

static void c_event(window_t *w, const gui_event_t *e)
{
    calc_t *s = C(w);
    if (s == NULL) {
        return;
    }
    int k = -1;
    switch (e->type) {
    case GUI_MOUSE_DOWN: {
        k          = key_at(e->x, e->y);
        s->pressed = k;
        if (k >= 0) {
            press(s, keys[k].act);
        }
        const int t = tape_at(w, s, e->x, e->y);
        if (t == -2) {
            s->ntape = 0;
        } else if (t >= 0 && !s->error) {
            set_entry(s, s->tape[t].result); /* the answer, to go on with */
        }
        break;
    }
    case GUI_MOUSE_UP: s->pressed = -1; break;
    case GUI_MOUSE_MOVE:
    case GUI_LEAVE: {
        const int h  = e->type == GUI_MOUSE_MOVE ? key_at(e->x, e->y) : -1;
        const int th = e->type == GUI_MOUSE_MOVE ? tape_at(w, s, e->x, e->y) : -1;
        if (h == s->hover && th == s->tape_hover) {
            return;
        }
        s->hover      = h;
        s->tape_hover = th;
        break;
    }
    case GUI_KEY: {
        const uint16_t key = e->key;
        if (key == 0x1B || key == 'c' || key == 'C') {
            press(s, 'C');
        } else if (key == '\n' || key == '=') {
            press(s, '=');
        } else if (key == '\b') {
            press(s, 'B');
        } else if ((key >= '0' && key <= '9') || key == '.' || key == '+' || key == '-' || key == '*' || key == '/' ||
                   key == '%') {
            press(s, (char)key);
        }
        break;
    }
    default: return;
    }
    gui_redraw(w);
}

static void c_open(window_t *w)
{
    w->priv = kzalloc(sizeof(calc_t));
    if (w->priv != NULL) {
        press(C(w), 'C');
    }
}

static void c_close(window_t *w)
{
    kfree(w->priv);
    w->priv = NULL;
}

const app_t app_calc = {
    .name = "Calculator", .icon = ICON_CALC, .w = TAPE_W + PAD + PAD_W + PAD, .h = DISPLAY + PAD_H + 20,
    .flags = APP_FIXED, .open = c_open, .draw = c_draw, .event = c_event, .close = c_close,
};
