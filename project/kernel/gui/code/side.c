/* Code's drawer: Files, Find and Run, out from the spine at the right.
 *
 * It is drawn in Facet (DESIGN.md): its head lines up with the chips row
 * beside it, its rows are 26 pixels, a folder has a diamond before it -
 * outlined while shut, filled while open - and a file a small page in its
 * language's hue; the selected row is ink-4 with a bar of the accent at its
 * left edge.
 *
 * The Explorer is the folder as a tree, read a directory at a time as it
 * is opened, folders first; it is read again when anything in the
 * filesystem changes (vfs_generation). New files and folders are named,
 * and renamed, in a box in the tree where they will be; deleting asks
 * first. A file dragged from it onto an editor opens there. Under the tree
 * is the Outline: the symbols of the file in front.
 *
 * Search finds in every file of the folder - the open ones as they are in
 * their editors, the rest as on disk - on a task of its own, so typing a
 * query never waits for the files. Results come grouped by file, the
 * match marked in its line; a click opens it. Replace changes every match:
 * in an open document as an edit that can be undone, in the others by
 * writing the file.
 *
 * The list of every file in the folder, which Quick Open searches, is made
 * by a walk on a task too, and kept until the filesystem changes. */

#include "code.h"

#include <kernel/sched.h>

#define ROW_H      26
#define HEAD_H     36
#define SECTION_H  28
#define WALK_MAX   20000
#define RESULTS_MAX 5000

/* -- the tree ---------------------------------------------------------------------------------- */

typedef struct node {
    char         name[VFS_NAME_MAX];
    int          dir, open, loaded;
    struct node *kids;
    int          nkids;
    struct node *parent;
} node_t;

static node_t   root;
static char     root_path[VFS_PATH_MAX];
static uint64_t seen_generation;
static uint64_t last_look;

typedef struct {
    node_t *n;
    int     depth;
} row_t;

static row_t *rows;
static int    nrows, caprows;
static int    sel_row = -1;
static int    tree_scroll;
static int    outline_open = 1, tree_open = 1;
static int    side_hover;

/* Naming a new file or folder, or renaming: a box in the tree. Paths,
 * not nodes: the tree may be read again while the name is typed. */
static struct {
    int     active;
    int     kind; /* 1 new file, 2 new folder, 3 rename */
    char    parent[VFS_PATH_MAX]; /* where it goes */
    char    node[VFS_PATH_MAX];   /* the one renamed */
    field_t f;
} edit;

static void node_path(const node_t *n, char *out, size_t cap)
{
    if (n == &root || n == NULL) {
        ksnprintf(out, cap, "%s", root_path);
        return;
    }
    char up[VFS_PATH_MAX];
    node_path(n->parent, up, sizeof(up));
    ksnprintf(out, cap, "%s%s%s", up, strcmp(up, "/") == 0 ? "" : "/", n->name);
}

static void free_kids(node_t *n)
{
    for (int i = 0; i < n->nkids; i++) {
        free_kids(&n->kids[i]);
    }
    kfree(n->kids);
    n->kids   = NULL;
    n->nkids  = 0;
    n->loaded = 0;
}

static int name_cmp(const node_t *a, const node_t *b)
{
    if (a->dir != b->dir) {
        return a->dir ? -1 : 1;
    }
    for (int i = 0;; i++) {
        const int x = lower_c((unsigned char)a->name[i]), y = lower_c((unsigned char)b->name[i]);
        if (x != y || x == 0) {
            return x - y;
        }
    }
}

static int hidden_name(const char *name)
{
    return starts_with(name, ".code-") || strcmp(name, ".git") == 0;
}

/* A directory's entries, kept open where they were open before. */
static void load(node_t *n)
{
    char path[VFS_PATH_MAX];
    node_path(n, path, sizeof(path));
    vfs_node_t *dir;
    if (vfs_lookup(path, NULL, &dir) != VFS_OK || dir->type != VFS_DIR) {
        free_kids(n);
        n->loaded = 1;
        return;
    }
    node_t      *old  = n->kids;
    const int    nold = n->nkids;
    int          cap  = 16, count = 0;
    node_t      *kids = kzalloc((size_t)cap * sizeof(node_t));
    vfs_dirent_t e;
    for (uint64_t i = 0; kids != NULL && vfs_readdir(dir, i, &e) > 0 && count < 4000; i++) {
        if (strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0 || hidden_name(e.name)) {
            continue;
        }
        if (count == cap) {
            node_t *k = kzalloc((size_t)cap * 2 * sizeof(node_t));
            if (k == NULL) {
                break;
            }
            memcpy(k, kids, (size_t)count * sizeof(node_t));
            kfree(kids);
            kids = k;
            cap *= 2;
        }
        node_t *k = &kids[count++];
        ksnprintf(k->name, sizeof(k->name), "%s", e.name);
        k->dir    = e.type == VFS_DIR;
        k->parent = n;
        /* what this one held before */
        for (int j = 0; j < nold; j++) {
            if (strcmp(old[j].name, k->name) == 0 && old[j].dir == k->dir) {
                k->open    = old[j].open;
                k->loaded  = old[j].loaded;
                k->kids    = old[j].kids;
                k->nkids   = old[j].nkids;
                old[j].kids = NULL;
                old[j].nkids = 0;
                for (int q = 0; q < k->nkids; q++) {
                    k->kids[q].parent = k;
                }
                break;
            }
        }
    }
    for (int j = 0; j < nold; j++) {
        free_kids(&old[j]);
    }
    kfree(old);
    /* sorted, folders first */
    for (int i = 1; i < count; i++) {
        node_t x = kids[i];
        int    j = i - 1;
        while (j >= 0 && name_cmp(&kids[j], &x) > 0) {
            kids[j + 1] = kids[j];
            j--;
        }
        kids[j + 1] = x;
    }
    n->kids   = kids;
    n->nkids  = count;
    n->loaded = 1;
    /* the children's parent pointers moved with the sort */
    for (int i = 0; i < count; i++) {
        for (int q = 0; q < kids[i].nkids; q++) {
            kids[i].kids[q].parent = &kids[i];
        }
    }
}

static void flatten_into(node_t *n, int depth)
{
    for (int i = 0; i < n->nkids; i++) {
        node_t *k = &n->kids[i];
        if (nrows == caprows) {
            const int nc = caprows ? caprows * 2 : 256;
            row_t    *r  = kmalloc((size_t)nc * sizeof(row_t));
            if (r == NULL) {
                return;
            }
            memcpy(r, rows, (size_t)nrows * sizeof(row_t));
            kfree(rows);
            rows    = r;
            caprows = nc;
        }
        rows[nrows++] = (row_t){ k, depth };
        if (k->dir && k->open) {
            if (!k->loaded) {
                load(k);
            }
            flatten_into(k, depth + 1);
        }
    }
}

static node_t *selected_node(void)
{
    return sel_row >= 0 && sel_row < nrows ? rows[sel_row].n : NULL;
}

static void flatten(void)
{
    node_t *keep = selected_node();
    char    keep_path[VFS_PATH_MAX] = "";
    if (keep != NULL) {
        node_path(keep, keep_path, sizeof(keep_path));
    }
    nrows = 0;
    if (!root.loaded) {
        load(&root);
    }
    flatten_into(&root, 0);
    sel_row = -1;
    for (int i = 0; i < nrows && keep_path[0] != '\0'; i++) {
        char p[VFS_PATH_MAX];
        node_path(rows[i].n, p, sizeof(p));
        if (strcmp(p, keep_path) == 0) {
            sel_row = i;
            break;
        }
    }
}

static void refresh_all(node_t *n)
{
    if (!n->loaded) {
        return;
    }
    load(n);
    for (int i = 0; i < n->nkids; i++) {
        if (n->kids[i].dir && n->kids[i].loaded) {
            refresh_all(&n->kids[i]);
        }
    }
}

void explorer_refresh(void)
{
    refresh_all(&root);
    flatten();
    seen_generation = vfs_generation();
    code_redraw();
}

void explorer_set_root(const char *path)
{
    free_kids(&root);
    ksnprintf(root_path, sizeof(root_path), "%s", path);
    ksnprintf(root.name, sizeof(root.name), "%s", base_name(path));
    root.dir  = 1;
    root.open = 1;
    tree_scroll = 0;
    sel_row     = -1;
    load(&root);
    flatten();
    seen_generation = vfs_generation();
}

/* Opens the folders down to a path and selects it. */
void explorer_reveal(const char *path)
{
    const size_t n = strlen(root_path);
    if (strncmp(path, root_path, n) != 0 || (path[n] != '/' && n > 1)) {
        return;
    }
    node_t     *at = &root;
    const char *p  = path + n + (n > 1);
    while (*p != '\0' && at != NULL) {
        const char *e = strchr(p, '/');
        const int   k = e != NULL ? (int)(e - p) : (int)strlen(p);
        if (!at->loaded) {
            load(at);
        }
        node_t *next = NULL;
        for (int i = 0; i < at->nkids; i++) {
            if ((int)strlen(at->kids[i].name) == k && memcmp(at->kids[i].name, p, (size_t)k) == 0) {
                next = &at->kids[i];
                break;
            }
        }
        if (next == NULL) {
            break;
        }
        if (e != NULL) {
            next->open = 1;
        }
        at = next;
        p += k + (e != NULL);
    }
    flatten();
    for (int i = 0; i < nrows; i++) {
        if (rows[i].n == at) {
            sel_row = i;
            const int vis = 20;
            if (i < tree_scroll || i >= tree_scroll + vis) {
                tree_scroll = i - vis / 2 > 0 ? i - vis / 2 : 0;
            }
        }
    }
    code_redraw();
}

