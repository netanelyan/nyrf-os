/* Connect your Anthropic account: the sheet Claude and Code show while
 * there is no API key, and once there is one, the account's state.
 *
 * Signing in with a claude.ai account is not open to a program of our
 * own - Anthropic's terms keep that sign-in, and a subscription's tokens,
 * for its own apps - so nyrf connects with an API key from the same
 * person's Anthropic Console, and this sheet makes that as little work as
 * signing in. There are three ways in, one under the other:
 *
 *   - paste a key: the field hides it as dots, with an eye to show it,
 *     and Connect asks the API at once (GET /v1/models, which costs
 *     nothing); the answer is said in words - the organisation the key
 *     belongs to and the models it reaches, or the API's own reason;
 *   - from the USB stick: claude-key.txt (or anthropic-key.txt) written in
 *     the home partition's root from Windows is taken in as nyrf starts
 *     and as the sheet opens, and the file deleted (claude_key_import);
 *   - Get a key: console.anthropic.com/settings/keys, opened in Web, and
 *     written out too, for a phone.
 *
 * Connected, the sheet is the account: the key's last four characters,
 * what the check found, Replace key and Disconnect. The check runs on a
 * task of its own; the sheet takes its answer on the window's tick. A
 * key that could not be checked because nothing answered is kept all the
 * same - there may be no network yet - and said so.
 *
 * The sheet is drawn in the system's palette wherever it is shown, as a
 * macOS sheet is: Claude puts it in the middle of its window, Code over
 * its own. */

#include "widgets.h"

#include <kernel/claude.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/net.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>

#define KEYS_URL   "https://console.anthropic.com/settings/keys"
#define KEYS_SHOWN "console.anthropic.com/settings/keys"
#define PAD        26
#define BADGE      30
#define TERRACOTTA 0xd97757
#define SHEET_W    540

/* What the check said. */
enum { CS_NONE, CS_CHECKING, CS_OK, CS_UNCHECKED, CS_BAD };

/* The controls, by where they were drawn. */
enum { R_FIELD, R_EYE, R_CONNECT, R_WEB, R_CANCEL, R_DONE, R_REPLACE, R_DISCONNECT, R_COUNT };

struct connect_job {
    volatile int    done, orphan;
    claude_config_t cfg;
    char            key[256];
    claude_check_t  r;
    int             e;
};

static int32_t segs[512][4];
static int     announced; /* the key a file brought in has been shown */

/* -- the check, on a task of its own ------------------------------------------------------------ */

static void job_main(void *arg)
{
    connect_job_t *j = arg;
    j->e             = claude_check(&j->cfg, j->key, &j->r);
    sched_preempt_disable();
    if (j->orphan) {
        sched_preempt_enable();
        kfree(j);
    } else {
        j->done = 1;
        sched_preempt_enable();
    }
    sched_exit();
}

static void check(connect_t *s, const char *key, const char *what)
{
    if (s->job != NULL) {
        return;
    }
    connect_job_t *j = kzalloc(sizeof(connect_job_t));
    if (j == NULL) {
        return;
    }
    claude_config_load(&j->cfg);
    ksnprintf(j->key, sizeof(j->key), "%s", key);
    if (sched_create("connect", job_main, j, SCHED_PRIO_SHELL) < 0) {
        kfree(j);
        return;
    }
    s->job   = j;
    s->state = CS_CHECKING;
    ksnprintf(s->msg, sizeof(s->msg), "%s", what);
}

static void job_drop(connect_t *s)
{
    connect_job_t *j = s->job;
    if (j == NULL) {
        return;
    }
    s->job = NULL;
    sched_preempt_disable();
    if (j->done) {
        sched_preempt_enable();
        kfree(j);
    } else {
        j->orphan = 1;
        sched_preempt_enable();
    }
}

/* What a working key reaches, in a line. */
static void found_line(const claude_check_t *f, char *out, size_t cap)
{
    if (f->models > 1 && f->model[0] != '\0') {
        ksnprintf(out, cap, "%s and %d more model%s", f->model, f->models - 1, f->models == 2 ? "" : "s");
    } else if (f->model[0] != '\0') {
        ksnprintf(out, cap, "%s", f->model);
    } else {
        ksnprintf(out, cap, "the API");
    }
}

