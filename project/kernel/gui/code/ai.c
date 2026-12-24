/* Claude in the editor: suggestions as you type, edits asked for in words,
 * and the commands - explain, fix, comment, test, summarise.
 *
 * Every request is a job on a task of its own (claude_send waits on the
 * network for as long as the model writes); the reply's text is gathered
 * as it streams and the desktop's tick shows what has come. Nothing here
 * waits: typing goes on while a suggestion is being written, and typing
 * something the suggestion did not expect cancels it.
 *
 * A suggestion is asked for half a second after typing stops, with the
 * text before the cursor (up to 6 KiB) and after it (2 KiB), the file's
 * name and language, and a system prompt asking for nothing but the text
 * to insert. It uses the completion model and low effort, and a small
 * budget of tokens. It shows grey at the cursor, its first line in the
 * line and the rest under it; Tab takes it all, Ctrl+Right a word of it,
 * Escape puts it away, and typing what it says next takes that much of it
 * without asking again. Answers are kept by the text they were asked for,
 * so coming back to the same place shows the same suggestion at once.
 *
 * An inline edit (Ctrl+K) asks for the lines selected - or the line the
 * cursor is on - to be rewritten as the words typed say. The answer goes
 * into the text at once, as one step to undo, and is shown as a diff
 * against what was there: the lines that went shown red above, the new
 * ones green, until it is accepted (Ctrl+Enter) or rejected (Escape),
 * which takes the step back. The same diff shows code applied from the
 * chat, and fixes for problems. */

#include "code.h"

#include <kernel/input.h>
#include <kernel/sched.h>

static claude_config_t cfg;
static uint64_t        cfg_mtime, cfg_checked;
static int             state; /* 0 off, 1 ready, 2 busy, 3 error */
static char            last_error[200];

claude_config_t *ai_config(void)
{
    return &cfg;
}

int ai_signed_in(void)
{
    return cfg.key[0] != '\0';
}

static void reload_config(void)
{
    claude_config_load(&cfg);
    vfs_node_t *n;
    cfg_mtime = vfs_lookup(CLAUDE_CONFIG, NULL, &n) == VFS_OK ? n->mtime + n->size : 0;
    if (state == 0 || state == 3) {
        state = ai_signed_in() ? 1 : 0;
    }
}

void ai_init(void)
{
    reload_config();
}

void ai_config_saved(void)
{
    claude_config_save(&cfg);
    reload_config();
    state = ai_signed_in() ? 1 : 0;
    last_error[0] = '\0';
    code_redraw();
}

/* -- jobs ---------------------------------------------------------------------------------------- */

#define AJ_COMPLETE 1
#define AJ_EDIT     2

typedef struct {
    code_job_t       job;
    int              kind;
    claude_config_t  cfg;
    char            *system;
    char            *user;
    char             model[64];
    char             effort[12];
    int              max_tokens;
    char            *out; /* the reply so far */
    size_t           n, cap;
    volatile int     updated;
    int              result;
    int              status;
    char             error[200];
    uint32_t         key;  /* a completion's cache key */
} ajob_t;

static int on_text(void *ctx, const char *text, size_t n)
{
    ajob_t *j = ctx;
    sched_preempt_disable();
    if (j->n + n + 1 > j->cap) {
        size_t cap = j->cap ? j->cap * 2 : 1024;
        while (cap < j->n + n + 1) {
            cap *= 2;
        }
        char *o = kmalloc(cap);
        if (o != NULL) {
            memcpy(o, j->out, j->n);
            kfree(j->out);
            j->out = o;
            j->cap = cap;
        }
    }
    if (j->n + n + 1 <= j->cap) {
        memcpy(j->out + j->n, text, n);
        j->n += n;
        j->out[j->n] = '\0';
    }
    j->updated = 1;
    sched_preempt_enable();
    code_wake();
    return j->job.cancel;
}

static void ajob_run(code_job_t *jj)
{
    ajob_t       *j = (ajob_t *)jj;
    claude_turn_t turn = { CLAUDE_USER, j->user, NULL };
    claude_req_t  q    = {
        .cfg = &j->cfg, .model = j->model, .effort = j->effort[0] != '\0' ? j->effort : NULL, .system = j->system,
        .turns = &turn, .nturns = 1, .max_tokens = j->max_tokens, .on_text = on_text, .ctx = j,
        .cancel = &j->job.cancel,
    };
    claude_reply_t r;
    j->result = claude_send(&q, &r);
    j->status = r.status;
    ksnprintf(j->error, sizeof(j->error), "%s", r.error);
    claude_reply_free(&r);
}

static void ajob_free(code_job_t *jj)
{
    ajob_t *j = (ajob_t *)jj;
    kfree(j->system);
    kfree(j->user);
    kfree(j->out);
}

static char *dup_str(const char *s, size_t n)
{
    char *d = kmalloc(n + 1);
    if (d != NULL) {
        memcpy(d, s, n);
        d[n] = '\0';
    }
    return d;
}

static ajob_t *ajob_start(int kind, const char *system, const char *user, size_t ulen, const char *model, const char *effort,
                          int max_tokens)
{
    ajob_t *j = kzalloc(sizeof(ajob_t));
    if (j == NULL) {
        return NULL;
    }
    j->kind       = kind;
    j->cfg        = cfg;
    j->system     = dup_str(system, strlen(system));
    j->user       = dup_str(user, ulen);
    j->max_tokens = max_tokens;
    ksnprintf(j->model, sizeof(j->model), "%s", model);
    ksnprintf(j->effort, sizeof(j->effort), "%s", effort != NULL ? effort : "");
    j->job.run  = ajob_run;
    j->job.free = ajob_free;
    if (j->system == NULL || j->user == NULL || !job_start(&j->job, "code-claude", SCHED_PRIO_SHELL - 1)) {
        ajob_free(&j->job);
        kfree(j);
        return NULL;
    }
    return j;
}