/* -- every file in the folder, walked on a task -------------------------------------------------- */

typedef struct {
    code_job_t job;
    char       root[VFS_PATH_MAX];
    char     **paths;
    int        n, cap;
} walk_t;

static walk_t *walk_job;
static char  **all_files;
static int     nall;
static int     files_stale = 1;
static uint64_t files_generation;

static void walk_dir(walk_t *w, const char *dir, int depth)
{
    vfs_node_t *d;
    if (depth > 14 || w->n >= WALK_MAX || w->job.cancel || vfs_lookup(dir, NULL, &d) != VFS_OK) {
        return;
    }
    vfs_dirent_t e;
    for (uint64_t i = 0; vfs_readdir(d, i, &e) > 0 && w->n < WALK_MAX && !w->job.cancel; i++) {
        if (strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0 || hidden_name(e.name)) {
            continue;
        }
        char path[VFS_PATH_MAX];
        ksnprintf(path, sizeof(path), "%s%s%s", dir, strcmp(dir, "/") == 0 ? "" : "/", e.name);
        if (e.type == VFS_DIR) {
            walk_dir(w, path, depth + 1);
            continue;
        }
        if (w->n == w->cap) {
            const int nc = w->cap ? w->cap * 2 : 512;
            char    **p  = kmalloc((size_t)nc * sizeof(char *));
            if (p == NULL) {
                return;
            }
            memcpy(p, w->paths, (size_t)w->n * sizeof(char *));
            kfree(w->paths);
            w->paths = p;
            w->cap   = nc;
        }
        const size_t len = strlen(path) + 1;
        char        *s   = kmalloc(len);
        if (s == NULL) {
            return;
        }
        memcpy(s, path, len);
        w->paths[w->n++] = s;
        if ((w->n & 63) == 0) {
            sched_yield();
        }
    }
}

static void walk_run(code_job_t *j)
{
    walk_t *w = (walk_t *)j;
    walk_dir(w, w->root, 0);
}

static void free_list(char **p, int n)
{
    for (int i = 0; i < n; i++) {
        kfree(p[i]);
    }
    kfree(p);
}

static void walk_free(code_job_t *j)
{
    walk_t *w = (walk_t *)j;
    free_list(w->paths, w->n);
}

void side_files_invalidate(void)
{
    files_stale = 1;
}

void side_files(char ***paths, int *n)
{
    *paths = all_files;
    *n     = nall;
    if (files_stale && walk_job == NULL) {
        walk_t *w = kzalloc(sizeof(walk_t));
        if (w != NULL) {
            ksnprintf(w->root, sizeof(w->root), "%s", root_path);
            w->job.run  = walk_run;
            w->job.free = walk_free;
            if (job_start(&w->job, "code-walk", SCHED_PRIO_SHELL - 1)) {
                walk_job         = w;
                files_stale      = 0;
                files_generation = vfs_generation();
            } else {
                kfree(w);
            }
        }
    }
}

/* -- search -------------------------------------------------------------------------------------- */

typedef struct {
    char    *path; /* the file's, kmalloc'd */
    int      line, col, len;
    uint32_t off;
    char     text[120]; /* the line, from a little before the match */
    int      text_at;   /* where the match is in text */
} result_t;

typedef struct {
    char    *path;
    char    *text; /* an open document's text, as it is now */
    uint32_t len;
} open_text_t;

typedef struct {
    code_job_t   job;
    char         root[VFS_PATH_MAX];
    char         query[200];
    char         include[64];
    int          flags;
    open_text_t *open;
    int          nopen;
    result_t    *res;
    int          nres, cap;
    int          files;
    char         error[64];
} search_t;

static struct {
    field_t   q, r, inc;
    int       focus; /* 0 query, 1 replace, 2 include */
    int       replace;
    int       icase, word, regex;
    search_t *job;
    uint64_t  due;
    result_t *res;
    int       nres, files;
    char      error[64];
    char     *collapsed[256];
    int       ncollapsed;
    int       scroll;
    int       sel;
    int       done_once;
} sr;

static int file_collapsed(const char *path)
{
    for (int i = 0; i < sr.ncollapsed; i++) {
        if (strcmp(sr.collapsed[i], path) == 0) {
            return 1;
        }
    }
    return 0;
}

static int glob_match(const char *pat, const char *s)
{
    if (*pat == '\0') {
        return *s == '\0';
    }
    if (*pat == '*') {
        for (; ; s++) {
            if (glob_match(pat + 1, s)) {
                return 1;
            }
            if (*s == '\0') {
                return 0;
            }
        }
    }
    return *s != '\0' && (*pat == '?' || lower_c((unsigned char)*pat) == lower_c((unsigned char)*s)) &&
           glob_match(pat + 1, s + 1);
}

static int include_ok(const search_t *s, const char *path)
{
    if (s->include[0] == '\0') {
        return 1;
    }
    /* a comma-separated list of patterns, against the name */
    char pats[64];
    ksnprintf(pats, sizeof(pats), "%s", s->include);
    for (char *p = pats; *p != '\0';) {
        char *e = strchr(p, ',');
        if (e != NULL) {
            *e = '\0';
        }
        while (*p == ' ') {
            p++;
        }
        if (*p != '\0' && (glob_match(p, base_name(path)) || strstr(path, p) != NULL)) {
            return 1;
        }
        if (e == NULL) {
            break;
        }
        p = e + 1;
    }
    return 0;
}

static void search_text(search_t *s, rx_t *rx, const char *path, const char *text, uint32_t len)
{
    int      line = 0, found = 0;
    uint32_t ls   = 0;
    char    *pcopy = NULL;
    while (ls <= len && s->nres < RESULTS_MAX && !s->job.cancel) {
        uint32_t le = ls;
        while (le < len && text[le] != '\n') {
            le++;
        }
        int from = 0, ms, me;
        const int n = (int)(le - ls);
        while (n <= 20000 && rx_search(rx, text + ls, n, from, &ms, &me) && s->nres < RESULTS_MAX) {
            if (s->nres == s->cap) {
                const int nc = s->cap ? s->cap * 2 : 256;
                result_t *r  = kmalloc((size_t)nc * sizeof(result_t));
                if (r == NULL) {
                    return;
                }
                memcpy(r, s->res, (size_t)s->nres * sizeof(result_t));
                kfree(s->res);
                s->res = r;
                s->cap = nc;
            }
            if (pcopy == NULL) {
                const size_t pl = strlen(path) + 1;
                pcopy           = kmalloc(pl);
                if (pcopy == NULL) {
                    return;
                }
                memcpy(pcopy, path, pl);
            }
            result_t *r = &s->res[s->nres++];
            r->path     = found == 0 ? pcopy : NULL; /* the first holds the path */
            r->line     = line;
            r->col      = ms;
            r->len      = me - ms;
            r->off      = ls + (uint32_t)ms;
            /* the line, from up to 24 bytes before the match, white space off its start */
            int start = ms > 24 ? ms - 24 : 0;
            while (start < ms && (text[ls + (uint32_t)start] == ' ' || text[ls + (uint32_t)start] == '\t')) {
                start++;
            }
            while (start > 0 && start < ms && ((unsigned char)text[ls + (uint32_t)start] & 0xC0) == 0x80) {
                start--;
            }
            int k = 0;
            for (int i = start; i < n && k < (int)sizeof(r->text) - 1; i++) {
                const char ch = text[ls + (uint32_t)i];
                r->text[k++]  = ch == '\t' ? ' ' : ch;
            }
            r->text[k] = '\0';
            r->text_at = ms - start;
            found++;
            from = me > ms ? me : ms + 1;
        }
        line++;
        ls = le + 1;
        if (le >= len) {
            break;
        }
    }
    if (found > 0) {
        s->files++;
        /* every result of the file points at the path: the first owns it */
        for (int i = s->nres - found + 1; i < s->nres; i++) {
            s->res[i].path = pcopy;
        }
    }
}

static void search_dir(search_t *s, rx_t *rx, const char *dir, int depth)
{
    vfs_node_t *d;
    if (depth > 14 || s->job.cancel || vfs_lookup(dir, NULL, &d) != VFS_OK) {
        return;
    }
    vfs_dirent_t e;
    for (uint64_t i = 0; vfs_readdir(d, i, &e) > 0 && !s->job.cancel && s->nres < RESULTS_MAX; i++) {
        if (strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0 || hidden_name(e.name)) {
            continue;
        }
        char path[VFS_PATH_MAX];
        ksnprintf(path, sizeof(path), "%s%s%s", dir, strcmp(dir, "/") == 0 ? "" : "/", e.name);
        if (e.type == VFS_DIR) {
            search_dir(s, rx, path, depth + 1);
            continue;
        }
        if (!include_ok(s, path) || e.size > (2u << 20)) {
            continue;
        }
        int open = -1;
        for (int k = 0; k < s->nopen; k++) {
            if (strcmp(s->open[k].path, path) == 0) {
                open = k;
            }
        }
        if (open >= 0) {
            search_text(s, rx, path, s->open[open].text, s->open[open].len);
            continue;
        }
        char    *data;
        uint64_t len;
        if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
            continue;
        }
        if (memchr(data, 0, len < 8192 ? len : 8192) == NULL) {
            search_text(s, rx, path, data, (uint32_t)len);
        }
        kfree(data);
        sched_yield();
    }
}

