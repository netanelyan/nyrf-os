/* Code's editor: one document seen through one view - its cursors, what
 * is scrolled to, how its lines become rows.
 *
 * Cursors are selections, an anchor and a head each, as byte offsets in
 * the text; there may be any number, and every command acts at each. An
 * edit is made at each cursor in turn from the last to the first, so the
 * offsets of those not yet reached do not move; the document tells every
 * view showing it what changed (code_doc_edited), and each maps its
 * cursors through the change. A command is one transaction, however many
 * cursors it ran at, and undoes as one.
 *
 * Lines become rows one to one, unless something says otherwise: word
 * wrap cuts a long line into several, a fold hides lines, and zones put
 * rows between lines that are not text - the deleted side of a diff, the
 * box an inline edit is typed in. Then the view keeps, for every line, the
 * row it starts on, and finds a row's line by bisection. It is worked out
 * again only when the text, the folds, the zones or the width change.
 *
 * Drawing is a row at a time, from the first one showing: the line's
 * tokens (lang.c, from the state the document keeps for its start), then
 * over and under them what marks the text - the line the cursor is on,
 * selections, what Find found, the other places the word under the
 * cursor is, brackets that match, indent guides, the lines under
 * problems - and the cursors last. Then the gutter, the minimap if it is
 * wanted, and the scrollbar, whose marks show where the problems and the
 * matches are in the whole file.
 *
 * The gutter is Facet's (DESIGN.md): at its left edge the margin rail,
 * where each line with a problem has a diamond - filled ember for an
 * error, an amber outline for a warning - then the numbers in the third
 * text tone, then the fold marks, small diamonds too. The line the cursor
 * is on is a faint band of ink-2 across the text, and a bar of the accent
 * two pixels wide at the gutter's edge. */

#include "code.h"

#include <kernel/input.h>

#define D        (v->doc)
#define B        (&v->doc->b)
#define MINIMAP_W 80
#define SCROLL_W 12
#define FOLD_W   16
#define GLYPH_W  18 /* the margin rail */

metrics_t M;

void metrics_update(int size)
{
    size     = size < 8 ? 8 : size > 40 ? 40 : size;
    M.size   = size;
    M.cell26 = text_advance26(code_face, size, '0');
    M.cell   = (M.cell26 + 32) >> 6;
    text_metrics_t tm;
    text_metrics(code_face, size, &tm);
    M.line_h = (size * 135 + 50) / 100;
    M.ascent = tm.ascent + (M.line_h - tm.ascent - tm.descent) / 2;
}

/* -- views ------------------------------------------------------------------------------------ */

view_t *view_new(doc_t *d)
{
    view_t *v = kzalloc(sizeof(view_t));
    if (v == NULL) {
        return NULL;
    }
    v->sel = kmalloc(16 * sizeof(sel_t));
    if (v->sel == NULL) {
        kfree(v);
        return NULL;
    }
    v->capsel   = 16;
    v->nsel     = 1;
    v->sel[0]   = (sel_t){ 0, 0, -1 };
    v->doc      = d;
    v->map_dirty = 1;
    v->hover_line = -1;
    if (d != NULL) {
        d->refs++;
    }
    return v;
}

void view_free(view_t *v)
{
    if (v == NULL) {
        return;
    }
    if (v->doc != NULL) {
        doc_release(v->doc);
    }
    kfree(v->sel);
    kfree(v->first_row);
    kfree(v);
}

static int reserve_sels(view_t *v, int n)
{
    if (n <= v->capsel) {
        return 1;
    }
    int cap = v->capsel * 2;
    while (cap < n) {
        cap *= 2;
    }
    sel_t *s = kmalloc((size_t)cap * sizeof(sel_t));
    if (s == NULL) {
        return 0;
    }
    memcpy(s, v->sel, (size_t)v->nsel * sizeof(sel_t));
    kfree(v->sel);
    v->sel    = s;
    v->capsel = cap;
    return 1;
}

static sel_t *P(view_t *v)
{
    return &v->sel[v->primary < v->nsel ? v->primary : 0];
}

static void add_sel(view_t *v, uint32_t a, uint32_t h)
{
    if (!reserve_sels(v, v->nsel + 1)) {
        return;
    }
    v->sel[v->nsel] = (sel_t){ a, h, -1 };
    v->primary      = v->nsel++;
}

/* Sorted by where they start, and those that overlap made one. */
void view_normalize(view_t *v)
{
    const uint32_t len = D->b.len;
    sel_t          prim = *P(v);
    for (int i = 0; i < v->nsel; i++) {
        v->sel[i].a = v->sel[i].a > len ? len : v->sel[i].a;
        v->sel[i].h = v->sel[i].h > len ? len : v->sel[i].h;
    }
    for (int i = 1; i < v->nsel; i++) {
        const sel_t x = v->sel[i];
        int         j = i - 1;
        while (j >= 0 && sel_min(&v->sel[j]) > sel_min(&x)) {
            v->sel[j + 1] = v->sel[j];
            j--;
        }
        v->sel[j + 1] = x;
    }
    int k = 0;
    for (int i = 0; i < v->nsel; i++) {
        if (k > 0) {
            sel_t         *p     = &v->sel[k - 1];
            const sel_t   *s     = &v->sel[i];
            const uint32_t pmax  = sel_max(p), smin = sel_min(s);
            const int      empty = sel_min(p) == pmax || smin == sel_max(s);
            if (smin < pmax || (smin == pmax && empty && (smin == sel_max(s) && sel_min(p) == pmax))) {
                /* Merge, keeping the direction of the later. */
                const uint32_t lo = sel_min(p), hi = sel_max(s) > pmax ? sel_max(s) : pmax;
                if (s->h >= s->a) {
                    p->a = lo, p->h = hi;
                } else {
                    p->a = hi, p->h = lo;
                }
                continue;
            }
        }
        v->sel[k++] = v->sel[i];
    }
    v->nsel    = k > 0 ? k : 1;
    v->primary = 0;
    for (int i = 0; i < v->nsel; i++) {
        if (sel_min(&v->sel[i]) <= prim.h && prim.h <= sel_max(&v->sel[i])) {
            v->primary = i;
            break;
        }
    }
}

void view_set_sel(view_t *v, const sel_t *s, int n)
{
    if (n <= 0 || !reserve_sels(v, n)) {
        return;
    }
    memcpy(v->sel, s, (size_t)n * sizeof(sel_t));
    v->nsel    = n;
    v->primary = n - 1;
    view_normalize(v);
}

void view_select(view_t *v, uint32_t a, uint32_t h)
{
    v->sel[0]  = (sel_t){ a, h, -1 };
    v->nsel    = 1;
    v->primary = 0;
    view_normalize(v);
}

void view_edited(view_t *v, uint32_t off, uint32_t ndel, uint32_t nins)
{
    for (int i = 0; i < v->nsel; i++) {
        v->sel[i].a = pos_map(v->sel[i].a, off, ndel, nins, 1);
        v->sel[i].h = pos_map(v->sel[i].h, off, ndel, nins, 1);
    }
    v->map_dirty = 1; /* zones follow their lines: their owners place them again (ai.c) */
}

void view_layout_dirty(view_t *v)
{
    v->map_dirty = 1;
}

/* -- columns ---------------------------------------------------------------------------------- */

static int tabsz(view_t *v)
{
    return D->tab_size > 0 ? D->tab_size : 4;
}

/* Columns along one long line, at every KiB of it: a column far along a
 * minified file's line is not counted from the line's start each time it is
 * asked for - by each match, each selection, the cursor. Any change to the
 * text makes it start again. */
#define CP_SHIFT 10
static struct {
    const buf_t *b;
    uint32_t     version;
    int          line, ts;
    int          n, cap; /* checkpoints known, and room */
    int         *col;    /* col[i]: the column at byte i << CP_SHIFT */
} cp;

static int col_scan(const char *s, int from, int to, int col, int ts)
{
    for (int i = from; i < to; i++) {
        if (s[i] == '\t') {
            col = (col / ts + 1) * ts;
        } else if (((unsigned char)s[i] & 0xC0) != 0x80) {
            col++;
        }
    }
    return col;
}

/* The checkpoint at or before byte k of a long line: its byte, and column. */
static int checkpoint(view_t *v, int line, const char *s, int k, int ts, int *col)
{
    if (cp.b != B || cp.version != B->version || cp.line != line || cp.ts != ts) {
        cp.b       = B;
        cp.version = B->version;
        cp.line    = line;
        cp.ts      = ts;
        cp.n       = 0;
    }
    const int want = k >> CP_SHIFT;
    if (want >= cp.cap) {
        const int cap = want + 1 + (want >> 1);
        int      *col2 = kmalloc((size_t)cap * sizeof(int));
        if (col2 == NULL) {
            *col = 0;
            return 0;
        }
        if (cp.n > 0) {
            memcpy(col2, cp.col, (size_t)cp.n * sizeof(int));
        }
        kfree(cp.col);
        cp.col = col2;
        cp.cap = cap;
    }
    if (cp.n == 0) {
        cp.col[cp.n++] = 0;
    }
    while (cp.n <= want) {
        cp.col[cp.n] = col_scan(s, (cp.n - 1) << CP_SHIFT, cp.n << CP_SHIFT, cp.col[cp.n - 1], ts);
        cp.n++;
    }
    *col = cp.col[want];
    return want << CP_SHIFT;
}

/* The first byte of a long line at or after column `col`, from the
 * checkpoints, and the column it is at. */
