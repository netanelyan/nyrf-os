/* Code's text: a gap buffer, the documents made of it, and their history.
 *
 * The text is one block of memory with a hole - the gap - where the
 * editing happens. Typing fills the gap from its front and Backspace
 * widens it, so neither moves the rest of the text; an edit somewhere else
 * first moves the gap there, which costs the distance moved. A file of
 * megabytes is a block of megabytes, read in one go, with no structure per
 * line beyond the offsets the lines start at: an edit adds its length to
 * the offsets after it, a loop over integers that is fast at any size an
 * editor meets.
 *
 * History is a list of transactions, each a list of edits - what was
 * deleted where, what was inserted - and the cursors before and after.
 * Undo plays a transaction's edits backwards, redo forwards. Typing joins
 * the transaction before it while nothing else happened in between, so a
 * run of typing undoes as one step, however many cursors typed it. Each
 * transaction has a number, and a document is unchanged when the number
 * on top of its history is the one it was saved at: undoing back to the
 * saved text makes it clean again.
 *
 * The tokenizer's state at the start of each line is kept too, known up
 * to some line and worked out further when asked: an edit forgets it from
 * its own line on, and only what is drawn is worked out again. */

#include "code.h"

#include <kernel/nysh.h>
#include <kernel/sched.h>

doc_t *docs[DOCS_MAX];
int    ndocs;

#define GAP_MIN   4096
#define UNDO_MAX  4000
#define UNDO_BYTES (48u << 20)
#define FILE_MAX  (48u << 20)

/* -- the gap buffer ------------------------------------------------------------------------- */

static uint32_t gap(const buf_t *b)
{
    return b->ge - b->gs;
}

static void move_gap(buf_t *b, uint32_t pos)
{
    if (pos < b->gs) {
        const uint32_t k = b->gs - pos;
        memmove(b->a + b->ge - k, b->a + pos, k);
        b->gs -= k;
        b->ge -= k;
    } else if (pos > b->gs) {
        const uint32_t k = pos - b->gs;
        memmove(b->a + b->gs, b->a + b->ge, k);
        b->gs += k;
        b->ge += k;
    }
}

static int grow(buf_t *b, uint32_t need)
{
    if (gap(b) >= need) {
        return 1;
    }
    uint32_t cap = b->cap * 2;
    if (cap < b->len + need + GAP_MIN) {
        cap = b->len + need + GAP_MIN;
    }
    char *a = kmalloc(cap);
    if (a == NULL) {
        return 0;
    }
    const uint32_t tail = b->cap - b->ge;
    memcpy(a, b->a, b->gs);
    memcpy(a + cap - tail, b->a + b->ge, tail);
    kfree(b->a);
    b->a   = a;
    b->ge  = cap - tail;
    b->cap = cap;
    return 1;
}

static int lines_reserve(buf_t *b, int n)
{
    if (n <= b->lcap) {
        return 1;
    }
    int cap = b->lcap ? b->lcap : 256;
    while (cap < n) {
        cap *= 2;
    }
    uint32_t *ls = kmalloc((size_t)cap * sizeof(uint32_t));
    if (ls == NULL) {
        return 0;
    }
    memcpy(ls, b->ls, (size_t)b->nlines * sizeof(uint32_t));
    kfree(b->ls);
    b->ls   = ls;
    b->lcap = cap;
    return 1;
}

int buf_init(buf_t *b, const char *text, uint32_t len)
{
    static uint32_t versions; /* far apart for each buffer: a cache keyed by one is not fooled by the next */
    memset(b, 0, sizeof(*b));
    versions += 1u << 20;
    b->version = versions;
    b->cap = len + GAP_MIN;
    b->a   = kmalloc(b->cap);
    if (b->a == NULL) {
        return 0;
    }
    memcpy(b->a, text, len);
    b->gs  = len;
    b->ge  = b->cap;
    b->len = len;
    int lines = 1;
    for (uint32_t i = 0; i < len; i++) {
        lines += text[i] == '\n';
    }
    if (!lines_reserve(b, lines + 1)) {
        kfree(b->a);
        return 0;
    }
    b->ls[0]  = 0;
    b->nlines = 1;
    for (uint32_t i = 0; i < len; i++) {
        if (text[i] == '\n') {
            b->ls[b->nlines++] = i + 1;
        }
    }
    return 1;
}

void buf_free(buf_t *b)
{
    kfree(b->a);
    kfree(b->ls);
    memset(b, 0, sizeof(*b));
}

char buf_at(const buf_t *b, uint32_t off)
{
    if (off >= b->len) {
        return '\0';
    }
    return off < b->gs ? b->a[off] : b->a[off + gap(b)];
}

void buf_copy(const buf_t *b, uint32_t off, uint32_t n, char *out)
{
    if (off > b->len) {
        return;
    }
    n = off + n > b->len ? b->len - off : n;
    if (off < b->gs) {
        const uint32_t k = off + n <= b->gs ? n : b->gs - off;
        memcpy(out, b->a + off, k);
        out += k, off += k, n -= k;
    }
    if (n > 0) {
        memcpy(out, b->a + off + gap(b), n);
    }
}

char *buf_dup(const buf_t *b, uint32_t off, uint32_t n)
{
    if (off > b->len) {
        off = b->len;
    }
    n       = off + n > b->len ? b->len - off : n;
    char *s = kmalloc(n + 1);
    if (s != NULL) {
        buf_copy(b, off, n, s);
        s[n] = '\0';
    }
    return s;
}