static void search_run(code_job_t *j)
{
    search_t *s = (search_t *)j;
    char      err[64];
    rx_t     *rx = rx_compile(s->query, s->flags, err, sizeof(err));
    if (rx == NULL) {
        ksnprintf(s->error, sizeof(s->error), "%s", err);
        return;
    }
    search_dir(s, rx, s->root, 0);
    rx_free(rx);
}

static void free_results(result_t *r, int n)
{
    for (int i = 0; i < n; i++) {
        if (r[i].path != NULL && (i == 0 || r[i - 1].path != r[i].path)) {
            kfree(r[i].path);
        }
    }
    kfree(r);
}

static void search_free(code_job_t *j)
{
    search_t *s = (search_t *)j;
    free_results(s->res, s->nres);
    for (int i = 0; i < s->nopen; i++) {
        kfree(s->open[i].path);
        kfree(s->open[i].text);
    }
    kfree(s->open);
}

static void search_start(void)
{
    if (sr.job != NULL) {
        job_release(&sr.job->job);
        sr.job = NULL;
    }
    if (sr.q.n == 0) {
        free_results(sr.res, sr.nres);
        sr.res  = NULL;
        sr.nres = sr.files = 0;
        sr.error[0] = '\0';
        sr.done_once = 0;
        return;
    }
    search_t *s = kzalloc(sizeof(search_t));
    if (s == NULL) {
        return;
    }
    ksnprintf(s->root, sizeof(s->root), "%s", root_path);
    ksnprintf(s->query, sizeof(s->query), "%s", sr.q.s);
    ksnprintf(s->include, sizeof(s->include), "%s", sr.inc.s != NULL ? sr.inc.s : "");
    s->flags = (sr.icase ? RX_ICASE : 0) | (sr.word ? RX_WORD : 0) | (sr.regex ? 0 : RX_LIT);
    /* Open documents as they are in their editors. */
    s->open = kzalloc((size_t)(ndocs + 1) * sizeof(open_text_t));
    for (int i = 0; s->open != NULL && i < ndocs; i++) {
        if (docs[i]->path[0] == '\0' || !doc_dirty(docs[i])) {
            continue;
        }
        open_text_t *o = &s->open[s->nopen];
        const size_t pl = strlen(docs[i]->path) + 1;
        o->path         = kmalloc(pl);
        o->text         = doc_text(docs[i], &o->len);
        if (o->path == NULL || o->text == NULL) {
            kfree(o->path);
            kfree(o->text);
            continue;
        }
        memcpy(o->path, docs[i]->path, pl);
        s->nopen++;
    }
    s->job.run  = search_run;
    s->job.free = search_free;
    if (!job_start(&s->job, "code-search", SCHED_PRIO_SHELL - 1)) {
        search_free(&s->job);
        kfree(s);
        return;
    }
    sr.job = s;
}

void search_focus(const char *initial)
{
    if (sr.q.s == NULL) {
        field_init(&sr.q, 190);
        field_init(&sr.r, 190);
        field_init(&sr.inc, 60);
        sr.q.placeholder   = "Search";
        sr.r.placeholder   = "Replace";
        sr.inc.placeholder = "files to include, e.g. *.c, *.h";
        sr.icase           = 1;
    }
    if (initial != NULL && strcmp(initial, "replace") == 0) {
        sr.replace = 1;
    }
    /* The selection, if there is one on a line, is what to look for. */
    view_t *v = code_view();
    if (v != NULL && v->kind == VIEW_TEXT) {
        const sel_t *p = &v->sel[v->primary];
        if (p->a != p->h && sel_max(p) - sel_min(p) < 180 && buf_line_of(&v->doc->b, p->a) == buf_line_of(&v->doc->b, p->h)) {
            char q[190];
            buf_copy(&v->doc->b, sel_min(p), sel_max(p) - sel_min(p), q);
            q[sel_max(p) - sel_min(p)] = '\0';
            field_set(&sr.q, q);
            search_start();
        }
    }
    sr.q.anchor = 0;
    sr.q.cur    = sr.q.n;
    sr.focus    = 0;
    C->side      = SIDE_SEARCH;
    C->side_open = 1;
    code_focus(F_SIDEBAR);
}

static void search_open_result(int i)
{
    if (i < 0 || i >= sr.nres) {
        return;
    }
    result_t *r = &sr.res[i];
    code_open_file(r->path, r->line, 0, 1);
    view_t *v = code_view();
    if (v != NULL && v->doc != NULL && strcmp(v->doc->path, r->path) == 0) {
        const uint32_t ls = buf_line_start(&v->doc->b, r->line);
        view_select(v, ls + (uint32_t)r->col, ls + (uint32_t)(r->col + r->len));
        view_reveal(v, 1);
    }
    code_focus(F_SIDEBAR);
}

/* Every match, in every file: open documents as edits, the rest written. */
static void replace_all_answer(int button, int ctx)
{
    (void)ctx;
    if (button != 0 || sr.nres == 0) {
        return;
    }
    char err[64];
    rx_t *rx = rx_compile(sr.q.s, (sr.icase ? RX_ICASE : 0) | (sr.word ? RX_WORD : 0) | (sr.regex ? 0 : RX_LIT), err,
                          sizeof(err));
    if (rx == NULL) {
        return;
    }
    int files = 0, total = 0;
    for (int i = 0; i < sr.nres;) {
        const char *path = sr.res[i].path;
        int         j    = i;
        while (j < sr.nres && sr.res[j].path == path) {
            j++;
        }
        doc_t   *d = doc_find(path);
        char    *text;
        uint32_t len;
        if (d != NULL) {
            text = doc_text(d, &len);
        } else {
            uint64_t l64;
            if (vfs_read_file(path, NULL, &text, &l64) != VFS_OK) {
                i = j;
                continue;
            }
            len = (uint32_t)l64;
        }
        if (text == NULL) {
            i = j;
            continue;
        }
        /* Built anew, line by line, each match replaced. */
        size_t cap = len + 1024;
        char  *out = kmalloc(cap);
        size_t o   = 0;
        int    count = 0;
        uint32_t ls = 0;
        while (out != NULL && ls <= len) {
            uint32_t le = ls;
            while (le < len && text[le] != '\n') {
                le++;
            }
            int from = 0, ms, me;
            const int n = (int)(le - ls);
            int done = 0;
            while (rx_search(rx, text + ls, n, from, &ms, &me)) {
                char      rep[512];
                const int rn = sr.regex ? rx_expand(rx, text + ls, sr.r.s, rep, sizeof(rep))
                                        : ksnprintf(rep, sizeof(rep), "%s", sr.r.s);
                if (o + (size_t)(ms - done) + (size_t)rn + 2 > cap) {
                    cap = (cap + (size_t)rn + (size_t)n) * 2;
                    char *bigger = kmalloc(cap);
                    if (bigger == NULL) {
                        kfree(out);
                        out = NULL;
                        break;
                    }
                    memcpy(bigger, out, o);
                    kfree(out);
                    out = bigger;
                }
                memcpy(out + o, text + ls + done, (size_t)(ms - done));
                o += (size_t)(ms - done);
                memcpy(out + o, rep, (size_t)rn);
                o += (size_t)rn;
                done = me;
                count++;
                from = me > ms ? me : ms + 1;
                if (me == ms) {
                    break;
                }
            }
            if (out == NULL) {
                break;
            }
            if (o + (size_t)(n - done) + 2 > cap) {
                cap = (cap + (size_t)n) * 2;
                char *bigger = kmalloc(cap);
                if (bigger == NULL) {
                    kfree(out);
                    out = NULL;
                    break;
                }
                memcpy(bigger, out, o);
                kfree(out);
                out = bigger;
            }
            memcpy(out + o, text + ls + done, (size_t)(n - done));
            o += (size_t)(n - done);
            if (le < len) {
                out[o++] = '\n';
            }
            if (le >= len) {
                break;
            }
            ls = le + 1;
        }
        if (out != NULL && count > 0) {
            if (d != NULL) {
                doc_set_text(d, NULL, out, (uint32_t)o);
            } else {
                vfs_write_file(path, NULL, out, o, 0);
            }
            files++;
            total += count;
        }
        kfree(out);
        kfree(text);
        i = j;
    }
    rx_free(rx);
    code_toast(SEV_INFO, "Replaced %d occurrence%s in %d file%s", total, total == 1 ? "" : "s", files, files == 1 ? "" : "s");
    search_start();
}

static void replace_all_ask(void)
{
    if (sr.nres == 0) {
        return;
    }
    char q[200];
    ksnprintf(q, sizeof(q), "Replace %d occurrence%s across %d file%s with '%s'?", sr.nres, sr.nres == 1 ? "" : "s",
              sr.files, sr.files == 1 ? "" : "s", sr.r.s);
    code_dialog(q, "Open files change in their editors, and can be undone there; the others are written.", "Replace",
                "Cancel", NULL, replace_all_answer, 0);
}