/* What went wrong, said plainly, once. */
static void report(const ajob_t *j)
{
    char msg[240];
    if (j->status == 401 || strstr(j->error, "authentication") != NULL || strstr(j->error, "x-api-key") != NULL) {
        ksnprintf(msg, sizeof(msg), "Claude refused the API key (%s). Sign in again with a key from console.anthropic.com.",
                  j->error);
    } else if (j->status == 429) {
        ksnprintf(msg, sizeof(msg), "Claude is rate limited for now: %s", j->error);
    } else if (j->status == 529 || j->status >= 500) {
        ksnprintf(msg, sizeof(msg), "Claude is overloaded: %s. Try again in a moment.", j->error);
    } else if (j->status == 0) {
        ksnprintf(msg, sizeof(msg), "Claude could not be reached: %s. Is the network up?", j->error);
    } else {
        ksnprintf(msg, sizeof(msg), "Claude: %s", j->error);
    }
    state = 3;
    if (strcmp(msg, last_error) != 0) {
        ksnprintf(last_error, sizeof(last_error), "%s", msg);
        extern void chat_show_signin(void);
        if (j->status == 401) {
            code_toast_action(SEV_ERROR, "Sign In", chat_show_signin, "%s", msg);
        } else {
            code_toast(SEV_ERROR, "%s", msg);
        }
        char line[300];
        ksnprintf(line, sizeof(line), "[claude] %s\n", msg);
        output_append(line, strlen(line));
    }
}

/* A reply as code: fences and a language line off, if the model put them on. */
static void unfence(char *s, size_t *n)
{
    size_t len = *n;
    size_t a   = 0;
    while (a < len && (s[a] == '\n' || s[a] == '\r')) {
        a++;
    }
    if (len - a >= 3 && memcmp(s + a, "```", 3) == 0) {
        while (a < len && s[a] != '\n') {
            a++;
        }
        a = a < len ? a + 1 : len;
        size_t e = len;
        while (e > a && (s[e - 1] == '\n' || s[e - 1] == ' ')) {
            e--;
        }
        if (e - a >= 3 && memcmp(s + e - 3, "```", 3) == 0) {
            e -= 3;
            while (e > a && s[e - 1] == '\n') {
                e--;
            }
        }
        memmove(s, s + a, e - a);
        len = e - a;
    } else if (a > 0) {
        memmove(s, s + a, len - a);
        len -= a;
    }
    s[len] = '\0';
    *n     = len;
}

/* -- suggestions as you type ----------------------------------------------------------------------- */

static struct {
    view_t  *view;
    doc_t   *doc;
    uint32_t at;       /* the cursor it was asked at */
    uint64_t due;
    ajob_t  *job;
    char    *text;     /* what is shown: the reply, cleaned */
    size_t   n;
    int      dismissed;
    uint32_t key;
} gh;

#define CACHE_N 8
static struct {
    uint32_t key;
    char    *text;
} cache[CACHE_N];
static int cache_next;

int ai_ghost_width;

static uint32_t hash(const char *s, size_t n, uint32_t h)
{
    for (size_t i = 0; i < n; i++) {
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    }
    return h;
}

static uint32_t context_key(doc_t *d, uint32_t at)
{
    char      before[512], after[128];
    const uint32_t a = at > 512 ? at - 512 : 0;
    buf_copy(&d->b, a, at - a, before);
    const uint32_t e = at + 128 < d->b.len ? at + 128 : d->b.len;
    buf_copy(&d->b, at, e - at, after);
    uint32_t h = hash(d->path, strlen(d->path), 2166136261u);
    h          = hash(before, at - a, h);
    return hash(after, e - at, h ^ 0x9e3779b9u);
}

void ai_ghost_clear(void)
{
    if (gh.job != NULL) {
        job_release(&gh.job->job);
        gh.job = NULL;
        if (state == 2) {
            state = 1;
        }
    }
    kfree(gh.text);
    gh.text = NULL;
    gh.n    = 0;
    gh.due  = 0;
}

static int ghost_live(view_t *v)
{
    return gh.text != NULL && gh.n > 0 && gh.view == v && v->doc == gh.doc && v->nsel == 1 &&
           v->sel[0].a == v->sel[0].h && v->sel[0].h == gh.at;
}

int ai_ghost_line(view_t *v)
{
    return ghost_live(v) ? buf_line_of(&v->doc->b, gh.at) : -1;
}

/* Cleaned for showing: what repeats the text after the cursor is cut. */
static void clean_ghost(void)
{
    if (gh.text == NULL) {
        return;
    }
    unfence(gh.text, &gh.n);
    /* the model may echo the line's start: what is already typed goes */
    char      line[256];
    const int ln   = buf_line_of(&gh.doc->b, gh.at);
    const uint32_t l0 = buf_line_start(&gh.doc->b, ln);
    const uint32_t k  = gh.at - l0 < sizeof(line) ? gh.at - l0 : 0;
    buf_copy(&gh.doc->b, l0, k, line);
    uint32_t skip = 0;
    for (uint32_t i = 0; i < k; i++) {
        /* the longest end of the typed line that the reply starts with */
        const uint32_t len = k - i;
        if (len <= gh.n && memcmp(line + i, gh.text, len) == 0 && len > 2) {
            skip = len;
            break;
        }
    }
    if (skip > 0) {
        memmove(gh.text, gh.text + skip, gh.n - skip + 1);
        gh.n -= skip;
    }
    /* and what is after the cursor on the line, if the reply ends with it */
    char tail[128];
    const uint32_t le = buf_line_end(&gh.doc->b, ln);
    const uint32_t tn = le - gh.at < sizeof(tail) ? le - gh.at : 0;
    buf_copy(&gh.doc->b, gh.at, tn, tail);
    if (tn > 0 && gh.n >= tn && memcmp(gh.text + gh.n - tn, tail, tn) == 0) {
        gh.n -= tn;
        gh.text[gh.n] = '\0';
    }
    /* newlines at its end show as empty rows: off */
    while (gh.n > 0 && gh.text[gh.n - 1] == '\n') {
        gh.text[--gh.n] = '\0';
    }
    /* in the middle of a line, one line of it: the rest of the line stays readable */
    int rest = 0;
    for (uint32_t i = gh.at; i < le; i++) {
        const char ch = buf_at(&gh.doc->b, i);
        rest |= ch != ' ' && ch != '\t' && ch != ')' && ch != ']' && ch != '}' && ch != ';' && ch != '"' && ch != '\'';
    }
    char *nl = rest ? memchr(gh.text, '\n', gh.n) : NULL;
    if (nl != NULL) {
        gh.n = (size_t)(nl - gh.text);
        gh.text[gh.n] = '\0';
    }
}

/* The rows a suggestion takes under its line: a zone, so the lines below
 * move down for it, as VS Code moves them. */