int buf_line_of(const buf_t *b, uint32_t off)
{
    int lo = 0, hi = b->nlines - 1;
    while (lo < hi) {
        const int mid = (lo + hi + 1) / 2;
        if (b->ls[mid] <= off) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return lo;
}

uint32_t buf_line_start(const buf_t *b, int line)
{
    if (line <= 0) {
        return 0;
    }
    return line >= b->nlines ? b->len : b->ls[line];
}

uint32_t buf_line_end(const buf_t *b, int line)
{
    if (line < 0) {
        return 0;
    }
    return line + 1 < b->nlines ? b->ls[line + 1] - 1 : b->len;
}

const char *buf_line(buf_t *b, int line, int *n)
{
    const uint32_t s = buf_line_start(b, line), e = buf_line_end(b, line);
    *n               = (int)(e - s);
    if (s < b->gs && e > b->gs) {
        move_gap(b, e);
    }
    return e <= b->gs ? b->a + s : b->a + s + gap(b);
}

int buf_insert(buf_t *b, uint32_t off, const char *s, uint32_t n)
{
    if (n == 0) {
        return 1;
    }
    off = off > b->len ? b->len : off;
    int nl = 0;
    for (uint32_t i = 0; i < n; i++) {
        nl += s[i] == '\n';
    }
    if (!grow(b, n) || !lines_reserve(b, b->nlines + nl + 1)) {
        return 0;
    }
    move_gap(b, off);
    memcpy(b->a + b->gs, s, n);
    b->gs += n;
    b->len += n;

    const int L = buf_line_of(b, off);
    for (int i = L + 1; i < b->nlines; i++) {
        b->ls[i] += n;
    }
    if (nl > 0) {
        memmove(&b->ls[L + 1 + nl], &b->ls[L + 1], (size_t)(b->nlines - L - 1) * sizeof(uint32_t));
        int k = L + 1;
        for (uint32_t i = 0; i < n; i++) {
            if (s[i] == '\n') {
                b->ls[k++] = off + i + 1;
            }
        }
        b->nlines += nl;
    }
    b->version++;
    return 1;
}

void buf_delete(buf_t *b, uint32_t off, uint32_t n)
{
    if (off >= b->len || n == 0) {
        return;
    }
    n = off + n > b->len ? b->len - off : n;
    const int L = buf_line_of(b, off);
    /* Lines starting inside the deleted bytes go: their \n went with them. */
    int k = L + 1;
    while (k < b->nlines && b->ls[k] <= off + n) {
        k++;
    }
    const int gone = k - (L + 1);
    if (gone > 0) {
        memmove(&b->ls[L + 1], &b->ls[k], (size_t)(b->nlines - k) * sizeof(uint32_t));
        b->nlines -= gone;
    }
    for (int i = L + 1; i < b->nlines; i++) {
        b->ls[i] -= n;
    }
    move_gap(b, off);
    b->ge += n;
    b->len -= n;
    b->version++;
}

/* -- documents ------------------------------------------------------------------------------- */

uint32_t doc_len(const doc_t *d)
{
    return d->b.len;
}

static uint32_t content_id(const doc_t *d)
{
    return d->nundo > 0 ? d->undo[d->nundo - 1].id : 0;
}

int doc_dirty(const doc_t *d)
{
    return content_id(d) != d->saved_id || d->untitled_dirty;
}

/* What the text looks like: NULs, or too much that is not UTF-8, and it is
 * taken for binary. */
static int looks_binary(const char *s, uint64_t n)
{
    const uint64_t scan = n < 65536 ? n : 65536;
    int            bad  = 0;
    for (uint64_t i = 0; i < scan;) {
        const unsigned char c = (unsigned char)s[i];
        if (c == 0) {
            return 1;
        }
        if (c < 0x80) {
            i++;
            continue;
        }
        const int more = c >= 0xF0 && c < 0xF8 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : -1;
        int       ok   = more > 0;
        for (int k = 1; ok && k <= more; k++) {
            ok = i + (uint64_t)k < n && ((unsigned char)s[i + (uint64_t)k] & 0xC0) == 0x80;
        }
        if (!ok) {
            bad++;
            i++;
        } else {
            i += (uint64_t)more + 1;
        }
    }
    return bad > 8 && (uint64_t)bad * 100 > scan / 50;
}

/* Spaces or tabs, and how many: from the lines the file has. */
static void detect_indent(doc_t *d)
{
    d->tab_size = S.tab_size > 0 ? S.tab_size : 4;
    d->spaces   = S.spaces;
    int tabs = 0, spaced = 0, two = 0, four = 0, eight = 0;
    const int lines = d->b.nlines < 2000 ? d->b.nlines : 2000;
    int       prev  = 0;
    for (int i = 0; i < lines; i++) {
        int         n;
        const char *s = buf_line(&d->b, i, &n);
        if (n == 0) {
            continue;
        }
        if (s[0] == '\t') {
            tabs++;
            continue;
        }
        int k = 0;
        while (k < n && s[k] == ' ') {
            k++;
        }
        if (k == n || k == 0) {
            prev = k == 0 ? 0 : prev;
            continue;
        }
        spaced++;
        const int delta = k > prev ? k - prev : prev - k;
        two += delta == 2;
        four += delta == 4;
        eight += delta == 8;
        prev = k;
    }
    if (tabs > spaced && tabs > 0) {
        d->spaces = 0;
    } else if (spaced > 0) {
        d->spaces   = 1;
        d->tab_size = two > four && two > eight ? 2 : eight > four ? 8 : 4;
    }
}

static doc_t *doc_alloc(void)
{
    if (ndocs >= DOCS_MAX) {
        return NULL;
    }
    doc_t *d = kzalloc(sizeof(doc_t));
    if (d == NULL) {
        return NULL;
    }
    docs[ndocs++] = d;
    return d;
}

static void doc_unlist(doc_t *d)
{
    for (int i = 0; i < ndocs; i++) {
        if (docs[i] == d) {
            memmove(&docs[i], &docs[i + 1], (size_t)(ndocs - i - 1) * sizeof(docs[0]));
            ndocs--;
            return;
        }
    }
}

doc_t *doc_find(const char *path)
{
    for (int i = 0; i < ndocs; i++) {
        if (docs[i]->path[0] != '\0' && strcmp(docs[i]->path, path) == 0) {
            return docs[i];
        }
    }
    return NULL;
}

/* Text as it is kept: \r\n made \n, the way the file had it remembered. */
static uint32_t strip_cr(char *s, uint32_t n, int *crlf)
{
    uint32_t o = 0, pairs = 0, lone = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (s[i] == '\r' && i + 1 < n && s[i + 1] == '\n') {
            pairs++;
            continue;
        }
        if (s[i] == '\n') {
            lone++;
        }
        s[o++] = s[i];
    }
    *crlf = pairs > lone;
    return o;
}