static void save_key(const char *key)
{
    claude_config_t c;
    claude_config_load(&c);
    ksnprintf(c.key, sizeof(c.key), "%s", key);
    claude_config_save(&c);
}

/* -- making one --------------------------------------------------------------------------------- */

void connect_init(connect_t *s, int mode)
{
    memset(s, 0, sizeof(*s));
    tf_init(&s->key, 0, 250);
    s->key.secret = 1;
    s->mode       = mode;
    s->focus      = mode == CONNECT_PASTE;
    s->hover      = -1;
    claude_config_t c;
    char            from[64];
    /* A key file written from Windows since nyrf started: taken in now. */
    const int got = claude_key_import(from, sizeof(from));
    const int have = claude_config_load(&c);
    if (!have) {
        s->mode  = CONNECT_PASTE;
        s->focus = 1;
    }
    if (got > 0) {
        s->mode     = CONNECT_PASTE;
        s->imported = 1;
        announced   = 1; /* shown here already */
        check(s, c.key, "");
        ksnprintf(s->msg, sizeof(s->msg), "Found %s on the USB stick. Checking the key in it\xE2\x80\xA6", from);
    } else if (got < 0) {
        s->state = CS_BAD;
        ksnprintf(s->msg, sizeof(s->msg), "%s has no API key in it: a key starts sk-ant-. It was left as it is.", from);
    } else if (have && mode == CONNECT_ACCOUNT) {
        check(s, c.key, "Checking the key\xE2\x80\xA6");
    }
    s->cancel = have && got <= 0;
}

int connect_announce(void)
{
    if (announced || claude_key_imported()[0] == '\0') {
        return 0;
    }
    announced = 1;
    return 1;
}

void connect_free(connect_t *s)
{
    job_drop(s);
    tf_free(&s->key);
}

/* -- drawing ------------------------------------------------------------------------------------ */

/* s in lines no wider than w, broken at spaces, from baseline y, lh
 * apart; centred in w when centred. Drawn only when c is not NULL: the
 * lines it takes either way. */
static int wrap(canvas_t *c, face_t *f, int size, int x, int y, int w, int lh, uint32_t color, const char *s,
                int centred)
{
    int lines = 0;
    while (*s != '\0') {
        int n = text_fit(f, size, s, w);
        if (n <= 0) {
            n = 1;
        }
        if (s[n] != '\0') {
            int k = n;
            while (k > 0 && s[k] != ' ') {
                k--;
            }
            n = k > 0 ? k : n;
        }
        if (c != NULL) {
            char line[256];
            const int m = n < (int)sizeof(line) - 1 ? n : (int)sizeof(line) - 1;
            memcpy(line, s, (size_t)m);
            line[m] = '\0';
            if (centred) {
                text_draw_centered(c, f, size, x + w / 2, y + lines * lh, color, line);
            } else {
                text_draw(c, f, size, x, y + lines * lh, color, line);
            }
        }
        lines++;
        s += n;
        while (*s == ' ') {
            s++;
        }
    }
    return lines;
}

static void stroke(path_t *p, int x0, int y0, int x1, int y1, int32_t w)
{
    path_stroke(p, x0, y0, x1, y1, w);
}

/* Small line pictures, in white on a badge or in a colour: centred on
 * (cx, cy), in 24.8. */
static void glyph_key(canvas_t *c, int cx, int cy, uint32_t color, uint32_t bg)
{
    gfx_circle(c, FX(cx - 5), FX(cy), FX(5) + 96, color);
    gfx_circle(c, FX(cx - 5), FX(cy), FX(3), bg);
    path_t p;
    path_init(&p, segs, 512);
    stroke(&p, FX(cx), FX(cy), FX(cx + 9), FX(cy), 520);
    stroke(&p, FX(cx + 5), FX(cy), FX(cx + 5), FX(cy + 4), 480);
    stroke(&p, FX(cx + 8), FX(cy), FX(cx + 8), FX(cy + 5), 480);
    path_fill(c, &p, color);
}