static int long_off_of_col(view_t *v, int line, const char *s, int n, int col, int *at)
{
    const int ts = tabsz(v);
    int       c;
    checkpoint(v, line, s, n, ts, &c); /* all of them */
    int lo = 0, hi = cp.n - 1;
    while (lo < hi) { /* the last checkpoint at or before col */
        const int mid = (lo + hi + 1) / 2;
        if (cp.col[mid] <= col) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    int i = lo << CP_SHIFT;
    c     = cp.col[lo];
    while (i < n && c < col) {
        c = col_scan(s, i, i + 1, c, ts);
        i++;
        while (i < n && ((unsigned char)s[i] & 0xC0) == 0x80) {
            i++;
        }
    }
    *at = c;
    return i;
}

int view_col_of(view_t *v, int line, uint32_t off)
{
    int            n;
    const char    *s  = buf_line(B, line, &n);
    const uint32_t ls = buf_line_start(B, line);
    int            k  = off < ls ? 0 : (int)(off - ls);
    k                 = k > n ? n : k;
    const int ts      = tabsz(v);
    int       col     = 0;
    int       i0      = 0;
    if (k > (4 << CP_SHIFT)) {
        i0 = checkpoint(v, line, s, k, ts, &col);
    }
    for (int i = i0; i < k; i++) {
        if (s[i] == '\t') {
            col = (col / ts + 1) * ts;
        } else if (((unsigned char)s[i] & 0xC0) != 0x80) {
            col++;
        }
    }
    return col;
}

/* The offset nearest a column, from byte `from` of the line counted as column `base`. */
static uint32_t off_near_col(view_t *v, int line, int from, int to, int base, int col)
{
    int            n;
    const char    *s  = buf_line(B, line, &n);
    const uint32_t ls = buf_line_start(B, line);
    to                = to > n ? n : to;
    const int ts      = tabsz(v);
    int       cur     = base;
    int       i       = from;
    while (i < to) {
        const int next = s[i] == '\t' ? (cur / ts + 1) * ts : cur + 1;
        if (col < next) {
            return ls + (uint32_t)(col - cur <= (next - cur) / 2 ? i : utf8_next(s, n, i));
        }
        cur = next;
        i   = utf8_next(s, n, i);
    }
    return ls + (uint32_t)i;
}

uint32_t view_off_of_col(view_t *v, int line, int col)
{
    return off_near_col(v, line, 0, 1 << 30, 0, col);
}

/* -- wrapping --------------------------------------------------------------------------------- */

#define SEGS_MAX 512

static int wrap_cols(view_t *v)
{
    const int w = v->r.w > 0 ? v->r.w : 800;
    const int c = (w - 12) * 64 / (M.cell26 > 0 ? M.cell26 : 512);
    return c < 20 ? 20 : c;
}

static int line_indent_cols(view_t *v, const char *s, int n)
{
    const int ts = tabsz(v);
    int       col = 0;
    for (int i = 0; i < n && (s[i] == ' ' || s[i] == '\t'); i++) {
        col = s[i] == '\t' ? (col / ts + 1) * ts : col + 1;
    }
    return col;
}

/* Where a line's rows start (bytes into it), and the indentation of the
 * rows after the first, which line up with the line's own. */
static int segments(view_t *v, int line, int *starts, int *indent)
{
    starts[0] = 0;
    *indent   = 0;
    if (!v->map_wrap) {
        return 1;
    }
    int         n;
    const char *s    = buf_line(B, line, &n);
    const int   cols = wrap_cols(v);
    const int   ts   = tabsz(v);
    int         ind  = line_indent_cols(v, s, n);
    ind              = ind > cols / 2 ? 0 : ind;
    *indent          = ind;
    int nseg = 1, col = 0, seg_start = 0, last_space = -1, avail = cols;
    for (int i = 0; i < n;) {
        const int w = s[i] == '\t' ? ts - col % ts : 1;
        if (col + w > avail && i > seg_start) {
            int at = last_space > seg_start ? last_space : i;
            if (nseg == SEGS_MAX) {
                break;
            }
            starts[nseg++] = at;
            seg_start      = at;
            last_space     = -1;
            avail          = cols - ind;
            /* the columns of what moved to the new row */
            col = 0;
            for (int k = at; k < i; k++) {
                if (((unsigned char)s[k] & 0xC0) != 0x80) {
                    col += s[k] == '\t' ? ts - col % ts : 1;
                }
            }
            continue;
        }
        if (s[i] == ' ' || s[i] == '\t') {
            last_space = i + 1;
        }
        col += w;
        i = utf8_next(s, n, i);
    }
    return nseg;
}

/* -- rows ------------------------------------------------------------------------------------- */

static int zones_before(view_t *v, int line)
{
    int rows = 0;
    for (int i = 0; i < v->nzones; i++) {
        if (v->zones[i].line == line) {
            rows += v->zones[i].rows;
        }
    }
    return rows;
}

static void layout(view_t *v)
{
    const int lines   = D->b.nlines;
    const int need    = S.wrap || D->ncollapsed > 0 || v->nzones > 0;
    if (!v->map_dirty && v->map_version == D->b.version && (need == (v->first_row != NULL))) {
        return;
    }
    v->map_version = D->b.version;
    v->map_dirty   = 0;
    v->map_wrap    = S.wrap && !D->large;
    if (!need) {
        kfree(v->first_row);
        v->first_row = NULL;
        v->map_cap   = 0;
        v->nrows     = lines;
        return;
    }
    doc_folds_update(D);
    if (v->map_cap < lines + 1) {
        kfree(v->first_row);
        v->map_cap   = lines + 256;
        v->first_row = kmalloc((size_t)v->map_cap * sizeof(int));
        if (v->first_row == NULL) {
            v->map_cap = 0;
            v->nrows   = lines;
            return;
        }
    }
    static int starts[SEGS_MAX];
    int        row = 0, hide_until = -1, k = 0;
    for (int i = 0; i < lines; i++) {
        v->first_row[i] = row;
        row += zones_before(v, i);
        const int hidden = i <= hide_until;
        while (k < D->ncollapsed && D->collapsed[k] < i) {
            k++;
        }
        if (!hidden && k < D->ncollapsed && D->collapsed[k] == i) {
            const int f = doc_fold_at(D, i);
            if (f >= 0 && D->folds[f].end > hide_until) {
                hide_until = D->folds[f].end;
            }
        }
        if (!hidden) {
            int ind;
            row += v->map_wrap ? segments(v, i, starts, &ind) : 1;
        }
    }
    v->first_row[lines] = row + zones_before(v, lines);
    v->nrows            = v->first_row[lines];
}

static int first_row(view_t *v, int line)
{
    if (v->first_row == NULL) {
        return line;
    }
    line = line < 0 ? 0 : line > D->b.nlines ? D->b.nlines : line;
    return v->first_row[line];
}

/* The row a line's text starts on, after its zones. */
static int text_row(view_t *v, int line)
{
    return first_row(v, line) + (v->first_row != NULL ? zones_before(v, line) : 0);
}

/* A row's line, and which of its rows it is (-1 - n for the n-th zone row before it). */
static int row_line(view_t *v, int row, int *seg)
{
    if (v->first_row == NULL) {
        *seg = 0;
        return row < 0 ? 0 : row >= D->b.nlines ? D->b.nlines - 1 : row;
    }
    int lo = 0, hi = D->b.nlines;
    while (lo < hi) {
        const int mid = (lo + hi + 1) / 2;
        if (v->first_row[mid] <= row) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    const int z = zones_before(v, lo);
    const int k = row - v->first_row[lo];
    *seg        = k < z ? -1 - k : k - z;
    if (lo >= D->b.nlines) {
        *seg = -1 - k;
        return D->b.nlines; /* zones after the last line */
    }
    return lo;
}

int view_line_of_y(view_t *v, int y, int *seg)
{
    const int row = (int)((v->scroll_y + y - v->r.y) / M.line_h);
    return row_line(v, row, seg);
}

/* Where an offset is: its row, and its column from the row's left edge. */
static int pos_row(view_t *v, uint32_t off, int *col)
{
    const int line = buf_line_of(B, off);
    const int r0   = text_row(v, line);
    if (!v->map_wrap) {
        *col = view_col_of(v, line, off);
        return r0;
    }
    static int starts[SEGS_MAX];
    int        ind;
    const int  nseg = segments(v, line, starts, &ind);
    const int  rel  = (int)(off - buf_line_start(B, line));
    int        seg  = 0;
    while (seg + 1 < nseg && starts[seg + 1] <= rel) {
        seg++;
    }
    const int c0 = view_col_of(v, line, buf_line_start(B, line) + (uint32_t)starts[seg]);
    *col         = view_col_of(v, line, off) - c0 + (seg > 0 ? ind : 0);
    return r0 + seg;
}

/* The offset at a row and column, nearest. */
static uint32_t row_pos(view_t *v, int row, int col)
{
    row = row < 0 ? 0 : row >= v->nrows ? v->nrows - 1 : row;
    int seg;
    int line = row_line(v, row, &seg);
    if (line >= D->b.nlines) {
        return D->b.len;
    }
    if (seg < 0) {
        return buf_line_start(B, line);
    }
    if (!v->map_wrap) {
        return view_off_of_col(v, line, col);
    }
    static int starts[SEGS_MAX];
    int        ind;
    const int  nseg = segments(v, line, starts, &ind);
    seg             = seg >= nseg ? nseg - 1 : seg;
    int        n;
    buf_line(B, line, &n);
    const int from = starts[seg], to = seg + 1 < nseg ? starts[seg + 1] : n;
    const int c0   = view_col_of(v, line, buf_line_start(B, line) + (uint32_t)from);
    const int base = seg > 0 ? ind : 0;
    uint32_t  off  = off_near_col(v, line, from, to, c0, col - base + c0);
    /* the end of a wrapped row belongs to the next */
    if (seg + 1 < nseg && off >= buf_line_start(B, line) + (uint32_t)to) {
        off = buf_line_start(B, line) + (uint32_t)to - 1;
    }
    return off;
}

/* -- scrolling ---------------------------------------------------------------------------------- */

static int64_t max_scroll(view_t *v)
{
    const int64_t m = (int64_t)(v->nrows - 1) * M.line_h;
    return m < 0 ? 0 : m;
}

static void clamp_scroll(view_t *v)
{
    const int64_t m = max_scroll(v);
    v->target_y     = v->target_y < 0 ? 0 : v->target_y > m ? m : v->target_y;
    v->scroll_y     = v->scroll_y < 0 ? 0 : v->scroll_y > m ? m : v->scroll_y;
    v->scroll_x     = v->scroll_x < 0 ? 0 : v->scroll_x;
}

void view_reveal(view_t *v, int center)
{
    layout(v);
    int       col;
    const int row   = pos_row(v, P(v)->h, &col);
    const int vis   = v->r.h > 0 ? v->r.h / M.line_h : 20;
    const int64_t y = (int64_t)row * M.line_h;
    if (center) {
        if (y < v->scroll_y || y + M.line_h > v->scroll_y + v->r.h) {
            v->scroll_y = y - (int64_t)(vis / 2) * M.line_h;
        }
    } else if (y < v->scroll_y) {
        v->scroll_y = y;
    } else if (y + M.line_h > v->scroll_y + v->r.h) {
        v->scroll_y = y + M.line_h - v->r.h;
    }
    v->target_y = v->scroll_y;
    if (!v->map_wrap && v->r.w > 0) {
        const int x  = (int)(((int64_t)col * M.cell26) >> 6);
        const int vw = v->r.w - 2 * M.cell;
        if (x < v->scroll_x) {
            v->scroll_x = x - vw / 3 > 0 ? x - vw / 3 : 0;
        } else if (x > v->scroll_x + vw) {
            v->scroll_x = x - vw * 2 / 3;
        }
        v->target_x = v->scroll_x;
    } else {
        v->scroll_x = 0;
    }
    clamp_scroll(v);
}

void view_goto(view_t *v, int line, int col, int center)
{
    line = line < 0 ? 0 : line >= D->b.nlines ? D->b.nlines - 1 : line;
    if (doc_line_hidden(D, line)) {
        for (int i = 0; i < D->ncollapsed; i++) {
            const int f = doc_fold_at(D, D->collapsed[i]);
            if (f >= 0 && D->collapsed[i] < line && line <= D->folds[f].end) {
                doc_toggle_fold(D, D->collapsed[i], 0);
                i = -1;
            }
        }
        v->map_dirty = 1;
    }
    const uint32_t off = view_off_of_col(v, line, col);
    view_select(v, off, off);
    view_reveal(v, center);
}

void view_wheel(view_t *v, int notches, int horizontal)
{
    if (horizontal) {
        v->scroll_x += notches * M.cell * 6;
        clamp_scroll(v);
        return;
    }
    v->target_y += (int64_t)notches * 3 * M.line_h;
    if (!S.smooth) {
        v->scroll_y = v->target_y;
    }
    clamp_scroll(v);
}

int view_tick(view_t *v, uint64_t now)
{
    (void)now;
    if (v->scroll_y == v->target_y) {
        return 0;
    }
    const int64_t d    = v->target_y - v->scroll_y;
    int64_t       step = d * 2 / 5;
    if (step == 0) {
        step = d > 0 ? 1 : -1;
    }
    v->scroll_y += step;
    if ((d > 0 && v->scroll_y > v->target_y) || (d < 0 && v->scroll_y < v->target_y) || (d < 2 && d > -2)) {
        v->scroll_y = v->target_y;
    }
    return 1;
}

/* -- words and brackets -------------------------------------------------------------------------- */

static int char_class(char c)
{
    if (is_word((unsigned char)c)) {
        return 2;
    }
    return c == ' ' || c == '\t' ? 0 : c == '\n' ? 3 : 1;
}

void view_word_at(view_t *v, uint32_t off, uint32_t *a, uint32_t *b)
{
    const uint32_t len = D->b.len;
    uint32_t       s = off, e = off;
    int            k = off < len ? char_class(buf_at(B, off)) : -1;
    if (k != 2 && off > 0 && char_class(buf_at(B, off - 1)) == 2) {
        k = 2;
    }
    if (k != 2) {
        *a = *b = off;
        return;
    }
    while (s > 0 && char_class(buf_at(B, s - 1)) == 2) {
        s--;
    }
    while (e < len && char_class(buf_at(B, e)) == 2) {
        e++;
    }
    *a = s, *b = e;
}

static uint32_t word_left(view_t *v, uint32_t off)
{
    if (off == 0) {
        return 0;
    }
    uint32_t p = off;
    if (buf_at(B, p - 1) == '\n') {
        return p - 1;
    }
    while (p > 0 && char_class(buf_at(B, p - 1)) == 0) {
        p--;
    }
    if (p > 0 && buf_at(B, p - 1) == '\n') {
        return p;
    }
    const int k = p > 0 ? char_class(buf_at(B, p - 1)) : 0;
    while (p > 0 && char_class(buf_at(B, p - 1)) == k && k != 3) {
        p--;
    }
    return p;
}

static uint32_t word_right(view_t *v, uint32_t off)
{
    const uint32_t len = D->b.len;
    if (off >= len) {
        return len;
    }
    uint32_t p = off;
    if (buf_at(B, p) == '\n') {
        return p + 1;
    }
    while (p < len && char_class(buf_at(B, p)) == 0) {
        p++;
    }
    if (p < len && buf_at(B, p) == '\n') {
        return p;
    }
    const int k = p < len ? char_class(buf_at(B, p)) : 0;
    while (p < len && char_class(buf_at(B, p)) == k && k != 3) {
        p++;
    }
    return p;
}

static int is_open(char c)
{
    return c == '(' || c == '[' || c == '{';
}

static int is_close(char c)
{
    return c == ')' || c == ']' || c == '}';
}

static char partner(char c)
{
    switch (c) {
    case '(': return ')';
    case ')': return '(';
    case '[': return ']';
    case ']': return '[';
    case '{': return '}';
    case '}': return '{';
    default: return 0;
    }
}

/* Whether the byte at off is code - not in a string or a comment. */
static int is_code_at(view_t *v, uint32_t off)
{
    const int      line = buf_line_of(B, off);
    const uint32_t ls   = buf_line_start(B, line);
    int            n;
    const char    *s     = buf_line(B, line, &n);
    uint32_t       state = doc_lstate(D, line).lex;
    static tok_t   toks[TOKS_MAX];
    const int      nt = lang_tokenize(D->lang, s, n > 20000 ? 20000 : n, &state, toks, TOKS_MAX);
    const int      x  = (int)(off - ls);
    for (int i = 0; i < nt; i++) {
        if (x >= toks[i].x && x < toks[i].x + toks[i].n) {
            return toks[i].k == TK_BRACKET;
        }
    }
    return 0;
}

/* The bracket matching the one at off, or -1: within a few thousand lines. */
static int64_t match_bracket(view_t *v, uint32_t off)
{
    const char c = buf_at(B, off);
    if (!is_open(c) && !is_close(c)) {
        return -1;
    }
    if (!is_code_at(v, off)) {
        return -1;
    }
    const int    dir   = is_open(c) ? 1 : -1;
    const char   want  = partner(c);
    int          depth = 0;
    const int    line0 = buf_line_of(B, off);
    static tok_t toks[TOKS_MAX];
    for (int line = line0; line >= 0 && line < D->b.nlines && (line - line0) * dir < 400; line += dir) {
        int            n;
        const char    *s     = buf_line(B, line, &n);
        uint32_t       state = doc_lstate(D, line).lex;
        const uint32_t ls    = buf_line_start(B, line);
        const int      nt    = lang_tokenize(D->lang, s, n > 20000 ? 20000 : n, &state, toks, TOKS_MAX);
        for (int k = dir > 0 ? 0 : nt - 1; k >= 0 && k < nt; k += dir) {
            if (toks[k].k != TK_BRACKET) {
                continue;
            }
            const uint32_t at = ls + toks[k].x;
            if ((dir > 0 && at <= off) || (dir < 0 && at >= off)) {
                continue;
            }
            const char b = s[toks[k].x];
            if (b == c) {
                depth++;
            } else if (b == want) {
                if (depth == 0) {
                    return at;
                }
                depth--;
            }
        }
    }
    return -1;
}

/* -- editing ------------------------------------------------------------------------------------- */

typedef struct {
    uint32_t    from, to; /* replaced */
    const char *s;
    uint32_t    n;
    uint32_t    na, nh;   /* the new selection, from `from` */
    int         skip;
} op_t;

/* One op per selection, made from the last to the first, as one step. */
static void apply_ops(view_t *v, int kind, op_t *ops)
{
    const int n = v->nsel;
    int       order[256];
    int      *ord = n <= 256 ? order : kmalloc((size_t)n * sizeof(int));
    if (ord == NULL) {
        return;
    }
    for (int i = 0; i < n; i++) {
        ord[i] = i;
    }
    for (int i = 1; i < n; i++) {
        const int x = ord[i];
        int       j = i - 1;
        while (j >= 0 && ops[ord[j]].from < ops[x].from) {
            ord[j + 1] = ord[j];
            j--;
        }
        ord[j + 1] = x;
    }
    doc_begin(D, kind, v);
    uint32_t floor = UINT32_MAX; /* where the op after this one started: none may reach past it */
    for (int k = 0; k < n; k++) {
        op_t *o = &ops[ord[k]];
        if (o->skip) {
            continue;
        }
        if (o->to > floor) {
            o->to = floor;
        }
        if (o->from > o->to) {
            o->from = o->to;
        }
        doc_replace(D, o->from, o->to - o->from, o->s, o->n);
        v->sel[ord[k]].a   = o->from + o->na;
        v->sel[ord[k]].h   = o->from + o->nh;
        v->sel[ord[k]].col = -1;
        floor              = o->from;
    }
    doc_end(D, v);
    if (ord != order) {
        kfree(ord);
    }
    view_normalize(v);
}

static op_t *ops_new(view_t *v)
{
    op_t *o = kzalloc((size_t)v->nsel * sizeof(op_t));
    if (o == NULL) {
        code_toast(SEV_ERROR, "Out of memory");
    }
    return o;
}

void view_insert_text(view_t *v, const char *s, uint32_t n, int kind)
{
    op_t *ops = ops_new(v);
    if (ops == NULL) {
        return;
    }
    for (int i = 0; i < v->nsel; i++) {
        ops[i] = (op_t){ sel_min(&v->sel[i]), sel_max(&v->sel[i]), s, n, n, n, 0 };
    }
    apply_ops(v, kind, ops);
    kfree(ops);
}

/* The indentation of a line, as its bytes. */
static int indent_bytes(view_t *v, int line, const char **s)
{
    int n;
    *s    = buf_line(B, line, &n);
    int k = 0;
    while (k < n && ((*s)[k] == ' ' || (*s)[k] == '\t')) {
        k++;
    }
    return k;
}

static int unit(view_t *v, char *out)
{
    if (!D->spaces) {
        out[0] = '\t';
        return 1;
    }
    const int ts = tabsz(v);
    for (int i = 0; i < ts; i++) {
        out[i] = ' ';
    }
    return ts;
}

static const char *closers(view_t *v)
{
    return langs[D->lang].closers;
}

/* Typing c at every cursor: closing pairs, typing over a closer, wrapping a
 * selection, and } finding its indentation. */
static void type_char(view_t *v, char c)
{
    const char *pairs = closers(v);
    const char *pos   = NULL;
    for (const char *p = pairs; p != NULL && *p != '\0'; p += 2) {
        if (p[0] == c || p[1] == c) {
            pos = p;
            break;
        }
    }
    op_t *ops = ops_new(v);
    if (ops == NULL) {
        return;
    }
    static char store[256][8];
    char       *buf = NULL;
    if (v->nsel > 256) {
        buf = kmalloc((size_t)v->nsel * 8);
        if (buf == NULL) {
            kfree(ops);
            return;
        }
    }
    for (int i = 0; i < v->nsel; i++) {
        char          *t   = buf != NULL ? buf + i * 8 : store[i];
        const sel_t   *s   = &v->sel[i];
        const uint32_t a   = sel_min(s), b = sel_max(s);
        const char     next = b < D->b.len ? buf_at(B, b) : '\0';
        const char     prev = a > 0 ? buf_at(B, a - 1) : '\0';
        t[0]               = c;
        ops[i]             = (op_t){ a, b, t, 1, 1, 1, 0 };
        if (pos != NULL && a != b && pos[0] == c) {
            ops[i].skip = 1; /* round the selection: done below, as two inserts */
            continue;
        }
        if (pos != NULL && pos[1] == c && a == b && next == c) {
            /* Over the closer that is there already. */
            ops[i] = (op_t){ a, a + 1, t, 1, 1, 1, 0 };
            continue;
        }
        if (pos != NULL && pos[0] == c && a == b) {
            const int quote = pos[0] == pos[1];
            int       ok    = next == '\0' || next == ' ' || next == '\t' || next == '\n' || is_close(next) ||
                       next == ';' || next == ',' || (!quote && next == pos[1]);
            if (quote && (is_word((unsigned char)prev) || prev == c)) {
                ok = 0; /* don't, after a letter: it's an apostrophe */
            }
            if (quote && c == '\'' && (D->lang == LANG_MARKDOWN || D->lang == LANG_PLAIN)) {
                ok = 0;
            }
            if (ok) {
                t[1]   = pos[1];
                ops[i] = (op_t){ a, b, t, 2, 1, 1, 0 };
            }
            continue;
        }
        if (c == '}' && a == b) {
            /* Alone on its line: to the indentation of its {. */
            const int   line = buf_line_of(B, a);
            const char *ls;
            const int   ind  = indent_bytes(v, line, &ls);
            int         n;
            buf_line(B, line, &n);
            if ((int)(a - buf_line_start(B, line)) == ind && ind == n) {
                int64_t open = -1;
                int     depth = 0;
                for (int64_t p = (int64_t)a - 1; p >= 0 && a - p < 200000; p--) {
                    const char ch = buf_at(B, (uint32_t)p);
                    if (ch == '}') {
                        depth++;
                    } else if (ch == '{') {
                        if (depth == 0) {
                            open = p;
                            break;
                        }
                        depth--;
                    }
                }
                if (open >= 0) {
                    const char *os;
                    const int   oind = indent_bytes(v, buf_line_of(B, (uint32_t)open), &os);
                    const int   k    = oind < 7 ? oind : 7;
                    memcpy(t, os, (size_t)k);
                    t[k]   = '}';
                    ops[i] = (op_t){ buf_line_start(B, line), a, t, (uint32_t)k + 1, (uint32_t)k + 1,
                                     (uint32_t)k + 1, 0 };
                }
            }
        }
    }
    int surround = 0;
    for (int i = 0; i < v->nsel; i++) {
        surround |= ops[i].skip;
    }
    if (surround) {
        /* Selections wrapped in the pair, each on its own. */
        doc_begin(D, EK_OTHER, v);
        for (int i = v->nsel - 1; i >= 0; i--) {
            const uint32_t a = sel_min(&v->sel[i]), b = sel_max(&v->sel[i]);
            if (a == b) {
                doc_replace(D, a, 0, &c, 1);
                v->sel[i].a = v->sel[i].h = a + 1;
                continue;
            }
            doc_replace(D, b, 0, &pos[1], 1);
            doc_replace(D, a, 0, &pos[0], 1);
            v->sel[i].a = a + 1;
            v->sel[i].h = b + 1;
        }
        doc_end(D, v);
        view_normalize(v);
    } else {
        apply_ops(v, EK_TYPE, ops);
    }
    kfree(ops);
    kfree(buf);
}

/* Enter: the new line indented as the last, and further after an opener; a
 * closer just after the cursor goes to a line of its own. */
static void newline(view_t *v, int keep_cursor_line)
{
    op_t *ops = ops_new(v);
    if (ops == NULL) {
        return;
    }
    char **texts = kzalloc((size_t)v->nsel * sizeof(char *));
    if (texts == NULL) {
        kfree(ops);
        return;
    }
    char u[16];
    const int un = unit(v, u);
    for (int i = 0; i < v->nsel; i++) {
        const sel_t   *s    = &v->sel[i];
        uint32_t       a    = sel_min(s), b = sel_max(s);
        const int      line = buf_line_of(B, a);
        const char    *ls;
        int            ind  = indent_bytes(v, line, &ls);
        const uint32_t l0   = buf_line_start(B, line);
        if ((int)(a - l0) < ind) {
            ind = (int)(a - l0);
        }
        if (keep_cursor_line) {
            a = b = buf_line_end(B, buf_line_of(B, b));
        }
        /* What is before the cursor, back over spaces. */
        uint32_t p = a;
        while (p > l0 && (buf_at(B, p - 1) == ' ' || buf_at(B, p - 1) == '\t')) {
            p--;
        }
        const char before = p > l0 ? buf_at(B, p - 1) : '\0';
        const char after  = b < D->b.len ? buf_at(B, b) : '\0';
        int        more   = is_open(before) || (langs[D->lang].indent_colon && before == ':');
        if (D->lang == LANG_LUA || D->lang == LANG_SHELL) {
            /* then, do, function: what opens a block in words */
            int         n;
            const char *s2 = buf_line(B, line, &n);
            const int   e  = (int)(p - l0);
            if ((e >= 4 && memcmp(s2 + e - 4, "then", 4) == 0) || (e >= 2 && memcmp(s2 + e - 2, "do", 2) == 0) ||
                (e >= 1 && s2[e - 1] == ')' && D->lang == LANG_LUA && memchr(s2, 'f', (size_t)e) != NULL &&
                 strstr(s2, "function") != NULL && (const char *)strstr(s2, "function") < s2 + e)) {
                more = 1;
            }
        }
        const int split = more && is_close(after) && partner(after) == before;
        const int len   = 1 + ind + (more ? un : 0) + (split ? 1 + ind : 0);
        char     *t     = kmalloc((size_t)len + 1);
        if (t == NULL) {
            ops[i].skip = 1;
            continue;
        }
        texts[i] = t;
        int o    = 0;
        t[o++]   = '\n';
        memcpy(t + o, ls, (size_t)ind), o += ind;
        if (more) {
            memcpy(t + o, u, (size_t)un), o += un;
        }
        const int cursor = o;
        if (split) {
            t[o++] = '\n';
            memcpy(t + o, ls, (size_t)ind), o += ind;
        }
        /* Trailing spaces before the cursor go: VS Code's trimAutoWhitespace. */
        ops[i] = (op_t){ p, b, t, (uint32_t)o, (uint32_t)cursor, (uint32_t)cursor, 0 };
    }
    apply_ops(v, EK_OTHER, ops);
    for (int i = 0; i < v->nsel && texts != NULL; i++) {
        kfree(texts[i]);
    }
    kfree(texts);
    kfree(ops);
}

static void delete_dir(view_t *v, int back, int word)
{
    op_t *ops = ops_new(v);
    if (ops == NULL) {
        return;
    }
    const char *pairs = closers(v);
    int         ts    = tabsz(v);
    for (int i = 0; i < v->nsel; i++) {
        const sel_t   *s = &v->sel[i];
        const uint32_t a = sel_min(s), b = sel_max(s);
        if (a != b) {
            ops[i] = (op_t){ a, b, "", 0, 0, 0, 0 };
            continue;
        }
        uint32_t from = a, to = a;
        if (back) {
            if (a == 0) {
                ops[i].skip = 1;
                continue;
            }
            if (word) {
                from = word_left(v, a);
            } else {
                const int      line = buf_line_of(B, a);
                const uint32_t l0   = buf_line_start(B, line);
                const char    *ls;
                const int      ind  = indent_bytes(v, line, &ls);
                if (D->spaces && a > l0 && (int)(a - l0) <= ind && buf_at(B, a - 1) == ' ') {
                    /* In the indentation: back to the last tab stop. */
                    const int col = view_col_of(v, line, a);
                    const int to_col = ((col - 1) / ts) * ts;
                    from = a;
                    while (from > l0 && buf_at(B, from - 1) == ' ' && view_col_of(v, line, from) > to_col) {
                        from--;
                    }
                } else {
                    int         n;
                    const char *line_s = buf_line(B, line, &n);
                    from               = a > l0 ? l0 + (uint32_t)utf8_prev(line_s, (int)(a - l0)) : a - 1;
                    /* Between a pair just typed: both go. */
                    const char pc = buf_at(B, a - 1), nc = a < D->b.len ? buf_at(B, a) : 0;
                    for (const char *p = pairs; p != NULL && *p != '\0'; p += 2) {
                        if (p[0] == pc && p[1] == nc) {
                            to = a + 1;
                            break;
                        }
                    }
                }
            }
        } else {
            if (a >= D->b.len) {
                ops[i].skip = 1;
                continue;
            }
            if (word) {
                to = word_right(v, a);
            } else {
                const int line = buf_line_of(B, a);
                int       n;
                const char *line_s = buf_line(B, line, &n);
                const uint32_t l0 = buf_line_start(B, line);
                to = a < l0 + (uint32_t)n ? l0 + (uint32_t)utf8_next(line_s, n, (int)(a - l0)) : a + 1;
            }
        }
        ops[i] = (op_t){ from, to, "", 0, 0, 0, 0 };
    }
    apply_ops(v, word ? EK_OTHER : EK_DELETE, ops);
    kfree(ops);
}

/* The lines the selections touch, as ranges [first, last], merged. */
static int sel_lines(view_t *v, int *first, int *last, int max)
{
    int n = 0;
    for (int i = 0; i < v->nsel && n < max; i++) {
        const sel_t *s  = &v->sel[i];
        int          l0 = buf_line_of(B, sel_min(s)), l1 = buf_line_of(B, sel_max(s));
        if (l1 > l0 && sel_max(s) == buf_line_start(B, l1)) {
            l1--; /* a selection ending at a line's start leaves that line out */
        }
        if (n > 0 && l0 <= last[n - 1] + 0) {
            if (l1 > last[n - 1]) {
                last[n - 1] = l1;
            }
            continue;
        }
        first[n] = l0;
        last[n]  = l1;
        n++;
    }
    return n;
}

/* Every line the selections touch, given or taken an indentation step. */
static void indent_lines(view_t *v, int out)
{
    static int first[512], last[512];
    const int  nr = sel_lines(v, first, last, 512);
    char       u[16];
    const int  un = unit(v, u);
    doc_begin(D, EK_OTHER, v);
    for (int r = nr - 1; r >= 0; r--) {
        for (int line = last[r]; line >= first[r]; line--) {
            const char *s;
            const int   ind = indent_bytes(v, line, &s);
            int         n;
            buf_line(B, line, &n);
            const uint32_t l0 = buf_line_start(B, line);
            if (!out) {
                if (n > 0 || first[r] == last[r]) {
                    doc_replace(D, l0, 0, u, (uint32_t)un);
                }
                continue;
            }
            if (ind == 0) {
                continue;
            }
            int k = 0;
            if (s[0] == '\t') {
                k = 1;
            } else {
                while (k < ind && k < tabsz(v) && s[k] == ' ') {
                    k++;
                }
            }
            doc_replace(D, l0, (uint32_t)k, "", 0);
        }
    }
    doc_end(D, v);
    view_normalize(v);
}

static void tab_key(view_t *v)
{
    int multi = 0;
    for (int i = 0; i < v->nsel; i++) {
        if (buf_line_of(B, v->sel[i].a) != buf_line_of(B, v->sel[i].h)) {
            multi = 1;
        }
    }
    if (multi) {
        indent_lines(v, 0);
        return;
    }
    op_t *ops = ops_new(v);
    if (ops == NULL) {
        return;
    }
    static char spaces[64] = "                                                               ";
    for (int i = 0; i < v->nsel; i++) {
        const uint32_t a = sel_min(&v->sel[i]), b = sel_max(&v->sel[i]);
        if (!D->spaces) {
            ops[i] = (op_t){ a, b, "\t", 1, 1, 1, 0 };
            continue;
        }
        const int col = view_col_of(v, buf_line_of(B, a), a);
        const int k   = tabsz(v) - col % tabsz(v);
        ops[i]        = (op_t){ a, b, spaces, (uint32_t)k, (uint32_t)k, (uint32_t)k, 0 };
    }
    apply_ops(v, EK_TYPE, ops);
    kfree(ops);
}

/* Ctrl+/: the line comment on every line touched, or off them all. */
static void toggle_line_comment(view_t *v)
{
    const lang_t *L = &langs[D->lang];
    if (L->line_comment == NULL) {
        view_command(v, VC_BLOCK_COMMENT);
        return;
    }
    const char *tok = L->line_comment;
    const int   tn  = (int)strlen(tok);
    static int  first[512], last[512];
    const int   nr = sel_lines(v, first, last, 512);
    /* Off if every line with text has it; on otherwise, at the least indentation. */
    int all = 1, min_ind = 1 << 30, any = 0;
    for (int r = 0; r < nr; r++) {
        for (int line = first[r]; line <= last[r]; line++) {
            const char *s;
            const int   ind = indent_bytes(v, line, &s);
            int         n;
            buf_line(B, line, &n);
            if (ind == n) {
                continue;
            }
            any = 1;
            min_ind = ind < min_ind ? ind : min_ind;
            if (n - ind < tn || memcmp(s + ind, tok, (size_t)tn) != 0) {
                all = 0;
            }
        }
    }
    if (!any) {
        all = 0, min_ind = 0;
    }
    doc_begin(D, EK_OTHER, v);
    for (int r = nr - 1; r >= 0; r--) {
        for (int line = last[r]; line >= first[r]; line--) {
            const char *s;
            const int   ind = indent_bytes(v, line, &s);
            int         n;
            buf_line(B, line, &n);
            const uint32_t l0 = buf_line_start(B, line);
            if (all) {
                if (n - ind >= tn && memcmp(s + ind, tok, (size_t)tn) == 0) {
                    const int k = n - ind > tn && s[ind + tn] == ' ' ? tn + 1 : tn;
                    doc_replace(D, l0 + (uint32_t)ind, (uint32_t)k, "", 0);
                }
            } else if (ind < n || first[r] == last[r]) {
                char t[16];
                ksnprintf(t, sizeof(t), "%s ", tok);
                const int at = ind < n ? min_ind : ind;
                doc_replace(D, l0 + (uint32_t)(at < n ? at : n), 0, t, (uint32_t)tn + 1);
            }
        }
    }
    doc_end(D, v);
    view_normalize(v);
}

static void toggle_block_comment(view_t *v)
{
    const lang_t *L = &langs[D->lang];
    if (L->block_open == NULL) {
        toggle_line_comment(v);
        return;
    }
    const int on = (int)strlen(L->block_open), cn = (int)strlen(L->block_close);
    doc_begin(D, EK_OTHER, v);
    for (int i = v->nsel - 1; i >= 0; i--) {
        uint32_t a = sel_min(&v->sel[i]), b = sel_max(&v->sel[i]);
        if (a == b) {
            const int line = buf_line_of(B, a);
            const char *s;
            a = buf_line_start(B, line) + (uint32_t)indent_bytes(v, line, &s);
            b = buf_line_end(B, line);
        }
        /* Already a comment: unwrap it. */
        char head[8] = "", tail[8] = "";
        if (b - a >= (uint32_t)(on + cn)) {
            buf_copy(B, a, (uint32_t)on, head);
            buf_copy(B, b - (uint32_t)cn, (uint32_t)cn, tail);
        }
        if (memcmp(head, L->block_open, (size_t)on) == 0 && memcmp(tail, L->block_close, (size_t)cn) == 0) {
            const int sp_open  = b - a > (uint32_t)(on + cn) && buf_at(B, a + (uint32_t)on) == ' ';
            const int sp_close = b - a > (uint32_t)(on + cn + 1) && buf_at(B, b - (uint32_t)cn - 1) == ' ';
            doc_replace(D, b - (uint32_t)cn - (uint32_t)sp_close, (uint32_t)(cn + sp_close), "", 0);
            doc_replace(D, a, (uint32_t)(on + sp_open), "", 0);
            continue;
        }
        char o[12], c[12];
        ksnprintf(o, sizeof(o), "%s ", L->block_open);
        ksnprintf(c, sizeof(c), " %s", L->block_close);
        doc_replace(D, b, 0, c, (uint32_t)cn + 1);
        doc_replace(D, a, 0, o, (uint32_t)on + 1);
    }
    doc_end(D, v);
    view_normalize(v);
}

static void move_lines(view_t *v, int down, int copy)
{
    static int first[512], last[512];
    const int  nr = sel_lines(v, first, last, 512);
    if (nr == 0 || (!copy && ((!down && first[0] == 0) || (down && last[nr - 1] >= D->b.nlines - 1)))) {
        return;
    }
    doc_begin(D, EK_OTHER, v);
    for (int k = 0; k < nr; k++) {
        const int r = down ? nr - 1 - k : k;
        const uint32_t a = buf_line_start(B, first[r]);
        const uint32_t e = buf_line_end(B, last[r]);
        char          *block = buf_dup(B, a, e - a);
        if (block == NULL) {
            continue;
        }
        const uint32_t n = e - a;
        if (copy) {
            /* The block again, below or above; the cursors go with the copy below. */
            char *t = kmalloc(n + 1);
            if (t != NULL) {
                memcpy(t, block, n);
                t[n] = '\n';
                doc_replace(D, a, 0, t, n + 1);
                if (!down) {
                    for (int i = 0; i < v->nsel; i++) {
                        if (v->sel[i].a >= a + n + 1 && v->sel[i].a <= e + n + 1) {
                            v->sel[i].a -= n + 1;
                        }
                        if (v->sel[i].h >= a + n + 1 && v->sel[i].h <= e + n + 1) {
                            v->sel[i].h -= n + 1;
                        }
                    }
                }
                kfree(t);
            }
            kfree(block);
            continue;
        }
        if (down) {
            const int      next = last[r] + 1;
            const uint32_t ne   = buf_line_end(B, next);
            const uint32_t nl   = ne - (e + 1);
            char          *nt   = buf_dup(B, e + 1, nl);
            if (nt != NULL) {
                /* swap: [block \n next] to [next \n block] */
                char *t = kmalloc(n + nl + 1);
                if (t != NULL) {
                    memcpy(t, nt, nl);
                    t[nl] = '\n';
                    memcpy(t + nl + 1, block, n);
                    sel_t saved[64];
                    const int ns = v->nsel < 64 ? v->nsel : 64;
                    memcpy(saved, v->sel, (size_t)ns * sizeof(sel_t));
                    doc_replace(D, a, n + 1 + nl, t, n + nl + 1);
                    for (int i = 0; i < ns; i++) {
                        sel_t *s = &v->sel[i];
                        if (saved[i].a >= a && saved[i].a <= e) {
                            s->a = saved[i].a + nl + 1;
                        }
                        if (saved[i].h >= a && saved[i].h <= e) {
                            s->h = saved[i].h + nl + 1;
                        }
                    }
                    kfree(t);
                }
                kfree(nt);
            }
        } else {
            const int      prev = first[r] - 1;
            const uint32_t pa   = buf_line_start(B, prev);
            const uint32_t pl   = a - 1 - pa;
            char          *pt   = buf_dup(B, pa, pl);
            if (pt != NULL) {
                char *t = kmalloc(n + pl + 1);
                if (t != NULL) {
                    memcpy(t, block, n);
                    t[n] = '\n';
                    memcpy(t + n + 1, pt, pl);
                    sel_t saved[64];
                    const int ns = v->nsel < 64 ? v->nsel : 64;
                    memcpy(saved, v->sel, (size_t)ns * sizeof(sel_t));
                    doc_replace(D, pa, pl + 1 + n, t, n + pl + 1);
                    for (int i = 0; i < ns; i++) {
                        sel_t *s = &v->sel[i];
                        if (saved[i].a >= a && saved[i].a <= e) {
                            s->a = saved[i].a - pl - 1;
                        }
                        if (saved[i].h >= a && saved[i].h <= e) {
                            s->h = saved[i].h - pl - 1;
                        }
                    }
                    kfree(t);
                }
                kfree(pt);
            }
        }
        kfree(block);
    }
    doc_end(D, v);
    view_normalize(v);
}

static void delete_lines(view_t *v)
{
    static int first[512], last[512];
    const int  nr = sel_lines(v, first, last, 512);
    doc_begin(D, EK_OTHER, v);
    for (int r = nr - 1; r >= 0; r--) {
        uint32_t a = buf_line_start(B, first[r]);
        uint32_t e = last[r] + 1 < D->b.nlines ? buf_line_start(B, last[r] + 1) : D->b.len;
        if (last[r] + 1 >= D->b.nlines && a > 0) {
            a--; /* the last line: the newline before it goes instead */
        }
        const int col  = view_col_of(v, buf_line_of(B, P(v)->h), P(v)->h);
        const int line = first[r] < D->b.nlines - (last[r] - first[r] + 1) ? first[r] : first[r] - 1;
        doc_replace(D, a, e - a, "", 0);
        /* The cursors there go to the line that took the deleted ones' place. */
        const int      to = line < 0 ? 0 : line >= D->b.nlines ? D->b.nlines - 1 : line;
        const uint32_t p  = view_off_of_col(v, to, col);
        for (int i = 0; i < v->nsel; i++) {
            if (v->sel[i].h == a || buf_line_of(B, v->sel[i].h) == to) {
                v->sel[i].a = v->sel[i].h = p;
            }
        }
    }
    doc_end(D, v);
    view_normalize(v);
}

static void insert_line(view_t *v, int above)
{
    op_t *ops = ops_new(v);
    if (ops == NULL) {
        return;
    }
    char **texts = kzalloc((size_t)v->nsel * sizeof(char *));
    for (int i = 0; i < v->nsel && texts != NULL; i++) {
        const int   line = buf_line_of(B, v->sel[i].h);
        const char *s;
        const int   ind  = indent_bytes(v, line, &s);
        char       *t    = kmalloc((size_t)ind + 2);
        if (t == NULL) {
            ops[i].skip = 1;
            continue;
        }
        texts[i] = t;
        if (above) {
            memcpy(t, s, (size_t)ind);
            t[ind]       = '\n';
            const uint32_t l0 = buf_line_start(B, line);
            ops[i]       = (op_t){ l0, l0, t, (uint32_t)ind + 1, (uint32_t)ind, (uint32_t)ind, 0 };
        } else {
            t[0] = '\n';
            memcpy(t + 1, s, (size_t)ind);
            const uint32_t le = buf_line_end(B, line);
            ops[i] = (op_t){ le, le, t, (uint32_t)ind + 1, (uint32_t)ind + 1, (uint32_t)ind + 1, 0 };
        }
    }
    if (texts != NULL) {
        apply_ops(v, EK_OTHER, ops);
        for (int i = 0; i < v->nsel; i++) {
            kfree(texts[i]);
        }
        kfree(texts);
    }
    kfree(ops);
}

/* Ctrl+D: the next place the selection's text is, selected too. */
static void add_next(view_t *v)
{
    sel_t *p = P(v);
    if (p->a == p->h) {
        /* First, the word under the cursor. */
        uint32_t a, b;
        view_word_at(v, p->h, &a, &b);
        if (a == b) {
            return;
        }
        for (int i = 0; i < v->nsel; i++) {
            if (v->sel[i].a == v->sel[i].h) {
                uint32_t wa, wb;
                view_word_at(v, v->sel[i].h, &wa, &wb);
                if (wa != wb) {
                    v->sel[i].a = wa, v->sel[i].h = wb;
                }
            }
        }
        view_normalize(v);
        return;
    }
    const uint32_t a = sel_min(p), b = sel_max(p);
    char          *w = buf_dup(B, a, b - a);
    if (w == NULL) {
        return;
    }
    const uint32_t n   = b - a;
    const uint32_t len = D->b.len;
    /* From the last selection on, round to the start. */
    uint32_t from = sel_max(&v->sel[v->nsel - 1]);
    for (int i = 0; i < v->nsel; i++) {
        if (sel_max(&v->sel[i]) > from) {
            from = sel_max(&v->sel[i]);
        }
    }
    char *text = doc_text(D, &(uint32_t){ 0 });
    if (text != NULL) {
        for (uint32_t k = 0; k < len; k++) {
            const uint32_t at = (from + k) % len;
            if (at + n <= len && memcmp(text + at, w, n) == 0) {
                int taken = 0;
                for (int i = 0; i < v->nsel; i++) {
                    taken |= sel_min(&v->sel[i]) == at;
                }
                if (!taken) {
                    add_sel(v, at, at + n);
                    view_normalize(v);
                    for (int i = 0; i < v->nsel; i++) {
                        if (sel_min(&v->sel[i]) == at) {
                            v->primary = i;
                        }
                    }
                    break;
                }
            }
        }
        kfree(text);
    }
    kfree(w);
}

static void select_all_occurrences(view_t *v)
{
    sel_t   *p = P(v);
    uint32_t a = sel_min(p), b = sel_max(p);
    if (a == b) {
        view_word_at(v, p->h, &a, &b);
        if (a == b) {
            return;
        }
    }
    const int whole = p->a == p->h;
    char     *w     = buf_dup(B, a, b - a);
    uint32_t  len;
    char     *text = doc_text(D, &len);
    if (w == NULL || text == NULL) {
        kfree(w);
        kfree(text);
        return;
    }
    const uint32_t n = b - a;
    v->nsel          = 0;
    for (uint32_t at = 0; at + n <= len; at++) {
        if (memcmp(text + at, w, n) != 0) {
            continue;
        }
        if (whole && ((at > 0 && is_word((unsigned char)text[at - 1])) ||
                      (at + n < len && is_word((unsigned char)text[at + n])))) {
            continue;
        }
        add_sel(v, at, at + n);
        at += n - 1;
        if (v->nsel >= 10000) {
            break;
        }
    }
    if (v->nsel == 0) {
        add_sel(v, a, b);
    }
    view_normalize(v);
    kfree(w);
    kfree(text);
}

static void cursor_vertical_add(view_t *v, int down)
{
    const int n = v->nsel;
    for (int i = 0; i < n; i++) {
        int       col;
        const int row = pos_row(v, v->sel[i].h, &col);
        const int c   = v->sel[i].col >= 0 ? v->sel[i].col : col;
        const int to  = row + (down ? 1 : -1);
        if (to < 0 || to >= v->nrows) {
            continue;
        }
        const uint32_t off = row_pos(v, to, c);
        add_sel(v, off, off);
        v->sel[v->nsel - 1].col = c;
    }
    const uint32_t keep = v->sel[v->nsel - 1].h;
    view_normalize(v);
    for (int i = 0; i < v->nsel; i++) {
        if (v->sel[i].h == keep) {
            v->primary = i;
        }
    }
}

/* -- clipboard ----------------------------------------------------------------------------------------- */

static int clip_lines; /* what was copied was whole lines, with no selection */

void view_copy(view_t *v, int cut)
{
    int empty = 1;
    for (int i = 0; i < v->nsel; i++) {
        empty &= v->sel[i].a == v->sel[i].h;
    }
    size_t total = 0;
    for (int i = 0; i < v->nsel; i++) {
        if (empty) {
            const int line = buf_line_of(B, v->sel[i].h);
            total += buf_line_end(B, line) - buf_line_start(B, line) + 1;
        } else {
            total += sel_max(&v->sel[i]) - sel_min(&v->sel[i]) + 1;
        }
    }
    char *out = kmalloc(total + 1);
    if (out == NULL) {
        code_toast(SEV_ERROR, "Out of memory: nothing copied");
        return;
    }
    size_t o = 0;
    for (int i = 0; i < v->nsel; i++) {
        uint32_t a, b;
        if (empty) {
            const int line = buf_line_of(B, v->sel[i].h);
            a              = buf_line_start(B, line);
            b              = buf_line_end(B, line);
        } else {
            a = sel_min(&v->sel[i]), b = sel_max(&v->sel[i]);
        }
        buf_copy(B, a, b - a, out + o);
        o += b - a;
        if (empty || i + 1 < v->nsel) {
            out[o++] = '\n';
        }
    }
    clipboard_set(out, o);
    clip_lines = empty;
    kfree(out);
    if (!cut) {
        return;
    }
    if (empty) {
        delete_lines(v);
    } else {
        delete_dir(v, 1, 0);
    }
}

void view_paste(view_t *v)
{
    size_t      n;
    const char *s = clipboard_get(&n);
    if (n == 0) {
        return;
    }
    /* As many lines as cursors: a line each. */
    int lines = 1;
    for (size_t i = 0; i < n; i++) {
        lines += s[i] == '\n';
    }
    if (s[n - 1] == '\n') {
        lines--;
    }
    if (v->nsel > 1 && lines == v->nsel) {
        op_t *ops = ops_new(v);
        if (ops == NULL) {
            return;
        }
        size_t p = 0;
        for (int i = 0; i < v->nsel; i++) {
            size_t e = p;
            while (e < n && s[e] != '\n') {
                e++;
            }
            ops[i] = (op_t){ sel_min(&v->sel[i]), sel_max(&v->sel[i]), s + p, (uint32_t)(e - p), (uint32_t)(e - p),
                             (uint32_t)(e - p), 0 };
            p      = e + 1;
        }
        apply_ops(v, EK_OTHER, ops);
        kfree(ops);
        return;
    }
    if (clip_lines && v->nsel == 1 && v->sel[0].a == v->sel[0].h) {
        /* Whole lines go in above the cursor's, as they were copied. */
        const int      line = buf_line_of(B, v->sel[0].h);
        const uint32_t l0   = buf_line_start(B, line);
        doc_begin(D, EK_OTHER, v);
        doc_replace(D, l0, 0, s, (uint32_t)n);
        doc_end(D, v);
        return;
    }
    view_insert_text(v, s, (uint32_t)n, EK_OTHER);
}

/* -- commands ----------------------------------------------------------------------------------------- */

static void transform_case(view_t *v, int upper)
{
    doc_begin(D, EK_OTHER, v);
    for (int i = v->nsel - 1; i >= 0; i--) {
        uint32_t a = sel_min(&v->sel[i]), b = sel_max(&v->sel[i]);
        if (a == b) {
            view_word_at(v, a, &a, &b);
        }
        char *t = buf_dup(B, a, b - a);
        if (t == NULL) {
            continue;
        }
        for (uint32_t k = 0; k < b - a; k++) {
            if (upper && t[k] >= 'a' && t[k] <= 'z') {
                t[k] = (char)(t[k] - 32);
            } else if (!upper && t[k] >= 'A' && t[k] <= 'Z') {
                t[k] = (char)(t[k] + 32);
            }
        }
        const sel_t keep = v->sel[i];
        doc_replace(D, a, b - a, t, b - a);
        v->sel[i] = keep;
        kfree(t);
    }
    doc_end(D, v);
}

static void trim_trailing(view_t *v)
{
    doc_begin(D, EK_OTHER, v);
    for (int line = D->b.nlines - 1; line >= 0; line--) {
        int         n;
        const char *s = buf_line(B, line, &n);
        int         k = n;
        while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) {
            k--;
        }
        if (k < n) {
            doc_replace(D, buf_line_start(B, line) + (uint32_t)k, (uint32_t)(n - k), "", 0);
        }
    }
    doc_end(D, v);
}

static void join_lines(view_t *v)
{
    doc_begin(D, EK_OTHER, v);
    for (int i = v->nsel - 1; i >= 0; i--) {
        const int l0 = buf_line_of(B, sel_min(&v->sel[i]));
        int       l1 = buf_line_of(B, sel_max(&v->sel[i]));
        if (l1 == l0) {
            l1 = l0 + 1;
        }
        for (int line = l1; line > l0 && line < D->b.nlines; line--) {
            const uint32_t e = buf_line_end(B, line - 1);
            const char    *s;
            const int      ind = indent_bytes(v, line, &s);
            uint32_t       from = e;
            while (from > buf_line_start(B, line - 1) && (buf_at(B, from - 1) == ' ' || buf_at(B, from - 1) == '\t')) {
                from--;
            }
            doc_replace(D, from, e + 1 + (uint32_t)ind - from, " ", 1);
        }
    }
    doc_end(D, v);
}

static void sort_lines(view_t *v)
{
    static int first[8], last[8];
    if (sel_lines(v, first, last, 8) < 1 || last[0] == first[0]) {
        return;
    }
    const uint32_t a = buf_line_start(B, first[0]), e = buf_line_end(B, last[0]);
    const int      n = last[0] - first[0] + 1;
    char         **l = kmalloc((size_t)n * sizeof(char *));
    if (l == NULL) {
        return;
    }
    for (int i = 0; i < n; i++) {
        l[i] = buf_dup(B, buf_line_start(B, first[0] + i), buf_line_end(B, first[0] + i) - buf_line_start(B, first[0] + i));
    }
    for (int i = 1; i < n; i++) {
        char *x = l[i];
        int   j = i - 1;
        while (j >= 0 && l[j] != NULL && x != NULL && strcmp(l[j], x) > 0) {
            l[j + 1] = l[j];
            j--;
        }
        l[j + 1] = x;
    }
    char  *t = kmalloc(e - a + 2);
    size_t o = 0;
    for (int i = 0; i < n && t != NULL; i++) {
        const size_t k = l[i] != NULL ? strlen(l[i]) : 0;
        memcpy(t + o, l[i] != NULL ? l[i] : "", k);
        o += k;
        if (i + 1 < n) {
            t[o++] = '\n';
        }
    }
    if (t != NULL) {
        doc_begin(D, EK_OTHER, v);
        doc_replace(D, a, e - a, t, (uint32_t)o);
        doc_end(D, v);
    }
    for (int i = 0; i < n; i++) {
        kfree(l[i]);
    }
    kfree(l);
    kfree(t);
}

void view_command(view_t *v, int cmd)
{
    if (v == NULL || v->doc == NULL) {
        return;
    }
    switch (cmd) {
    case VC_UNDO:
        if (!doc_undo(D, v)) {
            code_toast(SEV_INFO, "Nothing to undo");
        }
        break;
    case VC_REDO:
        if (!doc_redo(D, v)) {
            code_toast(SEV_INFO, "Nothing to redo");
        }
        break;
    case VC_SELECT_ALL: view_select(v, 0, D->b.len); return;
    case VC_COPY: view_copy(v, 0); return;
    case VC_CUT: view_copy(v, 1); break;
    case VC_PASTE: view_paste(v); break;
    case VC_DELETE_LINE: delete_lines(v); break;
    case VC_MOVE_UP: move_lines(v, 0, 0); break;
    case VC_MOVE_DOWN: move_lines(v, 1, 0); break;
    case VC_COPY_UP: move_lines(v, 0, 1); break;
    case VC_COPY_DOWN: move_lines(v, 1, 1); break;
    case VC_INSERT_BELOW: insert_line(v, 0); break;
    case VC_INSERT_ABOVE: insert_line(v, 1); break;
    case VC_COMMENT: toggle_line_comment(v); break;
    case VC_BLOCK_COMMENT: toggle_block_comment(v); break;
    case VC_INDENT: indent_lines(v, 0); break;
    case VC_OUTDENT: indent_lines(v, 1); break;
    case VC_ADD_NEXT: add_next(v); break;
    case VC_ADD_ALL: select_all_occurrences(v); break;
    case VC_CURSOR_UP: cursor_vertical_add(v, 0); break;
    case VC_CURSOR_DOWN: cursor_vertical_add(v, 1); break;
    case VC_FOLD:
    case VC_UNFOLD: {
        doc_folds_update(D);
        const int line = buf_line_of(B, P(v)->h);
        /* The innermost range that holds the cursor's line. */
        int best = -1;
        for (int i = 0; i < D->nfolds; i++) {
            const fold_t *f = &D->folds[i];
            if (f->start <= line && line <= f->end + 1 &&
                (cmd == VC_UNFOLD ? doc_is_collapsed(D, f->start) : !doc_is_collapsed(D, f->start))) {
                if (best < 0 || f->start >= D->folds[best].start) {
                    best = i;
                }
            }
        }
        if (best >= 0) {
            doc_toggle_fold(D, D->folds[best].start, cmd == VC_FOLD);
            if (cmd == VC_FOLD) {
                const uint32_t p = buf_line_start(B, D->folds[best].start);
                const int      inside = line > D->folds[best].start;
                if (inside) {
                    view_select(v, buf_line_end(B, D->folds[best].start), buf_line_end(B, D->folds[best].start));
                }
                (void)p;
            }
        }
        v->map_dirty = 1;
        break;
    }
    case VC_FOLD_ALL:
        doc_folds_update(D);
        for (int i = 0; i < D->nfolds; i++) {
            doc_toggle_fold(D, D->folds[i].start, 1);
        }
        {
            const int line = buf_line_of(B, P(v)->h);
            if (doc_line_hidden(D, line)) {
                for (int i = D->nfolds - 1; i >= 0; i--) {
                    if (D->folds[i].start < line && line <= D->folds[i].end) {
                        view_select(v, buf_line_end(B, D->folds[i].start), buf_line_end(B, D->folds[i].start));
                    }
                }
            }
        }
        v->map_dirty = 1;
        break;
    case VC_UNFOLD_ALL:
        D->ncollapsed = 0;
        v->map_dirty  = 1;
        break;
    case VC_JUMP_BRACKET: {
        const uint32_t h = P(v)->h;
        int64_t        m = match_bracket(v, h);
        if (m < 0 && h > 0) {
            m = match_bracket(v, h - 1);
            if (m >= (int64_t)h) {
                m = m + 1; /* after a closer, as the cursor was after its opener */
            }
        }
        if (m >= 0) {
            view_select(v, (uint32_t)m, (uint32_t)m);
        }
        break;
    }
    case VC_EXPAND_LINE: {
        for (int i = 0; i < v->nsel; i++) {
            const int l0 = buf_line_of(B, sel_min(&v->sel[i]));
            const int l1 = buf_line_of(B, sel_max(&v->sel[i]));
            v->sel[i].a = buf_line_start(B, l0);
            v->sel[i].h = l1 + 1 < D->b.nlines ? buf_line_start(B, l1 + 1) : D->b.len;
        }
        view_normalize(v);
        break;
    }
    case VC_TRIM: trim_trailing(v); break;
    case VC_UPPER: transform_case(v, 1); break;
    case VC_LOWER: transform_case(v, 0); break;
    case VC_SORT: sort_lines(v); break;
    case VC_JOIN: join_lines(v); break;
    case VC_CURSORS_AT_ENDS: {
        const sel_t s  = *P(v);
        const int   l0 = buf_line_of(B, sel_min(&s)), l1 = buf_line_of(B, sel_max(&s));
        v->nsel        = 0;
        for (int line = l0; line <= l1; line++) {
            const uint32_t e = line == l1 ? sel_max(&s) : buf_line_end(B, line);
            add_sel(v, e, e);
        }
        view_normalize(v);
        break;
    }
    default: break;
    }
    view_reveal(v, 0);
}

/* -- moving ---------------------------------------------------------------------------------------------- */

/* Home: to the line's first text, or its start if there already. */
static uint32_t smart_home(view_t *v, uint32_t off)
{
    const int      line = buf_line_of(B, off);
    const uint32_t l0   = buf_line_start(B, line);
    const char    *s;
    const uint32_t first = l0 + (uint32_t)indent_bytes(v, line, &s);
    if (v->map_wrap) {
        int       col;
        const int row = pos_row(v, off, &col);
        const uint32_t row0 = row_pos(v, row, 0);
        if (row0 > first && off != row0) {
            return row0;
        }
    }
    return off == first ? l0 : first;
}

static uint32_t line_end_of(view_t *v, uint32_t off)
{
    const int line = buf_line_of(B, off);
    if (v->map_wrap) {
        int       col;
        const int row  = pos_row(v, off, &col);
        const uint32_t e = row_pos(v, row, 1 << 20);
        if (e < buf_line_end(B, line) && e != off) {
            return e;
        }
    }
    return buf_line_end(B, line);
}

static void move(view_t *v, int key, int shift, int ctrl)
{
    const int page = v->r.h > M.line_h ? v->r.h / M.line_h - 1 : 10;
    for (int i = 0; i < v->nsel; i++) {
        sel_t         *s = &v->sel[i];
        uint32_t       h = s->h;
        const uint32_t a = sel_min(s), b = sel_max(s);
        int            keep_col = 0;
        switch (key) {
        case KEY_LEFT:
            if (!shift && a != b) {
                h = a;
            } else if (h > 0) {
                const int line = buf_line_of(B, h);
                const uint32_t l0 = buf_line_start(B, line);
                int n;
                const char *ls = buf_line(B, line, &n);
                h = h > l0 ? l0 + (uint32_t)utf8_prev(ls, (int)(h - l0)) : h - 1;
            }
            break;
        case KEY_RIGHT:
            if (!shift && a != b) {
                h = b;
            } else if (h < D->b.len) {
                const int line = buf_line_of(B, h);
                const uint32_t l0 = buf_line_start(B, line);
                int n;
                const char *ls = buf_line(B, line, &n);
                h = h < l0 + (uint32_t)n ? l0 + (uint32_t)utf8_next(ls, n, (int)(h - l0)) : h + 1;
            }
            break;
        case KEY_CTRL_LEFT: h = word_left(v, h); break;
        case KEY_CTRL_RIGHT: h = word_right(v, h); break;
        case KEY_UP:
        case KEY_DOWN:
        case KEY_PGUP:
        case KEY_PGDN:
        case KEY_SHIFT_PGUP:
        case KEY_SHIFT_PGDN: {
            if (!shift && a != b && (key == KEY_UP || key == KEY_DOWN)) {
                h = key == KEY_UP ? a : b;
                /* then a line further, as VS Code does */
            }
            int       col;
            int       row = pos_row(v, h, &col);
            const int c   = s->col >= 0 ? s->col : col;
            const int up  = key == KEY_UP || key == KEY_PGUP || key == KEY_SHIFT_PGUP;
            const int step = key == KEY_UP || key == KEY_DOWN ? 1 : page;
            int       to   = row + (up ? -step : step);
            /* not onto a zone */
            int seg;
            while (to >= 0 && to < v->nrows) {
                row_line(v, to, &seg);
                if (seg >= 0) {
                    break;
                }
                to += up ? -1 : 1;
            }
            if (to < 0) {
                h = 0;
            } else if (to >= v->nrows) {
                h = D->b.len;
            } else {
                h = row_pos(v, to, c);
            }
            s->col   = c;
            keep_col = 1;
            if (key != KEY_UP && key != KEY_DOWN) {
                v->scroll_y += (int64_t)(up ? -step : step) * M.line_h;
                v->target_y = v->scroll_y;
                clamp_scroll(v);
            }
            break;
        }
        case KEY_HOME: h = ctrl ? 0 : smart_home(v, h); break;
        case KEY_END: h = ctrl ? D->b.len : line_end_of(v, h); break;
        default: break;
        }
        if (!keep_col) {
            s->col = -1;
        }
        s->h = h;
        if (!shift) {
            s->a = h;
        }
    }
    view_normalize(v);
    view_reveal(v, 0);
}

/* -- keys -------------------------------------------------------------------------------------------- */

int view_key(view_t *v, const gui_event_t *e)
{
    if (v == NULL || v->doc == NULL || v->kind != VIEW_TEXT) {
        return 0;
    }
    const int shift = (e->mods & MOD_SHIFT) != 0, ctrl = (e->mods & MOD_CTRL) != 0, alt = (e->mods & MOD_ALT) != 0;
    const int letter = (e->mods & MOD_LETTER) != 0;
    const int k      = e->key;
    if (D->binary) {
        return 0;
    }
    v->blink_t0 = code_now();
    /* Moving, with or without Shift. */
    if (!alt && (k == KEY_LEFT || k == KEY_RIGHT || k == KEY_CTRL_LEFT || k == KEY_CTRL_RIGHT || k == KEY_HOME ||
                 k == KEY_END || k == KEY_PGUP || k == KEY_PGDN || k == KEY_SHIFT_PGUP || k == KEY_SHIFT_PGDN ||
                 ((k == KEY_UP || k == KEY_DOWN) && !ctrl))) {
        doc_break(D);
        move(v, k, shift || k == KEY_SHIFT_PGUP || k == KEY_SHIFT_PGDN, ctrl);
        return 1;
    }
    if (ctrl && !alt && (k == KEY_UP || k == KEY_DOWN)) {
        v->scroll_y += k == KEY_UP ? -M.line_h : M.line_h;
        v->target_y = v->scroll_y;
        clamp_scroll(v);
        return 1;
    }
    if (alt && !ctrl && (k == KEY_UP || k == KEY_DOWN)) {
        view_command(v, shift ? (k == KEY_UP ? VC_COPY_UP : VC_COPY_DOWN) : (k == KEY_UP ? VC_MOVE_UP : VC_MOVE_DOWN));
        return 1;
    }
    if (alt && ctrl && (k == KEY_UP || k == KEY_DOWN)) {
        view_command(v, k == KEY_UP ? VC_CURSOR_UP : VC_CURSOR_DOWN);
        view_reveal(v, 0);
        return 1;
    }
    if (alt && shift && (k == 'A' || k == 'a')) {
        view_command(v, VC_BLOCK_COMMENT);
        return 1;
    }
    if (alt && shift && (k == 'I' || k == 'i')) {
        view_command(v, VC_CURSORS_AT_ENDS);
        return 1;
    }
    if (ctrl && letter) {
        switch (k) {
        case 0x1A: view_command(v, shift ? VC_REDO : VC_UNDO); return 1; /* Ctrl+Z */
        case 0x19: view_command(v, VC_REDO); return 1;                    /* Ctrl+Y */
        case 0x01: view_command(v, VC_SELECT_ALL); return 1;              /* Ctrl+A */
        case 0x03: view_command(v, VC_COPY); return 1;                    /* Ctrl+C */
        case 0x18: view_command(v, VC_CUT); return 1;                     /* Ctrl+X */
        case 0x16: view_command(v, VC_PASTE); return 1;                   /* Ctrl+V */
        case 0x04: view_command(v, VC_ADD_NEXT); return 1;                /* Ctrl+D */
        case 0x0C:
            if (shift) {
                view_command(v, VC_ADD_ALL);                              /* Ctrl+Shift+L */
                return 1;
            }
            return 0;
        case 0x0B:
            if (shift) {
                view_command(v, VC_DELETE_LINE);                          /* Ctrl+Shift+K */
                return 1;
            }
            return 0;
        case 0x0A:
            return 0;                                                     /* Ctrl+J is the panel */
        default: break;
        }
    }
    if (ctrl && !letter && k == '\n') {
        view_command(v, shift ? VC_INSERT_ABOVE : VC_INSERT_BELOW);
        return 1;
    }
    if (ctrl && (k == '/' || k == '?')) {
        view_command(v, VC_COMMENT);
        return 1;
    }
    if (ctrl && !shift && (k == ']' || k == '[')) {
        view_command(v, k == ']' ? VC_INDENT : VC_OUTDENT);
        return 1;
    }
    if (ctrl && shift && (k == '{' || k == '}')) {
        view_command(v, k == '{' ? VC_FOLD : VC_UNFOLD);
        return 1;
    }
    if (ctrl && shift && k == '|') {
        view_command(v, VC_JUMP_BRACKET);
        return 1;
    }
    if (k == '\b' && !(ctrl && letter)) {
        delete_dir(v, 1, ctrl);
        view_reveal(v, 0);
        return 1;
    }
    if (k == KEY_DELETE || k == KEY_CTRL_DELETE) {
        if (shift && k == KEY_DELETE) {
            view_command(v, VC_CUT);
            return 1;
        }
        delete_dir(v, 0, k == KEY_CTRL_DELETE);
        view_reveal(v, 0);
        return 1;
    }
    if (k == '\n' && !ctrl && !alt) {
        newline(v, 0);
        view_reveal(v, 0);
        return 1;
    }
    if (k == '\t' && !ctrl && !alt) {
        tab_key(v);
        view_reveal(v, 0);
        return 1;
    }
    if (k == KEY_SHIFT_TAB && !ctrl) {
        view_command(v, VC_OUTDENT);
        return 1;
    }
    if (k == 0x1B) {
        if (v->nsel > 1) {
            const sel_t keep = *P(v);
            view_set_sel(v, &keep, 1);
            return 1;
        }
        if (v->sel[0].a != v->sel[0].h) {
            v->sel[0].a = v->sel[0].h;
            return 1;
        }
        return 0;
    }
    if (k == KEY_INSERT && shift) {
        view_command(v, VC_PASTE);
        return 1;
    }
    if (k == KEY_INSERT && ctrl) {
        view_command(v, VC_COPY);
        return 1;
    }
    if (!ctrl && k >= 0x20 && k < 0x7F && (!alt || shift)) {
        if (alt) {
            return 0;
        }
        /* A word ends: the next typing is a step of its own. */
        if (k == ' ' && P(v)->h > 0 && is_word((unsigned char)buf_at(B, P(v)->h - 1))) {
            doc_break(D);
        }
        type_char(v, (char)k);
        view_reveal(v, 0);
        return 1;
    }
    return 0;
}

/* -- the mouse ------------------------------------------------------------------------------------------- */

static int      last_click_n;
static uint64_t last_click_ms;
static int      last_click_x, last_click_y;
static int      drag_text;      /* dragging the selection to move it */
static uint32_t drag_text_at;

uint32_t view_offset_at(view_t *v, int x, int y)
{
    layout(v);
    const int row = (int)((v->scroll_y + (y - v->r.y)) / M.line_h);
    const int col = (int)((((int64_t)(x - v->r.x + v->scroll_x) << 6) + M.cell26 / 2) / (M.cell26 > 0 ? M.cell26 : 512));
    return row_pos(v, row < 0 ? 0 : row, col < 0 ? 0 : col);
}

static void select_drag(view_t *v, int x, int y)
{
    const uint32_t off = view_offset_at(v, x, y);
    sel_t         *s   = P(v);
    if (v->drag == 4) {
        /* A box: a cursor a line, from the column it started at to this one. */
        const int row1 = (int)((v->scroll_y + (y - v->r.y)) / M.line_h);
        const int col1 = (int)((((int64_t)(x - v->r.x + v->scroll_x) << 6) + M.cell26 / 2) / M.cell26);
        int       seg;
        const int l1   = row_line(v, row1 < 0 ? 0 : row1, &seg);
        const int a    = v->box_line0 < l1 ? v->box_line0 : l1, b = v->box_line0 < l1 ? l1 : v->box_line0;
        v->nsel        = 0;
        for (int line = a; line <= b && line < D->b.nlines; line++) {
            const uint32_t p0 = view_off_of_col(v, line, v->box_col0), p1 = view_off_of_col(v, line, col1 < 0 ? 0 : col1);
            add_sel(v, p0, p1);
        }
        if (v->nsel == 0) {
            add_sel(v, off, off);
        }
        view_normalize(v);
        return;
    }
    if (v->drag == 2) {
        uint32_t a, b;
        view_word_at(v, off, &a, &b);
        const uint32_t fa = sel_min(&v->drag_from), fb = sel_max(&v->drag_from);
        if (off < fa) {
            s->a = fb, s->h = a;
        } else {
            s->a = fa, s->h = b > fb ? b : fb;
        }
    } else if (v->drag == 3) {
        const int      line = buf_line_of(B, off);
        const uint32_t fa = sel_min(&v->drag_from), fb = sel_max(&v->drag_from);
        const uint32_t l0 = buf_line_start(B, line);
        const uint32_t l1 = line + 1 < D->b.nlines ? buf_line_start(B, line + 1) : D->b.len;
        if (l0 < fa) {
            s->a = fb, s->h = l0;
        } else {
            s->a = fa, s->h = l1 > fb ? l1 : fb;
        }
    } else {
        s->h = off;
    }
    s->col = -1;
}

static int gutter_hit(view_t *v, int x)
{
    return x < v->r.x && x >= v->area.x;
}

void view_mouse(view_t *v, const gui_event_t *e, int mods)
{
    if (v == NULL || v->doc == NULL || D->binary) {
        return;
    }
    layout(v);
    const int shift = (mods & MOD_SHIFT) != 0, alt = (mods & MOD_ALT) != 0, ctrl = (mods & MOD_CTRL) != 0;
    v->blink_t0     = code_now();
    switch (e->type) {
    case GUI_MOUSE_DOWN: {
        if (e->button != MOUSE_LEFT) {
            return;
        }
        const uint64_t now = code_now();
        int            n   = 1;
        if (now - last_click_ms < 450 && e->x - last_click_x < 6 && last_click_x - e->x < 6 &&
            e->y - last_click_y < 6 && last_click_y - e->y < 6) {
            n = last_click_n % 3 + 1;
        }
        last_click_n  = n;
        last_click_ms = now;
        last_click_x  = e->x;
        last_click_y  = e->y;
        doc_break(D);
        if (gutter_hit(v, e->x)) {
            int       seg;
            const int line = view_line_of_y(v, e->y, &seg);
            if (line >= D->b.nlines) {
                return;
            }
            if (e->x >= v->r.x - FOLD_W && doc_fold_at(D, line) >= 0) {
                doc_toggle_fold(D, line, -1);
                v->map_dirty = 1;
                const uint32_t h = P(v)->h;
                if (doc_line_hidden(D, buf_line_of(B, h))) {
                    view_select(v, buf_line_end(B, line), buf_line_end(B, line));
                }
                return;
            }
            /* The line number: the line selected, and lines as the pointer moves. */
            const uint32_t l0 = buf_line_start(B, line);
            const uint32_t l1 = line + 1 < D->b.nlines ? buf_line_start(B, line + 1) : D->b.len;
            if (shift) {
                P(v)->h = l1;
            } else {
                view_select(v, l0, l1);
            }
            v->drag_from = (sel_t){ l0, l1, -1 };
            v->drag      = 3;
            return;
        }
        const uint32_t off = view_offset_at(v, e->x, e->y);
        if (ctrl && !shift && !alt) {
            view_select(v, off, off);
            intel_definition(v, off, 0);
            return;
        }
        if (alt && shift) {
            /* A box, from here. */
            int       seg;
            v->box_line0 = view_line_of_y(v, e->y, &seg);
            v->box_col0  = (int)((((int64_t)(e->x - v->r.x + v->scroll_x) << 6) + M.cell26 / 2) / M.cell26);
            v->drag      = 4;
            select_drag(v, e->x, e->y);
            return;
        }
        if (alt) {
            /* Another cursor here - or this one gone, if there is one. */
            for (int i = 0; i < v->nsel && v->nsel > 1; i++) {
                if (v->sel[i].h == off && v->sel[i].a == off) {
                    memmove(&v->sel[i], &v->sel[i + 1], (size_t)(v->nsel - i - 1) * sizeof(sel_t));
                    v->nsel--;
                    v->primary = 0;
                    return;
                }
            }
            add_sel(v, off, off);
            v->drag      = 1;
            v->drag_from = *P(v);
            view_normalize(v);
            return;
        }
        if (n == 1 && !shift && v->nsel == 1 && v->sel[0].a != v->sel[0].h && off > sel_min(&v->sel[0]) &&
            off < sel_max(&v->sel[0])) {
            /* Inside the selection: perhaps a drag of it, to move it. */
            drag_text    = 1;
            drag_text_at = off;
            v->drag      = 0;
            return;
        }
        if (shift) {
            P(v)->h = off;
            v->drag = 1;
            v->drag_from = (sel_t){ P(v)->a, P(v)->a, -1 };
            return;
        }
        if (n == 2) {
            uint32_t a, b;
            view_word_at(v, off, &a, &b);
            view_select(v, a, b);
            v->drag_from = (sel_t){ a, b, -1 };
            v->drag      = 2;
        } else if (n == 3) {
            const int      line = buf_line_of(B, off);
            const uint32_t l0   = buf_line_start(B, line);
            const uint32_t l1   = line + 1 < D->b.nlines ? buf_line_start(B, line + 1) : D->b.len;
            view_select(v, l0, l1);
            v->drag_from = (sel_t){ l0, l1, -1 };
            v->drag      = 3;
        } else {
            view_select(v, off, off);
            v->drag_from = *P(v);
            v->drag      = 1;
        }
        return;
    }
    case GUI_MOUSE_MOVE:
        if (!(e->buttons & MOUSE_LEFT)) {
            if (gutter_hit(v, e->x)) {
                int seg;
                const int line = view_line_of_y(v, e->y, &seg);
                if (line != v->hover_line) {
                    v->hover_line = line;
                    code_redraw();
                }
            } else if (v->hover_line != -1) {
                v->hover_line = -1;
                code_redraw();
            }
            return;
        }
        if (drag_text) {
            drag_text_at = view_offset_at(v, e->x, e->y);
            code_redraw();
            return;
        }
        if (v->drag) {
            select_drag(v, e->x, e->y);
            code_redraw();
        }
        return;
    case GUI_MOUSE_UP:
        if (drag_text) {
            drag_text = 0;
            const uint32_t at = view_offset_at(v, e->x, e->y);
            const uint32_t a = sel_min(&v->sel[0]), b = sel_max(&v->sel[0]);
            if (at > a && at < b) {
                view_select(v, at, at); /* a click, not a drag */
                return;
            }
            char *t = buf_dup(B, a, b - a);
            if (t == NULL) {
                return;
            }
            const uint32_t n = b - a;
            doc_begin(D, EK_OTHER, v);
            if (ctrl) {
                doc_replace(D, at, 0, t, n);
                view_select(v, at, at + n);
            } else if (at >= b) {
                doc_replace(D, at, 0, t, n);
                doc_replace(D, a, n, "", 0);
                view_select(v, at - n, at);
            } else {
                doc_replace(D, a, n, "", 0);
                doc_replace(D, at, 0, t, n);
                view_select(v, at, at + n);
            }
            doc_end(D, v);
            kfree(t);
            return;
        }
        v->drag = 0;
        return;
    default: return;
    }
}

/* While selecting past the top or the bottom, the text scrolls. */
int view_drag_scroll(view_t *v, int y)
{
    if (!v->drag) {
        return 0;
    }
    int dy = 0;
    if (y < v->r.y) {
        dy = (y - v->r.y) / 2 - 2;
    } else if (y > v->r.y + v->r.h) {
        dy = (y - v->r.y - v->r.h) / 2 + 2;
    }
    if (dy == 0) {
        return 0;
    }
    v->scroll_y += dy;
    v->target_y = v->scroll_y;
    clamp_scroll(v);
    return 1;
}

int view_drag_text(uint32_t *at)
{
    *at = drag_text_at;
    return drag_text;
}

/* -- drawing -------------------------------------------------------------------------------------------- */

static int x_of_col(view_t *v, int col)
{
    return v->r.x + (int)(((int64_t)col * M.cell26) >> 6) - v->scroll_x;
}

/* Under a problem's range: a stitched line, dashes of three pixels with a
 * gap of one, two pixels deep - not a wave. */
static void squiggle(canvas_t *c, int x0, int x1, int y, uint32_t color)
{
    for (int x = x0; x < x1; x += 4) {
        gfx_fill(c, x, y + 1, x + 3 <= x1 ? 3 : x1 - x, 2, color);
    }
}

/* The tokens of a line, and the colour of each bracket by its depth. */
static int line_tokens(view_t *v, int line, const char *s, int n, tok_t *toks, uint8_t *colors)
{
    lstate_t       st    = doc_lstate(D, line);
    uint32_t       state = st.lex;
    int            depth = st.depth;
    const int      nt    = lang_tokenize(D->lang, s, n > 20000 ? 20000 : n, &state, toks, TOKS_MAX);
    for (int k = 0; k < nt; k++) {
        colors[k] = toks[k].k;
        if (toks[k].k == TK_BRACKET) {
            const char ch = s[toks[k].x];
            if (is_open(ch)) {
                colors[k] = (uint8_t)(100 + depth % 3);
                depth++;
            } else {
                depth--;
                colors[k] = depth < 0 ? TK_INVALID : (uint8_t)(100 + depth % 3);
                depth     = depth < 0 ? 0 : depth;
            }
            if (!S.bracket_colors) {
                colors[k] = TK_PUNCT;
            }
        }
    }
    return nt;
}

static uint32_t token_color(int k)
{
    if (k >= 100) {
        return T->brackets[k - 100];
    }
    return T->tok[k];
}

/* The visible matches of a word: whole, for the word under the cursor. */
static void draw_word_marks(view_t *v, canvas_t *c, int line, const char *s, int n, int from, int to, int y,
                            const char *w, int wn, int whole, int c0, int ind)
{
    if (wn <= 0 || wn > n) {
        return;
    }
    for (int i = from; i + wn <= to + (to == n ? 0 : 0) && i + wn <= n; i++) {
        if (memcmp(s + i, w, (size_t)wn) != 0) {
            continue;
        }
        if (whole && ((i > 0 && is_word((unsigned char)s[i - 1])) || (i + wn < n && is_word((unsigned char)s[i + wn])))) {
            continue;
        }
        const uint32_t ls = buf_line_start(B, line);
        const int      ca = view_col_of(v, line, ls + (uint32_t)i) - c0 + ind;
        const int      cb = view_col_of(v, line, ls + (uint32_t)(i + wn)) - c0 + ind;
        gfx_chamfer(c, x_of_col(v, ca), y, x_of_col(v, cb) - x_of_col(v, ca), M.line_h, 2, CORNERS_ALL, GFX_RGB(T->word_hl));
        i += wn - 1;
    }
}

static void draw_minimap(view_t *v, canvas_t *c, rect_t r, int top_row, int rows_visible)
{
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->bg));
    const int rows_fit = r.h / 2;
    int       first    = 0;
    if (v->nrows > rows_fit) {
        const int64_t span = (int64_t)v->nrows - rows_visible;
        first = span > 0 ? (int)((int64_t)top_row * (v->nrows - rows_fit) / span) : 0;
        first = first < 0 ? 0 : first > v->nrows - rows_fit ? v->nrows - rows_fit : first;
    }
    static tok_t   toks[TOKS_MAX];
    static uint8_t colors[TOKS_MAX];
    const int      ts = tabsz(v);
    for (int rr = 0; rr < rows_fit && first + rr < v->nrows; rr++) {
        int       seg;
        const int line = row_line(v, first + rr, &seg);
        if (line >= D->b.nlines || seg != 0) {
            continue; /* a wrapped line's further rows, and zones, stay blank */
        }
        int         n;
        const char *s  = buf_line(B, line, &n);
        const int   nt = line_tokens(v, line, s, n, toks, colors);
        const int   y  = r.y + rr * 2;
        int         col = 0;
        for (int k = 0; k < nt; k++) {
            const tok_t *t = &toks[k];
            int          run0 = -1;
            for (int i = t->x; i < t->x + t->n && col < r.w - 4; i++) {
                const char ch = s[i];
                if (((unsigned char)ch & 0xC0) == 0x80) {
                    continue;
                }
                if (ch == ' ' || ch == '\t') {
                    if (run0 >= 0) {
                        gfx_fill(c, r.x + 2 + run0, y, col - run0, 2, gfx_rgba(token_color(colors[k]), 150));
                        run0 = -1;
                    }
                    col = ch == '\t' ? (col / ts + 1) * ts : col + 1;
                    continue;
                }
                if (run0 < 0) {
                    run0 = col;
                }
                col++;
            }
            if (run0 >= 0) {
                gfx_fill(c, r.x + 2 + run0, y, col - run0, 2, gfx_rgba(token_color(colors[k]), 150));
            }
        }
    }
    /* The part shown, as a shade over the map. */
    const int sy = r.y + (top_row - first) * 2;
    const int hover = hit_hover(H_MINIMAP, 0, 0);
    gfx_fill(c, r.x, sy, r.w, rows_visible * 2, gfx_rgba(T->dark ? 0xFFFFFF : 0x000000, hover ? 16 : 8));
    gfx_fill(c, r.x, sy, 2, rows_visible * 2, GFX_RGB(T->accent));
    v->pinned_col = first; /* remembered for clicks on the map */
}