static void ghost_zone_sync(void)
{
    view_t *v     = gh.view;
    int     want  = 0, line = -1;
    if (v != NULL && ghost_live(v)) {
        for (size_t i = 0; i < gh.n; i++) {
            want += gh.text[i] == '\n';
        }
        want = want > 12 ? 12 : want;
        line = buf_line_of(&v->doc->b, gh.at) + 1;
    }
    for (int g = 0; g < C->ngroups; g++) {
        for (int t = 0; t < C->groups[g].n; t++) {
            view_t *o = C->groups[g].tab[t];
            int     have = 0, ok = 0;
            for (int z = 0; z < o->nzones; z++) {
                if (o->zones[z].kind == ZONE_GHOST) {
                    have = 1;
                    ok   = o == v && o->zones[z].line == line && o->zones[z].rows == want;
                }
            }
            if (have && !ok) {
                view_clear_zones(o, ZONE_GHOST);
            }
            if (o == v && want > 0 && !ok) {
                view_add_zone(o, line, want, ZONE_GHOST, NULL);
            }
        }
    }
}

void ai_typed(view_t *v)
{
    if (!S.ai_complete || !ai_signed_in() || v == NULL || v->kind != VIEW_TEXT || v->doc->binary) {
        return;
    }
    if (ghost_live(v)) {
        return;
    }
    /* What was typed may be what the suggestion said next: it shrinks. */
    if (gh.text != NULL && gh.view == v && v->nsel == 1 && v->sel[0].h == gh.at + 1 && gh.n > 1 &&
        buf_at(&v->doc->b, gh.at) == gh.text[0]) {
        memmove(gh.text, gh.text + 1, gh.n);
        gh.n--;
        gh.at++;
        return;
    }
    ai_ghost_clear();
    gh.view      = v;
    gh.doc       = v->doc;
    gh.at        = v->sel[v->primary].h;
    gh.due       = code_now() + 500;
    gh.dismissed = 0;
}

static const char ghost_system[] =
    "You are the inline code completion engine of Code, the code editor of nyrf OS. You are given one file with "
    "the marker <CURSOR/> where the user's cursor is. Reply with only the text to insert at the cursor - no "
    "explanation, no markdown, no code fences, and never the text that is already before or after the cursor. "
    "Finish the current line or statement, or write the next few lines the user is plainly about to write: at "
    "most about 12 lines. Match the file's style and indentation. If nothing useful can be added, reply with "
    "nothing at all.";

static void ghost_request(view_t *v)
{
    doc_t         *d  = v->doc;
    const uint32_t at = gh.at;
    /* not in the middle of a word */
    if (at < d->b.len && is_word((unsigned char)buf_at(&d->b, at))) {
        return;
    }
    gh.key = context_key(d, at);
    for (int i = 0; i < CACHE_N; i++) {
        if (cache[i].key == gh.key && cache[i].text != NULL) {
            gh.n    = strlen(cache[i].text);
            gh.text = dup_str(cache[i].text, gh.n);
            code_redraw();
            return;
        }
    }
    uint32_t a = at > 6144 ? at - 6144 : 0;
    while (a > 0 && a < at && buf_at(&d->b, a - 1) != '\n') {
        a++;
    }
    const uint32_t e = at + 2048 < d->b.len ? at + 2048 : d->b.len;
    char          *u = kmalloc((at - a) + (e - at) + 400);
    if (u == NULL) {
        return;
    }
    int o = ksnprintf(u, 400, "File: %s (%s)\n\n<file>\n", d->path[0] != '\0' ? base_name(d->path) : d->name, langs[d->lang].name);
    buf_copy(&d->b, a, at - a, u + o);
    o += (int)(at - a);
    memcpy(u + o, "<CURSOR/>", 9);
    o += 9;
    buf_copy(&d->b, at, e - at, u + o);
    o += (int)(e - at);
    memcpy(u + o, "\n</file>", 8);
    o += 8;
    gh.job = ajob_start(AJ_COMPLETE, ghost_system, u, (size_t)o, cfg.complete_model, "low", 256);
    kfree(u);
    if (gh.job != NULL) {
        gh.job->key = gh.key;
        state       = 2;
    }
}

static void ghost_tick(void)
{
    view_t *v = code_view();
    if (gh.due != 0 && code_now() >= gh.due) {
        gh.due = 0;
        if (v != NULL && v == gh.view && v->nsel == 1 && v->sel[0].a == v->sel[0].h && v->sel[0].h == gh.at &&
            C->focus == F_EDITOR && !intel_open()) {
            ghost_request(v);
        }
    }
    if (gh.job == NULL) {
        return;
    }
    if (gh.job->updated || gh.job->job.done) {
        sched_preempt_disable();
        gh.job->updated = 0;
        char        *copy = gh.job->out != NULL ? dup_str(gh.job->out, gh.job->n) : NULL;
        const size_t n    = gh.job->n;
        sched_preempt_enable();
        kfree(gh.text);
        gh.text = copy;
        gh.n    = copy != NULL ? n : 0;
        clean_ghost();
        code_redraw();
    }
    if (gh.job->job.done) {
        ajob_t *j = gh.job;
        gh.job    = NULL;
        if (j->result != 0 && !j->job.cancel) {
            report(j);
        } else {
            state = 1;
            if (gh.text != NULL && gh.n > 0) {
                kfree(cache[cache_next].text);
                cache[cache_next].key  = j->key;
                cache[cache_next].text = dup_str(gh.text, gh.n);
                cache_next             = (cache_next + 1) % CACHE_N;
            }
        }
        job_release(&j->job);
    }
}

/* The suggestion's lines after its first, grey, in their zone. */
void ai_ghost_draw_zone(view_t *v, canvas_t *c, zone_t *z, rect_t r)
{
    (void)z;
    if (!ghost_live(v)) {
        return;
    }
    const char *e = memchr(gh.text, '\n', gh.n);
    if (e == NULL) {
        return;
    }
    int         row = 0;
    const char *p   = e + 1;
    while (p < gh.text + gh.n && row < 12) {
        const char *q   = memchr(p, '\n', (size_t)(gh.text + gh.n - p));
        const int   len = q != NULL ? (int)(q - p) : (int)(gh.text + gh.n - p);
        int         cc  = 0;
        for (int i = 0; i < len; i++) {
            if (p[i] == '\t') {
                cc = (cc / v->doc->tab_size + 1) * v->doc->tab_size;
                continue;
            }
            if (((unsigned char)p[i] & 0xC0) == 0x80) {
                continue;
            }
            const int k = utf8_next(p, len, i) - i;
            text_draw_cells(c, code_face, M.size, ((int32_t)(v->r.x - v->scroll_x) << 6) + cc * M.cell26,
                            r.y + row * M.line_h + M.ascent, GFX_RGB(T->ghost), p + i, k, M.cell26);
            cc++;
        }
        row++;
        p = q != NULL ? q + 1 : gh.text + gh.n;
    }
}

