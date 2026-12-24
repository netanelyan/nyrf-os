/* Find and replace in the editor: VS Code's find widget, at the top right
 * of the editor in front.
 *
 * Every match in the document is found again whenever the text or the
 * query changes (the text's version says which), line by line through
 * the regular expression machine - plain text and whole words are
 * patterns too, escaped - and kept as offsets, sorted, so that drawing
 * finds a row's matches by bisection and the scrollbar can mark them all.
 * As the query is typed the selection moves to the first match from
 * where the search began; Enter and F3 go on to the next. Replacing one
 * replaces the selected match and moves to the next; replacing all is one
 * edit, undone at once, with $1 and the rest filled in for expressions and
 * the case of what was found kept if asked. */

#include "code.h"

#define MATCH_MAX 20000
#define FIND_W    430

static uint32_t searched_from; /* where the selection was when the query started */

static find_t *F(void)
{
    return &C->find;
}

static void clear_matches(void)
{
    F()->nmatch  = 0;
    F()->count   = 0;
    F()->current = 0;
}

static int add_match(uint32_t a, uint32_t b)
{
    find_t *f = F();
    if (f->nmatch >= MATCH_MAX) {
        return 0;
    }
    if (f->nmatch == f->capmatch) {
        const int nc = f->capmatch ? f->capmatch * 2 : 256;
        uint32_t *s  = kmalloc((size_t)nc * sizeof(uint32_t));
        uint32_t *e  = kmalloc((size_t)nc * sizeof(uint32_t));
        if (s == NULL || e == NULL) {
            kfree(s);
            kfree(e);
            return 0;
        }
        memcpy(s, f->starts, (size_t)f->nmatch * sizeof(uint32_t));
        memcpy(e, f->ends, (size_t)f->nmatch * sizeof(uint32_t));
        kfree(f->starts);
        kfree(f->ends);
        f->starts   = s;
        f->ends     = e;
        f->capmatch = nc;
    }
    f->starts[f->nmatch] = a;
    f->ends[f->nmatch]   = b;
    f->nmatch++;
    return 1;
}

/* The matches again, if the text or the query changed. */
static void update(void)
{
    find_t *f = F();
    view_t *v = f->view;
    if (v == NULL || v->kind != VIEW_TEXT) {
        clear_matches();
        return;
    }
    const uint32_t key = v->doc->b.version ^ 0x5a5a0000u;
    if (f->version == key && f->version != 0) {
        return;
    }
    f->version = key;
    clear_matches();
    rx_free(f->rx);
    f->rx       = NULL;
    f->error[0] = '\0';
    if (f->q.n == 0) {
        return;
    }
    char err[64];
    f->rx = rx_compile(f->q.s, (f->icase ? RX_ICASE : 0) | (f->word ? RX_WORD : 0) | (f->regex ? 0 : RX_LIT), err,
                       sizeof(err));
    if (f->rx == NULL) {
        ksnprintf(f->error, sizeof(f->error), "%s", err);
        return;
    }
    buf_t *b = &v->doc->b;
    for (int line = 0; line < b->nlines; line++) {
        int         n;
        const char *s    = buf_line(b, line, &n);
        const uint32_t ls = buf_line_start(b, line);
        int         from = 0;
        int         ms, me;
        while (from <= n && rx_search(f->rx, s, n, from, &ms, &me)) {
            if (!add_match(ls + (uint32_t)ms, ls + (uint32_t)me)) {
                line = b->nlines;
                break;
            }
            from = me > ms ? me : ms + 1;
        }
    }
    f->count = f->nmatch;
}

/* Which match the selection is, 1-based, or 0. */
static void locate(void)
{
    find_t *f = F();
    f->current = 0;
    if (f->view == NULL) {
        return;
    }
    const sel_t *p = &f->view->sel[f->view->primary];
    for (int i = 0; i < f->nmatch; i++) {
        if (f->starts[i] == sel_min(p) && f->ends[i] == sel_max(p)) {
            f->current = i + 1;
            return;
        }
    }
}

static void select_match(int i)
{
    find_t *f = F();
    if (i < 0 || i >= f->nmatch || f->view == NULL) {
        return;
    }
    view_t *v = f->view;
    view_select(v, f->starts[i], f->ends[i]);
    view_reveal(v, 1);
    f->current = i + 1;
}

