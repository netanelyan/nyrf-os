/* What Code's parts share to look and behave as one: the two themes, UI
 * text, the text fields that every box to type in is, the clipboard, jobs
 * on tasks of their own, and small helpers. Its glyphs are in glyph.c.
 *
 * The themes are Facet's (DESIGN.md): the chrome is the ink tokens - ink-1
 * under the text, ink-2 for the rows of chips, the spine and the drawers,
 * ink-0 for the console, one hard edge between them - and the person's
 * accent (ui_accent) for the cursor, the selection and what is active.
 *
 * The syntax colours are Code's own, chosen from the tokens' hues so that
 * text looks like the rest of nyrf. Structure is in the accent's family,
 * content in warm and green hues; functions are told apart by brightness
 * rather than by another hue, and punctuation and operators step back
 * towards the second text tone so that the words carry the line:
 *
 *   keywords        facet teal     if, for, return: the skeleton of the code
 *   storage         steel blue     int, static, struct, const
 *   types           mint           point_t, FILE
 *   functions       bright         the near-white of text-1 (darkest in light)
 *   strings         sand           "..."; their escapes a brighter amber
 *   numbers, consts rose           42, NULL, MAX_PATH
 *   preprocessor    soft lavender  #include, #define: facet-2, muted, so
 *                                  that Claude's own facet-2 stays apart
 *   comments        slate          between text-3 and text-2, still readable
 *
 * The light theme keeps every role and darkens each hue until it reads on
 * white, as the tokens' light column does. */

#include "code.h"

#include <kernel/nysh.h>
#include <kernel/sched.h>

const code_theme_t code_dark = {
    .dark = 1,
    .bg = 0x12161d, .fg = 0xe7ebf2, .fg2 = 0xa2acbd, .fg3 = 0x687387,
    .bar = 0x181d26, .bar_fg = 0xe7ebf2, .bar_fg2 = 0x687387,
    .border = 0x2c3544, .sash = 0x3ad1c4,
    .tab_bg = 0x181d26, .tab_active = 0x202734, .tab_fg = 0xa2acbd, .tab_fg_active = 0x3ad1c4, .tab_border_top = 0x3ad1c4,
    .accent = 0x3ad1c4, .accent_fg = 0x0d1015,
    .hover = 0x202734, .select = 0x2a3342, .select_fg = 0xe7ebf2, .select_inactive = 0x202734,
    .input_bg = 0x0d1015, .input_border = 0x2c3544, .input_fg = 0xe7ebf2, .placeholder = 0x687387,
    .widget = 0x181d26, .widget_border = 0x2c3544, .widget_shadow = 0x000000,
    .line_num = 0x4f5a6c, .line_num_active = 0xa2acbd, .line_hl = 0x181d26,
    .sel_bg = 0x1d4447, .sel_bg_inactive = 0x252d3b, .word_hl = 0x232b38, .find_match = 0xf4c152, .find_hl = 0x8a7134,
    .indent_guide = 0x1d232e, .indent_guide_active = 0x3a4556, .whitespace = 0x3a4556,
    .cursor = 0x3ad1c4, .bracket_match = 0x687387,
    .error = 0xff7a59, .warning = 0xf4c152, .info = 0x72a9da, .ok = 0x5fd38d,
    .added = 0x5fd38d, .removed = 0xff7a59, .added_line = 0x1b2d2a, .removed_line = 0x2e2224,
    .ghost = 0x675ba9, .badge = 0x3ad1c4, .badge_fg = 0x0d1015,
    .scroll = 0x687387, .scroll_hover = 0xa2acbd,
    .button = 0x3ad1c4, .button_fg = 0x0d1015, .button2 = 0x5edcd1, .button2_fg = 0x0d1015,
    .tok = {
        [TK_TEXT] = 0xc5cdd9, [TK_KEYWORD] = 0x3ad1c4, [TK_STORAGE] = 0x72a9da, [TK_TYPE] = 0x8ed6a8,
        [TK_FUNCTION] = 0xf1f4f9, [TK_VARIABLE] = 0xc5cdd9, [TK_CONSTANT] = 0xf08fa6, [TK_STRING] = 0xe5bf7a,
        [TK_ESCAPE] = 0xffd27a, [TK_NUMBER] = 0xf08fa6, [TK_COMMENT] = 0x6b7891, [TK_PREPROC] = 0xa697ee,
        [TK_OPERATOR] = 0x96a1b4, [TK_BRACKET] = 0x96a1b4, [TK_PUNCT] = 0x8592a6, [TK_TAG] = 0x3ad1c4,
        [TK_ATTR] = 0x72a9da, [TK_PROPERTY] = 0xa9bfe3, [TK_HEADING] = 0x3ad1c4, [TK_EMPH] = 0xc5cdd9,
        [TK_STRONG] = 0xf1f4f9, [TK_LINK] = 0x72a9da, [TK_CODE] = 0xe5bf7a, [TK_REGEX] = 0xf08fa6,
        [TK_LABEL] = 0xf4c152, [TK_INVALID] = 0xff7a59,
    },
    .brackets = { 0xd4b46e, 0x6fc2b8, 0x9a9ce6 },
};