int ai_ghost_draw(view_t *v, canvas_t *c, int line, int x, int y)
{
    (void)line;
    if (!ghost_live(v)) {
        return 0;
    }
    const char *e  = memchr(gh.text, '\n', gh.n);
    const int   n  = e != NULL ? (int)(e - gh.text) : (int)gh.n;
    int         col = 0;
    /* tabs in a suggestion: as spaces to the next stop */
    for (int i = 0; i < n; i++) {
        if (gh.text[i] == '\t') {
            col = (col / v->doc->tab_size + 1) * v->doc->tab_size;
            continue;
        }
        if (((unsigned char)gh.text[i] & 0xC0) == 0x80) {
            continue;
        }
        const int k = utf8_next(gh.text, n, i) - i;
        text_draw_cells(c, code_face, M.size, ((int32_t)x << 6) + col * M.cell26, y + M.ascent, GFX_RGB(T->ghost), gh.text + i, k,
                        M.cell26);
        col++;
    }
    ai_ghost_width = (int)(((int64_t)col * M.cell26) >> 6);
    return ai_ghost_width;
}

int ai_ghost_key(view_t *v, const gui_event_t *e)
{
    if (!ghost_live(v)) {
        return 0;
    }
    const int ctrl = (e->mods & MOD_CTRL) != 0;
    if (e->key == 0x1B) {
        ai_ghost_clear();
        gh.dismissed = 1;
        return 1;
    }
    if (e->key == '\t' && !ctrl && !(e->mods & MOD_SHIFT)) {
        /* all of it, as one step */
        char        *t = gh.text;
        const size_t n = gh.n;
        gh.text        = NULL;
        ai_ghost_clear();
        view_insert_text(v, t, (uint32_t)n, EK_OTHER);
        kfree(t);
        view_reveal(v, 0);
        return 1;
    }
    if (e->key == KEY_CTRL_RIGHT) {
        /* a word of it: to the end of the next word */
        size_t k = 0;
        while (k < gh.n && !is_word((unsigned char)gh.text[k]) && gh.text[k] != '\n') {
            k++;
        }
        while (k < gh.n && is_word((unsigned char)gh.text[k])) {
            k++;
        }
        if (k == 0) {
            k = 1;
        }
        char *part = dup_str(gh.text, k);
        if (part == NULL) {
            return 1;
        }
        memmove(gh.text, gh.text + k, gh.n - k + 1);
        gh.n -= k;
        view_insert_text(v, part, (uint32_t)k, EK_TYPE);
        kfree(part);
        gh.at = v->sel[0].h;
        if (gh.n == 0) {
            ai_ghost_clear();
        }
        return 1;
    }
    return 0;
}

/* -- the diff of an edit, until it is accepted or rejected ----------------------------------------- */

typedef struct {
    int new_line; /* the deleted lines show above this line of the new text */
    int old_from, old_n;
} hunk_t;

static struct {
    int      active;
    doc_t   *doc;
    view_t  *view;
    uint32_t a, b;      /* the new text, in the document */
    char    *old;       /* what it replaced */
    uint32_t old_len;
    uint32_t txn_id;    /* the step it was made in, to take back */
    int      first_line, nlines;
    uint8_t *added;     /* per new line: 1 added */
    hunk_t   hunks[64];
    int      nhunks;
    char   **old_lines;
    int      nold;
} df;

static void diff_clear(void)
{
    if (df.view != NULL) {
        view_clear_zones(df.view, ZONE_DELETED);
    }
    kfree(df.old);
    kfree(df.added);
    for (int i = 0; i < df.nold; i++) {
        kfree(df.old_lines[i]);
    }
    kfree(df.old_lines);
    memset(&df, 0, sizeof(df));
}

int ai_diff_pending(void)
{
    return df.active;
}

int ai_diff_line_kind(doc_t *d, int line)
{
    if (!df.active || d != df.doc || line < df.first_line || line >= df.first_line + df.nlines) {
        return 0;
    }
    return df.added != NULL && df.added[line - df.first_line];
}

/* Lines of a text, split. */
static int split_lines(const char *s, uint32_t n, char ***out)
{
    int lines = 1;
    for (uint32_t i = 0; i < n; i++) {
        lines += s[i] == '\n';
    }
    if (n > 0 && s[n - 1] == '\n') {
        lines--;
    }
    char **l = kzalloc((size_t)(lines + 1) * sizeof(char *));
    if (l == NULL) {
        *out = NULL;
        return 0;
    }
    uint32_t a = 0;
    for (int k = 0; k < lines; k++) {
        uint32_t e = a;
        while (e < n && s[e] != '\n') {
            e++;
        }
        l[k] = dup_str(s + a, e - a);
        a    = e + 1;
    }
    *out = l;
    return lines;
}

static int line_eq(const char *a, const char *b)
{
    return a != NULL && b != NULL && strcmp(a, b) == 0;
}

/* Which new lines are added, and where old lines went: a longest common
 * subsequence of lines, on small edits; everything replaced on large ones. */
