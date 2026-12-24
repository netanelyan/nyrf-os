/* Problems in C files, from cc itself: when a file is saved, and when
 * typing stops for a moment.
 *
 * cc runs as a program, on a task of Code's own (proc_run_captured), its
 * output kept rather than shown. A saved file is checked where it is; one
 * with changes not yet saved is written beside itself, hidden, under a
 * name the Explorer does not list - #include "x.h" means x.h beside the
 * file, so it must be there - and that copy checked instead. Where cc can
 * check without making a program (-fsyntax-only) it does; otherwise what
 * it makes goes to /tmp.
 *
 * Its words are read forgivingly: file:line:col: error: message, or
 * file:line: error: without a column, warnings and notes the same way,
 * colours or not, several to a run. The token cc names, (at 'x'), gives
 * the column and the length when the line does not. Every problem's range
 * then follows edits (code_doc_edited) until the next check replaces them. */

#include "code.h"

#include <kernel/proc.h>
#include <kernel/sched.h>
#include <kernel/timer.h>

#define OUT_MAX   (32 * 1024)
#define FOUND_MAX 200

typedef struct {
    int  line, col, len, sev;
    char file[VFS_PATH_MAX];
    char msg[200];
    char tok[64]; /* the token cc named */
} found_t;

typedef struct {
    code_job_t job;
    char       path[VFS_PATH_MAX];  /* the document's */
    char       check[VFS_PATH_MAX]; /* the file cc reads: it, or a copy */
    char      *text;                /* the copy's contents */
    uint32_t   len;
    uint32_t   version;
    int        syntax_only;
    found_t    found[FOUND_MAX];
    int        nfound;
    int        status;
    uint64_t   ms;
    char       error[128];
    char       first_line[200];
} check_t;

static check_t *running;
static int      cc_missing;

/* -- reading cc's words ---------------------------------------------------------------------------- */

static int strip_ansi(char *s, int n)
{
    int o = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] == 0x1B && i + 1 < n && s[i + 1] == '[') {
            i += 2;
            while (i < n && !((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z'))) {
                i++;
            }
            continue;
        }
        if (s[i] != '\r') {
            s[o++] = s[i];
        }
    }
    return o;
}

static int read_int(const char **p)
{
    int v = 0;
    while (**p >= '0' && **p <= '9') {
        v = v * 10 + (*(*p)++ - '0');
    }
    return v;
}

/* One line of output: a problem, or not. */
static int parse_line(const char *s, found_t *f)
{
    /* the file name runs to the first ':' followed by a digit */
    const char *p = s;
    const char *colon = NULL;
    for (; *p != '\0'; p++) {
        if (*p == ':' && p[1] >= '0' && p[1] <= '9') {
            colon = p;
            break;
        }
    }
    if (colon == NULL || colon == s || colon - s >= VFS_PATH_MAX) {
        return 0;
    }
    memcpy(f->file, s, (size_t)(colon - s));
    f->file[colon - s] = '\0';
    p       = colon + 1;
    f->line = read_int(&p) - 1;
    f->col  = -1;
    if (*p == ':' && p[1] >= '0' && p[1] <= '9') {
        p++;
        f->col = read_int(&p) - 1;
    }
    if (*p != ':') {
        return 0;
    }
    p++;
    while (*p == ' ') {
        p++;
    }
    if (starts_with(p, "error:") || starts_with(p, "fatal error:")) {
        f->sev = SEV_ERROR;
    } else if (starts_with(p, "warning:")) {
        f->sev = SEV_WARNING;
    } else if (starts_with(p, "note:")) {
        f->sev = SEV_INFO;
    } else {
        return 0;
    }
    p = strchr(p, ':') + 1;
    while (*p == ' ') {
        p++;
    }
    ksnprintf(f->msg, sizeof(f->msg), "%s", p);
    f->len    = 0;
    f->tok[0] = '\0';
    /* cc says which token: (at 'x') - kept out of the message, used for the range */
    char *at = strstr(f->msg, " (at '");
    if (at != NULL) {
        char *end = strstr(at + 6, "')");
        if (end != NULL) {
            f->len = (int)(end - (at + 6));
            f->len = f->len < 63 ? f->len : 63;
            memcpy(f->tok, at + 6, (size_t)f->len);
            f->tok[f->len] = '\0';
            *at            = '\0';
        }
    }
    return 1;
}