static void glyph_stick(canvas_t *c, int cx, int cy, uint32_t color)
{
    gfx_rrect(c, cx - 9, cy - 5, 12, 10, 3, color);
    gfx_rrect_stroke(c, cx + 3, cy - 3, 7, 6, 1, color);
    gfx_fill(c, cx + 5, cy - 1, 1, 1, color);
    gfx_fill(c, cx + 7, cy - 1, 1, 1, color);
}

static void glyph_eye(canvas_t *c, int cx, int cy, uint32_t color, uint32_t bg, int slashed)
{
    path_t p;
    path_init(&p, segs, 512);
    path_move(&p, FX(cx - 9), FX(cy));
    path_quad(&p, FX(cx), FX(cy - 9), FX(cx + 9), FX(cy));
    path_quad(&p, FX(cx), FX(cy + 9), FX(cx - 9), FX(cy));
    path_close(&p);
    path_fill(c, &p, color);
    path_init(&p, segs, 512);
    path_move(&p, FX(cx - 7) + 64, FX(cy));
    path_quad(&p, FX(cx), FX(cy - 7) + 96, FX(cx + 7) - 64, FX(cy));
    path_quad(&p, FX(cx), FX(cy + 7) - 96, FX(cx - 7) + 64, FX(cy));
    path_close(&p);
    path_fill(c, &p, bg);
    gfx_circle(c, FX(cx), FX(cy), FX(2) + 128, color);
    if (slashed) {
        path_init(&p, segs, 512);
        stroke(&p, FX(cx - 7), FX(cy - 7), FX(cx + 7), FX(cy + 7), 700);
        path_fill(c, &p, bg);
        path_init(&p, segs, 512);
        stroke(&p, FX(cx - 7), FX(cy - 7), FX(cx + 7), FX(cy + 7), 360);
        path_fill(c, &p, color);
    }
}

static void glyph_check(canvas_t *c, int cx, int cy, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 512);
    stroke(&p, FX(cx - 4), FX(cy), FX(cx - 1), FX(cy + 3), 440);
    stroke(&p, FX(cx - 1), FX(cy + 3), FX(cx + 5), FX(cy - 4), 440);
    path_fill(c, &p, color);
}

static void glyph_cross(canvas_t *c, int cx, int cy, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 512);
    stroke(&p, FX(cx - 3), FX(cy - 3), FX(cx + 3), FX(cy + 3), 440);
    stroke(&p, FX(cx + 3), FX(cy - 3), FX(cx - 3), FX(cy + 3), 440);
    path_fill(c, &p, color);
}

/* Eight dots round a circle, the brightest turning: waiting. */
static void spinner(canvas_t *c, int cx, int cy, int r, uint32_t color)
{
    const int at = (int)((timer_now_ns() / 90000000) % 8);
    for (int k = 0; k < 8; k++) {
        const int     ang = k * 128;
        const int32_t x   = FX(cx) + (int32_t)((int64_t)FX(r) * gfx_cos(ang) / 16384);
        const int32_t y   = FX(cy) + (int32_t)((int64_t)FX(r) * gfx_sin(ang) / 16384);
        const int     age = (at - k + 8) % 8;
        gfx_circle(c, x, y, 300, gfx_rgba(color & 0xFFFFFF, (uint32_t)(255 - age * 28)));
    }
}

/* The state of the check, as a line with its mark: the lines it took. */
static int status_line(connect_t *s, canvas_t *c, int x, int y, int w)
{
    if (s->msg[0] == '\0') {
        return 0;
    }
    const uint32_t color = s->state == CS_OK ? GFX_RGB(UI_LEAF) : s->state == CS_BAD ? GFX_RGB(UI_EMBER)
                           : s->state == CS_UNCHECKED ? GFX_RGB(UI_AMBER) : GFX_RGB(UI_TEXT2);
    if (c != NULL) {
        if (s->state == CS_CHECKING) {
            spinner(c, x + 7, y - 4, 5, GFX_RGB(UI_TEXT2));
        } else if (s->state == CS_OK) {
            gfx_circle(c, FX(x + 7), FX(y - 4), FX(7), color);
            glyph_check(c, x + 7, y - 4, GFX_RGB(0xFFFFFF));
        } else if (s->state == CS_BAD) {
            gfx_circle(c, FX(x + 7), FX(y - 4), FX(7), color);
            glyph_cross(c, x + 7, y - 4, GFX_RGB(0xFFFFFF));
        } else if (s->state == CS_UNCHECKED) {
            gfx_circle(c, FX(x + 7), FX(y - 4), FX(7), color);
            gfx_fill(c, x + 6, y - 9, 2, 6, GFX_RGB(0x1c1c1e));
            gfx_fill(c, x + 6, y - 1, 2, 2, GFX_RGB(0x1c1c1e));
        }
    }
    return wrap(c, face_regular, 12, x + 22, y, w - 22, 17, s->state == CS_CHECKING ? GFX_RGB(UI_TEXT2) : color,
                s->msg, 0);
}