static void compute_diff(char **ol, int on, char **nl, int nn)
{
    df.added = kzalloc((size_t)(nn + 1));
    if (df.added == NULL) {
        return;
    }
    df.nhunks = 0;
    if ((int64_t)on * nn > 250000 || on == 0 || nn == 0) {
        for (int i = 0; i < nn; i++) {
            df.added[i] = 1;
        }
        if (on > 0) {
            df.hunks[df.nhunks++] = (hunk_t){ 0, 0, on };
        }
        return;
    }
    uint16_t *t = kmalloc((size_t)(on + 1) * (size_t)(nn + 1) * sizeof(uint16_t));
    if (t == NULL) {
        for (int i = 0; i < nn; i++) {
            df.added[i] = 1;
        }
        df.hunks[df.nhunks++] = (hunk_t){ 0, 0, on };
        return;
    }
#define TT(i, j) t[(size_t)(i) * (size_t)(nn + 1) + (size_t)(j)]
    for (int i = on; i >= 0; i--) {
        for (int j = nn; j >= 0; j--) {
            if (i == on || j == nn) {
                TT(i, j) = 0;
            } else if (line_eq(ol[i], nl[j])) {
                TT(i, j) = (uint16_t)(TT(i + 1, j + 1) + 1);
            } else {
                TT(i, j) = TT(i + 1, j) > TT(i, j + 1) ? TT(i + 1, j) : TT(i, j + 1);
            }
        }
    }
    int i = 0, j = 0, del_from = -1, del_n = 0, del_at = 0;
    while (i < on || j < nn) {
        if (i < on && j < nn && line_eq(ol[i], nl[j])) {
            if (del_n > 0 && df.nhunks < 64) {
                df.hunks[df.nhunks++] = (hunk_t){ del_at, del_from, del_n };
            }
            del_n = 0;
            i++, j++;
        } else if (j < nn && (i == on || TT(i, j + 1) >= TT(i + 1, j))) {
            df.added[j++] = 1;
        } else {
            if (del_n == 0) {
                del_from = i;
                del_at   = j;
            }
            del_n++;
            i++;
        }
    }
    if (del_n > 0 && df.nhunks < 64) {
        df.hunks[df.nhunks++] = (hunk_t){ del_at, del_from, del_n };
    }
#undef TT
    kfree(t);
}

/* The text [a, b) of d replaced by text, shown as a diff to accept or reject. */
static void diff_apply(view_t *v, uint32_t a, uint32_t b, const char *text, uint32_t n)
{
    diff_clear();
    doc_t *d = v->doc;
    df.old   = buf_dup(&d->b, a, b - a);
    if (df.old == NULL) {
        return;
    }
    df.old_len = b - a;
    doc_begin(d, EK_OTHER, v);
    doc_replace(d, a, b - a, text, n);
    doc_end(d, v);
    df.txn_id     = d->nundo > 0 ? d->undo[d->nundo - 1].id : 0;
    df.active     = 1;
    df.doc        = d;
    df.view       = v;
    df.a          = a;
    df.b          = a + n;
    df.first_line = buf_line_of(&d->b, a);
    char **nl;
    const int nn = split_lines(text, n, &nl);
    df.nold      = split_lines(df.old, df.old_len, &df.old_lines);
    df.nlines    = nn;
    compute_diff(df.old_lines, df.nold, nl, nn);
    for (int i = 0; i < nn; i++) {
        kfree(nl[i]);
    }
    kfree(nl);
    for (int k = 0; k < df.nhunks; k++) {
        view_add_zone(v, df.first_line + df.hunks[k].new_line, df.hunks[k].old_n, ZONE_DELETED, (void *)(intptr_t)k);
    }
    view_select(v, a, a);
    view_reveal(v, 1);
}

void ai_diff_accept(int yes)
{
    if (!df.active) {
        return;
    }
    doc_t  *d = df.doc;
    view_t *v = df.view;
    if (!yes) {
        /* the step taken back, if it is still the last; else the old text put back */
        if (d->nundo > 0 && d->undo[d->nundo - 1].id == df.txn_id) {
            doc_undo(d, v);
            if (d->nredo > 0) {
                d->nredo--; /* not to redo: it was rejected */
                txn_t *t = &d->redo[d->nredo];
                for (int i = 0; i < t->n; i++) {
                    kfree(t->e[i].del);
                    kfree(t->e[i].ins);
                }
                kfree(t->e);
                kfree(t->before);
                kfree(t->after);
            }
        } else {
            doc_begin(d, EK_OTHER, v);
            doc_replace(d, df.a, df.b - df.a, df.old, df.old_len);
            doc_end(d, v);
        }
        code_toast(SEV_INFO, "The change was rejected");
    }
    extern void ai_inline_cancel(void);
    diff_clear();
    ai_inline_cancel();
    code_redraw();
}

/* A diff's deleted lines: red, the old text in the code font. */
void ai_diff_draw_zone(view_t *v, canvas_t *c, zone_t *z, rect_t r)
{
    const int k = (int)(intptr_t)z->data;
    if (!df.active || k < 0 || k >= df.nhunks) {
        return;
    }
    const hunk_t *h = &df.hunks[k];
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->removed_line));
    static tok_t toks[TOKS_MAX];
    for (int i = 0; i < h->old_n; i++) {
        const char *s = df.old_lines[h->old_from + i];
        if (s == NULL) {
            continue;
        }
        const int y = r.y + i * M.line_h;
        text_draw(c, face_bold, 12, r.x + v->gutter_w - 18, y + M.ascent, GFX_RGB(T->removed), "\xE2\x88\x92");
        uint32_t  st  = 0;
        const int n   = (int)strlen(s);
        const int nt  = lang_tokenize(v->doc->lang, s, n, &st, toks, TOKS_MAX);
        int       col = 0;
        for (int t = 0; t < nt; t++) {
            int a = toks[t].x;
            while (a < toks[t].x + toks[t].n) {
                if (s[a] == '\t') {
                    col = (col / v->doc->tab_size + 1) * v->doc->tab_size;
                    a++;
                    continue;
                }
                int e = a;
                while (e < toks[t].x + toks[t].n && s[e] != '\t') {
                    e++;
                }
                col += text_draw_cells(c, code_face, M.size, ((int32_t)(v->r.x - v->scroll_x) << 6) + col * M.cell26, y + M.ascent,
                                       gfx_rgba(T->tok[toks[t].k == TK_BRACKET ? TK_PUNCT : toks[t].k], 200), s + a, e - a, M.cell26);
                a = e;
            }
        }
    }
}

/* -- inline edits -------------------------------------------------------------------------------------- */

static struct {
    int      open;
    view_t  *view;
    field_t  f;
    int      line;      /* the zone is above it */
    uint32_t a, b;      /* what is being rewritten */
    ajob_t  *job;
    char     status[120];
    char     instruction[200];
} ie;

static const char edit_system[] =
    "You edit code inside Code, the code editor of nyrf OS. You are given a file in which the part to rewrite is "
    "between <SELECTION> and </SELECTION>, and an instruction. Reply with only the new text for that part - no "
    "explanation, no markdown, no code fences, and not the rest of the file. Keep the indentation and style of "
    "the code around it. If the selection is empty, reply with the code to insert there.";