static void check_run(code_job_t *j)
{
    check_t *c = (check_t *)j;
    if (c->text != NULL) {
        if (vfs_write_file(c->check, NULL, c->text, c->len, 0) != VFS_OK) {
            ksnprintf(c->error, sizeof(c->error), "could not write %s to check it", c->check);
            return;
        }
    }
    char dir[VFS_PATH_MAX];
    path_dir(c->check, dir, sizeof(dir));
    char *argv[5];
    int   argc = 0;
    argv[argc++] = "cc";
    if (c->syntax_only) {
        argv[argc++] = "-fsyntax-only";
    } else {
        argv[argc++] = "-o";
        argv[argc++] = "/tmp/.code-check";
    }
    argv[argc++] = c->check;
    argv[argc]   = NULL;
    char *out = kmalloc(OUT_MAX + 1);
    if (out == NULL) {
        ksnprintf(c->error, sizeof(c->error), "out of memory");
        return;
    }
    size_t         len;
    char           err[96];
    const uint64_t t0 = timer_now_ns();
    vfs_mkdir_p("/tmp", NULL);
    c->status = proc_run_captured("/bin/cc", argc, argv, dir, out, OUT_MAX, &len, 15000, err, sizeof(err));
    c->ms     = (timer_now_ns() - t0) / 1000000;
    if (c->text != NULL) {
        vfs_remove(c->check, NULL);
    }
    if (c->status < 0) {
        ksnprintf(c->error, sizeof(c->error), "cc did not start: %s", err);
        kfree(out);
        return;
    }
    const int n = strip_ansi(out, (int)len);
    out[n]      = '\0';
    for (char *line = out; *line != '\0' && c->nfound < FOUND_MAX;) {
        char *e = strchr(line, '\n');
        if (e != NULL) {
            *e = '\0';
        }
        if (c->first_line[0] == '\0' && *line != '\0') {
            ksnprintf(c->first_line, sizeof(c->first_line), "%s", line);
        }
        found_t f;
        if (parse_line(line, &f)) {
            /* the copy's name is the document's */
            if (strcmp(f.file, c->check) == 0 || ends_with(c->check, f.file)) {
                ksnprintf(f.file, sizeof(f.file), "%s", c->path);
            } else if (f.file[0] != '/') {
                char abs[VFS_PATH_MAX];
                if (vfs_absolute(f.file, dir, abs, sizeof(abs)) == VFS_OK) {
                    ksnprintf(f.file, sizeof(f.file), "%s", abs);
                }
            }
            c->found[c->nfound++] = f;
        }
        if (e == NULL) {
            break;
        }
        line = e + 1;
    }
    kfree(out);
}

static void check_free(code_job_t *j)
{
    check_t *c = (check_t *)j;
    kfree(c->text);
}

/* -- the desktop's side ----------------------------------------------------------------------------- */

static void start(doc_t *d)
{
    vfs_node_t *n;
    if (vfs_lookup("/bin/cc", NULL, &n) != VFS_OK) {
        if (!cc_missing) {
            cc_missing = 1;
            const char *m = "[problems] /bin/cc is not here: C files are not checked\n";
            output_append(m, strlen(m));
        }
        return;
    }
    check_t *c = kzalloc(sizeof(check_t));
    if (c == NULL) {
        return;
    }
    c->version     = d->b.version;
    c->syntax_only = cc_has_syntax_only();
    if (d->path[0] != '\0') {
        ksnprintf(c->path, sizeof(c->path), "%s", d->path);
    } else {
        ksnprintf(c->path, sizeof(c->path), "/tmp/%s.c", d->name);
    }
    if (d->path[0] != '\0' && !doc_dirty(d)) {
        ksnprintf(c->check, sizeof(c->check), "%s", d->path);
    } else {
        char dir[VFS_PATH_MAX];
        if (d->path[0] != '\0') {
            path_dir(d->path, dir, sizeof(dir));
        } else {
            ksnprintf(dir, sizeof(dir), "/tmp");
        }
        ksnprintf(c->check, sizeof(c->check), "%s/.code-%s", dir, d->path[0] != '\0' ? d->name : "untitled.c");
        if (!ends_with(c->check, ".c") && !ends_with(c->check, ".h")) {
            ksnprintf(c->check + strlen(c->check), sizeof(c->check) - strlen(c->check), ".c");
        }
        c->text = doc_text(d, &c->len);
        if (c->text == NULL) {
            kfree(c);
            return;
        }
    }
    c->job.run  = check_run;
    c->job.free = check_free;
    if (!job_start(&c->job, "code-cc", SCHED_PRIO_SHELL - 1)) {
        check_free(&c->job);
        kfree(c);
        return;
    }
    running     = c;
}