static void badge(canvas_t *c, int x, int y, uint32_t color)
{
    gfx_rrect(c, x, y, BADGE, BADGE, 8, GFX_RGB(color));
}

static int button_w(const char *label)
{
    return text_width(face_bold, 13, label) + 32;
}

/* A button that says what it does in red: Disconnect. */
static void danger_button(canvas_t *c, rect_t r, const char *label, int hover)
{
    gfx_rrect(c, r.x, r.y, r.w, r.h, 8, GFX_RGB(hover ? UI_HOVER : UI_RAISED));
    gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 8, gfx_rgba(UI_INK, 22));
    text_metrics_t m;
    text_metrics(face_bold, 13, &m);
    text_draw_centered(c, face_bold, 13, r.x + r.w / 2, r.y + (r.h + m.cap) / 2, GFX_RGB(UI_EMBER), label);
}

static void group_box(canvas_t *c, int x, int y, int w, int h)
{
    gfx_rrect(c, x, y, w, h, 10, gfx_rgba(UI_INK, 9));
    gfx_rrect_stroke(c, x, y, w, h, 10, gfx_rgba(UI_INK, 16));
}

static void separator(canvas_t *c, int x, int y, int w)
{
    gfx_fill(c, x, y, w, 1, gfx_rgba(UI_INK, 18));
}

/* The heading: Claude's icon, a title, a line under it. The height. */
static int heading(canvas_t *c, rect_t r, const char *title, const char *sub, uint32_t sub_color, int dot)
{
    int y = r.y + 24;
    if (c != NULL) {
        icon_draw(c, ICON_CLAUDE, r.x + (r.w - 52) / 2, y, 52);
        text_draw_centered(c, face_bold, 19, r.x + r.w / 2, y + 52 + 30, GFX_RGB(UI_TEXT), title);
    }
    y += 52 + 30 + 24;
    if (dot && c != NULL) {
        const int tw = text_width(face_regular, 13, sub);
        const int x  = r.x + (r.w - tw - 14) / 2;
        gfx_circle(c, FX(x + 4), FX(y - 4), FX(4), sub_color);
        text_draw(c, face_regular, 13, x + 14, y, GFX_RGB(UI_TEXT2), sub);
        return y + 8 - r.y;
    }
    const int n = wrap(c, face_regular, 13, r.x + PAD, y, r.w - 2 * PAD, 19, sub_color, sub, 1);
    return y + (n - 1) * 19 + 8 - r.y;
}