static void set_name(doc_t *d)
{
    if (d->path[0] != '\0') {
        ksnprintf(d->name, sizeof(d->name), "%s", base_name(d->path));
    } else {
        ksnprintf(d->name, sizeof(d->name), "Untitled-%d", d->untitled);
    }
}

doc_t *doc_open(const char *path, char *why, size_t cap)
{
    doc_t *d = doc_find(path);
    if (d != NULL) {
        return d;
    }
    vfs_node_t *node;
    int         e = vfs_lookup(path, NULL, &node);
    if (e != VFS_OK) {
        ksnprintf(why, cap, "%s: %s", base_name(path), vfs_strerror(e));
        return NULL;
    }
    if (node->type == VFS_DIR) {
        ksnprintf(why, cap, "%s is a folder", base_name(path));
        return NULL;
    }
    if (node->size > FILE_MAX) {
        ksnprintf(why, cap, "%s is %u MB: too large to open", base_name(path), (unsigned)(node->size >> 20));
        return NULL;
    }
    char    *data;
    uint64_t len;
    e = vfs_read_file(path, NULL, &data, &len);
    if (e != VFS_OK) {
        ksnprintf(why, cap, "%s: %s", base_name(path), vfs_strerror(e));
        return NULL;
    }
    d = doc_alloc();
    if (d == NULL) {
        kfree(data);
        ksnprintf(why, cap, ndocs >= DOCS_MAX ? "too many files open" : "out of memory");
        return NULL;
    }
    ksnprintf(d->path, sizeof(d->path), "%s", path);
    set_name(d);
    d->mtime  = node->mtime;
    d->binary = looks_binary(data, len);
    uint32_t n = (uint32_t)len;
    if (!d->binary) {
        n = strip_cr(data, n, &d->crlf);
    }
    if (!buf_init(&d->b, d->binary ? "" : data, d->binary ? 0 : n)) {
        kfree(data);
        doc_unlist(d);
        kfree(d);
        ksnprintf(why, cap, "out of memory for %s", base_name(path));
        return NULL;
    }
    d->large = n > (4u << 20) || d->b.nlines > 200000;
    if (!d->binary && !d->large) {
        d->original     = data;
        d->original_len = n;
    } else {
        kfree(data);
    }
    int         fl;
    const char *first = buf_line(&d->b, 0, &fl);
    char        head[128];
    ksnprintf(head, sizeof(head), "%.*s", fl < 120 ? fl : 120, first);
    d->lang = lang_for_path(path, head);
    detect_indent(d);
    d->ls_valid = 0;
    return d;
}

/* Binary files open as nothing: this reads it whole anyway, as text. */
int doc_open_anyway(doc_t *d)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(d->path, NULL, &data, &len) != VFS_OK) {
        return 0;
    }
    buf_t nb;
    for (uint64_t i = 0; i < len; i++) {
        if (data[i] == '\0') {
            data[i] = ' ';
        }
    }
    if (!buf_init(&nb, data, (uint32_t)len)) {
        kfree(data);
        return 0;
    }
    kfree(data);
    buf_free(&d->b);
    d->b        = nb;
    d->binary   = 0;
    d->ls_valid = 0;
    return 1;
}

doc_t *doc_new_untitled(void)
{
    doc_t *d = doc_alloc();
    if (d == NULL) {
        return NULL;
    }
    if (!buf_init(&d->b, "", 0)) {
        doc_unlist(d);
        kfree(d);
        return NULL;
    }
    int n = 1;
    for (int busy = 1; busy;) {
        busy = 0;
        for (int i = 0; i < ndocs; i++) {
            if (docs[i] != d && docs[i]->untitled == n) {
                n++, busy = 1;
            }
        }
    }
    d->untitled = n;
    set_name(d);
    d->lang     = LANG_PLAIN;
    d->tab_size = S.tab_size;
    d->spaces   = S.spaces;
    return d;
}

static void txn_free(txn_t *t)
{
    for (int i = 0; i < t->n; i++) {
        kfree(t->e[i].del);
        kfree(t->e[i].ins);
    }
    kfree(t->e);
    kfree(t->before);
    kfree(t->after);
    memset(t, 0, sizeof(*t));
}

static void clear_redo(doc_t *d)
{
    while (d->nredo > 0) {
        txn_free(&d->redo[--d->nredo]);
    }
}