void diag_request(doc_t *d, int now)
{
    if (d == NULL || d->lang != LANG_C || !S.diagnostics || ends_with(d->name, ".h")) {
        return;
    }
    d->diag_due = now ? code_now() : code_now() + 300;
}

static void apply(check_t *c)
{
    char line[300];
    if (c->error[0] != '\0') {
        ksnprintf(line, sizeof(line), "[problems] %s\n", c->error);
        output_append(line, strlen(line));
        return;
    }
    int errors = 0, warnings = 0;
    for (int i = 0; i < ndocs; i++) {
        doc_t *d = docs[i];
        const char *path = d->path[0] != '\0' ? d->path : NULL;
        char tmp[VFS_PATH_MAX];
        if (path == NULL) {
            ksnprintf(tmp, sizeof(tmp), "/tmp/%s.c", d->name);
            path = tmp;
        }
        int mine = strcmp(path, c->path) == 0;
        int any  = 0;
        for (int k = 0; k < c->nfound; k++) {
            any |= strcmp(c->found[k].file, path) == 0;
        }
        if (!mine && !any) {
            continue;
        }
        diag_t *list = kzalloc((size_t)(c->nfound + 1) * sizeof(diag_t));
        int     n    = 0;
        for (int k = 0; list != NULL && k < c->nfound; k++) {
            const found_t *f = &c->found[k];
            if (strcmp(f->file, path) != 0) {
                continue;
            }
            diag_t *dg = &list[n++];
            const int ln = f->line < 0 ? 0 : f->line >= d->b.nlines ? d->b.nlines - 1 : f->line;
            int         ll;
            const char *ls  = buf_line(&d->b, ln, &ll);
            int         col = f->col;
            int         len = f->len;
            const char *tok = f->tok;
            if (col < 0 && len > 0) {
                /* the token, on the line */
                for (int q = 0; q + len <= ll; q++) {
                    if (memcmp(ls + q, tok, (size_t)len) == 0) {
                        col = q;
                        break;
                    }
                }
            }
            if (col < 0) {
                /* the line's text, from its indentation */
                col = 0;
                while (col < ll && (ls[col] == ' ' || ls[col] == '\t')) {
                    col++;
                }
                len = ll - col;
            } else if (len <= 0) {
                /* a word from the column */
                len = 0;
                while (col + len < ll && is_word((unsigned char)ls[col + len])) {
                    len++;
                }
                len = len > 0 ? len : 1;
            }
            col           = col > ll ? ll : col;
            const uint32_t l0 = buf_line_start(&d->b, ln);
            dg->a         = l0 + (uint32_t)col;
            dg->b         = l0 + (uint32_t)(col + len > ll ? ll : col + len);
            dg->line      = ln;
            dg->col       = col;
            dg->sev       = f->sev;
            ksnprintf(dg->msg, sizeof(dg->msg), "%s", f->msg);
            errors += f->sev == SEV_ERROR;
            warnings += f->sev == SEV_WARNING;
        }
        kfree(d->diags);
        d->diags        = list;
        d->ndiags       = n;
        d->diag_version = c->version;
    }
    rtc_time_t t;
    timer_localtime(&t);
    if (errors + warnings > 0) {
        ksnprintf(line, sizeof(line), "[%02u:%02u:%02u] cc checked %s: %d error%s, %d warning%s (%u ms)\n", t.hour, t.minute,
                  t.second, base_name(c->path), errors, errors == 1 ? "" : "s", warnings, warnings == 1 ? "" : "s",
                  (unsigned)c->ms);
    } else if (c->status != 0 && c->first_line[0] != '\0' && strstr(c->first_line, "there is no main") == NULL) {
        ksnprintf(line, sizeof(line), "[%02u:%02u:%02u] cc on %s: %s\n", t.hour, t.minute, t.second, base_name(c->path),
                  c->first_line);
    } else {
        ksnprintf(line, sizeof(line), "[%02u:%02u:%02u] cc checked %s: no problems (%u ms)\n", t.hour, t.minute, t.second,
                  base_name(c->path), (unsigned)c->ms);
    }
    output_append(line, strlen(line));
    code_redraw();
}

