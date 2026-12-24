/* What Code's parts share to look and behave as one: the two themes, its
 * icons, UI text, the text fields that every box to type in is, the
 * clipboard, jobs on tasks of their own, and small helpers.
 *
 * The themes are VS Code's Dark Modern and Light Modern, colour for
 * colour where VS Code names one; the light one is used when the desktop
 * is light, unless the settings say otherwise. Icons are VS Code's own
 * codicons, a font drawn through ttf.c like any other: crisp at 16 pixels,
 * which is the grid they are drawn on. */

#include "code.h"

#include <kernel/nysh.h>
#include <kernel/sched.h>

const code_theme_t code_dark = {
    .dark = 1,
    .bg = 0x1f1f1f, .fg = 0xcccccc, .fg2 = 0x9d9d9d, .fg3 = 0x6e7681,
    .bar = 0x181818, .bar_fg = 0xd7d7d7, .bar_fg2 = 0x868686,
    .border = 0x2b2b2b, .sash = 0x0078d4,
    .tab_bg = 0x181818, .tab_active = 0x1f1f1f, .tab_fg = 0x9d9d9d, .tab_fg_active = 0xffffff, .tab_border_top = 0x0078d4,
    .accent = 0x0078d4, .accent_fg = 0xffffff,
    .hover = 0x2a2d2e, .select = 0x04395e, .select_fg = 0xffffff, .select_inactive = 0x37373d,
    .input_bg = 0x313131, .input_border = 0x3c3c3c, .input_fg = 0xcccccc, .placeholder = 0x989898,
    .widget = 0x202020, .widget_border = 0x454545, .widget_shadow = 0x000000,
    .line_num = 0x6e7681, .line_num_active = 0xcccccc, .line_hl = 0x282828,
    .sel_bg = 0x264f78, .sel_bg_inactive = 0x3a3d41, .word_hl = 0x3d4044, .find_match = 0x9e6a03, .find_hl = 0xea5c00,
    .indent_guide = 0x404040, .indent_guide_active = 0x707070, .whitespace = 0x4a4a4a,
    .cursor = 0xaeafad, .bracket_match = 0x888888,
    .error = 0xf14c4c, .warning = 0xcca700, .info = 0x3794ff, .ok = 0x89d185,
    .added = 0x2ea043, .removed = 0xf85149, .added_line = 0x243424, .removed_line = 0x3f2224,
    .ghost = 0x7b7b7b, .badge = 0x0078d4, .badge_fg = 0xffffff,
    .scroll = 0x797979, .scroll_hover = 0x8c8c8c,
    .button = 0x0078d4, .button_fg = 0xffffff, .button2 = 0x026ec1, .button2_fg = 0xffffff,
    .tok = {
        [TK_TEXT] = 0xcccccc, [TK_KEYWORD] = 0xc586c0, [TK_STORAGE] = 0x569cd6, [TK_TYPE] = 0x4ec9b0,
        [TK_FUNCTION] = 0xdcdcaa, [TK_VARIABLE] = 0x9cdcfe, [TK_CONSTANT] = 0x4fc1ff, [TK_STRING] = 0xce9178,
        [TK_ESCAPE] = 0xd7ba7d, [TK_NUMBER] = 0xb5cea8, [TK_COMMENT] = 0x6a9955, [TK_PREPROC] = 0xc586c0,
        [TK_OPERATOR] = 0xd4d4d4, [TK_BRACKET] = 0xd4d4d4, [TK_PUNCT] = 0xcccccc, [TK_TAG] = 0x569cd6,
        [TK_ATTR] = 0x9cdcfe, [TK_PROPERTY] = 0x9cdcfe, [TK_HEADING] = 0x569cd6, [TK_EMPH] = 0xcccccc,
        [TK_STRONG] = 0x569cd6, [TK_LINK] = 0x4fc1ff, [TK_CODE] = 0xce9178, [TK_REGEX] = 0xd16969,
        [TK_LABEL] = 0xd7ba7d, [TK_INVALID] = 0xf44747,
    },
    .brackets = { 0xffd700, 0xda70d6, 0x179fff },
};