void find_go(int back)
{
    find_t *f = F();
    if (!f->open) {
        /* F3 with the widget closed: search for the selection again */
        f->view = code_view();
        if (f->view == NULL || f->q.n == 0) {
            return;
        }
        f->open = 1;
    }
    update();
    if (f->nmatch == 0) {
        return;
    }
    const sel_t   *p   = &f->view->sel[f->view->primary];
    const uint32_t at  = back ? sel_min(p) : sel_max(p);
    int            pick = -1;
    if (!back) {
        for (int i = 0; i < f->nmatch; i++) {
            if (f->starts[i] >= at && !(f->starts[i] == sel_min(p) && f->ends[i] == sel_max(p) && f->starts[i] == at)) {
                pick = i;
                break;
            }
        }
        pick = pick < 0 ? 0 : pick;
    } else {
        for (int i = f->nmatch - 1; i >= 0; i--) {
            if (f->starts[i] < at) {
                pick = i;
                break;
            }
        }
        pick = pick < 0 ? f->nmatch - 1 : pick;
    }
    select_match(pick);
}

static void live(void)
{
    find_t *f = F();
    f->version = 0;
    update();
    if (f->nmatch == 0 || f->view == NULL) {
        return;
    }
    for (int i = 0; i < f->nmatch; i++) {
        if (f->starts[i] >= searched_from) {
            select_match(i);
            return;
        }
    }
    select_match(0);
}

void find_open(int replace)
{
    find_t *f = F();
    view_t *v = code_view();
    if (v == NULL || v->kind != VIEW_TEXT) {
        return;
    }
    f->view = v;
    f->open = 1;
    if (replace) {
        f->replace = 1;
    }
    /* What to look for: the selection on one line, or the word under the cursor. */
    const sel_t *p  = &v->sel[v->primary];
    uint32_t     a  = sel_min(p), b = sel_max(p);
    if (a == b) {
        view_word_at(v, p->h, &a, &b);
    }
    if (b > a && b - a < 190 && buf_line_of(&v->doc->b, a) == buf_line_of(&v->doc->b, b)) {
        char q[200];
        buf_copy(&v->doc->b, a, b - a, q);
        q[b - a] = '\0';
        field_set(&f->q, q);
    }
    f->q.anchor   = 0;
    f->q.cur      = f->q.n;
    f->focus_r    = replace && f->q.n > 0;
    searched_from = sel_min(p);
    f->version    = 0;
    update();
    locate();
    code_focus(F_FIND);
}

static void close_find(void)
{
    F()->open = 0;
    code_focus(F_EDITOR);
}

/* The replacement for a match: expanded, and in its case if asked. */
static int replacement(const char *found, int fn, char *out, int cap)
{
    find_t   *f = F();
    int       n;
    if (f->regex && f->rx != NULL) {
        /* the match again, alone, for its groups */
        int ms, me;
        if (rx_search(f->rx, found, fn, 0, &ms, &me)) {
            n = rx_expand(f->rx, found, f->r.s, out, cap);
        } else {
            n = ksnprintf(out, (size_t)cap, "%s", f->r.s);
        }
    } else {
        n = ksnprintf(out, (size_t)cap, "%s", f->r.s);
    }
    if (f->preserve && fn > 0 && n > 0) {
        int upper = 1, lower = 1;
        for (int i = 0; i < fn; i++) {
            upper &= !(found[i] >= 'a' && found[i] <= 'z');
            lower &= !(found[i] >= 'A' && found[i] <= 'Z');
        }
        if (upper && !lower) {
            for (int i = 0; i < n; i++) {
                out[i] = out[i] >= 'a' && out[i] <= 'z' ? (char)(out[i] - 32) : out[i];
            }
        } else if (found[0] >= 'A' && found[0] <= 'Z' && out[0] >= 'a' && out[0] <= 'z') {
            out[0] = (char)(out[0] - 32);
        }
    }
    return n < cap ? n : cap - 1;
}

static void replace_one(void)
{
    find_t *f = F();
    update();
    locate();
    if (f->current == 0) {
        find_go(0);
        return;
    }
    view_t        *v = f->view;
    const uint32_t a = f->starts[f->current - 1], b = f->ends[f->current - 1];
    char           found[1024], rep[1024];
    const int      fn = (int)(b - a < sizeof(found) ? b - a : sizeof(found) - 1);
    buf_copy(&v->doc->b, a, (uint32_t)fn, found);
    const int rn = replacement(found, fn, rep, sizeof(rep));
    doc_begin(v->doc, EK_OTHER, v);
    doc_replace(v->doc, a, b - a, rep, (uint32_t)rn);
    doc_end(v->doc, v);
    view_select(v, a + (uint32_t)rn, a + (uint32_t)rn);
    f->version = 0;
    find_go(0);
}