const code_theme_t code_light = {
    .dark = 0,
    .bg = 0xffffff, .fg = 0x141922, .fg2 = 0x4a5466, .fg3 = 0x7d8798,
    .bar = 0xeef0f3, .bar_fg = 0x141922, .bar_fg2 = 0x7d8798,
    .border = 0xcfd5de, .sash = 0x0e9c90,
    .tab_bg = 0xeef0f3, .tab_active = 0xe2e6ec, .tab_fg = 0x4a5466, .tab_fg_active = 0x0e9c90, .tab_border_top = 0x0e9c90,
    .accent = 0x0e9c90, .accent_fg = 0xffffff,
    .hover = 0xe2e6ec, .select = 0xd3d9e1, .select_fg = 0x141922, .select_inactive = 0xe2e6ec,
    .input_bg = 0xf4f5f7, .input_border = 0xcfd5de, .input_fg = 0x141922, .placeholder = 0x7d8798,
    .widget = 0xf4f5f7, .widget_border = 0xcfd5de, .widget_shadow = 0x000000,
    .line_num = 0xa3acba, .line_num_active = 0x4a5466, .line_hl = 0xf3f5f7,
    .sel_bg = 0xcae9e7, .sel_bg_inactive = 0xe2e6ec, .word_hl = 0xe9edf1, .find_match = 0xe8b83a, .find_hl = 0xf5dc96,
    .indent_guide = 0xeceff3, .indent_guide_active = 0xc3cad4, .whitespace = 0xc3cad4,
    .cursor = 0x0e9c90, .bracket_match = 0x7d8798,
    .error = 0xd8502e, .warning = 0xb8860b, .info = 0x2d64a0, .ok = 0x1f9d55,
    .added = 0x1f9d55, .removed = 0xd8502e, .added_line = 0xe9f5ee, .removed_line = 0xfbedea,
    .ghost = 0xaea1ee, .badge = 0x0e9c90, .badge_fg = 0xffffff,
    .scroll = 0x7d8798, .scroll_hover = 0x4a5466,
    .button = 0x0e9c90, .button_fg = 0xffffff, .button2 = 0x0b857a, .button2_fg = 0xffffff,
    .tok = {
        [TK_TEXT] = 0x2b3340, [TK_KEYWORD] = 0x0b877c, [TK_STORAGE] = 0x2d64a0, [TK_TYPE] = 0x1d8248,
        [TK_FUNCTION] = 0x0d1118, [TK_VARIABLE] = 0x2b3340, [TK_CONSTANT] = 0xc23a62, [TK_STRING] = 0x996100,
        [TK_ESCAPE] = 0xb86e00, [TK_NUMBER] = 0xc23a62, [TK_COMMENT] = 0x7d8798, [TK_PREPROC] = 0x6c54e0,
        [TK_OPERATOR] = 0x566173, [TK_BRACKET] = 0x566173, [TK_PUNCT] = 0x5f6a7c, [TK_TAG] = 0x0b877c,
        [TK_ATTR] = 0x2d64a0, [TK_PROPERTY] = 0x3a5893, [TK_HEADING] = 0x0b877c, [TK_EMPH] = 0x2b3340,
        [TK_STRONG] = 0x0d1118, [TK_LINK] = 0x2d64a0, [TK_CODE] = 0x996100, [TK_REGEX] = 0xc23a62,
        [TK_LABEL] = 0x996100, [TK_INVALID] = 0xd8502e,
    },
    .brackets = { 0x9a7414, 0x177f75, 0x5a5cc4 },
};