const code_theme_t code_light = {
    .dark = 0,
    .bg = 0xffffff, .fg = 0x3b3b3b, .fg2 = 0x616161, .fg3 = 0x8b949e,
    .bar = 0xf8f8f8, .bar_fg = 0x1f1f1f, .bar_fg2 = 0x616161,
    .border = 0xe5e5e5, .sash = 0x005fb8,
    .tab_bg = 0xf8f8f8, .tab_active = 0xffffff, .tab_fg = 0x868686, .tab_fg_active = 0x3b3b3b, .tab_border_top = 0x005fb8,
    .accent = 0x005fb8, .accent_fg = 0xffffff,
    .hover = 0xf0f0f0, .select = 0xd6ebff, .select_fg = 0x1f1f1f, .select_inactive = 0xe4e6f1,
    .input_bg = 0xffffff, .input_border = 0xcecece, .input_fg = 0x3b3b3b, .placeholder = 0x767676,
    .widget = 0xf8f8f8, .widget_border = 0xd0d0d0, .widget_shadow = 0x000000,
    .line_num = 0x6e7681, .line_num_active = 0x171184, .line_hl = 0xeeeeee,
    .sel_bg = 0xadd6ff, .sel_bg_inactive = 0xe5ebf1, .word_hl = 0xe2e2e2, .find_match = 0xa8ac94, .find_hl = 0xea5c00,
    .indent_guide = 0xd3d3d3, .indent_guide_active = 0x939393, .whitespace = 0xc0c0c0,
    .cursor = 0x000000, .bracket_match = 0xb9b9b9,
    .error = 0xe51400, .warning = 0xbf8803, .info = 0x1a85ff, .ok = 0x388a34,
    .added = 0x2ea043, .removed = 0xd1242f, .added_line = 0xe4f3e0, .removed_line = 0xfbe3e2,
    .ghost = 0x8f8f8f, .badge = 0x005fb8, .badge_fg = 0xffffff,
    .scroll = 0x646464, .scroll_hover = 0x4a4a4a,
    .button = 0x005fb8, .button_fg = 0xffffff, .button2 = 0x0258a8, .button2_fg = 0xffffff,
    .tok = {
        [TK_TEXT] = 0x3b3b3b, [TK_KEYWORD] = 0xaf00db, [TK_STORAGE] = 0x0000ff, [TK_TYPE] = 0x267f99,
        [TK_FUNCTION] = 0x795e26, [TK_VARIABLE] = 0x001080, [TK_CONSTANT] = 0x0070c1, [TK_STRING] = 0xa31515,
        [TK_ESCAPE] = 0xee0000, [TK_NUMBER] = 0x098658, [TK_COMMENT] = 0x008000, [TK_PREPROC] = 0xaf00db,
        [TK_OPERATOR] = 0x000000, [TK_BRACKET] = 0x000000, [TK_PUNCT] = 0x3b3b3b, [TK_TAG] = 0x800000,
        [TK_ATTR] = 0xe50000, [TK_PROPERTY] = 0x0451a5, [TK_HEADING] = 0x800000, [TK_EMPH] = 0x3b3b3b,
        [TK_STRONG] = 0x000080, [TK_LINK] = 0x0070c1, [TK_CODE] = 0xa31515, [TK_REGEX] = 0x811f3f,
        [TK_LABEL] = 0x800000, [TK_INVALID] = 0xcd3131,
    },
    .brackets = { 0x0431fa, 0x319331, 0x7b3814 },
};

const code_theme_t *T = &code_dark;
face_t             *code_face, *icon_face;

/* -- icons and text ------------------------------------------------------------------------------- */

void icon(canvas_t *c, uint32_t cp, int cx, int cy, int size, uint32_t color)
{
    if (icon_face == NULL) {
        gfx_circle(c, FX(cx), FX(cy), FX(size / 5), color);
        return;
    }
    char u[4];
    u[0] = (char)(0xE0 | (cp >> 12));
    u[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    u[2] = (char)(0x80 | (cp & 0x3F));
    u[3] = '\0';
    text_metrics_t m;
    text_metrics(icon_face, size, &m);
    /* The codicons sit on a square of the em: from its top to the baseline. */
    const int base = cy - size / 2 + m.ascent - (m.ascent + m.descent - size) / 2;
    text_draw(c, icon_face, size, cx - size / 2, base, color, u);
}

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
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->input_bg));
    gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 2, GFX_RGB(focused ? T->accent : T->input_border));
    canvas_t in = canvas_sub(c, r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    in.ox -= r.x + 1;
    in.oy -= r.y + 1;
    const int pad = 6;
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
    const int pad = 6;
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