static void replace_all(void)
{
    find_t *f = F();
    update();
    if (f->nmatch == 0 || f->view == NULL) {
        return;
    }
    view_t   *v = f->view;
    const int n = f->nmatch;
    doc_begin(v->doc, EK_OTHER, v);
    for (int i = n - 1; i >= 0; i--) {
        const uint32_t a = f->starts[i], b = f->ends[i];
        char           found[1024], rep[1024];
        const int      fn = (int)(b - a < sizeof(found) ? b - a : sizeof(found) - 1);
        buf_copy(&v->doc->b, a, (uint32_t)fn, found);
        const int rn = replacement(found, fn, rep, sizeof(rep));
        doc_replace(v->doc, a, b - a, rep, (uint32_t)rn);
    }
    doc_end(v->doc, v);
    f->version = 0;
    code_toast(SEV_INFO, "Replaced %d occurrence%s of '%s'", n, n == 1 ? "" : "s", f->q.s);
}

int find_key(const gui_event_t *e)
{
    find_t   *f     = F();
    const int shift = (e->mods & MOD_SHIFT) != 0, ctrl = (e->mods & MOD_CTRL) != 0, alt = (e->mods & MOD_ALT) != 0;
    if (!f->open) {
        code_focus(F_EDITOR);
        return 0;
    }
    if (f->view != code_view()) {
        f->view    = code_view();
        f->version = 0;
    }
    if (e->key == 0x1B) {
        close_find();
        return 1;
    }
    if (alt && (e->key == 'c' || e->key == 'C')) {
        f->icase = !f->icase, f->version = 0, live();
        return 1;
    }
    if (alt && (e->key == 'w' || e->key == 'W')) {
        f->word = !f->word, f->version = 0, live();
        return 1;
    }
    if (alt && (e->key == 'r' || e->key == 'R')) {
        f->regex = !f->regex, f->version = 0, live();
        return 1;
    }
    if (alt && (e->key == 'p' || e->key == 'P')) {
        f->preserve = !f->preserve;
        return 1;
    }
    if (e->key == '\t' || e->key == KEY_SHIFT_TAB) {
        if (f->replace) {
            f->focus_r = !f->focus_r;
        }
        return 1;
    }
    if (e->key == '\n') {
        if (f->focus_r) {
            if (ctrl) {
                replace_all();
            } else {
                replace_one();
            }
        } else {
            find_go(shift);
        }
        return 1;
    }
    if (e->key == KEY_F1 + 2) {
        find_go(shift);
        return 1;
    }
    field_t  *fld = f->focus_r ? &f->r : &f->q;
    const int n0  = fld->n;
    char      before[200];
    memcpy(before, fld->s, (size_t)fld->n + 1);
    if (!field_key(fld, e)) {
        return 0;
    }
    if (!f->focus_r && (fld->n != n0 || strcmp(before, fld->s) != 0)) {
        live();
    }
    return 1;
}

/* -- drawing --------------------------------------------------------------------------------------- */

static rect_t widget_rect(view_t *v)
{
    const int h = F()->replace ? 66 : 36;
    const int w = FIND_W < v->area.w - 40 ? FIND_W : v->area.w - 40;
    return rect_make(v->area.x + v->area.w - w - 28, v->area.y, w, h);
}

static void toggle(canvas_t *c, int x, int y, uint32_t ic, int on, int id)
{
    const rect_t r = rect_make(x, y, 22, 20);
    if (on) {
        gfx_rrect(c, r.x, r.y, r.w, r.h, 3, gfx_rgba(T->accent, 90));
        gfx_rrect_stroke(c, r.x, r.y, r.w, r.h, 3, GFX_RGB(T->accent));
    } else if (hit_hover(H_FIND_TOGGLE, id, 0)) {
        gfx_rrect(c, r.x, r.y, r.w, r.h, 3, gfx_rgba(T->fg, 30));
    }
    icon(c, ic, r.x + 11, r.y + 10, 16, GFX_RGB(T->fg));
    hit_add(r, H_FIND_TOGGLE, id, 0, CURSOR_ARROW);
}

static void button(canvas_t *c, int x, int y, uint32_t ic, int id, int enabled)
{
    const rect_t r = rect_make(x, y, 22, 22);
    if (enabled && hit_hover(H_FIND_BUTTON, id, 0)) {
        gfx_rrect(c, r.x, r.y, r.w, r.h, 4, gfx_rgba(T->fg, 30));
    }
    icon(c, ic, r.x + 11, r.y + 11, 16, enabled ? GFX_RGB(T->fg) : gfx_rgba(T->fg, 90));
    hit_add(r, H_FIND_BUTTON, id, 0, CURSOR_ARROW);
}