void ai_inline_cancel(void)
{
    if (ie.job != NULL) {
        job_release(&ie.job->job);
        ie.job = NULL;
    }
    if (ie.view != NULL) {
        view_clear_zones(ie.view, ZONE_PROMPT);
    }
    if (ie.open && C->focus == F_INLINE) {
        code_focus(F_EDITOR);
    }
    ie.open = 0;
    if (state == 2) {
        state = 1;
    }
}

void ai_inline_open(view_t *v)
{
    if (v == NULL || v->kind != VIEW_TEXT) {
        return;
    }
    if (!ai_signed_in()) {
        extern void chat_show_signin(void);
        chat_show_signin();
        code_toast(SEV_INFO, "Sign in to Claude to edit with it");
        return;
    }
    if (df.active) {
        ai_diff_accept(1);
    }
    ai_inline_cancel();
    if (ie.f.s == NULL) {
        field_init(&ie.f, 190);
    }
    field_set(&ie.f, "");
    ie.f.placeholder = "Ask Claude to edit the selection, or write code here...";
    doc_t       *d = v->doc;
    const sel_t *p = &v->sel[v->primary];
    if (p->a != p->h) {
        /* whole lines */
        const int l0 = buf_line_of(&d->b, sel_min(p));
        int       l1 = buf_line_of(&d->b, sel_max(p));
        if (sel_max(p) == buf_line_start(&d->b, l1) && l1 > l0) {
            l1--;
        }
        ie.a    = buf_line_start(&d->b, l0);
        ie.b    = buf_line_end(&d->b, l1);
        ie.line = l0;
    } else {
        /* nothing selected: the line, if it has text; else code goes in here */
        const int   line = buf_line_of(&d->b, p->h);
        int         n;
        const char *s     = buf_line(&d->b, line, &n);
        int         blank = 1;
        for (int i = 0; i < n; i++) {
            blank &= s[i] == ' ' || s[i] == '\t';
        }
        ie.a    = buf_line_start(&d->b, line);
        ie.b    = blank ? ie.a + (uint32_t)n : buf_line_end(&d->b, line);
        ie.line = line;
    }
    ie.view   = v;
    ie.open   = 1;
    ie.status[0] = '\0';
    view_add_zone(v, ie.line, 3, ZONE_PROMPT, NULL);
    view_reveal(v, 0);
    code_focus(F_INLINE);
}

static void inline_start(const char *instruction)
{
    view_t *v = ie.view;
    doc_t  *d = v->doc;
    ksnprintf(ie.instruction, sizeof(ie.instruction), "%s", instruction);
    /* the file round the selection, bounded */
    const uint32_t a = ie.a > 8192 ? ie.a - 8192 : 0;
    const uint32_t e = ie.b + 4096 < d->b.len ? ie.b + 4096 : d->b.len;
    char          *u = kmalloc((e - a) + 600);
    if (u == NULL) {
        return;
    }
    int o = ksnprintf(u, 300, "File: %s (%s)\n\n<file>\n", d->path[0] != '\0' ? base_name(d->path) : d->name, langs[d->lang].name);
    buf_copy(&d->b, a, ie.a - a, u + o);
    o += (int)(ie.a - a);
    memcpy(u + o, "<SELECTION>", 11), o += 11;
    buf_copy(&d->b, ie.a, ie.b - ie.a, u + o);
    o += (int)(ie.b - ie.a);
    memcpy(u + o, "</SELECTION>", 12), o += 12;
    buf_copy(&d->b, ie.b, e - ie.b, u + o);
    o += (int)(e - ie.b);
    o += ksnprintf(u + o, 300, "\n</file>\n\nInstruction: %s", instruction);
    ie.job = ajob_start(AJ_EDIT, edit_system, u, (size_t)o, cfg.model, cfg.effort, 8000);
    kfree(u);
    if (ie.job == NULL) {
        ksnprintf(ie.status, sizeof(ie.status), "Could not start the request");
        return;
    }
    state = 2;
    ksnprintf(ie.status, sizeof(ie.status), "Claude is writing...");
}

int ai_inline_key(const gui_event_t *e)
{
    if (!ie.open) {
        if (df.active && e->key == 0x1B) {
            ai_diff_accept(0);
            return 1;
        }
        code_focus(F_EDITOR);
        return 0;
    }
    if (e->key == 0x1B) {
        ai_inline_cancel();
        if (df.active) {
            ai_diff_accept(0);
        }
        return 1;
    }
    if (e->key == '\n' && (e->mods & MOD_CTRL) && df.active) {
        ai_diff_accept(1);
        return 1;
    }
    if (e->key == '\n' && ie.job == NULL && !df.active) {
        if (ie.f.n == 0) {
            return 1;
        }
        inline_start(ie.f.s);
        return 1;
    }
    if (ie.job != NULL) {
        return 1;
    }
    field_key(&ie.f, e);
    return 1;
}

static void inline_tick(void)
{
    if (ie.job == NULL) {
        return;
    }
    if (ie.job->updated) {
        ie.job->updated = 0;
        const size_t n  = ie.job->n;
        ksnprintf(ie.status, sizeof(ie.status), "Claude is writing... %u characters", (unsigned)n);
        code_redraw();
    }
    if (!ie.job->job.done) {
        return;
    }
    ajob_t *j = ie.job;
    ie.job    = NULL;
    if (j->result != 0) {
        report(j);
        ksnprintf(ie.status, sizeof(ie.status), "%s", last_error);
        job_release(&j->job);
        code_redraw();
        return;
    }
    state = 1;
    size_t n = j->n;
    if (j->out == NULL || n == 0) {
        ksnprintf(ie.status, sizeof(ie.status), "Claude had nothing to change");
        job_release(&j->job);
        return;
    }
    unfence(j->out, &n);
    /* the old text's final newline state kept */
    view_t *v = ie.view;
    if (v != NULL && code_view() != NULL) {
        diff_apply(v, ie.a, ie.b, j->out, (uint32_t)n);
        ksnprintf(ie.status, sizeof(ie.status), "Accept with Ctrl+Enter, reject with Escape");
        view_clear_zones(v, ZONE_PROMPT);
        view_add_zone(v, df.first_line, 2, ZONE_PROMPT, NULL);
        ie.line = df.first_line;
    }
    job_release(&j->job);
    code_redraw();
}