/* The theme in use: one of the two above, with the person's accent where
 * Facet's own was. */
static code_theme_t live;
const code_theme_t *T = &code_dark;
face_t             *code_face;

/* b towards a by t/256, channel by channel */
uint32_t code_mix(uint32_t b, uint32_t a, int t)
{
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        const int cb = (int)((b >> sh) & 0xFF), ca = (int)((a >> sh) & 0xFF);
        out |= (uint32_t)(cb + (ca - cb) * t / 256) << sh;
    }
    return out;
}

void code_theme_use(const code_theme_t *base)
{
    live = *base;
    /* Facet's accent is the dark one; in light, its darker twin, unless
     * the person picked another. */
    uint32_t a = ui_accent;
    if (!base->dark && a == 0x3ad1c4) {
        a = 0x0e9c90;
    }
    live.accent = live.cursor = live.sash = live.tab_fg_active = live.tab_border_top = live.badge = live.button = a;
    live.button2 = code_mix(a, base->dark ? 0xffffff : 0x000000, 36);
    live.sel_bg  = code_mix(base->bg, a, base->dark ? 72 : 56);
    T            = &live;
}

/* -- text ------------------------------------------------------------------------------------------ */

int ui_text(canvas_t *c, int x, int baseline, uint32_t color, const char *s, int max_w)
{
    return text_draw_ex(c, face_regular, UI_SIZE, x, baseline, color, s, 0, max_w);
}

int ui_text_bold(canvas_t *c, int x, int baseline, uint32_t color, const char *s, int max_w)
{
    return text_draw_ex(c, face_bold, UI_SIZE, x, baseline, color, s, 0, max_w);
}

int code_text_w(const char *s)
{
    return text_width(face_regular, UI_SIZE, s);
}

int ui_baseline(int y, int h)
{
    text_metrics_t m;
    text_metrics(face_regular, UI_SIZE, &m);
    return y + (h + m.cap) / 2;
}

/* Tiny labels (DESIGN.md 4): 11 pixels, capitals, spaced by about 6%. */
int code_caps(canvas_t *c, int x, int baseline, uint32_t color, const char *s)
{
    int x0 = x;
    for (const char *p = s; *p != '\0'; p++) {
        char ch[2] = { (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p), 0 };
        x += text_draw(c, face_bold, 11, x, baseline, color, ch) + 1;
    }
    return x - x0;
}

int code_caps_w(const char *s)
{
    int w = 0;
    for (const char *p = s; *p != '\0'; p++) {
        char ch[2] = { (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p), 0 };
        w += text_width(face_bold, 11, ch) + 1;
    }
    return w;
}

/* A Facet field (DESIGN.md 5): ink-0, a hard edge; focused, the edge in
 * the accent and a bar of it inside the left. */
void code_field_frame(canvas_t *c, rect_t r, int focused)
{
    gfx_chamfer(c, r.x, r.y, r.w, r.h, 4, CORNERS_ALL, GFX_RGB(T->input_bg));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, 4, CORNERS_ALL, GFX_RGB(focused ? T->accent : T->input_border));
    if (focused) {
        gfx_fill(c, r.x + 1, r.y + 4, 2, r.h - 8, GFX_RGB(T->accent));
    }
}

/* -- small helpers --------------------------------------------------------------------------------- */

int utf8_next(const char *s, int n, int i)
{
    if (i >= n) {
        return n;
    }
    i++;
    while (i < n && ((unsigned char)s[i] & 0xC0) == 0x80) {
        i++;
    }
    return i;
}

int utf8_prev(const char *s, int i)
{
    if (i <= 0) {
        return 0;
    }
    i--;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) {
        i--;
    }
    return i;
}

int is_word(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
}

int lower_c(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

const char *base_name(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p != '\0'; p++) {
        if (*p == '/' && p[1] != '\0') {
            b = p + 1;
        }
    }
    return b;
}