/* -- the outline ------------------------------------------------------------------------------------ */

typedef struct {
    char name[80];
    char detail[80];
    int  kind, line, depth;
} osym_t;

static osym_t osyms[512];
static int    nosyms;
static int    outline_scroll;

static void outline_emit(const char *name, const char *detail, int kind, int line, int depth, void *ctx)
{
    (void)ctx;
    if (nosyms < 512) {
        osym_t *o = &osyms[nosyms++];
        ksnprintf(o->name, sizeof(o->name), "%s", name);
        ksnprintf(o->detail, sizeof(o->detail), "%s", detail != NULL ? detail : "");
        o->kind  = kind;
        o->line  = line;
        o->depth = depth;
    }
}

/* -- drawing ------------------------------------------------------------------------------------------ */

/* The drawer's head: its name, and what it is about in the quiet tone. */
static void header(canvas_t *c, rect_t r, const char *title, const char *about)
{
    gfx_fill(c, r.x, r.y, r.w, HEAD_H, GFX_RGB(T->bar));
    gfx_fill(c, r.x, r.y + HEAD_H - 1, r.w, 1, GFX_RGB(T->border));
    const int tw = text_draw(c, face_bold, UI_SIZE, r.x + 16, ui_baseline(r.y, HEAD_H) - 1, GFX_RGB(T->fg), title);
    if (about != NULL && about[0] != '\0') {
        text_draw_ex(c, face_regular, 12, r.x + 24 + tw, ui_baseline(r.y, HEAD_H) - 1, GFX_RGB(T->fg3), about, 0,
                     r.w - tw - 40 - 4 * 24);
    }
}

static int action(canvas_t *c, int x, int y, uint32_t ic, int id, const char *tip)
{
    (void)tip;
    const rect_t b = rect_make(x, y, 24, 24);
    const int    hv = hit_hover(H_SIDE_ACTION, id, 0);
    if (hv) {
        gfx_chamfer(c, b.x, b.y, b.w, b.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->hover));
    }
    icon(c, ic, b.x + 12, b.y + 12, 16, GFX_RGB(hv ? T->fg : T->fg3));
    hit_add(b, H_SIDE_ACTION, id, 0, CURSOR_ARROW);
    return x - 26;
}

/* A section: a tiny label in capitals, its diamond open or shut. */
static void section(canvas_t *c, rect_t r, int y, const char *title, int open, int id)
{
    const rect_t s = rect_make(r.x, y, r.w, SECTION_H);
    if (id != 0) {
        gfx_fill(c, s.x, s.y, s.w, 1, GFX_RGB(T->border));
    }
    if (open) {
        gfx_diamond(c, s.x + 18, s.y + 15, 3, GFX_RGB(T->fg3));
    } else {
        gfx_diamond_stroke(c, s.x + 18, s.y + 15, 3, GFX_RGB(T->fg3));
    }
    code_caps(c, s.x + 28, s.y + 19, GFX_RGB(hit_hover(H_SIDE_SECTION, id, 0) ? T->fg : T->fg3), title);
    hit_add(s, H_SIDE_SECTION, id, 0, CURSOR_ARROW);
}

/* A row: hovered ink-3, selected ink-4 with the accent's bar. */
static void row_ground(canvas_t *c, rect_t rr, int selected, int focused, int hover)
{
    if (selected) {
        gfx_fill(c, rr.x, rr.y, rr.w, rr.h, GFX_RGB(focused ? T->select : T->select_inactive));
        gfx_fill(c, rr.x, rr.y, 3, rr.h, GFX_RGB(focused ? T->accent : T->fg3));
    } else if (hover) {
        gfx_fill(c, rr.x, rr.y, rr.w, rr.h, GFX_RGB(T->hover));
    }
}

static int tree_y0, tree_h; /* where the tree's rows are, for clicks */

static void draw_explorer(canvas_t *c, rect_t r)
{
    /* The selection follows the editor in front, as explorer.autoReveal
     * does: one row is selected, not one clicked and another shown. */
    static char followed[VFS_PATH_MAX];
    const char *front = code_doc() != NULL ? code_doc()->path : "";
    if (strcmp(front, followed) != 0) {
        ksnprintf(followed, sizeof(followed), "%s", front);
        if (front[0] != '\0') {
            explorer_reveal(front);
        }
    }
    header(c, r, "Files", root_path[0] != '\0' ? root.name : NULL);
    {
        int x = r.x + r.w - 32;
        x     = action(c, x, r.y + 6, IC_COLLAPSE, 4, "Collapse Folders");
        x     = action(c, x, r.y + 6, IC_REFRESH, 3, "Refresh");
        x     = action(c, x, r.y + 6, IC_NEW_FOLDER, 2, "New Folder");
        action(c, x, r.y + 6, IC_NEW_FILE, 1, "New File");
    }
    int y = r.y + HEAD_H;
    if (root_path[0] == '\0') {
        ui_text(c, r.x + 16, y + 30, GFX_RGB(T->fg2), "No folder is open.", r.w - 32);
        const rect_t b = rect_make(r.x + 16, y + 46, 132, 30);
        code_button(c, b, "Open a folder", 1, hit_hover(H_SIDE_BUTTON, 1, 0));
        hit_add(b, H_SIDE_BUTTON, 1, 0, CURSOR_ARROW);
        return;
    }
    const char *title = "Tree";
    const int outline_h = outline_open ? (r.h - HEAD_H) * 2 / 5 : SECTION_H;
    const int tree_area = r.h - HEAD_H - outline_h;
    section(c, r, y, title, tree_open, 0);
    y += SECTION_H;
    tree_y0 = y;
    tree_h  = tree_area - SECTION_H;
    const int vis = tree_h / ROW_H;
    if (tree_open) {
        if (tree_scroll > nrows - vis) {
            tree_scroll = nrows - vis > 0 ? nrows - vis : 0;
        }
        canvas_t tc = *c;
        tc.clip     = rect_intersect(c->clip, rect_make(c->ox + r.x, c->oy + y, r.w, tree_h));
        const char *active = code_doc() != NULL ? code_doc()->path : "";
        for (int i = tree_scroll; i < nrows && i - tree_scroll <= vis; i++) {
            const int    ry = y + (i - tree_scroll) * ROW_H;
            const row_t *rw = &rows[i];
            const rect_t rr = rect_make(r.x, ry, r.w - 1, ROW_H);
            char         path[VFS_PATH_MAX];
            node_path(rw->n, path, sizeof(path));
            const int is_active = strcmp(path, active) == 0;
            row_ground(&tc, rr, i == sel_row || (sel_row < 0 && is_active), C->focus == F_SIDEBAR, hit_hover(H_SIDE_ROW, i, 0));
            const int x = r.x + 8 + rw->depth * 14;
            /* guides for the levels above, under the pointer */
            for (int d = 0; d < rw->depth && side_hover; d++) {
                gfx_fill(&tc, r.x + 20 + d * 14, ry, 1, ROW_H, GFX_RGB(T->border));
            }
            if (edit.active && edit.kind == 3 && strcmp(edit.node, path) == 0) {
                field_draw(&edit.f, &tc, rect_make(x + 22, ry + 1, r.w - x - 30, ROW_H - 2), 1);
                continue;
            }
            uint32_t col = T->fg2;
            if (rw->n->dir) {
                if (rw->n->open) {
                    gfx_diamond(&tc, x + 12, ry + ROW_H / 2, 4, GFX_RGB(T->accent));
                } else {
                    gfx_diamond_stroke(&tc, x + 12, ry + ROW_H / 2, 4, GFX_RGB(T->fg2));
                }
            } else {
                icon(&tc, code_file_icon(rw->n->name, &col), x + 12, ry + ROW_H / 2, 14, GFX_RGB(col));
            }
            doc_t *d = doc_find(path);
            uint32_t name_col = T->fg;
            int      worst    = 0;
            for (int q = 0; d != NULL && q < d->ndiags; q++) {
                worst = worst == 0 || d->diags[q].sev < worst ? d->diags[q].sev : worst;
            }
            if (worst == SEV_ERROR) {
                name_col = T->error;
            } else if (worst == SEV_WARNING) {
                name_col = T->warning;
            }
            text_draw_ex(&tc, rw->n->dir ? face_bold : face_regular, UI_SIZE, x + 26, ui_baseline(ry, ROW_H),
                         GFX_RGB(rw->n->dir && name_col == T->fg ? T->fg : name_col), rw->n->name, 0, r.w - x - 56);
            if (d != NULL && doc_dirty(d)) {
                gfx_diamond(&tc, r.x + r.w - 18, ry + ROW_H / 2, 3, GFX_RGB(T->warning));
            } else if (worst) {
                int count = 0;
                for (int q = 0; q < d->ndiags; q++) {
                    count += d->diags[q].sev == worst;
                }
                char num[8];
                ksnprintf(num, sizeof(num), "%d", count);
                text_draw_right(&tc, face_regular, 12, r.x + r.w - 12, ui_baseline(ry, ROW_H), GFX_RGB(name_col), num);
            }
            hit_add(rr, H_SIDE_ROW, i, 0, CURSOR_ARROW);
        }
        if (edit.active && edit.kind != 3) {
            /* drawn where it goes: after the folder, or at the top */
            int at = -1;
            for (int i = 0; i < nrows; i++) {
                char p2[VFS_PATH_MAX];
                node_path(rows[i].n, p2, sizeof(p2));
                if (strcmp(p2, edit.parent) == 0) {
                    at = i;
                }
            }
            const int depth = at >= 0 ? rows[at].depth + 1 : 0;
            const int ry    = y + (at + 1 - tree_scroll) * ROW_H;
            const int x     = r.x + 8 + depth * 14;
            gfx_fill(&tc, r.x, ry, r.w, ROW_H, GFX_RGB(T->bar));
            if (edit.kind == 2) {
                gfx_diamond_stroke(&tc, x + 12, ry + ROW_H / 2, 4, GFX_RGB(T->fg2));
            } else {
                icon(&tc, IC_FILE, x + 12, ry + ROW_H / 2, 14, GFX_RGB(T->fg2));
            }
            field_draw(&edit.f, &tc, rect_make(x + 22, ry + 1, r.w - x - 30, ROW_H - 2), 1);
        }
        hit_add(rect_make(r.x, y, r.w, tree_h), H_SIDE_ROW, -3, 0, CURSOR_ARROW);
        if (nrows > vis) {
            ui_scrollbar(c, rect_make(r.x + r.w - 8, y, 6, tree_h), nrows, vis, tree_scroll);
        }
    }
    /* The outline. */
    y = r.y + HEAD_H + tree_area;
    section(c, r, y, "Outline", outline_open, 1);
    y += SECTION_H;
    if (!outline_open) {
        return;
    }
    nosyms   = 0;
    doc_t *d = code_doc();
    if (d != NULL) {
        intel_outline(d, outline_emit, NULL);
    }
    const int oh = outline_h - SECTION_H;
    canvas_t  oc = *c;
    oc.clip      = rect_intersect(c->clip, rect_make(c->ox + r.x, c->oy + y, r.w, oh));
    if (nosyms == 0) {
        ui_text(&oc, r.x + 28, y + 18, GFX_RGB(T->fg3),
                d == NULL ? "No file is open." : "The file has no symbols.", r.w - 36);
        return;
    }
    const int ovis = oh / ROW_H;
    if (outline_scroll > nosyms - ovis) {
        outline_scroll = nosyms - ovis > 0 ? nosyms - ovis : 0;
    }
    const int cur_line = code_view() != NULL ? buf_line_of(&d->b, code_view()->sel[code_view()->primary].h) : -1;
    int       here     = -1;
    for (int i = 0; i < nosyms; i++) {
        if (osyms[i].line <= cur_line) {
            here = i;
        }
    }
    for (int i = outline_scroll; i < nosyms && i - outline_scroll <= ovis; i++) {
        const int    ry = y + (i - outline_scroll) * ROW_H;
        const rect_t rr = rect_make(r.x, ry, r.w - 1, ROW_H);
        row_ground(&oc, rr, i == here, 0, hit_hover(H_SIDE_RESULT, 10000 + i, 0));
        const int x = r.x + 20 + osyms[i].depth * 12;
        icon(&oc, kind_icon(osyms[i].kind), x + 8, ry + ROW_H / 2, 16, GFX_RGB(kind_color(osyms[i].kind)));
        const int tw = text_draw_ex(&oc, face_regular, UI_SIZE, x + 22, ui_baseline(ry, ROW_H), GFX_RGB(T->fg),
                                    osyms[i].name, 0, r.w - x - 30);
        if (osyms[i].detail[0] != '\0' && x + 30 + tw < r.x + r.w - 20) {
            text_draw_ex(&oc, face_regular, 12, x + 30 + tw, ui_baseline(ry, ROW_H), GFX_RGB(T->fg2), osyms[i].detail,
                         0, r.x + r.w - (x + 30 + tw) - 10);
        }
        hit_add(rr, H_SIDE_RESULT, 10000 + i, osyms[i].line, CURSOR_ARROW);
    }
}