/* The three ways in. Drawn when c is not NULL; the height either way. */
static int paste_sheet(connect_t *s, canvas_t *c, rect_t r, int focused)
{
    const int x = r.x + PAD, w = r.w - 2 * PAD;
    int       y = r.y + heading(c, r, "Connect your Anthropic account",
                                "Claude works in nyrf through Anthropic's API, with a key from your account. "
                                "Bring one in any of these ways:",
                                GFX_RGB(UI_TEXT2), 0) + 10;
    const int top = y;
    const int tx = x + 16 + BADGE + 14, tw = x + w - 16 - tx;
    /* 1: paste it. */
    y += 16;
    const int r1 = y;
    y += 15;
    if (c != NULL) {
        text_draw(c, face_bold, 13, tx, y, GFX_RGB(UI_TEXT), "Paste an API key");
    }
    y += 19;
    y += 17 * wrap(c, face_regular, 12, tx, y, tw, 17, GFX_RGB(UI_TEXT2), "It starts sk-ant-. Ctrl+V pastes.", 0);
    y += 2;
    const int    cw = button_w("Connect");
    const rect_t fr = rect_make(tx, y, tw - cw - 8, 34);
    const rect_t eye = rect_make(fr.x + fr.w - 34, fr.y, 34, fr.h);
    const rect_t cb = rect_make(fr.x + fr.w + 8, y, cw, 34);
    s->hit[R_FIELD]   = fr;
    s->hit[R_EYE]     = eye;
    s->hit[R_CONNECT] = cb;
    if (c != NULL) {
        badge(c, x + 16, r1, ui_accent);
        glyph_key(c, x + 16 + BADGE / 2 - 1, r1 + BADGE / 2, GFX_RGB(0xFFFFFF), GFX_RGB(ui_accent));
        gfx_rrect(c, fr.x, fr.y, fr.w, fr.h, 8, GFX_RGB(UI_FIELD));
        gfx_rrect_stroke(c, fr.x, fr.y, fr.w, fr.h, 8, s->focus ? GFX_RGB(ui_accent) : gfx_rgba(UI_INK, 30));
        tf_draw(c, &s->key, rect_make(fr.x + 10, fr.y, fr.w - 10 - eye.w, fr.h), "sk-ant-api03-\xE2\x80\xA6",
                s->focus && focused);
        glyph_eye(c, eye.x + eye.w / 2, eye.y + eye.h / 2, GFX_RGB(s->hover == R_EYE ? UI_TEXT : UI_TEXT3),
                  GFX_RGB(UI_FIELD), !s->key.secret);
        ui_button(c, cb, s->state == CS_CHECKING ? "Checking" : "Connect", 1, s->hover == R_CONNECT);
    }
    y += 34 + 10;
    if (s->msg[0] != '\0') {
        y += 14;
        y += 17 * status_line(s, c, tx, y, tw) - 6;
    }
    y += 14;
    if (c != NULL) {
        separator(c, tx, y, x + w - tx);
    }
    /* 2: on the USB stick. */
    const int r2 = y + 16;
    y        = r2 + 15;
    if (c != NULL) {
        badge(c, x + 16, r2, 0x8e8e93);
        glyph_stick(c, x + 16 + BADGE / 2, r2 + BADGE / 2, GFX_RGB(0xFFFFFF));
        text_draw(c, face_bold, 13, tx, y, GFX_RGB(UI_TEXT), "Or bring it on the USB stick");
    }
    y += 19;
    y += 17 * wrap(c, face_regular, 12, tx, y, tw, 17, GFX_RGB(UI_TEXT2),
                   "In Windows, save the key as " CLAUDE_KEY_FILE " on the nyrf-home drive. nyrf takes it in as it "
                   "starts, then deletes the file.",
                   0);
    y += 2;
    if (c != NULL) {
        separator(c, tx, y, x + w - tx);
    }
    /* 3: make one. */
    const int r3 = y + 16;
    y            = r3 + 15;
    const int    ww = button_w("Open in Web");
    const rect_t wb = rect_make(x + w - 16 - ww, r3 + 2, ww, 30);
    s->hit[R_WEB]   = wb;
    if (c != NULL) {
        icon_draw(c, ICON_WEB, x + 16, r3, BADGE);
        text_draw(c, face_bold, 13, tx, y, GFX_RGB(UI_TEXT), "No key yet?");
        ui_button(c, wb, "Open in Web", 0, s->hover == R_WEB);
    }
    y += 19;
    y += 17 * wrap(c, face_regular, 12, tx, y, wb.x - 10 - tx, 17, GFX_RGB(UI_TEXT2), "Make one at " KEYS_SHOWN, 0);
    y += 8;
    if (c != NULL) {
        group_box(c, x, top, w, y - top);
    }
    y += 22;
    y += 16 * wrap(c, face_regular, 11, x, y, w, 16, GFX_RGB(UI_TEXT3),
                   "Claude Pro and Max plans sign in only in Anthropic's own apps, so nyrf connects with an API key, "
                   "billed by use in the Console. It is kept in ~/.config/claude/config.",
                   1);
    if (s->cancel) {
        const int    bw = button_w("Cancel");
        const rect_t b  = rect_make(x + w - bw, y, bw, 32);
        s->hit[R_CANCEL] = b;
        if (c != NULL) {
            ui_button(c, b, "Cancel", 0, s->hover == R_CANCEL);
        }
        y += 32 + 6;
    } else {
        s->hit[R_CANCEL] = rect_make(0, 0, 0, 0);
    }
    return y + 14 - r.y;
}