void find_draw(canvas_t *c, view_t *v)
{
    find_t *f = F();
    if (!f->open || v == NULL || v->kind != VIEW_TEXT) {
        return;
    }
    if (f->view != v) {
        f->view    = v;
        f->version = 0;
    }
    update();
    locate();
    const rect_t r = widget_rect(v);
    code_widget_box(c, r);
    hit_add(r, H_FIND_BUTTON, -1, 0, CURSOR_ARROW);
    /* The chevron that opens the replace row. */
    const rect_t ch = rect_make(r.x + 3, r.y + 4, 16, r.h - 8);
    if (hit_hover(H_FIND_BUTTON, 9, 0)) {
        gfx_rrect(c, ch.x, ch.y, ch.w, ch.h, 3, gfx_rgba(T->fg, 30));
    }
    icon(c, f->replace ? IC_CHEVRON_D : IC_CHEVRON_R, ch.x + 8, ch.y + ch.h / 2, 16, GFX_RGB(T->fg));
    hit_add(ch, H_FIND_BUTTON, 9, 0, CURSOR_ARROW);
    const int fx = r.x + 22, fw = r.w - 22 - 136;
    const rect_t qr = rect_make(fx, r.y + 5, fw, 26);
    field_draw(&f->q, c, qr, C->focus == F_FIND && !f->focus_r);
    hit_add(qr, H_FIND_FIELD, 0, 0, CURSOR_TEXT);
    toggle(c, qr.x + qr.w - 72, qr.y + 3, IC_CASE, !f->icase, 0);
    toggle(c, qr.x + qr.w - 48, qr.y + 3, IC_WORD, f->word, 1);
    toggle(c, qr.x + qr.w - 24, qr.y + 3, IC_REGEX, f->regex, 2);
    char count[48];
    uint32_t color = T->fg;
    if (f->error[0] != '\0') {
        ksnprintf(count, sizeof(count), "Invalid");
        color = T->error;
    } else if (f->q.n > 0 && f->nmatch == 0) {
        ksnprintf(count, sizeof(count), "No results");
        color = T->error;
    } else if (f->nmatch > 0 && f->current > 0) {
        ksnprintf(count, sizeof(count), "%d of %d%s", f->current, f->nmatch, f->nmatch >= MATCH_MAX ? "+" : "");
    } else if (f->nmatch > 0) {
        ksnprintf(count, sizeof(count), "? of %d", f->nmatch);
    } else {
        ksnprintf(count, sizeof(count), "No results");
        color = T->fg2;
    }
    text_draw_ex(c, face_regular, 12, qr.x + qr.w + 6, ui_baseline(qr.y, qr.h), GFX_RGB(color), count, 0, 66);
    const int bx = r.x + r.w - 66;
    button(c, bx - 4, qr.y + 2, IC_ARROW_UP, 0, f->nmatch > 0);
    button(c, bx + 18, qr.y + 2, IC_ARROW_DOWN, 1, f->nmatch > 0);
    button(c, bx + 40, qr.y + 2, IC_CLOSE, 2, 1);
    if (f->replace) {
        const rect_t rr = rect_make(fx, r.y + 35, fw, 26);
        field_draw(&f->r, c, rr, C->focus == F_FIND && f->focus_r);
        hit_add(rr, H_FIND_FIELD, 1, 0, CURSOR_TEXT);
        toggle(c, rr.x + rr.w - 24, rr.y + 3, IC_PRESERVE, f->preserve, 3);
        button(c, rr.x + rr.w + 6, rr.y + 2, IC_REPLACE, 3, f->nmatch > 0);
        button(c, rr.x + rr.w + 30, rr.y + 2, IC_REPLACE_ALL, 4, f->nmatch > 0);
    }
    if (f->q.placeholder == NULL) {
        f->q.placeholder = "Find";
        f->r.placeholder = "Replace";
    }
}

void find_mouse(const gui_event_t *e, int id, int a)
{
    find_t *f = F();
    view_t *v = f->view;
    if (v == NULL) {
        return;
    }
    const rect_t r  = widget_rect(v);
    const int    fx = r.x + 22, fw = r.w - 22 - 136;
    if (id == H_FIND_FIELD) {
        f->focus_r = a == 1;
        field_click(a == 1 ? &f->r : &f->q, rect_make(fx, r.y + (a == 1 ? 35 : 5), fw, 26), e->x, e->y,
                    (input_modifiers() & MOD_SHIFT) != 0);
        code_focus(F_FIND);
        return;
    }
    if (id == H_FIND_TOGGLE) {
        switch (a) {
        case 0: f->icase = !f->icase; break;
        case 1: f->word = !f->word; break;
        case 2: f->regex = !f->regex; break;
        case 3: f->preserve = !f->preserve; break;
        default: break;
        }
        f->version = 0;
        live();
        return;
    }
    switch (a) {
    case 0: find_go(1); break;
    case 1: find_go(0); break;
    case 2: close_find(); break;
    case 3: replace_one(); break;
    case 4: replace_all(); break;
    case 9: f->replace = !f->replace; break;
    default: code_focus(F_FIND); break;
    }
}