static void toggle(canvas_t *c, int x, int y, uint32_t ic, int on, int id)
{
    const rect_t b = rect_make(x, y, 22, 20);
    if (on) {
        gfx_chamfer(c, b.x, b.y, b.w, b.h, 3, CORNERS_ALL, gfx_rgba(T->accent, 60));
        gfx_chamfer_stroke(c, b.x, b.y, b.w, b.h, 3, CORNERS_ALL, GFX_RGB(T->accent));
    } else if (hit_hover(H_SIDE_TOGGLE, id, 0)) {
        gfx_chamfer(c, b.x, b.y, b.w, b.h, 3, CORNERS_ALL, GFX_RGB(T->hover));
    }
    icon(c, ic, b.x + 11, b.y + 10, 16, GFX_RGB(on ? T->fg : T->fg2));
    hit_add(b, H_SIDE_TOGGLE, id, 0, CURSOR_ARROW);
}

static void draw_search(canvas_t *c, rect_t r)
{
    if (sr.q.s == NULL) {
        search_focus(NULL);
    }
    header(c, r, "Find", "in every file of the folder");
    int x = r.x + r.w - 32;
    x     = action(c, x, r.y + 6, IC_CLEAR_ALL, 11, "Clear");
    action(c, x, r.y + 6, IC_REFRESH, 10, "Refresh");
    int y = r.y + HEAD_H + 8;
    /* the chevron for replace */
    const rect_t chev = rect_make(r.x + 4, y, 16, sr.replace ? 56 : 26);
    if (hit_hover(H_SIDE_TOGGLE, 9, 0)) {
        gfx_chamfer(c, chev.x, chev.y, chev.w, chev.h, 3, CORNERS_ALL, GFX_RGB(T->hover));
    }
    icon(c, sr.replace ? IC_CHEVRON_D : IC_CHEVRON_R, chev.x + 8, y + 13, 16, GFX_RGB(T->fg));
    hit_add(chev, H_SIDE_TOGGLE, 9, 0, CURSOR_ARROW);
    const int    fw = r.w - 22 - 12;
    const rect_t qr = rect_make(r.x + 22, y, fw, 26);
    field_draw(&sr.q, c, qr, C->focus == F_SIDEBAR && sr.focus == 0);
    hit_add(qr, H_SIDE_FIELD, 0, 0, CURSOR_TEXT);
    toggle(c, qr.x + qr.w - 72, qr.y + 3, IC_CASE, !sr.icase, 0);
    toggle(c, qr.x + qr.w - 48, qr.y + 3, IC_WORD, sr.word, 1);
    toggle(c, qr.x + qr.w - 24, qr.y + 3, IC_REGEX, sr.regex, 2);
    y += 30;
    if (sr.replace) {
        const rect_t rr = rect_make(r.x + 22, y, fw - 28, 26);
        field_draw(&sr.r, c, rr, C->focus == F_SIDEBAR && sr.focus == 1);
        hit_add(rr, H_SIDE_FIELD, 1, 0, CURSOR_TEXT);
        const rect_t b = rect_make(rr.x + rr.w + 4, rr.y + 2, 22, 22);
        if (hit_hover(H_SIDE_BUTTON, 2, 0)) {
            gfx_chamfer(c, b.x, b.y, b.w, b.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->hover));
        }
        icon(c, IC_REPLACE_ALL, b.x + 11, b.y + 11, 16, GFX_RGB(sr.nres > 0 ? T->fg : T->fg3));
        hit_add(b, H_SIDE_BUTTON, 2, 0, CURSOR_ARROW);
        y += 30;
    }
    const rect_t ir = rect_make(r.x + 22, y, fw, 26);
    field_draw(&sr.inc, c, ir, C->focus == F_SIDEBAR && sr.focus == 2);
    hit_add(ir, H_SIDE_FIELD, 2, 0, CURSOR_TEXT);
    y += 34;
    char summary[96];
    if (sr.error[0] != '\0') {
        ksnprintf(summary, sizeof(summary), "%s", sr.error);
    } else if (sr.job != NULL && !sr.done_once) {
        ksnprintf(summary, sizeof(summary), "Searching...");
    } else if (sr.q.n > 0 && sr.nres == 0 && sr.done_once) {
        ksnprintf(summary, sizeof(summary), "No results found.");
    } else if (sr.nres > 0) {
        ksnprintf(summary, sizeof(summary), "%d result%s in %d file%s%s", sr.nres, sr.nres == 1 ? "" : "s", sr.files,
                  sr.files == 1 ? "" : "s", sr.nres >= RESULTS_MAX ? " (the first ones)" : "");
    } else {
        summary[0] = '\0';
    }
    ui_text(c, r.x + 22, y + 4, GFX_RGB(sr.error[0] != '\0' ? T->error : T->fg2), summary, r.w - 30);
    y += 14;
    /* The results: a row per file, then its matches. */
    const int area_h = r.y + r.h - y;
    canvas_t  rc     = *c;
    rc.clip          = rect_intersect(c->clip, rect_make(c->ox + r.x, c->oy + y, r.w, area_h));
    int       row    = 0;
    const int vis    = area_h / ROW_H;
    int       total_rows = 0;
    for (int i = 0; i < sr.nres;) {
        const char *path = sr.res[i].path;
        int         j    = i;
        while (j < sr.nres && sr.res[j].path == path) {
            j++;
        }
        const int collapsed = file_collapsed(path);
        total_rows += 1 + (collapsed ? 0 : j - i);
        if (row - sr.scroll >= -1 && row - sr.scroll <= vis) {
            const int ry = y + (row - sr.scroll) * ROW_H;
            const rect_t rr = rect_make(r.x, ry, r.w - 1, ROW_H);
            row_ground(&rc, rr, 0, 0, hit_hover(H_SIDE_RESULT, i, 1));
            if (collapsed) {
                gfx_diamond_stroke(&rc, r.x + 14, ry + ROW_H / 2, 3, GFX_RGB(T->fg3));
            } else {
                gfx_diamond(&rc, r.x + 14, ry + ROW_H / 2, 3, GFX_RGB(T->fg3));
            }
            uint32_t col;
            const uint32_t ic = code_file_icon(base_name(path), &col);
            icon(&rc, ic, r.x + 30, ry + ROW_H / 2, 14, GFX_RGB(col));
            const int nw = text_draw(&rc, face_bold, UI_SIZE, r.x + 42, ui_baseline(ry, ROW_H), GFX_RGB(T->fg), base_name(path));
            char dir[VFS_PATH_MAX], rel[VFS_PATH_MAX];
            path_dir(path, dir, sizeof(dir));
            code_display_path(dir, rel, sizeof(rel));
            if (strcmp(dir, C->folder) == 0) {
                rel[0] = '\0';
            }
            char count[12];
            ksnprintf(count, sizeof(count), "%d", j - i);
            const int cw = text_width(face_regular, 11, count) + 12;
            text_draw_ex(&rc, face_regular, 12, r.x + 50 + nw, ui_baseline(ry, ROW_H), GFX_RGB(T->fg2), rel, 0,
                         r.w - nw - 70 - cw);
            text_draw_right(&rc, face_regular, 12, r.x + r.w - 14, ui_baseline(ry, ROW_H), GFX_RGB(T->fg3), count);
            hit_add(rr, H_SIDE_RESULT, i, 1, CURSOR_ARROW);
        }
        row++;
        if (!collapsed) {
            for (int k = i; k < j; k++, row++) {
                if (row - sr.scroll < 0 || row - sr.scroll > vis) {
                    continue;
                }
                const result_t *res = &sr.res[k];
                const int       ry  = y + (row - sr.scroll) * ROW_H;
                const rect_t    rr  = rect_make(r.x, ry, r.w - 1, ROW_H);
                row_ground(&rc, rr, k == sr.sel && C->focus == F_SIDEBAR, 1, hit_hover(H_SIDE_RESULT, k, 0));
                const int x = r.x + 40, base = ui_baseline(ry, ROW_H);
                const int pre = text_width_n(face_regular, UI_SIZE, res->text, res->text_at, 0);
                const int mw  = text_width_n(face_regular, UI_SIZE, res->text + res->text_at,
                                             res->len < (int)sizeof(res->text) - res->text_at ? res->len : 0, 0);
                if (sr.replace && sr.r.n > 0) {
                    gfx_fill(&rc, x + pre, ry + 3, mw, ROW_H - 6, gfx_rgba(T->removed, 70));
                    gfx_fill(&rc, x + pre, ry + ROW_H / 2, mw, 1, GFX_RGB(T->fg2));
                } else {
                    gfx_fill(&rc, x + pre, ry + 3, mw, ROW_H - 6, gfx_rgba(T->find_hl, 90));
                }
                text_draw_ex(&rc, face_regular, UI_SIZE, x, base, GFX_RGB(T->fg), res->text, 0, r.w - 50);
                if (sr.replace && sr.r.n > 0) {
                    const int rx = x + pre + mw;
                    const int rw = text_draw(&rc, face_regular, UI_SIZE, rx, base, GFX_RGB(T->ok), sr.r.s);
                    gfx_fill(&rc, rx, ry + 3, rw, ROW_H - 6, gfx_rgba(T->added, 50));
                }
                hit_add(rr, H_SIDE_RESULT, k, 0, CURSOR_ARROW);
            }
        }
        i = j;
    }
    if (total_rows > vis) {
        ui_scrollbar(c, rect_make(r.x + r.w - 8, y, 6, area_h), total_rows, vis, sr.scroll);
    }
    hit_add(rect_make(r.x, y, r.w, area_h), H_SIDE_RESULT, -1, 2, CURSOR_ARROW);
}