void path_dir(const char *path, char *out, size_t cap)
{
    ksnprintf(out, cap, "%s", path);
    char *slash = strrchr(out, '/');
    if (slash == out) {
        out[1] = '\0';
    } else if (slash != NULL) {
        *slash = '\0';
    }
}

int starts_with(const char *s, const char *p)
{
    return strncmp(s, p, strlen(p)) == 0;
}

int ends_with(const char *s, const char *tail)
{
    const size_t a = strlen(s), b = strlen(tail);
    return a >= b && strcmp(s + a - b, tail) == 0;
}

uint64_t code_now(void)
{
    return gui_now_ms();
}

/* -- the clipboard ----------------------------------------------------------------------------------- */

/* The shell's clipboard holds 4 KiB; Code keeps its own copy of anything
 * longer, and uses it while the shell's still starts the same. */
static char  *clip;
static size_t clip_n;

void clipboard_set(const char *s, size_t n)
{
    kfree(clip);
    clip   = kmalloc(n + 1);
    clip_n = 0;
    if (clip != NULL) {
        memcpy(clip, s, n);
        clip[n] = '\0';
        clip_n  = n;
    }
    nysh_set_clipboard(s, n);
}

const char *clipboard_get(size_t *n)
{
    size_t      sn;
    const char *s = nysh_clipboard(&sn);
    if (clip != NULL && sn <= clip_n && sn > 0 && memcmp(s, clip, sn) == 0) {
        *n = clip_n;
        return clip;
    }
    *n = sn;
    return s;
}

/* -- jobs ---------------------------------------------------------------------------------------------- */

static void job_main(void *arg)
{
    code_job_t *j = arg;
    j->run(j);
    sched_preempt_disable();
    if (j->orphan) {
        sched_preempt_enable();
        if (j->free != NULL) {
            j->free(j);
        }
        kfree(j);
    } else {
        j->done = 1;
        sched_preempt_enable();
        code_wake();
    }
    sched_exit();
}

int job_start(code_job_t *j, const char *name, int prio)
{
    return sched_create(name, job_main, j, (uint32_t)prio) >= 0;
}

void job_release(code_job_t *j)
{
    if (j == NULL) {
        return;
    }
    sched_preempt_disable();
    if (j->done) {
        sched_preempt_enable();
        if (j->free != NULL) {
            j->free(j);
        }
        kfree(j);
        return;
    }
    j->orphan = 1;
    j->cancel = 1;
    sched_preempt_enable();
}

void code_wake(void)
{
    input_gui_wake();
}

/* -- text fields --------------------------------------------------------------------------------------- */

void field_init(field_t *f, int cap)
{
    memset(f, 0, sizeof(*f));
    f->s = kzalloc((size_t)cap + 1);
    f->cap = f->s != NULL ? cap : 0;
}

void field_free(field_t *f)
{
    kfree(f->s);
    f->s   = NULL;
    f->cap = f->n = 0;
}

void field_set(field_t *f, const char *s)
{
    if (f->s == NULL) {
        return;
    }
    int n = (int)strlen(s);
    n     = n > f->cap ? f->cap : n;
    memcpy(f->s, s, (size_t)n);
    f->s[n]   = '\0';
    f->n      = n;
    f->cur    = n;
    f->anchor = n;
    f->scroll = 0;
}

static void field_delete(field_t *f, int a, int b)
{
    if (a > b) {
        const int t = a;
        a = b, b = t;
    }
    memmove(f->s + a, f->s + b, (size_t)(f->n - b + 1));
    f->n -= b - a;
    f->cur = f->anchor = a;
}

static void field_insert(field_t *f, const char *s, int n)
{
    if (f->cur != f->anchor) {
        field_delete(f, f->cur, f->anchor);
    }
    if (f->n + n > f->cap) {
        n = f->cap - f->n;
    }
    if (n <= 0) {
        return;
    }
    memmove(f->s + f->cur + n, f->s + f->cur, (size_t)(f->n - f->cur + 1));
    memcpy(f->s + f->cur, s, (size_t)n);
    f->n += n;
    f->cur += n;
    f->anchor = f->cur;
}