/* A line of the account's: what, and its value at the right. */
static void row(canvas_t *c, int x, int y, int w, const char *label, const char *value, uint32_t color)
{
    text_draw(c, face_regular, 13, x + 16, y + 27, GFX_RGB(UI_TEXT), label);
    const int lw = text_width(face_regular, 13, label);
    const int vw = text_width(face_regular, 13, value);
    const int max = w - 32 - lw - 16;
    text_draw_ex(c, face_regular, 13, x + w - 16 - (vw < max ? vw : max), y + 27, color, value, 0, max);
}

static int account_sheet(connect_t *s, canvas_t *c, rect_t r)
{
    const int x = r.x + PAD, w = r.w - 2 * PAD;
    claude_config_t cfg;
    claude_config_load(&cfg);
    const char    *sub   = s->state == CS_BAD ? "The key was refused" : s->state == CS_OK ? "Connected"
                           : s->state == CS_CHECKING ? "Connected \xC2\xB7 checking\xE2\x80\xA6" : "Connected";
    const uint32_t color = s->state == CS_BAD ? GFX_RGB(UI_EMBER) : s->state == CS_OK ? GFX_RGB(UI_LEAF)
                           : GFX_RGB(UI_AMBER);
    int y = r.y + heading(c, r, "Anthropic account", sub, color, 1) + 16;
    char key[48], org[80], models[120], from[96];
    const size_t n = strlen(cfg.key);
    ksnprintf(key, sizeof(key), "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2 %s", n >= 4 ? cfg.key + n - 4 : "");
    if (s->state == CS_OK) {
        ksnprintf(org, sizeof(org), "%s", s->found.org[0] != '\0' ? s->found.org : "yours");
        found_line(&s->found, models, sizeof(models));
    } else if (s->state == CS_CHECKING) {
        ksnprintf(org, sizeof(org), "\xE2\x80\xA6");
        ksnprintf(models, sizeof(models), "\xE2\x80\xA6");
    } else {
        ksnprintf(org, sizeof(org), "not known yet");
        ksnprintf(models, sizeof(models), "not checked");
    }
    const char *imp = claude_key_imported();
    if (imp[0] != '\0') {
        ksnprintf(from, sizeof(from), "%s, on the USB stick", imp);
    } else {
        ksnprintf(from, sizeof(from), "~/.config/claude/config");
    }
    const int rows = 4, rh = 42;
    if (c != NULL) {
        group_box(c, x, y, w, rows * rh);
        row(c, x, y, w, "API key", key, GFX_RGB(UI_TEXT2));
        separator(c, x + 16, y + rh, w - 16);
        row(c, x, y + rh, w, "Organisation", org, GFX_RGB(UI_TEXT2));
        separator(c, x + 16, y + 2 * rh, w - 16);
        row(c, x, y + 2 * rh, w, "Reaches", models, GFX_RGB(UI_TEXT2));
        separator(c, x + 16, y + 3 * rh, w - 16);
        row(c, x, y + 3 * rh, w, imp[0] != '\0' ? "Came from" : "Kept in", from, GFX_RGB(UI_TEXT2));
    }
    y += rows * rh + 12;
    if (s->state == CS_BAD || s->state == CS_UNCHECKED) {
        y += 14;
        y += 17 * status_line(s, c, x, y, w) - 6;
        y += 8;
    }
    y += 8;
    const int    dw = button_w("Disconnect"), pw = button_w("Replace key"), ow = button_w("Done");
    const rect_t db = rect_make(x, y, dw, 32);
    const rect_t ob = rect_make(x + w - ow, y, ow, 32);
    const rect_t pb = rect_make(ob.x - 8 - pw, y, pw, 32);
    s->hit[R_DISCONNECT] = db;
    s->hit[R_REPLACE]    = pb;
    s->hit[R_DONE]       = ob;
    if (c != NULL) {
        danger_button(c, db, "Disconnect", s->hover == R_DISCONNECT);
        ui_button(c, pb, "Replace key", 0, s->hover == R_REPLACE);
        ui_button(c, ob, "Done", 1, s->hover == R_DONE);
    }
    return y + 32 + PAD - r.y;
}