void doc_release(doc_t *d)
{
    if (--d->refs > 0) {
        return;
    }
    while (d->nundo > 0) {
        txn_free(&d->undo[--d->nundo]);
    }
    clear_redo(d);
    kfree(d->undo);
    kfree(d->redo);
    kfree(d->ls);
    kfree(d->folds);
    kfree(d->collapsed);
    kfree(d->diags);
    kfree(d->original);
    buf_free(&d->b);
    doc_unlist(d);
    kfree(d);
}

char *doc_text(doc_t *d, uint32_t *len)
{
    *len = d->b.len;
    return buf_dup(&d->b, 0, d->b.len);
}

void doc_set_lang(doc_t *d, int lang)
{
    if (lang >= 0 && lang < LANG_COUNT && lang != d->lang) {
        d->lang          = lang;
        d->ls_valid      = 0;
        d->folds_version = d->b.version - 1;
    }
}

/* A save that failed: whatever is on the disk now - nothing, or part of the
 * file - is not the text, so the document is dirty, and what is there is not
 * news to reload over it. */
static void save_failed(doc_t *d)
{
    d->saved_id = 0xFFFFFFFFu;
    vfs_node_t *node;
    if (vfs_lookup(d->path, NULL, &node) == VFS_OK) {
        d->mtime = node->mtime;
    }
}

/* -- saving ------------------------------------------------------------------------------------- */

int doc_save(doc_t *d, char *why, size_t cap)
{
    if (d->path[0] == '\0') {
        ksnprintf(why, cap, "no file yet: Save As");
        return 0;
    }
    if (S.trim_on_save || S.final_newline) {
        /* Tidied as an edit of its own, so Undo takes it back. */
        int any = 0;
        for (int i = d->b.nlines - 1; S.trim_on_save && i >= 0; i--) {
            int         n;
            const char *s = buf_line(&d->b, i, &n);
            int         k = n;
            while (k > 0 && (s[k - 1] == ' ' || s[k - 1] == '\t')) {
                k--;
            }
            if (k < n) {
                if (!any) {
                    doc_begin(d, EK_OTHER, NULL);
                    any = 1;
                }
                doc_replace(d, buf_line_start(&d->b, i) + (uint32_t)k, (uint32_t)(n - k), "", 0);
            }
        }
        if (S.final_newline && d->b.len > 0 && buf_at(&d->b, d->b.len - 1) != '\n') {
            if (!any) {
                doc_begin(d, EK_OTHER, NULL);
                any = 1;
            }
            doc_replace(d, d->b.len, 0, "\n", 1);
        }
        if (any) {
            doc_end(d, NULL);
        }
    }
    uint32_t len;
    char    *text = doc_text(d, &len);
    if (text == NULL) {
        ksnprintf(why, cap, "out of memory: not saved");
        return 0;
    }
    char    *out = text;
    uint32_t n   = len;
    if (d->crlf) {
        uint32_t lines = 0;
        for (uint32_t i = 0; i < len; i++) {
            lines += text[i] == '\n';
        }
        out = kmalloc(len + lines + 1);
        if (out == NULL) {
            kfree(text);
            ksnprintf(why, cap, "out of memory: not saved");
            return 0;
        }
        n = 0;
        for (uint32_t i = 0; i < len; i++) {
            if (text[i] == '\n') {
                out[n++] = '\r';
            }
            out[n++] = text[i];
        }
    }
    char dir[VFS_PATH_MAX];
    path_dir(d->path, dir, sizeof(dir));
    vfs_mkdir_p(dir, NULL);
    const int e = vfs_write_file(d->path, NULL, out, n, 0);
    if (out != text) {
        kfree(out);
    }
    kfree(text);
    if (e != VFS_OK) {
        ksnprintf(why, cap, "%s was not saved: %s", d->name, vfs_strerror(e));
        save_failed(d);
        return 0;
    }
    d->saved_id       = content_id(d);
    d->untitled_dirty = 0;
    d->deleted        = 0;
    vfs_node_t *node;
    if (vfs_lookup(d->path, NULL, &node) == VFS_OK) {
        d->mtime = node->mtime;
    }
    return 1;
}

/* -- saving a large file, on a task ------------------------------------------------------------------
 *
 * Writing megabytes to a disk driven by polling takes seconds: a file over
 * 256 KiB is written by a task of its own from a copy of its text, and is
 * clean when that is done - unless it was typed in meanwhile. */

typedef struct {
    code_job_t job;
    doc_t     *doc;
    char       path[VFS_PATH_MAX];
    char      *text;
    uint32_t   len;
    uint32_t   id;     /* the history's top the copy was taken at */
    int        result;
} save_job_t;

static save_job_t *saves[8];
static int         nsaves;

static void save_run(code_job_t *j)
{
    save_job_t *s = (save_job_t *)j;
    char        dir[VFS_PATH_MAX];
    path_dir(s->path, dir, sizeof(dir));
    vfs_mkdir_p(dir, NULL);
    s->result = vfs_write_file(s->path, NULL, s->text, s->len, 0);
}

static void save_free(code_job_t *j)
{
    kfree(((save_job_t *)j)->text);
}

int doc_saving(const doc_t *d)
{
    for (int i = 0; i < nsaves; i++) {
        if (saves[i]->doc == d) {
            return 1;
        }
    }
    return 0;
}