static int field_word(field_t *f, int i, int dir)
{
    if (dir < 0) {
        while (i > 0 && !is_word((unsigned char)f->s[i - 1])) {
            i--;
        }
        while (i > 0 && is_word((unsigned char)f->s[i - 1])) {
            i--;
        }
    } else {
        while (i < f->n && !is_word((unsigned char)f->s[i])) {
            i++;
        }
        while (i < f->n && is_word((unsigned char)f->s[i])) {
            i++;
        }
    }
    return i;
}

int field_key(field_t *f, const gui_event_t *e)
{
    if (f->s == NULL) {
        return 0;
    }
    const int shift = (e->mods & MOD_SHIFT) != 0, ctrl = (e->mods & MOD_CTRL) != 0;
    const int letter = (e->mods & MOD_LETTER) != 0;
    const int k = e->key;
    int       to = -1;
    switch (k) {
    case KEY_LEFT: to = f->cur != f->anchor && !shift ? (f->cur < f->anchor ? f->cur : f->anchor) : utf8_prev(f->s, f->cur); break;
    case KEY_RIGHT: to = f->cur != f->anchor && !shift ? (f->cur > f->anchor ? f->cur : f->anchor) : utf8_next(f->s, f->n, f->cur); break;
    case KEY_CTRL_LEFT: to = field_word(f, f->cur, -1); break;
    case KEY_CTRL_RIGHT: to = field_word(f, f->cur, 1); break;
    case KEY_HOME:
        to = 0;
        if (f->multi) {
            to = f->cur;
            while (to > 0 && f->s[to - 1] != '\n') {
                to--;
            }
        }
        break;
    case KEY_END:
        to = f->n;
        if (f->multi) {
            to = f->cur;
            while (to < f->n && f->s[to] != '\n') {
                to++;
            }
        }
        break;
    default: break;
    }
    if (to >= 0) {
        f->cur = to;
        if (!shift) {
            f->anchor = to;
        }
        return 1;
    }
    if (ctrl && letter) {
        switch (k) {
        case 0x01: f->anchor = 0, f->cur = f->n; return 1; /* Ctrl+A */
        case 0x03:
        case 0x18: {                                        /* Ctrl+C, Ctrl+X */
            const int a = f->cur < f->anchor ? f->cur : f->anchor, b = f->cur < f->anchor ? f->anchor : f->cur;
            if (b > a && !f->secret) {
                clipboard_set(f->s + a, (size_t)(b - a));
                if (k == 0x18) {
                    field_delete(f, a, b);
                }
            }
            return 1;
        }
        case 0x16: {                                        /* Ctrl+V */
            size_t      n;
            const char *s = clipboard_get(&n);
            for (size_t i = 0; i < n; i++) {
                const char ch = s[i];
                if (ch == '\r' || (ch == '\n' && !f->multi)) {
                    continue;
                }
                if ((unsigned char)ch >= 0x20 || ch == '\n' || ch == '\t') {
                    field_insert(f, &ch, 1);
                }
            }
            return 1;
        }
        default: return 0;
        }
    }
    if (k == '\b') {
        if (f->cur != f->anchor) {
            field_delete(f, f->cur, f->anchor);
        } else if (f->cur > 0) {
            field_delete(f, ctrl ? field_word(f, f->cur, -1) : utf8_prev(f->s, f->cur), f->cur);
        }
        return 1;
    }
    if (k == KEY_DELETE || k == KEY_CTRL_DELETE) {
        if (f->cur != f->anchor) {
            field_delete(f, f->cur, f->anchor);
        } else if (f->cur < f->n) {
            field_delete(f, f->cur, k == KEY_CTRL_DELETE ? field_word(f, f->cur, 1) : utf8_next(f->s, f->n, f->cur));
        }
        return 1;
    }
    if (f->multi && (k == KEY_UP || k == KEY_DOWN)) {
        /* A line up or down, at the same distance into it. */
        int start = f->cur;
        while (start > 0 && f->s[start - 1] != '\n') {
            start--;
        }
        const int col = f->cur - start;
        if (k == KEY_UP) {
            if (start == 0) {
                return 0;
            }
            int p = start - 1;
            while (p > 0 && f->s[p - 1] != '\n') {
                p--;
            }
            to = p + col < start - 1 ? p + col : start - 1;
        } else {
            int e = f->cur;
            while (e < f->n && f->s[e] != '\n') {
                e++;
            }
            if (e >= f->n) {
                return 0;
            }
            int e2 = e + 1;
            while (e2 < f->n && f->s[e2] != '\n') {
                e2++;
            }
            to = e + 1 + col < e2 ? e + 1 + col : e2;
        }
        f->cur = to;
        if (!shift) {
            f->anchor = to;
        }
        return 1;
    }
    if (k == '\n' && f->multi && shift) {
        field_insert(f, "\n", 1);
        return 1;
    }
    if (k >= 0x20 && k < 0x7F && !ctrl && !(e->mods & MOD_ALT)) {
        const char ch = (char)k;
        field_insert(f, &ch, 1);
        return 1;
    }
    return 0;
}