static int connect_height(connect_t *s, int w)
{
    /* Measured as it would be drawn: the controls' places, which the
     * mouse goes by, are kept as they were drawn last. */
    rect_t keep[R_COUNT];
    memcpy(keep, s->hit, sizeof(keep));
    const rect_t r = rect_make(0, 0, w, 0);
    const int    h = s->mode == CONNECT_ACCOUNT ? account_sheet(s, NULL, r) : paste_sheet(s, NULL, r, 0);
    memcpy(s->hit, keep, sizeof(keep));
    return h;
}

rect_t connect_place(connect_t *s, rect_t area)
{
    const int w = area.w - 32 < SHEET_W ? area.w - 32 : SHEET_W;
    const int h = connect_height(s, w);
    /* Placed by its height without the check's line, so that the line
     * coming and going grows the sheet downwards, not both ways. */
    const char first = s->msg[0];
    s->msg[0]        = '\0';
    const int bare   = connect_height(s, w);
    s->msg[0]        = first;
    const int y      = area.y + (area.h - bare) / 2 - 20;
    return rect_make(area.x + (area.w - w) / 2, y > area.y + 16 ? y : area.y + 16, w, h);
}

void connect_draw(connect_t *s, canvas_t *c, rect_t r, int focused)
{
    ui_card(c, r);
    for (int k = 0; k < R_COUNT; k++) {
        s->hit[k] = rect_make(0, 0, 0, 0);
    }
    if (s->mode == CONNECT_ACCOUNT) {
        account_sheet(s, c, r);
    } else {
        paste_sheet(s, c, r, focused);
    }
}

/* -- doing -------------------------------------------------------------------------------------- */

static void connect_now(connect_t *s)
{
    const char *key = tf_text(&s->key);
    while (*key == ' ') {
        key++;
    }
    char k[256];
    ksnprintf(k, sizeof(k), "%s", key);
    for (int n = (int)strlen(k); n > 0 && (k[n - 1] == ' ' || k[n - 1] == '\n' || k[n - 1] == '\r'); n--) {
        k[n - 1] = '\0';
    }
    if (s->job != NULL) {
        return;
    }
    if (k[0] == '\0') {
        s->state = CS_BAD;
        ksnprintf(s->msg, sizeof(s->msg), "Paste the key first: Ctrl+V, or the middle mouse button.");
        return;
    }
    if (!claude_key_plausible(k)) {
        s->state = CS_BAD;
        ksnprintf(s->msg, sizeof(s->msg), "That does not look like an API key: they start sk-ant- and have no spaces.");
        return;
    }
    tf_set(&s->key, k);
    check(s, k, "Asking Anthropic's API about this key\xE2\x80\xA6");
}

static int hit(const connect_t *s, int x, int y)
{
    for (int k = 0; k < R_COUNT; k++) {
        if (s->hit[k].w > 0 && rect_contains(s->hit[k], x, y)) {
            return k;
        }
    }
    return -1;
}

static rect_t text_rect(const connect_t *s)
{
    const rect_t f = s->hit[R_FIELD];
    return rect_make(f.x + 10, f.y, f.w - 10 - s->hit[R_EYE].w, f.h);
}