/* The scrollbar (DESIGN.md 5): no track, a thumb of six pixels with its
 * corners cut, widening to ten under the pointer; beside it, the marks of
 * the whole file - problems as small diamonds, matches, the cursors. */
static void draw_scrollbar(view_t *v, canvas_t *c, rect_t r, int rows_visible)
{
    const int total = v->nrows + rows_visible - 1;
    if (total <= 0) {
        return;
    }
    if (C->find.open && C->find.view == v) {
        int last = -100;
        for (int i = 0; i < C->find.nmatch; i++) {
            int       col;
            const int row = pos_row(v, C->find.starts[i], &col);
            const int y   = r.y + (int)((int64_t)row * r.h / total);
            if (y != last) {
                gfx_fill(c, r.x + 1, y, 4, 2, GFX_RGB(T->find_match));
                last = y;
            }
        }
    }
    for (int i = 0; i < v->nsel; i++) {
        int       col;
        const int row = pos_row(v, v->sel[i].h, &col);
        const int y   = r.y + (int)((int64_t)row * r.h / total);
        gfx_fill(c, r.x + 1, y, r.w - 2, 1, GFX_RGB(T->accent));
    }
    if (v->nrows > 1 || rows_visible < v->nrows) {
        int       th = (int)((int64_t)r.h * rows_visible / total);
        th           = th < 24 ? 24 : th;
        const int64_t maxs = max_scroll(v);
        const int ty = r.y + (maxs > 0 ? (int)((int64_t)(r.h - th) * v->scroll_y / maxs) : 0);
        const int hover = hit_hover(H_VSCROLL, 0, 0) || C->capture == H_VSCROLL;
        const int tw = hover ? 10 : 6;
        if (th < r.h) {
            gfx_chamfer(c, r.x + r.w - tw - 1, ty, tw, th, 2, CORNERS_ALL,
                        gfx_rgba(hover ? T->scroll_hover : T->scroll, hover ? 150 : 102));
        }
    }
    /* Problems over the thumb, so that they always show. */
    for (int i = 0; i < D->ndiags; i++) {
        const diag_t *d = &D->diags[i];
        int           col;
        const int     row = pos_row(v, d->a, &col);
        const int     y   = r.y + (int)((int64_t)row * r.h / total);
        gfx_diamond(c, r.x + r.w - 4, y + 2, 3, GFX_RGB(d->sev == SEV_ERROR ? T->error : T->warning));
    }
}