/* The field's text as drawn: dots for a secret. */
static const char *shown(field_t *f, char *buf, size_t cap)
{
    if (!f->secret) {
        return f->s;
    }
    size_t o = 0;
    for (int i = 0; i < f->n && o + 4 < cap; i++) {
        memcpy(buf + o, "\xE2\x80\xA2", 3);
        o += 3;
    }
    buf[o] = '\0';
    return buf;
}

static int text_w(field_t *f, const char *s, int n)
{
    if (f->mono) {
        int cells = 0;
        for (int i = 0; i < n; i++) {
            cells += ((unsigned char)s[i] & 0xC0) != 0x80;
        }
        return (int)(((int64_t)cells * M.cell26) >> 6);
    }
    return text_width_n(face_regular, UI_SIZE, s, n, 0);
}

static int shown_index(field_t *f, int i)
{
    return f->secret ? i * 3 : i;
}

/* Lines of a multi-line field, wrapped to width: their starts. */
static int wrap_lines(field_t *f, int width, int *starts, int max)
{
    int n = 0, i = 0;
    starts[n++] = 0;
    while (i < f->n && n < max) {
        int line_end = i;
        while (line_end < f->n && f->s[line_end] != '\n') {
            line_end++;
        }
        /* within [i, line_end): break at spaces when too wide */
        int seg = i;
        while (text_w(f, f->s + seg, line_end - seg) > width && n < max) {
            int fit = seg, last_space = -1;
            while (fit < line_end && text_w(f, f->s + seg, fit - seg + 1) <= width) {
                if (f->s[fit] == ' ') {
                    last_space = fit + 1;
                }
                fit++;
            }
            const int br = last_space > seg ? last_space : (fit > seg ? fit : seg + 1);
            starts[n++] = br;
            seg         = br;
        }
        if (line_end < f->n && n < max) {
            starts[n++] = line_end + 1;
        }
        i = line_end + 1;
    }
    return n;
}

int field_height(field_t *f, int width, int max_lines)
{
    int       starts[64];
    const int lines = f->multi ? wrap_lines(f, width, starts, 64) : 1;
    const int k     = lines < 1 ? 1 : lines > max_lines ? max_lines : lines;
    return k * 18;
}