/* The box over the lines: the instruction, then the buttons to keep or drop. */
void ai_inline_draw_zone(view_t *v, canvas_t *c, zone_t *z, rect_t r)
{
    (void)z;
    const int x = v->r.x - 6, w = v->r.w > 620 ? 620 : v->r.w - 20;
    const rect_t box = rect_make(x, r.y + 3, w, r.h - 6);
    gfx_rrect(c, box.x, box.y, box.w, box.h, 6, GFX_RGB(T->widget));
    gfx_rrect_stroke(c, box.x, box.y, box.w, box.h, 6, GFX_RGB(C->focus == F_INLINE ? T->accent : T->widget_border));
    icon(c, IC_SPARKLE, box.x + 16, box.y + 16, 16, GFX_RGB(T->accent));
    if (df.active && !ie.job) {
        /* the answer is in: Accept, Reject */
        text_draw(c, face_regular, UI_SIZE, box.x + 32, box.y + 21, GFX_RGB(T->fg), ie.instruction);
        const char *labels[2] = { "Accept  Ctrl+Enter", "Reject  Esc" };
        int         bx        = box.x + box.w - 10;
        for (int k = 1; k >= 0; k--) {
            const int    bw = code_text_w(labels[k]) + 24;
            const rect_t b  = rect_make(bx - bw, box.y + 6, bw, 24);
            const int    hv = hit_hover(H_DIFF_BUTTON, k, 0);
            gfx_rrect(c, b.x, b.y, b.w, b.h, 3, GFX_RGB(k == 0 ? (hv ? T->button2 : T->button) : (hv ? T->hover : T->input_bg)));
            if (k == 1) {
                gfx_rrect_stroke(c, b.x, b.y, b.w, b.h, 3, GFX_RGB(T->input_border));
            }
            text_draw_centered(c, face_regular, 12, b.x + bw / 2, b.y + 16, GFX_RGB(k == 0 ? T->button_fg : T->fg), labels[k]);
            hit_add(b, H_DIFF_BUTTON, k, 0, CURSOR_ARROW);
            bx = b.x - 8;
        }
        return;
    }
    const rect_t fr = rect_make(box.x + 32, box.y + 6, box.w - 44, 26);
    field_draw(&ie.f, c, fr, C->focus == F_INLINE && ie.job == NULL);
    hit_add(fr, H_INLINE_FIELD, 0, 0, CURSOR_TEXT);
    char hint[200];
    if (ie.status[0] != '\0') {
        ksnprintf(hint, sizeof(hint), "%s", ie.status);
    } else {
        ksnprintf(hint, sizeof(hint), "Enter to ask %s  \xC2\xB7  Esc to close", cfg.model);
    }
    text_draw_ex(c, face_regular, 12, box.x + 32, box.y + 50, GFX_RGB(ie.job != NULL ? T->accent : T->fg2), hint, 0, box.w - 50);
    if (ie.job != NULL) {
        /* a small spinner, by time */
        const int k = (int)((code_now() / 120) % 8);
        for (int i = 0; i < 8; i++) {
            const int32_t a  = i * 128;
            const int32_t cx = FX(box.x + box.w - 24) + (int32_t)((int64_t)FX(6) * gfx_cos(a) / 16384);
            const int32_t cy = FX(box.y + 46) + (int32_t)((int64_t)FX(6) * gfx_sin(a) / 16384);
            gfx_circle(c, cx, cy, FX(1) + 96, gfx_rgba(T->accent, (uint32_t)(40 + ((i - k + 8) % 8) * 26)));
        }
        code_redraw();
    }
}

void ai_mouse(const gui_event_t *e, int id, int a)
{
    if (e->type != GUI_MOUSE_DOWN) {
        return;
    }
    if (id == H_DIFF_BUTTON) {
        ai_diff_accept(a == 0);
        return;
    }
    if (id == H_INLINE_FIELD) {
        code_focus(F_INLINE);
    }
}

/* -- fixes, commands, code from the chat ------------------------------------------------------------- */

void ai_fix_diag(view_t *v, const diag_t *dg)
{
    if (v == NULL || dg == NULL) {
        return;
    }
    /* the lines round the problem: the instruction says what cc said */
    doc_t    *d    = v->doc;
    const int l0   = dg->line - 3 > 0 ? dg->line - 3 : 0;
    const int l1   = dg->line + 3 < d->b.nlines - 1 ? dg->line + 3 : d->b.nlines - 1;
    view_select(v, buf_line_start(&d->b, l0), buf_line_end(&d->b, l1));
    char inst[260];
    ksnprintf(inst, sizeof(inst), "Fix this problem the compiler (cc) reports on line %d: %s", dg->line + 1, dg->msg);
    ai_inline_open(v);
    if (ie.open) {
        field_set(&ie.f, inst);
        inline_start(inst);
    }
}

/* What changed in a file since it was opened, as a unified diff. */
static char *changes_of(doc_t *d, size_t *len)
{
    uint32_t n;
    char    *now = doc_text(d, &n);
    if (now == NULL) {
        return NULL;
    }
    char **ol, **nl;
    const int on = split_lines(d->original != NULL ? d->original : "", d->original != NULL ? d->original_len : 0, &ol);
    const int nn = split_lines(now, n, &nl);
    kfree(now);
    compute_diff(ol, on, nl, nn);
    char  *out = kmalloc(64 * 1024);
    size_t o   = 0;
    if (out != NULL && df.added != NULL) {
        /* walk both: deleted hunks, added lines, a line of context each side */
        for (int j = 0; j <= nn && o + 400 < 64 * 1024; j++) {
            for (int k = 0; k < df.nhunks; k++) {
                if (df.hunks[k].new_line == j) {
                    for (int q = 0; q < df.hunks[k].old_n; q++) {
                        o += (size_t)ksnprintf(out + o, 64 * 1024 - o, "-%s\n", ol[df.hunks[k].old_from + q]);
                    }
                }
            }
            if (j < nn && df.added[j]) {
                o += (size_t)ksnprintf(out + o, 64 * 1024 - o, "+%s\n", nl[j]);
            } else if (j < nn) {
                /* context only next to changes */
                const int near = (j > 0 && df.added[j - 1]) || (j + 1 < nn && df.added[j + 1]);
                if (near) {
                    o += (size_t)ksnprintf(out + o, 64 * 1024 - o, " %s\n", nl[j]);
                }
            }
        }
    }
    for (int k = 0; k < on; k++) {
        kfree(ol[k]);
    }
    for (int k = 0; k < nn; k++) {
        kfree(nl[k]);
    }
    kfree(ol);
    kfree(nl);
    kfree(df.added);
    df.added  = NULL;
    df.nhunks = 0;
    *len      = o;
    return out;
}