void view_draw(view_t *v, canvas_t *c, rect_t r, int focused)
{
    v->area = r;
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->bg));
    if (D->binary) {
        const int x = r.x + 56, y = r.y + 64;
        icon(c, IC_FILE, x + 12, y - 6, 24, GFX_RGB(T->fg3));
        text_draw(c, face_bold, 15, x + 36, y, GFX_RGB(T->fg), "Not shown as text");
        text_draw(c, face_regular, UI_SIZE, x + 36, y + 24, GFX_RGB(T->fg2),
                  "The file has bytes that are not text: it is binary, or not in UTF-8.");
        const rect_t b = rect_make(x + 36, y + 40, 136, 30);
        code_button(c, b, "Open as text", 1, hit_hover(H_EDITOR, -2, 0));
        hit_add(b, H_EDITOR, -2, 0, CURSOR_ARROW);
        return;
    }
    /* The parts: gutter | text | minimap | scrollbar. */
    char digits[16];
    const int nd     = ksnprintf(digits, sizeof(digits), "%d", D->b.nlines);
    const int num_w  = S.line_numbers ? (nd < 3 ? 3 : nd) * M.cell + 6 : 0;
    v->gutter_w      = GLYPH_W + num_w + FOLD_W + 4;
    const int mini_w = S.minimap && r.w > 600 ? MINIMAP_W : 0;
    v->r             = rect_make(r.x + v->gutter_w, r.y, r.w - v->gutter_w - mini_w - SCROLL_W, r.h);
    layout(v);
    clamp_scroll(v);
    const int rows_visible = r.h / M.line_h + 1;
    v->rows_visible        = rows_visible;
    const int top_row      = (int)(v->scroll_y / M.line_h);
    const int y_off        = (int)(v->scroll_y % M.line_h);
    canvas_t  text_c       = *c;
    text_c.clip            = rect_intersect(c->clip, rect_make(c->ox + v->r.x, c->oy + v->r.y, v->r.w, v->r.h));
    canvas_t gut_c         = *c;
    gut_c.clip             = rect_intersect(c->clip, rect_make(c->ox + r.x, c->oy + r.y, v->gutter_w, r.h));

    /* What the cursor marks: its lines, its word, its bracket. */
    const sel_t   *p        = P(v);
    const int      cur_line = buf_line_of(B, p->h);
    char           word[64];
    int            wn = 0, whole = 0;
    if (p->a == p->h) {
        uint32_t a, b;
        view_word_at(v, p->h, &a, &b);
        if (b > a && b - a < sizeof(word)) {
            buf_copy(B, a, b - a, word);
            wn    = (int)(b - a);
            whole = 1;
        }
    } else if (sel_max(p) - sel_min(p) < sizeof(word) && buf_line_of(B, sel_min(p)) == buf_line_of(B, sel_max(p))) {
        buf_copy(B, sel_min(p), sel_max(p) - sel_min(p), word);
        wn = (int)(sel_max(p) - sel_min(p));
        int nonblank = 0;
        for (int i = 0; i < wn; i++) {
            nonblank |= word[i] != ' ' && word[i] != '\t';
        }
        wn = nonblank ? wn : 0;
    }
    /* the bracket pair at the cursor: found once for a text and a place */
    static view_t  *br_view;
    static uint32_t br_version, br_at;
    static int64_t  br_a = -1, br_b = -1;
    if (br_view != v || br_version != D->b.version || br_at != p->h) {
        br_view    = v;
        br_version = D->b.version;
        br_at      = p->h;
        br_a = br_b = -1;
        if (p->a == p->h && !D->large) {
            br_b = match_bracket(v, p->h);
            if (br_b >= 0) {
                br_a = p->h;
            } else if (p->h > 0) {
                br_b = match_bracket(v, p->h - 1);
                br_a = br_b >= 0 ? (int64_t)p->h - 1 : -1;
            }
        }
    }
    if (p->a != p->h) {
        br_a = br_b = -1;
    }
    /* The indent guide the cursor is in. */
    const int ts = tabsz(v);
    int       act_col = -1, act_from = -1, act_to = -1;
    if (S.guides) {
        const char *s;
        int         n;
        buf_line(B, cur_line, &n);
        const int ib  = indent_bytes(v, cur_line, &s);
        int       ind = ib == n ? -1 : view_col_of(v, cur_line, buf_line_start(B, cur_line) + (uint32_t)ib);
        if (ind > 0) {
            act_col  = ((ind - 1) / ts) * ts;
            act_from = act_to = cur_line;
            for (int l = cur_line - 1; l >= 0 && cur_line - l < 300; l--) {
                const char *ls2;
                int         n2;
                buf_line(B, l, &n2);
                const int ib2 = indent_bytes(v, l, &ls2);
                if (ib2 == n2) {
                    continue;
                }
                if (view_col_of(v, l, buf_line_start(B, l) + (uint32_t)ib2) <= act_col) {
                    break;
                }
                act_from = l;
            }
            for (int l = cur_line + 1; l < D->b.nlines && l - cur_line < 300; l++) {
                const char *ls2;
                int         n2;
                buf_line(B, l, &n2);
                const int ib2 = indent_bytes(v, l, &ls2);
                if (ib2 == n2) {
                    continue;
                }
                if (view_col_of(v, l, buf_line_start(B, l) + (uint32_t)ib2) <= act_col) {
                    break;
                }
                act_to = l;
            }
        }
    }
    uint32_t  drop_at;
    const int dropping = view_drag_text(&drop_at) && C->capture == H_EDITOR;

    static tok_t   toks[TOKS_MAX];
    static uint8_t colors[TOKS_MAX];
    static int     starts[SEGS_MAX];
    int            prev_indent = 0;

    for (int rr = 0; rr <= rows_visible; rr++) {
        const int row = top_row + rr;
        if (row >= v->nrows) {
            break;
        }
        const int y = r.y + rr * M.line_h - y_off;
        int       seg;
        const int line = row_line(v, row, &seg);
        if (seg < 0) {
            /* A zone's row: drawn whole, at its first. */
            int zrow = -1 - seg, zi = -1, acc = 0;
            for (int i = 0; i < v->nzones; i++) {
                if (v->zones[i].line != line) {
                    continue;
                }
                if (zrow < acc + v->zones[i].rows) {
                    zi = i;
                    break;
                }
                acc += v->zones[i].rows;
            }
            if (zi >= 0 && (zrow == acc || rr == 0)) {
                zone_t      *z  = &v->zones[zi];
                const int    zy = y - (zrow - acc) * M.line_h;
                const rect_t zr = rect_make(r.x, zy, v->r.x + v->r.w - r.x, z->rows * M.line_h);
                canvas_t     zc = *c;
                zc.clip         = rect_intersect(c->clip, rect_make(c->ox + r.x, c->oy + r.y, r.w - mini_w - SCROLL_W, r.h));
                if (z->kind == ZONE_DELETED) {
                    ai_diff_draw_zone(v, &zc, z, zr);
                } else if (z->kind == ZONE_PEEK) {
                    intel_peek_draw_zone(v, &zc, z, zr);
                } else if (z->kind == ZONE_GHOST) {
                    ai_ghost_draw_zone(v, &zc, z, zr);
                } else {
                    ai_inline_draw_zone(v, &zc, z, zr);
                }
            }
            continue;
        }
        if (line >= D->b.nlines) {
            continue;
        }
        int            n;
        const char    *s    = buf_line(B, line, &n);
        const uint32_t ls   = buf_line_start(B, line);
        int            ind  = 0;
        const int      nseg = v->map_wrap ? segments(v, line, starts, &ind) : 1;
        if (!v->map_wrap) {
            starts[0] = 0;
        }
        const int sa  = starts[seg < nseg ? seg : nseg - 1];
        const int sb  = seg + 1 < nseg ? starts[seg + 1] : n;
        const int c0  = seg > 0 ? view_col_of(v, line, ls + (uint32_t)sa) : 0;
        const int sh  = seg > 0 ? ind : 0; /* the columns a wrapped row is moved right */

        /* Under the text: the line's own colour, selections, matches. */
        const int is_cur = line == cur_line;
        const int added  = ai_diff_line_kind(D, line);
        if (added) {
            gfx_fill(&text_c, v->r.x, y, v->r.w, M.line_h, gfx_rgba(T->added_line, 255));
        }
        if (is_cur && p->a == p->h && v->nsel == 1 && seg == 0) {
            if (focused) {
                gfx_fill(c, r.x + GLYPH_W, y, r.w - GLYPH_W - SCROLL_W, M.line_h, GFX_RGB(T->line_hl));
            }
            gfx_fill(&gut_c, r.x + GLYPH_W - 4, y, 2, M.line_h, GFX_RGB(focused ? T->accent : T->fg3));
        }
        if (wn > 0) {
            draw_word_marks(v, &text_c, line, s, n, sa, sb, y, word, wn, whole, c0, sh);
        }
        if (C->find.open && C->find.view == v && C->find.nmatch > 0) {
            /* the matches on this row, by bisection */
            int lo = 0, hi = C->find.nmatch;
            while (lo < hi) {
                const int mid = (lo + hi) / 2;
                if (C->find.ends[mid] <= ls + (uint32_t)sa) {
                    lo = mid + 1;
                } else {
                    hi = mid;
                }
            }
            for (int i = lo; i < C->find.nmatch && C->find.starts[i] < ls + (uint32_t)sb + (sb == n ? 1 : 0); i++) {
                const uint32_t ma = C->find.starts[i] < ls + (uint32_t)sa ? ls + (uint32_t)sa : C->find.starts[i];
                const uint32_t mb = C->find.ends[i] > ls + (uint32_t)sb ? ls + (uint32_t)sb : C->find.ends[i];
                const int      xa = x_of_col(v, view_col_of(v, line, ma) - c0 + sh);
                const int      xb = x_of_col(v, view_col_of(v, line, mb) - c0 + sh);
                const int      cur = i + 1 == C->find.current;
                if (cur) {
                    gfx_chamfer(&text_c, xa, y, xb - xa > 2 ? xb - xa : 2, M.line_h, 2, CORNERS_ALL, gfx_rgba(T->find_match, 110));
                    gfx_chamfer_stroke(&text_c, xa, y, xb - xa > 2 ? xb - xa : 2, M.line_h, 2, CORNERS_ALL, GFX_RGB(T->find_match));
                } else {
                    gfx_chamfer(&text_c, xa, y, xb - xa > 2 ? xb - xa : 2, M.line_h, 2, CORNERS_ALL, gfx_rgba(T->find_hl, 150));
                }
            }
        }
        for (int i = 0; i < v->nsel; i++) {
            const sel_t   *q  = &v->sel[i];
            const uint32_t qa = sel_min(q), qb = sel_max(q);
            if (qa == qb || qb < ls + (uint32_t)sa || qa > ls + (uint32_t)sb) {
                continue;
            }
            const uint32_t a  = qa < ls + (uint32_t)sa ? ls + (uint32_t)sa : qa;
            const uint32_t b  = qb > ls + (uint32_t)sb ? ls + (uint32_t)sb : qb;
            int            xa = x_of_col(v, view_col_of(v, line, a) - c0 + sh);
            int            xb = x_of_col(v, view_col_of(v, line, b) - c0 + sh);
            if (qb > ls + (uint32_t)n && seg == nseg - 1) {
                xb += M.cell / 2 + 2; /* the newline is selected too */
            }
            if (xb > xa) {
                gfx_chamfer(&text_c, xa, y, xb - xa, M.line_h, 2, CORNERS_ALL,
                            GFX_RGB(focused ? T->sel_bg : T->sel_bg_inactive));
            }
        }
        if (br_a >= 0) {
            for (int k = 0; k < 2; k++) {
                const uint32_t at = (uint32_t)(k == 0 ? br_a : br_b);
                if (at >= ls + (uint32_t)sa && at < ls + (uint32_t)sb) {
                    const int xa = x_of_col(v, view_col_of(v, line, at) - c0 + sh);
                    gfx_fill(&text_c, xa, y, M.cell, M.line_h, gfx_rgba(T->bracket_match, 50));
                    gfx_fill(&text_c, xa, y + M.line_h - 2, M.cell, 2, GFX_RGB(T->accent));
                }
            }
        }

        /* Indent guides, through blank lines at the indentation around them. */
        if (S.guides && seg == 0) {
            const char *is;
            const int   ib    = indent_bytes(v, line, &is);
            int         guide = ib == n ? -1 : view_col_of(v, line, ls + (uint32_t)ib);
            if (guide < 0) {
                int next = 0;
                for (int l = line + 1; l < D->b.nlines && l - line < 200; l++) {
                    const char *ls2;
                    int         n2;
                    buf_line(B, l, &n2);
                    const int ib2 = indent_bytes(v, l, &ls2);
                    if (ib2 < n2) {
                        next = view_col_of(v, l, buf_line_start(B, l) + (uint32_t)ib2);
                        break;
                    }
                }
                guide = prev_indent < next ? prev_indent : next;
                s     = buf_line(B, line, &n);
            } else {
                prev_indent = guide;
            }
            for (int g = 0; g < guide; g += ts) {
                const int active = g == act_col && line >= act_from && line <= act_to;
                gfx_fill(&text_c, x_of_col(v, g), y, 1, M.line_h,
                         GFX_RGB(active ? T->indent_guide_active : T->indent_guide));
            }
        }

        /* The text. A line too long to colour (tokens count in 16 bits) is
         * drawn plain, only the columns that show. */
        const int nt   = n > 20000 ? 0 : line_tokens(v, line, s, n, toks, colors);
        const int base = y + M.ascent;
        if (n > 20000) {
            const int lv0 = (int)(((int64_t)v->scroll_x << 6) / M.cell26) - 1;
            const int lv1 = lv0 + (int)(((int64_t)v->r.w << 6) / M.cell26) + 3;
            int       col = c0, run = -1, run_col = 0;
            int       from = sa;
            if (!v->map_wrap && lv0 > 0) {
                from = long_off_of_col(v, line, s, n, lv0, &col);
            }
            for (int i = from;; i = utf8_next(s, n, i)) {
                const int stop = i >= sb || col > lv1 || s[i] == '\t';
                if ((stop || col < lv0) && run >= 0) {
                    text_draw_cells(&text_c, code_face, M.size,
                                    ((int32_t)(v->r.x - v->scroll_x) << 6) + (int32_t)(run_col - c0 + sh) * M.cell26, base,
                                    GFX_RGB(T->tok[TK_TEXT]), s + run, i - run, M.cell26);
                    run = -1;
                }
                if (i >= sb || col > lv1) {
                    break;
                }
                if (s[i] == '\t') {
                    col = (col / ts + 1) * ts;
                    continue;
                }
                if (col >= lv0 && run < 0) {
                    run     = i;
                    run_col = col;
                }
                col++;
            }
        }
        int       col  = c0;
        const int vis0 = (int)(((int64_t)v->scroll_x << 6) / M.cell26) - 1;
        const int vis1 = vis0 + (int)(((int64_t)v->r.w << 6) / M.cell26) + 3;
        const int ghost_line = ai_ghost_line(v);
        int       ghost_x    = -1, ghost_w = 0;
        if (ghost_line == line && p->h >= ls + (uint32_t)sa && p->h <= ls + (uint32_t)sb) {
            ghost_x = x_of_col(v, view_col_of(v, line, p->h) - c0 + sh);
        }
        int pushed = 0; /* text after the cursor moves right of a suggestion */
        for (int k = 0; k < nt; k++) {
            const tok_t *t  = &toks[k];
            int          a  = t->x < sa ? sa : t->x;
            const int    b  = t->x + t->n > sb ? sb : t->x + t->n;
            if (a >= b) {
                continue;
            }
            const uint32_t color = GFX_RGB(token_color(colors[k]));
            while (a < b) {
                if (ghost_x >= 0 && !pushed && ls + (uint32_t)a >= p->h) {
                    pushed  = 1;
                    ghost_w = ai_ghost_draw(v, &text_c, line, ghost_x, y);
                }
                if (s[a] == '\t') {
                    if (S.whitespace == 2) {
                        text_draw_cells(&text_c, code_face, M.size,
                                        ((int64_t)(v->r.x - v->scroll_x + ghost_w) << 6) + (int64_t)(col - c0 + sh) * M.cell26 + 0, base,
                                        gfx_rgba(T->dark ? 0xffffff : 0x000000, 64), "\xE2\x86\x92", 3, M.cell26);
                    }
                    col = (col / ts + 1) * ts;
                    a++;
                    continue;
                }
                int e = a;
                while (e < b && s[e] != '\t' && !(ghost_x >= 0 && !pushed && ls + (uint32_t)e >= p->h && e > a)) {
                    e++;
                }
                if (col <= vis1 && col + (e - a) >= vis0) {
                    const int32_t x26 = ((int32_t)(v->r.x - v->scroll_x + (pushed ? ghost_w : 0)) << 6) +
                                        (int32_t)(col - c0 + sh) * M.cell26;
                    if (S.whitespace == 2 && (t->k == TK_TEXT)) {
                        for (int q = a; q < e; q++) {
                            if (s[q] == ' ') {
                                text_draw_cells(&text_c, code_face, M.size, x26 + (q - a) * M.cell26, base,
                                                gfx_rgba(T->dark ? 0xffffff : 0x000000, 64), "\xC2\xB7", 2, M.cell26);
                            }
                        }
                    }
                    const int cells = text_draw_cells(&text_c, code_face, M.size, x26, base, color, s + a, e - a, M.cell26);
                    if (colors[k] == TK_HEADING || colors[k] == TK_STRONG) {
                        text_draw_cells(&text_c, code_face, M.size, x26 + 20, base, color, s + a, e - a, M.cell26);
                    }
                    col += cells;
                } else {
                    for (int q = a; q < e; q = utf8_next(s, n, q)) {
                        col++;
                    }
                }
                a = e;
            }
        }
        /* Spaces in selections, when that is the setting. */
        if (S.whitespace == 1) {
            for (int i = 0; i < v->nsel; i++) {
                const uint32_t qa = sel_min(&v->sel[i]), qb = sel_max(&v->sel[i]);
                for (int q = sa; q < sb; q++) {
                    if ((s[q] == ' ' || s[q] == '\t') && ls + (uint32_t)q >= qa && ls + (uint32_t)q < qb) {
                        const int qc = view_col_of(v, line, ls + (uint32_t)q) - c0 + sh;
                        text_draw_cells(&text_c, code_face, M.size, ((int64_t)(v->r.x - v->scroll_x) << 6) + (int64_t)qc * M.cell26,
                                        base, gfx_rgba(T->dark ? 0xffffff : 0x000000, 64), s[q] == ' ' ? "\xC2\xB7" : "\xE2\x86\x92",
                                        s[q] == ' ' ? 2 : 3, M.cell26);
                    }
                }
            }
        }
        if (ghost_x >= 0 && !pushed) {
            ai_ghost_draw(v, &text_c, line, ghost_x, y);
        }
        /* A folded range: ... after its first line. */
        if (seg == nseg - 1 && doc_is_collapsed(D, line) && doc_fold_at(D, line) >= 0) {
            const int fx = x_of_col(v, view_col_of(v, line, ls + (uint32_t)n) - c0 + sh) + 6;
            gfx_chamfer(&text_c, fx, y + 3, 28, M.line_h - 6, 3, CORNERS_ALL, GFX_RGB(T->hover));
            for (int k = 0; k < 3; k++) {
                gfx_diamond(&text_c, fx + 8 + k * 6, y + M.line_h / 2, 2, GFX_RGB(T->fg2));
            }
        }
        /* Problems, under their ranges. */
        for (int i = 0; i < D->ndiags; i++) {
            const diag_t  *dg = &D->diags[i];
            uint32_t       a = dg->a, b = dg->b > dg->a ? dg->b : dg->a + 1;
            if (b <= ls + (uint32_t)sa || a > ls + (uint32_t)sb) {
                continue;
            }
            a = a < ls + (uint32_t)sa ? ls + (uint32_t)sa : a;
            b = b > ls + (uint32_t)sb ? ls + (uint32_t)sb : b;
            int xa = x_of_col(v, view_col_of(v, line, a) - c0 + sh);
            int xb = x_of_col(v, view_col_of(v, line, b) - c0 + sh);
            if (xb - xa < M.cell) {
                xb = xa + M.cell;
            }
            squiggle(&text_c, xa, xb, y + M.line_h - 3,
                     GFX_RGB(dg->sev == SEV_ERROR ? T->error : dg->sev == SEV_WARNING ? T->warning : T->info));
        }
        /* Cursors. */
        if (focused && (C->blink_on || !S.blink)) {
            for (int i = 0; i < v->nsel; i++) {
                const uint32_t h = v->sel[i].h;
                if (h < ls + (uint32_t)sa || h > ls + (uint32_t)sb || (h == ls + (uint32_t)sb && seg + 1 < nseg)) {
                    continue;
                }
                const int x = x_of_col(v, view_col_of(v, line, h) - c0 + sh);
                gfx_fill(&text_c, x, y, 2, M.line_h, GFX_RGB(T->cursor));
            }
        }
        if (dropping && drop_at >= ls + (uint32_t)sa && drop_at <= ls + (uint32_t)sb) {
            const int x = x_of_col(v, view_col_of(v, line, drop_at) - c0 + sh);
            gfx_fill(&text_c, x, y, 2, M.line_h, GFX_RGB(T->accent));
        }

        /* The gutter: a mark for problems, the number, the fold's chevron. */
        if (seg == 0) {
            int worst = 0;
            for (int i = 0; i < D->ndiags; i++) {
                if (D->diags[i].line == line && (worst == 0 || D->diags[i].sev < worst)) {
                    worst = D->diags[i].sev;
                }
            }
            if (worst) {
                const int dx = r.x + 8, dy = y + M.line_h / 2;
                if (worst == SEV_ERROR) {
                    gfx_diamond(&gut_c, dx, dy, 5, GFX_RGB(T->error));
                } else {
                    gfx_diamond_stroke(&gut_c, dx, dy, 5, GFX_RGB(worst == SEV_WARNING ? T->warning : T->info));
                    gfx_diamond_stroke(&gut_c, dx, dy, 4, GFX_RGB(worst == SEV_WARNING ? T->warning : T->info));
                }
            }
            if (S.line_numbers) {
                char      num[12];
                const int nn = ksnprintf(num, sizeof(num), "%d", line + 1);
                int       on = 0;
                for (int i = 0; i < v->nsel; i++) {
                    on |= buf_line_of(B, v->sel[i].h) == line;
                }
                const int32_t x26 = ((int32_t)(r.x + GLYPH_W + num_w - 6) << 6) - nn * M.cell26;
                text_draw_cells(&gut_c, code_face, M.size, x26, base, GFX_RGB(on ? T->line_num_active : T->line_num),
                                num, nn, M.cell26);
            }
            if (!D->large && D->nfolds > 0 && doc_fold_at(D, line) >= 0) {
                const int collapsed = doc_is_collapsed(D, line);
                if (collapsed) {
                    gfx_diamond(&gut_c, v->r.x - FOLD_W / 2 - 2, y + M.line_h / 2, 4, GFX_RGB(T->accent));
                } else if (v->hover_line >= 0) {
                    gfx_diamond_stroke(&gut_c, v->r.x - FOLD_W / 2 - 2, y + M.line_h / 2, 4, GFX_RGB(T->fg3));
                }
            }
        }
    }
    if (mini_w > 0) {
        draw_minimap(v, c, rect_make(v->r.x + v->r.w, r.y, mini_w, r.h), top_row, rows_visible - 1);
        hit_add(rect_make(v->r.x + v->r.w, r.y, mini_w, r.h), H_MINIMAP, 0, 0, CURSOR_ARROW);
    }
    const rect_t sb = rect_make(r.x + r.w - SCROLL_W, r.y, SCROLL_W, r.h);
    draw_scrollbar(v, c, sb, rows_visible - 1);
    hit_add(sb, H_VSCROLL, 0, 0, CURSOR_ARROW);
    /* Scrolled: the chips' edge doubles, so that the cut through the text shows. */
    if (v->scroll_y > 0) {
        gfx_fill(c, r.x, r.y, r.w, 1, GFX_RGB(T->border));
    }
}