int doc_save_async(doc_t *d, char *why, size_t cap)
{
    if (d->path[0] == '\0' || nsaves == 8 || doc_saving(d)) {
        ksnprintf(why, cap, d->path[0] == '\0' ? "no file yet: Save As" : "%s is still being saved", d->name);
        return 0;
    }
    save_job_t *s = kzalloc(sizeof(save_job_t));
    if (s == NULL) {
        ksnprintf(why, cap, "out of memory: not saved");
        return 0;
    }
    uint32_t len;
    char    *text = doc_text(d, &len);
    if (text != NULL && d->crlf) {
        uint32_t lines = 0;
        for (uint32_t i = 0; i < len; i++) {
            lines += text[i] == '\n';
        }
        char *out = kmalloc(len + lines + 1);
        if (out != NULL) {
            uint32_t n = 0;
            for (uint32_t i = 0; i < len; i++) {
                if (text[i] == '\n') {
                    out[n++] = '\r';
                }
                out[n++] = text[i];
            }
            kfree(text);
            text = out;
            len  = n;
        }
    }
    if (text == NULL) {
        kfree(s);
        ksnprintf(why, cap, "out of memory: not saved");
        return 0;
    }
    s->doc  = d;
    s->text = text;
    s->len  = len;
    s->id   = content_id(d);
    ksnprintf(s->path, sizeof(s->path), "%s", d->path);
    s->job.run  = save_run;
    s->job.free = save_free;
    if (!job_start(&s->job, "code-save", SCHED_PRIO_SHELL - 1)) {
        save_free(&s->job);
        kfree(s);
        ksnprintf(why, cap, "no task to save with");
        return 0;
    }
    saves[nsaves++] = s;
    return 1;
}

/* From the desktop's tick: saves that finished. */
void doc_save_tick(void)
{
    for (int i = 0; i < nsaves; i++) {
        save_job_t *s = saves[i];
        if (!s->job.done) {
            continue;
        }
        int alive = 0;
        for (int k = 0; k < ndocs; k++) {
            alive |= docs[k] == s->doc;
        }
        if (s->result != VFS_OK) {
            code_toast(SEV_ERROR, "%s was not saved: %s", base_name(s->path), vfs_strerror(s->result));
            if (alive) {
                save_failed(s->doc);
            }
        } else if (alive) {
            s->doc->saved_id       = s->id;
            s->doc->untitled_dirty = 0;
            s->doc->deleted        = 0;
            vfs_node_t *node;
            if (vfs_lookup(s->path, NULL, &node) == VFS_OK) {
                s->doc->mtime = node->mtime;
            }
            code_toast(SEV_INFO, "Saved %s (%u KB)", base_name(s->path), s->len >> 10);
        }
        job_release(&s->job);
        saves[i--] = saves[--nsaves];
        code_redraw();
    }
}

/* -- history ------------------------------------------------------------------------------------- */

static int push_txn(txn_t **stack, int *n, int *cap)
{
    if (*n == *cap) {
        const int nc = *cap ? *cap * 2 : 64;
        txn_t    *s  = kmalloc((size_t)nc * sizeof(txn_t));
        if (s == NULL) {
            return 0;
        }
        memcpy(s, *stack, (size_t)*n * sizeof(txn_t));
        kfree(*stack);
        *stack = s;
        *cap   = nc;
    }
    memset(&(*stack)[*n], 0, sizeof(txn_t));
    (*n)++;
    return 1;
}

static sel_t *copy_sels(const view_t *v, int *n)
{
    *n = 0;
    if (v == NULL || v->nsel == 0) {
        return NULL;
    }
    sel_t *s = kmalloc((size_t)v->nsel * sizeof(sel_t));
    if (s != NULL) {
        memcpy(s, v->sel, (size_t)v->nsel * sizeof(sel_t));
        *n = v->nsel;
    }
    return s;
}

/* The oldest goes when history grows past its bounds. */
static void trim_history(doc_t *d)
{
    while (d->nundo > 1 && (d->nundo > UNDO_MAX || d->undo_bytes > UNDO_BYTES)) {
        d->undo_bytes -= d->undo[0].bytes;
        txn_free(&d->undo[0]);
        memmove(&d->undo[0], &d->undo[1], (size_t)(d->nundo - 1) * sizeof(txn_t));
        d->nundo--;
    }
}

static uint32_t next_id = 1;

void doc_begin(doc_t *d, int kind, view_t *v)
{
    const uint64_t now = code_now();
    d->in_txn          = 1;
    if (d->merge && d->nundo > 0 && kind != EK_OTHER && kind == d->last_kind && now - d->last_ms < 4000) {
        return; /* a run of typing goes on */
    }
    clear_redo(d);
    if (!push_txn(&d->undo, &d->nundo, &d->capundo)) {
        d->in_txn = 0;
        return;
    }
    txn_t *t    = &d->undo[d->nundo - 1];
    t->kind     = kind;
    t->before   = copy_sels(v, &t->nbefore);
    t->id = next_id++;
    d->merge    = 0;
}

/* The edit itself, kept or not, and everything that follows an offset told. */
static void apply(doc_t *d, uint32_t off, uint32_t ndel, const char *ins, uint32_t nins)
{
    const int line   = buf_line_of(&d->b, off);
    const int before = d->b.nlines;
    buf_delete(&d->b, off, ndel);
    if (!buf_insert(&d->b, off, ins, nins)) {
        code_toast(SEV_ERROR, "Out of memory: the edit was not made");
        nins = 0;
    }
    if (d->ls_valid > line) {
        d->ls_valid = line;
    }
    if (d->b.nlines != before) {
        doc_lines_moved(d, line, d->b.nlines - before);
    }
    code_doc_edited(d, off, ndel, nins);
}

