/* Calculator. Numbers are fixed point - six decimal places in a 64-bit
 * integer - since the kernel has no floating point: exact for the sums a
 * calculator is for, and "Overflow" rather than a wrong answer past about
 * nine trillion. Keys work too: digits, + - * /, Enter, Backspace, Escape. */

#include "widgets.h"

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/string.h>

#define SCALE   1000000LL
#define DIGITS  6
#define DISPLAY 132

typedef struct {
    int64_t acc;        /* the left operand */
    char    entry[24];  /* what is being typed, as text */
    int     typing;     /* entry is live */
    int     op;         /* pending: + - * / or 0 */
    int     error;
    char    history[48];
    int     pressed, hover; /* key indexes */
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

static const char *const keys[20] = { "AC", "\xC2\xB1", "%", "\xC3\xB7", "7", "8", "9", "\xC3\x97", "4", "5",
                                      "6", "\xE2\x88\x92", "1", "2", "3", "+", "0", "", ".", "=" };

static void press(calc_t *c, int k)
{
    static const char ops[20] = { 0, 0, 0, '/', 0, 0, 0, '*', 0, 0, 0, '-', 0, 0, 0, '+', 0, 0, 0, '=' };
    if (k == 0) {
        memset(c, 0, sizeof(*c));
        c->hover = c->pressed = -1;
        return;
    }
    if (c->error) {
        return; /* until AC */
    }
    const char *label = keys[k];
    if ((label[0] >= '0' && label[0] <= '9') || label[0] == '.') {
        if (!c->typing) {
            c->entry[0] = '\0';
            c->typing   = 1;
        }
        const size_t n = strlen(c->entry);
        if (n + 1 >= 16 || (label[0] == '.' && strchr(c->entry, '.') != NULL)) {
            return;
        }
        if (n == 0 && label[0] == '.') {
            ksnprintf(c->entry, sizeof(c->entry), "0.");
        } else if (!(n == 1 && c->entry[0] == '0' && label[0] != '.')) {
            c->entry[n]     = label[0];
            c->entry[n + 1] = '\0';
        } else {
            c->entry[0] = label[0];
        }
        return;
    }
    if (k == 1) { /* the sign */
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
    if (k == 2) { /* percent: of the left operand, for + and -; else a hundredth */
        int64_t v = current(c), r;
        if ((c->op == '+' || c->op == '-') && mul(c->acc, v, &r)) {
            v = r / 100;
        } else {
            v /= 100;
        }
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
        return;
    }
    const char op = ops[k];
    char       a[32], b[32];
    format(c->acc, a, sizeof(a));
    format(current(c), b, sizeof(b));
    if (c->op && c->typing) {
        static const char *const sym[] = { ['+'] = "+", ['-'] = "\xE2\x88\x92", ['*'] = "\xC3\x97", ['/'] = "\xC3\xB7" };
        ksnprintf(c->history, sizeof(c->history), "%s %s %s", a, sym[(int)c->op], b);
        apply(c);
    } else if (c->typing) {
        c->acc    = current(c);
        c->typing = 0;
        c->history[0] = '\0';
    }
    c->op = op == '=' ? 0 : op;
}

/* -- drawing ------------------------------------------------------------------------------------- */

#define KEY_SIZE 58
#define KEY_GAP  12

static rect_t key_rect(const window_t *w, int k)
{
    const int x0 = (w->content->w - 4 * KEY_SIZE - 3 * KEY_GAP) / 2;
    const int col = k % 4, row = k / 4;
    if (k == 16) {
        return rect_make(x0, DISPLAY + row * (KEY_SIZE + KEY_GAP), 2 * KEY_SIZE + KEY_GAP, KEY_SIZE);
    }
    return rect_make(x0 + col * (KEY_SIZE + KEY_GAP), DISPLAY + row * (KEY_SIZE + KEY_GAP), KEY_SIZE, KEY_SIZE);
}

static void c_draw(window_t *w, canvas_t *c)
{
    calc_t   *s  = C(w);
    const int cw = w->content->w;
    if (s == NULL) {
        return;
    }
    gfx_fill(c, 0, 0, cw, w->content->h, GFX_RGB(0x121317));

    /* The display: what was done, small, and the number, as large as fits. */
    char shown[40];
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
    text_draw_right(c, face_regular, 15, cw - 26, 46, GFX_RGB(UI_TEXT3), s->history);
    int size = 52;
    while (size > 20 && text_width(face_light, size, shown) > cw - 48) {
        size -= 4;
    }
    text_draw_right(c, face_light, size, cw - 24, 108, GFX_RGB(UI_TEXT), shown);

    for (int k = 0; k < 20; k++) {
        if (k == 17) {
            continue; /* the second half of 0 */
        }
        const rect_t r    = key_rect(w, k);
        const int    func = k < 3, op = k % 4 == 3;
        const int    lit  = op && s->op != 0 && !s->typing && ((k == 3 && s->op == '/') || (k == 7 && s->op == '*') ||
                                                         (k == 11 && s->op == '-') || (k == 15 && s->op == '+'));
        uint32_t bg = op ? GFX_RGB(ui_accent) : func ? GFX_RGB(0x5a5c66) : GFX_RGB(0x2c2d35);
        if (lit) {
            bg = 0xFFFFFFFFu;
        }
        if (k == s->pressed) {
            bg = gfx_lerp(bg, 0xFFFFFFFFu, 70);
        } else if (k == s->hover) {
            bg = gfx_lerp(bg, 0xFFFFFFFFu, 24);
        }
        gfx_rrect(c, r.x, r.y, r.w, r.h, KEY_SIZE / 2, bg);
        const uint32_t ink = lit ? GFX_RGB(ui_accent) : op ? GFX_RGB(0x0c0d11) : GFX_RGB(UI_TEXT);
        text_metrics_t m;
        text_metrics(face_regular, 24, &m);
        const int tx = k == 16 ? r.x + KEY_SIZE / 2 : r.x + r.w / 2;
        text_draw_centered(c, func ? face_bold : face_regular, func ? 19 : 24, tx, r.y + (r.h + m.cap) / 2, ink,
                           keys[k]);
    }
}

static int key_at(const window_t *w, int x, int y)
{
    for (int k = 0; k < 20; k++) {
        if (k != 17 && rect_contains(key_rect(w, k), x, y)) {
            return k;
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
    case GUI_MOUSE_DOWN:
        k          = key_at(w, e->x, e->y);
        s->pressed = k;
        if (k >= 0) {
            press(s, k);
        }
        break;
    case GUI_MOUSE_UP:
        s->pressed = -1;
        break;
    case GUI_MOUSE_MOVE:
    case GUI_LEAVE: {
        const int h = e->type == GUI_MOUSE_MOVE ? key_at(w, e->x, e->y) : -1;
        if (h == s->hover) {
            return;
        }
        s->hover = h;
        break;
    }
    case GUI_KEY: {
        static const char map[] = "\x00\x00%/789*456-123+0\x00.=";
        const uint16_t    key   = e->key;
        if (key == 0x1B || key == 'c' || key == 'C') {
            press(s, 0);
        } else if (key == '\n') {
            press(s, 19);
        } else if (key == '\b') {
            if (s->typing && s->entry[0] != '\0') {
                s->entry[strlen(s->entry) - 1] = '\0';
            }
        } else {
            for (int i = 2; i < 20; i++) {
                if (i != 17 && map[i] == key) {
                    press(s, i);
                }
            }
        }
        break;
    }
    default:
        return;
    }
    gui_redraw(w);
}

static void c_open(window_t *w)
{
    w->priv = kzalloc(sizeof(calc_t));
    if (w->priv != NULL) {
        press(C(w), 0);
    }
}

static void c_close(window_t *w)
{
    kfree(w->priv);
    w->priv = NULL;
}

const app_t app_calc = {
    .name = "Calculator", .icon = ICON_CALC, .w = 304, .h = DISPLAY + 5 * (KEY_SIZE + KEY_GAP) + 10, .flags = APP_FIXED,
    .open = c_open, .draw = c_draw, .event = c_event, .close = c_close,
};