/* The scrollbar and minimap, dragged or clicked. */
void view_scroll_to_y(view_t *v, rect_t track, int y, int minimap)
{
    if (minimap) {
        const int row = v->pinned_col + (y - track.y) / 2 - v->rows_visible / 2;
        v->target_y   = (int64_t)(row < 0 ? 0 : row) * M.line_h;
    } else {
        const int64_t maxs = max_scroll(v);
        v->target_y        = track.h > 0 ? (int64_t)(y - track.y) * (maxs + (int64_t)v->rows_visible * M.line_h) / track.h -
                                    (int64_t)v->rows_visible * M.line_h / 2
                                          : 0;
    }
    v->scroll_y = v->target_y;
    clamp_scroll(v);
}

int view_cursor_xy(view_t *v, uint32_t off, int *x, int *y)
{
    layout(v);
    int       col;
    const int row = pos_row(v, off, &col);
    *x            = x_of_col(v, col);
    *y            = v->r.y + (int)((int64_t)row * M.line_h - v->scroll_y);
    return *y + M.line_h > v->r.y && *y < v->r.y + v->r.h;
}

int view_add_zone(view_t *v, int line, int rows, int kind, void *data)
{
    if (v->nzones >= 8) {
        return 0;
    }
    v->zones[v->nzones++] = (zone_t){ line, rows, kind, data };
    v->map_dirty          = 1;
    return 1;
}

void view_clear_zones(view_t *v, int kind)
{
    int k = 0;
    for (int i = 0; i < v->nzones; i++) {
        if (kind != 0 && v->zones[i].kind != kind) {
            v->zones[k++] = v->zones[i];
        }
    }
    v->nzones    = k;
    v->map_dirty = 1;
}

void view_find_next(view_t *v, int back)
{
    (void)v;
    (void)back;
}