void ai_command(const char *what)
{
    view_t *v = code_view();
    extern void chat_show_signin(void);
    extern void chat_new(void);
    if (strcmp(what, "signin") == 0) {
        chat_show_signin();
        return;
    }
    if (strcmp(what, "newchat") == 0) {
        chat_new();
        chat_show(1);
        return;
    }
    if (v == NULL || v->kind != VIEW_TEXT) {
        code_toast(SEV_INFO, "Open a file first");
        return;
    }
    if (!ai_signed_in()) {
        chat_show_signin();
        return;
    }
    if (strcmp(what, "explain") == 0) {
        chat_ask("Explain this code: what it does, and how.", 1, 1);
    } else if (strcmp(what, "tests") == 0) {
        chat_ask("Write tests for this code: a small C program (or tests in the file's language) that checks what it does, "
                 "edge cases included.",
                 1, 1);
    } else if (strcmp(what, "comments") == 0) {
        ai_inline_open(v);
        if (ie.open) {
            field_set(&ie.f, "Add clear comments to this code");
            inline_start(ie.f.s);
        }
    } else if (strcmp(what, "fix") == 0) {
        const diag_t *dg = diag_at(v->doc, v->sel[v->primary].h);
        if (dg == NULL && v->doc->ndiags > 0) {
            dg = &v->doc->diags[0];
        }
        if (dg != NULL) {
            ai_fix_diag(v, dg);
        } else {
            ai_inline_open(v);
            if (ie.open) {
                field_set(&ie.f, "Fix the bugs in this code");
                inline_start(ie.f.s);
            }
        }
    } else if (strcmp(what, "summary") == 0) {
        size_t len;
        char  *diff = changes_of(v->doc, &len);
        if (diff == NULL || len == 0) {
            kfree(diff);
            code_toast(SEV_INFO, "%s has not changed since it was opened", v->doc->name);
            return;
        }
        char  *q = kmalloc(len + 400);
        if (q != NULL) {
            ksnprintf(q, len + 400, "Write a commit-style summary of these changes to %s: a short title line, a blank line, then "
                                    "a few sentences on what changed and why.\n\n```diff\n%.*s```", v->doc->name, (int)len, diff);
            chat_ask(q, 0, 0);
            kfree(q);
        }
        kfree(diff);
    }
}

/* Code from the chat: inserted at the cursor, or applied - to the selection,
 * or to the whole file if it looks like the whole file - as a diff. */
void ai_apply_code(const char *code, size_t n, int how)
{
    view_t *v = code_view();
    if (v == NULL || v->kind != VIEW_TEXT) {
        code_toast(SEV_INFO, "Open a file to put the code in");
        return;
    }
    doc_t       *d = v->doc;
    const sel_t *p = &v->sel[v->primary];
    if (how == 0) {
        view_insert_text(v, code, (uint32_t)n, EK_OTHER);
        code_focus(F_EDITOR);
        return;
    }
    if (df.active) {
        ai_diff_accept(1);
    }
    uint32_t a = sel_min(p), b = sel_max(p);
    if (a == b) {
        /* the whole file, when the block starts as the file does or is most of it */
        int lines = 1;
        for (size_t i = 0; i < n; i++) {
            lines += code[i] == '\n';
        }
        int         fl;
        const char *first = buf_line(&d->b, 0, &fl);
        const int   same  = fl > 0 && (size_t)fl <= n && memcmp(code, first, (size_t)fl) == 0;
        if (same || lines * 2 >= d->b.nlines) {
            a = 0, b = d->b.len;
        } else {
            const int line = buf_line_of(&d->b, p->h);
            a = b = buf_line_start(&d->b, line);
        }
    }
    diff_apply(v, a, b, code, (uint32_t)n);
    ie.view   = v;
    ie.open   = 1;
    ie.job    = NULL;
    ksnprintf(ie.instruction, sizeof(ie.instruction), "Code from the chat");
    view_add_zone(v, df.first_line, 2, ZONE_PROMPT, NULL);
    code_focus(F_INLINE);
}

void ai_doc_edited(doc_t *d, uint32_t off, uint32_t ndel, uint32_t nins)
{
    if (df.active && df.doc == d) {
        df.a = pos_map(df.a, off, ndel, nins, 0);
        df.b = pos_map(df.b, off, ndel, nins, 1);
    }
    if (ie.open && ie.view != NULL && ie.view->doc == d && !df.active) {
        ie.a = pos_map(ie.a, off, ndel, nins, 0);
        ie.b = pos_map(ie.b, off, ndel, nins, 1);
    }
}

/* -- status ----------------------------------------------------------------------------------------------- */

int ai_status(char *out, size_t cap)
{
    if (!ai_signed_in()) {
        ksnprintf(out, cap, "Sign in to Claude");
        return 0;
    }
    extern int chat_busy(void);
    if (state == 2 || chat_busy()) {
        ksnprintf(out, cap, "Claude: thinking...");
        return 2;
    }
    if (state == 3) {
        ksnprintf(out, cap, "Claude: error");
        return 3;
    }
    ksnprintf(out, cap, "Claude");
    return 1;
}

void ai_tick(void)
{
    /* the shell's `claude key` writes the same file: read again when it changes */
    const uint64_t now = code_now();
    if (now - cfg_checked > 2000) {
        cfg_checked = now;
        vfs_node_t *n;
        const uint64_t m = vfs_lookup(CLAUDE_CONFIG, NULL, &n) == VFS_OK ? n->mtime + n->size : 0;
        if (m != cfg_mtime) {
            reload_config();
            code_redraw();
        }
    }
    ghost_tick();
    ghost_zone_sync();
    inline_tick();
    if (df.active && (code_doc() != df.doc)) {
        /* the editor changed under it: kept as it is */
        diff_clear();
        ai_inline_cancel();
    }
}