/* Run and build: what F5 does for the file in front, and what exists to run it. */
extern int run_describe(doc_t *d, char *out, size_t cap); /* panel.c */
extern int run_have(const char *what);

static void draw_run(canvas_t *c, rect_t r)
{
    header(c, r, "Run", "and build");
    int    y = r.y + HEAD_H + 16;
    doc_t *d = code_doc();
    char   what[200];
    const int can = d != NULL && run_describe(d, what, sizeof(what));
    const rect_t b = rect_make(r.x + 16, y, r.w - 32, 30);
    char label[64];
    ksnprintf(label, sizeof(label), "Run %s", d != NULL ? d->name : "the file");
    if (can) {
        code_button(c, b, label, 1, hit_hover(H_SIDE_BUTTON, 3, 0));
    } else {
        gfx_chamfer_stroke(c, b.x, b.y, b.w, b.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(T->border));
        text_draw(c, face_bold, UI_SIZE, b.x + 14, ui_baseline(b.y, b.h), GFX_RGB(T->fg3), label);
    }
    hit_add(b, H_SIDE_BUTTON, 3, 0, CURSOR_ARROW);
    y += 38;
    ui_text(c, r.x + 16, y + 10, GFX_RGB(T->fg2), can ? what : "Open a C, Python, Lua, JavaScript or shell file to run it.",
            r.w - 32);
    y += 30;
    char mk[VFS_PATH_MAX];
    ksnprintf(mk, sizeof(mk), "%s/Makefile", C->folder);
    vfs_node_t *n;
    const int   has_make = vfs_lookup(mk, NULL, &n) == VFS_OK;
    const rect_t b2 = rect_make(r.x + 16, y, r.w - 32, 30);
    code_button(c, b2, has_make ? "Build with make" : "No Makefile in the folder", 0, has_make && hit_hover(H_SIDE_BUTTON, 4, 0));
    hit_add(b2, H_SIDE_BUTTON, 4, 0, CURSOR_ARROW);
    y += 50;
    code_caps(c, r.x + 16, y + 10, GFX_RGB(T->fg3), "Languages");
    y += 20;
    static const struct {
        const char *name, *cmd, *how;
    } tools[] = {
        { "C", "cc", "cc, nyrf's C compiler" },  { "Python", "python", "python" },  { "Lua", "lua", "lua" },
        { "JavaScript", "js", "js" },             { "Shell", "nysh", "the shell, nysh" }, { "make", "make", "make" },
    };
    for (size_t i = 0; i < sizeof(tools) / sizeof(tools[0]); i++) {
        const int have = run_have(tools[i].cmd);
        if (have) {
            gfx_diamond(c, r.x + 22, y + ROW_H / 2, 4, GFX_RGB(T->ok));
        } else {
            gfx_diamond_stroke(c, r.x + 22, y + ROW_H / 2, 4, GFX_RGB(T->fg3));
        }
        ui_text(c, r.x + 36, ui_baseline(y, ROW_H), GFX_RGB(have ? T->fg : T->fg3), tools[i].name, 0);
        text_draw_right(c, face_regular, 12, r.x + r.w - 16, ui_baseline(y, ROW_H), GFX_RGB(T->fg2),
                        have ? tools[i].how : "not installed yet");
        y += ROW_H;
    }
    y += 14;
    ui_text(c, r.x + 16, y, GFX_RGB(T->fg3), "F5 runs the file in the console; Ctrl+Shift+B runs make.", r.w - 28);
}

void side_draw(canvas_t *c, rect_t r)
{
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->bar));
    gfx_fill(c, r.x, r.y, 1, r.h, GFX_RGB(T->border));
    side_hover = rect_contains(r, C->mx, C->my);
    hit_add(rect_make(r.x + 2, r.y, r.w - 2, r.h), H_SIDE_ACTION, -1, 0, CURSOR_ARROW);
    switch (C->side) {
    case SIDE_SEARCH: draw_search(c, r); break;
    case SIDE_RUN: draw_run(c, r); break;
    default: draw_explorer(c, r); break;
    }
}

/* -- making, renaming, deleting ------------------------------------------------------------------------- */

static void edit_begin(int kind, node_t *parent, node_t *node)
{
    if (edit.f.s == NULL) {
        field_init(&edit.f, VFS_NAME_MAX - 1);
    }
    edit.active = 1;
    edit.kind   = kind;
    node_path(parent != NULL ? parent : &root, edit.parent, sizeof(edit.parent));
    edit.node[0] = '\0';
    if (node != NULL) {
        node_path(node, edit.node, sizeof(edit.node));
    }
    field_set(&edit.f, node != NULL ? node->name : "");
    if (node != NULL) {
        /* the name selected without its extension, as VS Code does */
        const char *dot = strrchr(node->name, '.');
        edit.f.anchor   = 0;
        edit.f.cur      = dot != NULL && dot != node->name ? (int)(dot - node->name) : edit.f.n;
    }
    if (parent != NULL && parent != &root) {
        parent->open = 1;
        flatten();
    }
    code_focus(F_SIDEBAR);
}