void doc_replace(doc_t *d, uint32_t off, uint32_t ndel, const char *ins, uint32_t nins)
{
    if (off > d->b.len) {
        off = d->b.len;
    }
    if (off + ndel > d->b.len) {
        ndel = d->b.len - off;
    }
    if (ndel == 0 && nins == 0) {
        return;
    }
    char *del = ndel > 0 ? buf_dup(&d->b, off, ndel) : NULL;
    if (ndel > 0 && del == NULL) {
        code_toast(SEV_ERROR, "Out of memory: the edit was not made");
        return;
    }
    txn_t *t = d->in_txn && d->nundo > 0 ? &d->undo[d->nundo - 1] : NULL;
    if (t != NULL) {
        edit_t *last = t->n > 0 ? &t->e[t->n - 1] : NULL;
        int     done = 0;
        /* Typing on: the inserted text grows, rather than an edit a key. */
        if (last != NULL && ndel == 0 && last->off + last->nins == off && t->kind == EK_TYPE) {
            char *s = kmalloc(last->nins + nins);
            if (s != NULL) {
                memcpy(s, last->ins, last->nins);
                memcpy(s + last->nins, ins, nins);
                kfree(last->ins);
                last->ins = s;
                last->nins += nins;
                done = 1;
            }
        } else if (last != NULL && nins == 0 && last->nins == 0 && off + ndel == last->off && t->kind == EK_DELETE) {
            /* Backspace on: what was deleted grows at the front. */
            char *s = kmalloc(last->ndel + ndel);
            if (s != NULL) {
                memcpy(s, del, ndel);
                memcpy(s + ndel, last->del, last->ndel);
                kfree(last->del);
                last->del = s;
                last->ndel += ndel;
                last->off = off;
                done      = 1;
            }
        }
        if (!done) {
            if (t->n == t->cap) {
                const int nc = t->cap ? t->cap * 2 : 4;
                edit_t   *e  = kmalloc((size_t)nc * sizeof(edit_t));
                if (e == NULL) {
                    kfree(del);
                    code_toast(SEV_ERROR, "Out of memory: the edit was not made");
                    return;
                }
                memcpy(e, t->e, (size_t)t->n * sizeof(edit_t));
                kfree(t->e);
                t->e   = e;
                t->cap = nc;
            }
            edit_t *e = &t->e[t->n++];
            e->off    = off;
            e->ndel   = ndel;
            e->nins   = nins;
            e->del    = del;
            e->ins    = NULL;
            del       = NULL;
            if (nins > 0) {
                e->ins = kmalloc(nins);
                if (e->ins != NULL) {
                    memcpy(e->ins, ins, nins);
                } else {
                    e->nins = 0;
                }
            }
        }
        t->bytes += ndel + nins + 32;
        d->undo_bytes += ndel + nins + 32;
        t->id = next_id++;
    }
    kfree(del);
    apply(d, off, ndel, ins, nins);
}

void doc_end(doc_t *d, view_t *v)
{
    if (!d->in_txn) {
        return;
    }
    d->in_txn = 0;
    if (d->nundo == 0) {
        return;
    }
    txn_t *t = &d->undo[d->nundo - 1];
    if (t->n == 0) {
        /* Nothing happened: no step to undo. */
        txn_free(t);
        d->nundo--;
        return;
    }
    kfree(t->after);
    t->after     = copy_sels(v, &t->nafter);
    d->merge     = t->kind == EK_TYPE || t->kind == EK_DELETE;
    d->last_kind = t->kind;
    d->last_ms   = code_now();
    trim_history(d);
}

void doc_break(doc_t *d)
{
    d->merge = 0;
}

int doc_undo(doc_t *d, view_t *v)
{
    if (d->nundo == 0) {
        return 0;
    }
    txn_t t = d->undo[--d->nundo];
    d->undo_bytes -= t.bytes;
    for (int i = t.n - 1; i >= 0; i--) {
        const edit_t *e = &t.e[i];
        apply(d, e->off, e->nins, e->del, e->ndel);
    }
    if (push_txn(&d->redo, &d->nredo, &d->capredo)) {
        d->redo[d->nredo - 1] = t;
    } else {
        txn_free(&t);
    }
    if (v != NULL && t.nbefore > 0 && t.before != NULL) {
        view_set_sel(v, t.before, t.nbefore);
    }
    d->merge = 0;
    return 1;
}

int doc_redo(doc_t *d, view_t *v)
{
    if (d->nredo == 0) {
        return 0;
    }
    txn_t t = d->redo[--d->nredo];
    for (int i = 0; i < t.n; i++) {
        const edit_t *e = &t.e[i];
        apply(d, e->off, e->ndel, e->ins, e->nins);
    }
    if (push_txn(&d->undo, &d->nundo, &d->capundo)) {
        d->undo[d->nundo - 1] = t;
        d->undo_bytes += t.bytes;
    } else {
        txn_free(&t);
    }
    if (v != NULL && t.nafter > 0 && t.after != NULL) {
        view_set_sel(v, t.after, t.nafter);
    }
    d->merge = 0;
    return 1;
}

/* The smallest edit that turns the text into another: what both share at
 * the start and at the end is left alone, so cursors and folds there keep
 * their places. */
void doc_set_text(doc_t *d, view_t *v, const char *text, uint32_t len)
{
    const uint32_t old = d->b.len;
    uint32_t       pre = 0;
    while (pre < old && pre < len && buf_at(&d->b, pre) == text[pre]) {
        pre++;
    }
    uint32_t post = 0;
    while (post < old - pre && post < len - pre && buf_at(&d->b, old - 1 - post) == text[len - 1 - post]) {
        post++;
    }
    if (pre == old && pre == len) {
        return;
    }
    doc_begin(d, EK_OTHER, v);
    doc_replace(d, pre, old - pre - post, text + pre, len - pre - post);
    doc_end(d, v);
}