void field_draw(field_t *f, canvas_t *c, rect_t r, int focused)
{
    code_field_frame(c, r, focused);
    canvas_t in = canvas_sub(c, r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    in.ox -= r.x + 1;
    in.oy -= r.y + 1;
    const int pad = 8;
    if (f->n == 0 && f->placeholder != NULL) {
        ui_text(&in, r.x + pad, f->multi ? r.y + 15 : ui_baseline(r.y, r.h), GFX_RGB(T->placeholder), f->placeholder,
                r.w - 2 * pad);
    }
    char        sbuf[600];
    const char *s = shown(f, sbuf, sizeof(sbuf));
    const int   a = f->cur < f->anchor ? f->cur : f->anchor, b = f->cur < f->anchor ? f->anchor : f->cur;
    if (!f->multi) {
        const int base = ui_baseline(r.y, r.h);
        const int cx   = text_w(f, s, shown_index(f, f->cur));
        const int room = r.w - 2 * pad - 2;
        if (cx - f->scroll > room) {
            f->scroll = cx - room;
        } else if (cx < f->scroll) {
            f->scroll = cx;
        }
        const int x0 = r.x + pad - f->scroll;
        if (b > a && focused) {
            const int xa = x0 + text_w(f, s, shown_index(f, a)), xb = x0 + text_w(f, s, shown_index(f, b));
            gfx_fill(&in, xa, r.y + 4, xb - xa, r.h - 8, GFX_RGB(T->sel_bg));
        }
        if (f->mono) {
            text_draw_cells(&in, code_face, M.size, (int32_t)x0 << 6, base, GFX_RGB(T->input_fg), s, (int)strlen(s),
                            M.cell26);
        } else {
            text_draw(&in, face_regular, UI_SIZE, x0, base, GFX_RGB(T->input_fg), s);
        }
        if (focused && (C == NULL || C->blink_on || !S.blink)) {
            gfx_fill(&in, x0 + cx, r.y + 5, 1, r.h - 10, GFX_RGB(T->cursor));
        }
        return;
    }
    int       starts[64];
    const int lines = wrap_lines(f, r.w - 2 * pad, starts, 64);
    int       cur_line = 0;
    for (int i = 0; i < lines; i++) {
        if (starts[i] <= f->cur) {
            cur_line = i;
        }
    }
    const int vis = (r.h - 6) / 18;
    if (cur_line - f->scroll >= vis) {
        f->scroll = cur_line - vis + 1;
    } else if (cur_line < f->scroll) {
        f->scroll = cur_line;
    }
    for (int i = f->scroll; i < lines && i - f->scroll < vis + 1; i++) {
        const int y    = r.y + 4 + (i - f->scroll) * 18;
        const int s0   = starts[i];
        int       e    = i + 1 < lines ? starts[i + 1] : f->n;
        if (e > s0 && e <= f->n && e - 1 >= 0 && f->s[e - 1] == '\n') {
            e--;
        }
        if (b > a && focused) {
            const int sa = a > s0 ? a : s0, sb = b < e ? b : e;
            if (sb > sa) {
                const int xa = r.x + pad + text_w(f, f->s + s0, sa - s0);
                const int xb = r.x + pad + text_w(f, f->s + s0, sb - s0);
                gfx_fill(&in, xa, y, xb - xa, 18, GFX_RGB(T->sel_bg));
            }
        }
        char line[512];
        const int ln = e - s0 < (int)sizeof(line) - 1 ? e - s0 : (int)sizeof(line) - 1;
        memcpy(line, f->s + s0, (size_t)(ln > 0 ? ln : 0));
        line[ln > 0 ? ln : 0] = '\0';
        text_draw(&in, face_regular, UI_SIZE, r.x + pad, y + 13, GFX_RGB(T->input_fg), line);
        if (focused && i == cur_line && (C == NULL || C->blink_on || !S.blink)) {
            const int cx = r.x + pad + text_w(f, f->s + s0, f->cur - s0);
            gfx_fill(&in, cx, y + 1, 1, 16, GFX_RGB(T->cursor));
        }
    }
}

void field_click(field_t *f, rect_t r, int x, int y, int shift)
{
    const int pad = 8;
    int       at  = f->n;
    if (!f->multi) {
        char        sbuf[600];
        const char *s  = shown(f, sbuf, sizeof(sbuf));
        const int   x0 = r.x + pad - f->scroll;
        at             = 0;
        for (int i = 0; i <= f->n; i = utf8_next(f->s, f->n, i)) {
            const int w = text_w(f, s, shown_index(f, i));
            if (x0 + w > x) {
                break;
            }
            at = i;
            if (i == f->n) {
                break;
            }
        }
    } else {
        int       starts[64];
        const int lines = wrap_lines(f, r.w - 2 * pad, starts, 64);
        int       line  = f->scroll + (y - r.y - 4) / 18;
        line            = line < 0 ? 0 : line >= lines ? lines - 1 : line;
        const int s0    = starts[line];
        int       e     = line + 1 < lines ? starts[line + 1] : f->n;
        if (e > s0 && f->s[e - 1] == '\n') {
            e--;
        }
        at = s0;
        for (int i = s0; i <= e; i = utf8_next(f->s, f->n, i)) {
            if (r.x + pad + text_w(f, f->s + s0, i - s0) > x) {
                break;
            }
            at = i;
            if (i == e) {
                break;
            }
        }
    }
    f->cur = at;
    if (!shift) {
        f->anchor = at;
    }
}