void diag_tick(void)
{
    if (running != NULL) {
        if (!running->job.done) {
            return;
        }
        apply(running);
        job_release(&running->job);
        running     = NULL;
    }
    const uint64_t now = code_now();
    for (int i = 0; i < ndocs; i++) {
        doc_t *d = docs[i];
        if (d->lang == LANG_C && S.diagnostics && d->diag_due != 0 && now >= d->diag_due && !ends_with(d->name, ".h") &&
            !d->binary) {
            d->diag_due = 0;
            start(d);
            return;
        }
        if (d->lang != LANG_C) {
            d->diag_due = 0;
        }
    }
}

int diag_counts(int *errors, int *warnings)
{
    *errors = *warnings = 0;
    for (int i = 0; i < ndocs; i++) {
        for (int k = 0; k < docs[i]->ndiags; k++) {
            *errors += docs[i]->diags[k].sev == SEV_ERROR;
            *warnings += docs[i]->diags[k].sev == SEV_WARNING;
        }
    }
    return *errors + *warnings;
}

const diag_t *diag_at(doc_t *d, uint32_t off)
{
    const diag_t *best = NULL;
    for (int i = 0; d != NULL && i < d->ndiags; i++) {
        const diag_t *g = &d->diags[i];
        if (off >= g->a && off <= (g->b > g->a ? g->b : g->a + 1) && (best == NULL || g->sev < best->sev)) {
            best = g;
        }
    }
    return best;
}

/* F8: the next problem after the cursor, in this file or the next with one. */
void diag_goto_next(int back)
{
    view_t *v = code_view();
    doc_t  *d = code_doc();
    if (d == NULL || d->ndiags == 0) {
        for (int i = 0; i < ndocs; i++) {
            if (docs[i]->ndiags > 0 && docs[i]->path[0] != '\0') {
                code_open_file(docs[i]->path, docs[i]->diags[0].line, docs[i]->diags[0].col, 0);
                v = code_view();
                d = code_doc();
                break;
            }
        }
        if (d == NULL || d->ndiags == 0) {
            code_toast(SEV_INFO, "No problems have been detected");
            return;
        }
    }
    const uint32_t at   = v->sel[v->primary].h;
    int            pick = -1;
    for (int i = 0; i < d->ndiags; i++) {
        const uint32_t a = d->diags[i].a;
        if (!back && a > at && (pick < 0 || a < d->diags[pick].a)) {
            pick = i;
        }
        if (back && a < at && (pick < 0 || a > d->diags[pick].a)) {
            pick = i;
        }
    }
    if (pick < 0) {
        /* round to the first, or the last */
        pick = 0;
        for (int i = 1; i < d->ndiags; i++) {
            if ((!back && d->diags[i].a < d->diags[pick].a) || (back && d->diags[i].a > d->diags[pick].a)) {
                pick = i;
            }
        }
    }
    const diag_t *g = &d->diags[pick];
    view_select(v, g->a, g->a);
    view_reveal(v, 1);
    extern void intel_show_problem(view_t * v, const diag_t *g);
    intel_show_problem(v, g);
}