int connect_event(connect_t *s, rect_t r, const gui_event_t *e)
{
    (void)r;
    switch (e->type) {
    case GUI_MOUSE_DOWN: {
        const int k = hit(s, e->x, e->y);
        if (k == R_EYE) {
            s->key.secret = !s->key.secret;
        } else if (k == R_FIELD) {
            s->focus = 1;
            tf_mouse(&s->key, text_rect(s), e);
        } else if (k == R_CONNECT) {
            connect_now(s);
        } else if (k == R_WEB) {
            web_open_url(KEYS_URL);
        } else if (k == R_CANCEL || k == R_DONE) {
            return CONNECT_CLOSE;
        } else if (k == R_REPLACE) {
            s->mode   = CONNECT_PASTE;
            s->cancel = 1;
            s->focus  = 1;
            s->state  = CS_NONE;
            s->msg[0] = '\0';
            job_drop(s);
            tf_set(&s->key, "");
        } else if (k == R_DISCONNECT) {
            job_drop(s);
            save_key("");
            s->mode   = CONNECT_PASTE;
            s->cancel = 0;
            s->focus  = 1;
            s->state  = CS_NONE;
            ksnprintf(s->msg, sizeof(s->msg), "Disconnected: the key is gone from this computer.");
            tf_set(&s->key, "");
            return CONNECT_OUT;
        }
        return CONNECT_NONE;
    }
    case GUI_MOUSE_MOVE: {
        if (s->key.drag) {
            tf_mouse(&s->key, text_rect(s), e);
            return CONNECT_NONE;
        }
        const int k = hit(s, e->x, e->y);
        s->hover    = k;
        gui_set_cursor(k == R_FIELD ? CURSOR_TEXT : CURSOR_ARROW);
        return CONNECT_NONE;
    }
    case GUI_MOUSE_UP:
        tf_mouse(&s->key, text_rect(s), e);
        s->key.drag = 0;
        return CONNECT_NONE;
    case GUI_KEY: {
        if (s->mode == CONNECT_ACCOUNT) {
            return e->key == 0x1B || e->key == '\n' ? CONNECT_CLOSE : CONNECT_NONE;
        }
        const int t = tf_key(&s->key, e);
        if (t == TF_ENTER) {
            connect_now(s);
        } else if (t == TF_ESCAPE && s->cancel) {
            return CONNECT_CLOSE;
        } else if (t == TF_CHANGED && s->state == CS_BAD) {
            s->state  = CS_NONE;
            s->msg[0] = '\0';
        }
        return CONNECT_NONE;
    }
    case GUI_LEAVE: s->hover = -1; return CONNECT_NONE;
    default: return CONNECT_NONE;
    }
}

int connect_tick(connect_t *s)
{
    connect_job_t *j = s->job;
    if (j == NULL) {
        return CONNECT_NONE;
    }
    if (!j->done) {
        return CONNECT_REDRAW; /* the spinner turns */
    }
    s->job = NULL;
    int out = CONNECT_REDRAW;
    if (j->e == 0) {
        s->found = j->r;
        s->state = CS_OK;
        char what[120];
        found_line(&j->r, what, sizeof(what));
        ksnprintf(s->msg, sizeof(s->msg), "Connected. The key reaches %s.", what);
        if (s->mode == CONNECT_PASTE) {
            save_key(j->key);
            tf_set(&s->key, "");
            out = CONNECT_DONE;
        }
    } else if (j->r.status == 0) {
        /* Nothing answered: kept, since it may well be right. */
        s->state = CS_UNCHECKED;
        net_info_t ni;
        net_info(&ni);
        ksnprintf(s->msg, sizeof(s->msg), "Saved, but not checked: %s. It is used once the network is up.",
                  !ni.up ? "there is no network yet" : j->r.error);
        if (s->mode == CONNECT_PASTE) {
            save_key(j->key);
            tf_set(&s->key, "");
            out = CONNECT_DONE;
        }
    } else {
        s->state = CS_BAD;
        if (s->imported && j->r.status == 401) {
            /* Refused: not kept, so it is not tried again and again. */
            save_key("");
            s->cancel = 0;
        }
        s->imported = 0;
        ksnprintf(s->msg, sizeof(s->msg), "%s %s",
                  j->r.status == 401   ? "Anthropic did not accept this key. Check it was copied whole. It said:"
                  : j->r.status == 403 ? "The key may not use the API. It said:"
                                       : "The API said:",
                  j->r.error);
    }
    kfree(j);
    return out;
}