/* The folder a new file goes in: the selected one, or the selected file's. */
static node_t *target_dir(void)
{
    node_t *n = selected_node();
    if (n == NULL) {
        return &root;
    }
    return n->dir ? n : (n->parent != NULL ? n->parent : &root);
}

static int remove_tree(const char *path)
{
    vfs_node_t *n;
    if (vfs_lookup(path, NULL, &n) != VFS_OK) {
        return VFS_ENOENT;
    }
    if (n->type == VFS_DIR) {
        vfs_dirent_t e;
        char         kids[64][VFS_NAME_MAX];
        int          nk;
        do {
            nk = 0;
            for (uint64_t i = 0; nk < 64 && vfs_readdir(n, i, &e) > 0; i++) {
                if (strcmp(e.name, ".") != 0 && strcmp(e.name, "..") != 0) {
                    ksnprintf(kids[nk++], VFS_NAME_MAX, "%s", e.name);
                }
            }
            for (int k = 0; k < nk; k++) {
                char sub[VFS_PATH_MAX];
                ksnprintf(sub, sizeof(sub), "%s/%s", path, kids[k]);
                const int r = remove_tree(sub);
                if (r != VFS_OK) {
                    return r;
                }
            }
        } while (nk > 0);
    }
    return vfs_remove(path, NULL);
}

static char delete_target[VFS_PATH_MAX];

static void delete_answer(int button, int ctx)
{
    (void)ctx;
    if (button != 0 || delete_target[0] == '\0') {
        return;
    }
    const int r = remove_tree(delete_target);
    if (r != VFS_OK) {
        code_toast(SEV_ERROR, "%s was not deleted: %s", base_name(delete_target), vfs_strerror(r));
    }
    delete_target[0] = '\0';
    explorer_refresh();
    side_files_invalidate();
}

static void delete_ask(node_t *n)
{
    if (n == NULL || n == &root) {
        return;
    }
    node_path(n, delete_target, sizeof(delete_target));
    char q[160];
    ksnprintf(q, sizeof(q), "Are you sure you want to delete '%s'%s?", n->name, n->dir ? " and its contents" : "");
    code_dialog(q, "This cannot be undone.", "Delete", "Cancel", NULL, delete_answer, 0);
}

static void edit_commit(void)
{
    edit.active = 0;
    if (edit.f.n == 0) {
        return;
    }
    if (strchr(edit.f.s, '/') != NULL && edit.kind == 3) {
        code_toast(SEV_ERROR, "A name cannot have a / in it");
        return;
    }
    char dir[VFS_PATH_MAX], path[VFS_PATH_MAX];
    if (edit.kind == 3) {
        char old[VFS_PATH_MAX];
        ksnprintf(old, sizeof(old), "%s", edit.node);
        path_dir(old, dir, sizeof(dir));
        ksnprintf(path, sizeof(path), "%s/%s", dir, edit.f.s);
        if (strcmp(old, path) == 0) {
            return;
        }
        const int r = vfs_rename(old, path, NULL);
        if (r != VFS_OK) {
            code_toast(SEV_ERROR, "Could not rename %s: %s", base_name(old), vfs_strerror(r));
            return;
        }
        /* an open document follows its file */
        doc_t *d = doc_find(old);
        if (d != NULL) {
            ksnprintf(d->path, sizeof(d->path), "%s", path);
            ksnprintf(d->name, sizeof(d->name), "%s", base_name(path));
            doc_set_lang(d, lang_for_path(path, NULL));
        }
    } else {
        ksnprintf(dir, sizeof(dir), "%s", edit.parent);
        ksnprintf(path, sizeof(path), "%s/%s", dir, edit.f.s);
        /* a/b/c.c makes the folders on the way */
        char up[VFS_PATH_MAX];
        path_dir(path, up, sizeof(up));
        vfs_mkdir_p(up, NULL);
        const int r = edit.kind == 2 ? vfs_mkdir_p(path, NULL) : vfs_create(path, NULL, VFS_FILE, NULL);
        if (r != VFS_OK) {
            code_toast(SEV_ERROR, "Could not create %s: %s", edit.f.s, vfs_strerror(r));
            return;
        }
    }
    explorer_refresh();
    side_files_invalidate();
    explorer_reveal(path);
    if (edit.kind == 1) {
        code_open_file(path, 0, 0, 0);
    }
}

static void row_menu_picked(void *ctx, int id)
{
    const int i = (int)(intptr_t)ctx;
    node_t   *n = i >= 0 && i < nrows ? rows[i].n : &root;
    char      path[VFS_PATH_MAX];
    node_path(n, path, sizeof(path));
    switch (id) {
    case 1: edit_begin(1, n->dir ? n : n->parent, NULL); break;
    case 2: edit_begin(2, n->dir ? n : n->parent, NULL); break;
    case 3: edit_begin(3, n->parent, n); break;
    case 4: delete_ask(n); break;
    case 5: clipboard_set(path, strlen(path)); break;
    case 6: {
        char rel[VFS_PATH_MAX];
        code_display_path(path, rel, sizeof(rel));
        clipboard_set(rel, strlen(rel));
        break;
    }
    case 7: {
        char dir[VFS_PATH_MAX];
        if (n->dir) {
            ksnprintf(dir, sizeof(dir), "%s", path);
        } else {
            path_dir(path, dir, sizeof(dir));
        }
        files_open_path(dir);
        break;
    }
    case 8: {
        char line[VFS_PATH_MAX + 8], dir[VFS_PATH_MAX];
        if (n->dir) {
            ksnprintf(dir, sizeof(dir), "%s", path);
        } else {
            path_dir(path, dir, sizeof(dir));
        }
        ksnprintf(line, sizeof(line), "cd %s", dir);
        panel_terminal_run(line);
        break;
    }
    case 9: code_open_file(path, -1, -1, 0); code_run_command("run.file"); break;
    case 10: code_open_folder(path); break;
    default: break;
    }
}

/* -- keys and the mouse ----------------------------------------------------------------------------------- */

static int drag_row = -1, drag_x0, drag_y0, dragging;

static void open_row(int i, int preview)
{
    if (i < 0 || i >= nrows) {
        return;
    }
    node_t *n = rows[i].n;
    if (n->dir) {
        n->open = !n->open;
        flatten();
        return;
    }
    char path[VFS_PATH_MAX];
    node_path(n, path, sizeof(path));
    code_open_file(path, -1, -1, preview);
    if (preview) {
        code_focus(F_SIDEBAR);
    }
}

int side_key(const gui_event_t *e)
{
    if (edit.active) {
        if (e->key == '\n') {
            edit_commit();
        } else if (e->key == 0x1B) {
            edit.active = 0;
        } else {
            field_key(&edit.f, e);
        }
        return 1;
    }
    if (C->side == SIDE_SEARCH) {
        field_t *f = sr.focus == 0 ? &sr.q : sr.focus == 1 ? &sr.r : &sr.inc;
        if (e->key == '\n') {
            if (sr.focus == 1 && (e->mods & MOD_CTRL)) {
                replace_all_ask();
            } else if (sr.nres > 0 && sr.sel >= 0) {
                search_open_result(sr.sel);
            } else {
                search_start();
            }
            return 1;
        }
        if (e->key == '\t' || e->key == KEY_SHIFT_TAB) {
            sr.focus = (sr.focus + (e->key == '\t' ? 1 : 2)) % 3;
            if (sr.focus == 1 && !sr.replace) {
                sr.focus = e->key == '\t' ? 2 : 0;
            }
            return 1;
        }
        if (e->key == KEY_DOWN || e->key == KEY_UP) {
            if (sr.nres > 0) {
                sr.sel += e->key == KEY_DOWN ? 1 : -1;
                sr.sel = sr.sel < 0 ? 0 : sr.sel >= sr.nres ? sr.nres - 1 : sr.sel;
                search_open_result(sr.sel);
            }
            return 1;
        }
        if ((e->mods & MOD_ALT) && (e->key == 'c' || e->key == 'C')) {
            sr.icase = !sr.icase;
            search_start();
            return 1;
        }
        if ((e->mods & MOD_ALT) && (e->key == 'w' || e->key == 'W')) {
            sr.word = !sr.word;
            search_start();
            return 1;
        }
        if ((e->mods & MOD_ALT) && (e->key == 'r' || e->key == 'R')) {
            sr.regex = !sr.regex;
            search_start();
            return 1;
        }
        const int n0 = f->n;
        char      before[200];
        memcpy(before, f->s, (size_t)f->n + 1);
        if (field_key(f, e)) {
            if (sr.focus != 1 && (f->n != n0 || strcmp(before, f->s) != 0)) {
                sr.due = code_now() + 250;
            }
            return 1;
        }
        return 0;
    }
    if (C->side != SIDE_EXPLORER) {
        return 0;
    }
    node_t *n = selected_node();
    switch (e->key) {
    case KEY_DOWN: sel_row = sel_row + 1 < nrows ? sel_row + 1 : sel_row; break;
    case KEY_UP: sel_row = sel_row > 0 ? sel_row - 1 : 0; break;
    case KEY_RIGHT:
        if (n != NULL && n->dir && !n->open) {
            n->open = 1;
            flatten();
        } else if (n != NULL && n->dir) {
            sel_row++;
        }
        break;
    case KEY_LEFT:
        if (n != NULL && n->dir && n->open) {
            n->open = 0;
            flatten();
        } else if (n != NULL && n->parent != &root) {
            for (int i = 0; i < nrows; i++) {
                if (rows[i].n == n->parent) {
                    sel_row = i;
                }
            }
        }
        break;
    case '\n': open_row(sel_row, 0); break;
    case ' ': open_row(sel_row, 1); break;
    case KEY_DELETE: delete_ask(n); break;
    case KEY_HOME: sel_row = 0; break;
    case KEY_END: sel_row = nrows - 1; break;
    default:
        if (e->key == KEY_F1 + 1 && n != NULL) {
            edit_begin(3, n->parent, n);
            return 1;
        }
        return 0;
    }
    const int vis = tree_h > 0 ? tree_h / ROW_H : 20;
    if (sel_row < tree_scroll) {
        tree_scroll = sel_row;
    } else if (sel_row >= tree_scroll + vis) {
        tree_scroll = sel_row - vis + 1;
    }
    return 1;
}