int doc_reload(doc_t *d)
{
    char    *data;
    uint64_t len;
    if (d->path[0] == '\0' || vfs_read_file(d->path, NULL, &data, &len) != VFS_OK) {
        return 0;
    }
    int            crlf;
    const uint32_t n = strip_cr(data, (uint32_t)len, &crlf);
    doc_set_text(d, NULL, data, n);
    kfree(data);
    d->crlf     = crlf;
    d->saved_id = content_id(d);
    vfs_node_t *node;
    if (vfs_lookup(d->path, NULL, &node) == VFS_OK) {
        d->mtime = node->mtime;
    }
    return 1;
}

/* -- the tokenizer's states ---------------------------------------------------------------------- */

#define TOKENIZE_MAX 20000 /* bytes of a line coloured; the rest of a longer one is plain */

lstate_t doc_lstate(doc_t *d, int line)
{
    lstate_t zero = { 0, 0 };
    if (line <= 0) {
        return zero;
    }
    if (line >= d->b.nlines) {
        line = d->b.nlines - 1;
    }
    if (d->ls_cap < d->b.nlines + 1) {
        int cap = d->ls_cap ? d->ls_cap : 1024;
        while (cap < d->b.nlines + 1) {
            cap *= 2;
        }
        lstate_t *ls = kmalloc((size_t)cap * sizeof(lstate_t));
        if (ls == NULL) {
            return zero;
        }
        if (d->ls != NULL) {
            memcpy(ls, d->ls, (size_t)(d->ls_valid + 1) * sizeof(lstate_t));
        }
        kfree(d->ls);
        d->ls     = ls;
        d->ls_cap = cap;
    }
    if (d->ls_valid <= 0) {
        d->ls[0]    = zero;
        d->ls_valid = 0;
    }
    static tok_t toks[TOKS_MAX];
    while (d->ls_valid < line) {
        const int   i = d->ls_valid;
        int         n;
        const char *s     = buf_line(&d->b, i, &n);
        uint32_t    state = d->ls[i].lex;
        int         depth = d->ls[i].depth;
        const int   nt    = lang_tokenize(d->lang, s, n > TOKENIZE_MAX ? TOKENIZE_MAX : n, &state, toks, TOKS_MAX);
        for (int k = 0; k < nt; k++) {
            if (toks[k].k == TK_BRACKET) {
                const char ch = s[toks[k].x];
                depth += ch == '(' || ch == '[' || ch == '{' ? 1 : -1;
            }
        }
        depth = depth < 0 ? 0 : depth > 30000 ? 30000 : depth;
        d->ls[i + 1].lex   = state;
        d->ls[i + 1].depth = (int16_t)depth;
        d->ls_valid        = i + 1;
    }
    return d->ls[line];
}

/* -- folding -------------------------------------------------------------------------------------- */

static int add_fold(doc_t *d, int *cap, int start, int end)
{
    if (end <= start) {
        return 1;
    }
    if (d->nfolds == *cap) {
        const int nc = *cap ? *cap * 2 : 128;
        fold_t   *f  = kmalloc((size_t)nc * sizeof(fold_t));
        if (f == NULL) {
            return 0;
        }
        memcpy(f, d->folds, (size_t)d->nfolds * sizeof(fold_t));
        kfree(d->folds);
        d->folds = f;
        *cap     = nc;
    }
    d->folds[d->nfolds].start = start;
    d->folds[d->nfolds].end   = end;
    d->nfolds++;
    return 1;
}

static int indent_of(const char *s, int n, int tab, int *blank)
{
    int col = 0, i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) {
        col = s[i] == '\t' ? (col / tab + 1) * tab : col + 1;
        i++;
    }
    *blank = i == n;
    return col;
}

static int cmp_fold(const fold_t *a, const fold_t *b)
{
    return a->start != b->start ? a->start - b->start : b->end - a->end;
}

static void sort_folds(fold_t *f, int n)
{
    for (int i = 1; i < n; i++) {
        const fold_t x = f[i];
        int          j = i - 1;
        while (j >= 0 && cmp_fold(&f[j], &x) > 0) {
            f[j + 1] = f[j];
            j--;
        }
        f[j + 1] = x;
    }
}