void side_mouse(const gui_event_t *e, int id, int a, int b)
{
    if (id == -1) { /* the wheel */
        if (C->side == SIDE_SEARCH) {
            sr.scroll += a * 3;
            sr.scroll = sr.scroll < 0 ? 0 : sr.scroll;
        } else if (C->my > tree_y0 + tree_h) {
            outline_scroll += a * 3;
            outline_scroll = outline_scroll < 0 ? 0 : outline_scroll;
        } else {
            tree_scroll += a * 3;
            tree_scroll = tree_scroll < 0 ? 0 : tree_scroll;
        }
        return;
    }
    if (id == H_SIDE_ROW && a == -1) { /* a drag going on */
        if (drag_row >= 0 && (e->x - drag_x0 > 6 || drag_x0 - e->x > 6 || e->y - drag_y0 > 6 || drag_y0 - e->y > 6)) {
            dragging = 1;
            gui_set_cursor(CURSOR_ARROW);
        }
        return;
    }
    if (id == H_SIDE_ROW && a == -2) { /* let go: over an editor, it opens there */
        if (dragging && drag_row >= 0 && drag_row < nrows && !rows[drag_row].n->dir &&
            (e->x > C->groups[0].r.x && e->x < C->cw - (C->chat_open ? C->chat_w : 0))) {
            for (int g = 0; g < C->ngroups; g++) {
                if (rect_contains(C->groups[g].r, e->x, e->y)) {
                    C->active = g;
                }
            }
            char path[VFS_PATH_MAX];
            node_path(rows[drag_row].n, path, sizeof(path));
            code_open_file(path, -1, -1, 0);
        }
        dragging = 0;
        drag_row = -1;
        return;
    }
    if (e->type != GUI_MOUSE_DOWN) {
        return;
    }
    code_focus(F_SIDEBAR);
    const int right = e->button == MOUSE_RIGHT;
    switch (id) {
    case H_SIDE_ACTION:
        switch (a) {
        case 1: edit_begin(1, target_dir(), NULL); break;
        case 2: edit_begin(2, target_dir(), NULL); break;
        case 3: explorer_refresh(); break;
        case 4:
            for (int i = 0; i < root.nkids; i++) {
                root.kids[i].open = 0;
            }
            flatten();
            break;
        case 10: search_start(); break;
        case 11:
            field_set(&sr.q, "");
            search_start();
            break;
        default: break;
        }
        break;
    case H_SIDE_SECTION:
        if (a == 0) {
            tree_open = !tree_open;
        } else {
            outline_open = !outline_open;
        }
        break;
    case H_SIDE_ROW: {
        if (edit.active) {
            edit_commit();
        }
        if (a == -3) {
            if (right) {
                static const menu_item_t items[] = { { "New File...", 1, 0 }, { "New Folder...", 2, 0 } };
                menu_open(C->w->frame.x + e->x, C->w->frame.y + TITLE_H + e->y, items, 2, row_menu_picked, (void *)(intptr_t)-1);
            }
            sel_row = -1;
            break;
        }
        sel_row = a;
        if (right) {
            const node_t *n = rows[a].n;
            menu_item_t   items[12];
            int           k = 0;
            items[k++]      = (menu_item_t){ "New File...", 1, 0 };
            items[k++]      = (menu_item_t){ "New Folder...", 2, 0 };
            items[k++]      = (menu_item_t){ "", 0, MENU_SEPARATOR };
            if (!n->dir) {
                items[k++] = (menu_item_t){ "Run", 9, 0 };
            } else {
                items[k++] = (menu_item_t){ "Open as Folder", 10, 0 };
            }
            items[k++] = (menu_item_t){ "Open in Terminal", 8, 0 };
            items[k++] = (menu_item_t){ "Reveal in Files", 7, 0 };
            items[k++] = (menu_item_t){ "", 0, MENU_SEPARATOR };
            items[k++] = (menu_item_t){ "Copy Path", 5, 0 };
            items[k++] = (menu_item_t){ "Copy Relative Path", 6, 0 };
            items[k++] = (menu_item_t){ "", 0, MENU_SEPARATOR };
            items[k++] = (menu_item_t){ "Rename...", 3, 0 };
            items[k++] = (menu_item_t){ "Delete", 4, MENU_DANGER };
            menu_open(C->w->frame.x + e->x, C->w->frame.y + TITLE_H + e->y, items, k, row_menu_picked, (void *)(intptr_t)a);
            break;
        }
        drag_row = a;
        drag_x0  = e->x;
        drag_y0  = e->y;
        dragging = 0;
        open_row(a, e->clicks < 2);
        break;
    }
    case H_SIDE_RESULT:
        if (a >= 10000) {
            view_t *v = code_view();
            if (v != NULL) {
                view_goto(v, b, 0, 1);
                code_focus(F_EDITOR);
            }
            break;
        }
        if (a < 0) {
            break;
        }
        if (b == 1) {
            /* a file's row: its matches fold away, or come back */
            const char *path = sr.res[a].path;
            int         k    = -1;
            for (int i = 0; i < sr.ncollapsed; i++) {
                if (strcmp(sr.collapsed[i], path) == 0) {
                    k = i;
                }
            }
            if (k >= 0) {
                kfree(sr.collapsed[k]);
                sr.collapsed[k] = sr.collapsed[--sr.ncollapsed];
            } else if (sr.ncollapsed < 256) {
                const size_t n = strlen(path) + 1;
                sr.collapsed[sr.ncollapsed] = kmalloc(n);
                if (sr.collapsed[sr.ncollapsed] != NULL) {
                    memcpy(sr.collapsed[sr.ncollapsed++], path, n);
                }
            }
            break;
        }
        sr.sel = a;
        search_open_result(a);
        break;
    case H_SIDE_FIELD: {
        sr.focus = a;
        field_t *f = a == 0 ? &sr.q : a == 1 ? &sr.r : &sr.inc;
        (void)f;
        break;
    }
    case H_SIDE_TOGGLE:
        switch (a) {
        case 0: sr.icase = !sr.icase; break;
        case 1: sr.word = !sr.word; break;
        case 2: sr.regex = !sr.regex; break;
        case 9: sr.replace = !sr.replace; break;
        default: break;
        }
        if (a != 9) {
            search_start();
        }
        break;
    case H_SIDE_BUTTON:
        if (a == 1) {
            code_run_command("file.openFolder");
        } else if (a == 2) {
            replace_all_ask();
        } else if (a == 3) {
            code_run_command("run.file");
        } else if (a == 4) {
            code_run_command("run.build");
        }
        break;
    default: break;
    }
}

void side_tick(void)
{
    const uint64_t now = code_now();
    /* The filesystem changed: the tree is read again, a little later. */
    if (now - last_look > 700) {
        last_look = now;
        const uint64_t g = vfs_generation();
        if (g != seen_generation && !edit.active) {
            explorer_refresh();
            if (g != files_generation) {
                files_stale = 1;
            }
        }
    }
    if (walk_job != NULL && walk_job->job.done) {
        free_list(all_files, nall);
        all_files      = walk_job->paths;
        nall           = walk_job->n;
        walk_job->paths = NULL;
        walk_job->n     = 0;
        job_release(&walk_job->job);
        walk_job = NULL;
        extern void quick_files_ready(void);
        quick_files_ready();
    }
    if (sr.due != 0 && now >= sr.due) {
        sr.due = 0;
        search_start();
        code_redraw();
    }
    if (sr.job != NULL && sr.job->job.done) {
        free_results(sr.res, sr.nres);
        sr.res      = sr.job->res;
        sr.nres     = sr.job->nres;
        sr.files    = sr.job->files;
        ksnprintf(sr.error, sizeof(sr.error), "%s", sr.job->error);
        sr.job->res  = NULL;
        sr.job->nres = 0;
        job_release(&sr.job->job);
        sr.job       = NULL;
        sr.scroll    = 0;
        sr.sel       = -1;
        sr.done_once = 1;
        code_redraw();
    }
}