void doc_folds_update(doc_t *d)
{
    if (d->folds_version == d->b.version && d->folds != NULL) {
        return;
    }
    d->folds_version = d->b.version;
    d->nfolds        = 0;
    if (d->large || d->binary) {
        return;
    }
    int        cap = 0;
    const lang_t *L = &langs[d->lang];
    const int  lines = d->b.nlines;
    if (L->fold_indent || d->lang == LANG_PLAIN) {
        /* By indentation: a line, and those after it indented further. */
        static int stack_line[128], stack_ind[128];
        int        sp = 0, last = 0;
        for (int i = 0; i <= lines; i++) {
            int blank = 0, ind = 0;
            if (i < lines) {
                int         n;
                const char *s = buf_line(&d->b, i, &n);
                ind           = indent_of(s, n, d->tab_size, &blank);
                if (blank) {
                    continue;
                }
            }
            while (sp > 0 && (i == lines || ind <= stack_ind[sp - 1])) {
                sp--;
                add_fold(d, &cap, stack_line[sp], last);
            }
            if (i < lines && sp < 128) {
                stack_line[sp] = i;
                stack_ind[sp]  = ind;
                sp++;
            }
            last = i;
        }
    } else if (d->lang == LANG_MARKDOWN) {
        /* A heading folds to the next of its level or higher. */
        static int open[7];
        for (int k = 0; k < 7; k++) {
            open[k] = -1;
        }
        int in_fence = 0;
        for (int i = 0; i <= lines; i++) {
            int level = 0;
            if (i < lines) {
                int         n;
                const char *s = buf_line(&d->b, i, &n);
                if (n >= 3 && (memcmp(s, "```", 3) == 0 || memcmp(s, "~~~", 3) == 0)) {
                    in_fence = !in_fence;
                }
                while (!in_fence && level < n && level < 6 && s[level] == '#') {
                    level++;
                }
                if (level == 0 || level >= n || s[level] != ' ') {
                    level = 0;
                }
            } else {
                level = 1;
            }
            if (level == 0) {
                continue;
            }
            for (int k = level; k <= 6; k++) {
                if (open[k] >= 0) {
                    int end = i - 1;
                    while (end > open[k]) {
                        int         n;
                        const char *s = buf_line(&d->b, end, &n);
                        int         blank;
                        indent_of(s, n, 4, &blank);
                        if (!blank) {
                            break;
                        }
                        end--;
                    }
                    add_fold(d, &cap, open[k], end);
                    open[k] = -1;
                }
            }
            if (i < lines) {
                open[level] = i;
            }
        }
    } else {
        /* By brackets, in code - not in strings and comments - and block
         * comments of more than one line. */
        static tok_t toks[TOKS_MAX];
        static int   stack[256];
        int          sp = 0, comment_from = -1;
        uint32_t     state = 0;
        for (int i = 0; i < lines; i++) {
            int         n;
            const char *s  = buf_line(&d->b, i, &n);
            const uint32_t before = state;
            const int   nt = lang_tokenize(d->lang, s, n > 20000 ? 20000 : n, &state, toks, TOKS_MAX);
            for (int k = 0; k < nt; k++) {
                if (toks[k].k != TK_BRACKET) {
                    continue;
                }
                const char ch = s[toks[k].x];
                if (ch == '{' || ch == '[') {
                    if (sp < 256) {
                        stack[sp] = i;
                    }
                    sp++;
                } else if (ch == '}' || ch == ']') {
                    if (sp > 0) {
                        sp--;
                        if (sp < 256 && i - 1 > stack[sp]) {
                            add_fold(d, &cap, stack[sp], i - 1);
                        }
                    }
                }
            }
            /* A comment open at the end of a line, and not at its start. */
            const int open_after = nt > 0 && toks[nt - 1].k == TK_COMMENT && state != 0 && (state & 0xFF) != 0;
            if (open_after && (before & 0xFF) == 0 && comment_from < 0) {
                comment_from = i;
            } else if (comment_from >= 0 && !(state != 0 && (state & 0xFF) != 0)) {
                add_fold(d, &cap, comment_from, i);
                comment_from = -1;
            }
        }
        sort_folds(d->folds, d->nfolds);
    }
    /* Folded lines that no longer start a range open again. */
    int k = 0;
    for (int i = 0; i < d->ncollapsed; i++) {
        if (doc_fold_at(d, d->collapsed[i]) >= 0) {
            d->collapsed[k++] = d->collapsed[i];
        }
    }
    d->ncollapsed = k;
}

int doc_fold_at(doc_t *d, int line)
{
    int lo = 0, hi = d->nfolds - 1, found = -1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (d->folds[mid].start < line) {
            lo = mid + 1;
        } else {
            if (d->folds[mid].start == line) {
                found = mid;
            }
            hi = mid - 1;
        }
    }
    return found; /* the widest of those starting there: they are sorted so */
}

int doc_is_collapsed(const doc_t *d, int line)
{
    for (int i = 0; i < d->ncollapsed; i++) {
        if (d->collapsed[i] == line) {
            return 1;
        }
    }
    return 0;
}

void doc_toggle_fold(doc_t *d, int line, int on)
{
    doc_folds_update(d);
    if (doc_fold_at(d, line) < 0) {
        return;
    }
    const int is = doc_is_collapsed(d, line);
    if (on < 0) {
        on = !is;
    }
    if (on && !is) {
        if (d->ncollapsed == d->capcollapsed) {
            const int nc = d->capcollapsed ? d->capcollapsed * 2 : 32;
            int      *c  = kmalloc((size_t)nc * sizeof(int));
            if (c == NULL) {
                return;
            }
            memcpy(c, d->collapsed, (size_t)d->ncollapsed * sizeof(int));
            kfree(d->collapsed);
            d->collapsed    = c;
            d->capcollapsed = nc;
        }
        int i = d->ncollapsed;
        while (i > 0 && d->collapsed[i - 1] > line) {
            d->collapsed[i] = d->collapsed[i - 1];
            i--;
        }
        d->collapsed[i] = line;
        d->ncollapsed++;
    } else if (!on && is) {
        for (int i = 0; i < d->ncollapsed; i++) {
            if (d->collapsed[i] == line) {
                memmove(&d->collapsed[i], &d->collapsed[i + 1], (size_t)(d->ncollapsed - i - 1) * sizeof(int));
                d->ncollapsed--;
                break;
            }
        }
    }
}

int doc_line_hidden(const doc_t *d, int line)
{
    for (int i = 0; i < d->ncollapsed; i++) {
        const int s = d->collapsed[i];
        if (s >= line) {
            break;
        }
        const int f = doc_fold_at((doc_t *)d, s);
        if (f >= 0 && line <= d->folds[f].end) {
            return 1;
        }
    }
    return 0;
}

/* After an edit, folded lines below it move with their text. */
void doc_lines_moved(doc_t *d, int line, int delta)
{
    if (delta == 0) {
        return;
    }
    int k = 0;
    for (int i = 0; i < d->ncollapsed; i++) {
        int s = d->collapsed[i];
        if (s > line) {
            s += delta;
            if (s <= line) {
                continue; /* its line was deleted */
            }
        }
        d->collapsed[k++] = s;
    }
    d->ncollapsed = k;
}
