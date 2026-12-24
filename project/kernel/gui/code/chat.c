/* The conversation with Claude: a drawer out from the spine, at the right.
 *
 * It is drawn as nyrf's Claude app is (DESIGN.md 6): Claude's turns are
 * not boxed, each under a small spark in facet-2 - the second accent, which
 * in Code means Claude and nothing else - the person's turns are ink-3
 * cards with their corners cut, and the composer is a field docked at the
 * bottom with a diamond to send.
 *
 * A message goes with what it is about: the file in front (a chip, on or
 * off), the selection if there is one, the problems cc found, and any file
 * named with @ - their text put into the message, between <context> tags,
 * after the words typed. The answer streams in and is drawn as Markdown as
 * it comes: headings, emphasis, lists, quotes, inline code, links, and
 * fenced code coloured by its language, each block with Copy, Insert (at
 * the cursor) and Apply (to the selection, or to the whole file when the
 * block is the file) - applying shows the change as a diff to keep or
 * drop. A reply's content blocks are kept as the API wrote them, thinking
 * and its signature included, and sent back with the next turn, as the
 * Messages API requires.
 *
 * Without a key there is a sign-in card instead: an API key from
 * console.anthropic.com, tested with a request of a few tokens, kept in
 * ~/.config/claude with the shell's `claude` command - a claude.ai
 * subscription cannot be used by a program of our own.
 *
 * Conversations are kept per folder, in ~/.config/code/chats/, and the
 * history button lists them. */

#include "code.h"

#include <kernel/input.h>
#include <kernel/sched.h>
#include <kernel/timer.h>

#define HEAD_H    36
#define PAD       16
#define MSG_MAX   200
#define CTX_FILE  (16 * 1024)
#define CHATS_DIR CODE_DIR "/chats"

typedef struct {
    int   role;
    char *text;    /* as shown */
    char *send;    /* a user's, as sent: with its context; NULL is text */
    char *content; /* a reply's content blocks */
    char  note[120]; /* what went with a message: "shapes.c, lines 3-9" */
    int   error;   /* an error, not a turn: never sent */
    int   h, w;    /* height, for a width */
} msg_t;

static struct {
    msg_t   m[MSG_MAX];
    int     n;
    int     scroll, follow, total_h;
    field_t in;
    int     with_file;
    char    path[VFS_PATH_MAX]; /* where this conversation is kept */
    rect_t  r, body, input_r;
    int     show_signin;
    field_t key;
    int     testing;
    char    test_result[200];
    int     test_ok;
    /* @: files to mention */
    int     at_open, at_sel, at_n;
    char    at_items[8][VFS_PATH_MAX];
    int     at_start;
    char    mentions[8][VFS_PATH_MAX];
    int     nmentions;
} ch;

/* -- the request ---------------------------------------------------------------------------------- */

typedef struct {
    code_job_t      job;
    claude_config_t cfg;
    char           *system;
    claude_turn_t   turns[MSG_MAX];
    char           *texts[MSG_MAX], *contents[MSG_MAX];
    int             nturns;
    int             max_tokens;
    int             test;
    char           *out;
    size_t          n, cap;
    volatile int    updated;
    int             result, status;
    char            error[200];
    char           *reply_content;
    char            model[64];
} cjob_t;

static cjob_t *job;
static int     job_msg = -1; /* the message the reply is going into */

int chat_busy(void)
{
    return job != NULL;
}

static int on_text(void *ctx, const char *text, size_t n)
{
    cjob_t *j = ctx;
    sched_preempt_disable();
    if (j->n + n + 1 > j->cap) {
        size_t cap = j->cap ? j->cap * 2 : 4096;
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

static void cjob_run(code_job_t *jj)
{
    cjob_t      *j = (cjob_t *)jj;
    claude_req_t q = {
        .cfg = &j->cfg, .system = j->system, .turns = j->turns, .nturns = j->nturns, .max_tokens = j->max_tokens,
        .on_text = on_text, .ctx = j, .cancel = &j->job.cancel,
    };
    claude_reply_t r;
    j->result = claude_send(&q, &r);
    j->status = r.status;
    ksnprintf(j->error, sizeof(j->error), "%s", r.error);
    ksnprintf(j->model, sizeof(j->model), "%s", r.model);
    j->reply_content = r.content;
    r.content        = NULL;
    claude_reply_free(&r);
}

static void cjob_free(code_job_t *jj)
{
    cjob_t *j = (cjob_t *)jj;
    kfree(j->system);
    for (int i = 0; i < j->nturns; i++) {
        kfree(j->texts[i]);
        kfree(j->contents[i]);
    }
    kfree(j->out);
    kfree(j->reply_content);
}

static char *sdup(const char *s)
{
    if (s == NULL) {
        return NULL;
    }
    const size_t n = strlen(s) + 1;
    char        *d = kmalloc(n);
    if (d != NULL) {
        memcpy(d, s, n);
    }
    return d;
}

static const char chat_system[] =
    "You are Claude, the assistant built into Code, the code editor of nyrf OS - an x86-64 operating system its "
    "user wrote from scratch in C, with its own kernel, desktop and shell. Help with programming: explain, write, "
    "review and fix code. Be direct and concise. Write Markdown, and put code in fenced blocks marked with their "
    "language; the user can copy a block, insert it at the cursor or apply it to the file with a button. Programs "
    "here are built with nyrf's own C compiler, cc, and its small C library (/usr/include: stdio.h, stdlib.h, "
    "string.h, ctype.h, nyrf.h). What the user is looking at comes in <context> tags.";

/* -- messages ----------------------------------------------------------------------------------- */

static void msg_free(msg_t *m)
{
    kfree(m->text);
    kfree(m->send);
    kfree(m->content);
    memset(m, 0, sizeof(*m));
}

static msg_t *msg_add(int role, const char *text)
{
    if (ch.n == MSG_MAX) {
        msg_free(&ch.m[0]);
        memmove(&ch.m[0], &ch.m[1], (MSG_MAX - 1) * sizeof(msg_t));
        ch.n--;
        job_msg--;
    }
    msg_t *m = &ch.m[ch.n++];
    memset(m, 0, sizeof(*m));
    m->role = role;
    m->text = sdup(text);
    m->h    = -1;
    return m;
}

/* -- keeping conversations ------------------------------------------------------------------------- */

static uint32_t folder_hash(void)
{
    uint32_t h = 2166136261u;
    for (const char *p = C->folder; *p != '\0'; p++) {
        h = (h ^ (uint8_t)*p) * 16777619u;
    }
    return h;
}

static void save_chat(void)
{
    if (ch.n == 0 || ch.path[0] == '\0') {
        return;
    }
    size_t total = 256;
    for (int i = 0; i < ch.n; i++) {
        total += (ch.m[i].text ? strlen(ch.m[i].text) : 0) + (ch.m[i].content ? strlen(ch.m[i].content) : 0) +
                 strlen(ch.m[i].note) + 64;
    }
    char *s = kmalloc(total);
    if (s == NULL) {
        return;
    }
    size_t o = (size_t)ksnprintf(s, total, "code chat 1\n");
    for (int i = 0; i < ch.n; i++) {
        const msg_t *m = &ch.m[i];
        if (m->error) {
            continue;
        }
        const char  *t  = m->text != NULL ? m->text : "";
        const char  *c  = m->content != NULL ? m->content : "";
        o += (size_t)ksnprintf(s + o, total - o, "%c %u %u %u\n", m->role == CLAUDE_USER ? 'U' : 'A', (unsigned)strlen(t),
                               (unsigned)strlen(c), (unsigned)strlen(m->note));
        memcpy(s + o, t, strlen(t)), o += strlen(t);
        memcpy(s + o, c, strlen(c)), o += strlen(c);
        memcpy(s + o, m->note, strlen(m->note)), o += strlen(m->note);
        s[o++] = '\n';
    }
    char dir[VFS_PATH_MAX];
    path_dir(ch.path, dir, sizeof(dir));
    vfs_mkdir_p(dir, NULL);
    vfs_write_file(ch.path, NULL, s, o, 0);
    kfree(s);
}

static unsigned rnum(const char **p)
{
    unsigned v = 0;
    while (**p == ' ') {
        (*p)++;
    }
    while (**p >= '0' && **p <= '9') {
        v = v * 10 + (unsigned)(*(*p)++ - '0');
    }
    return v;
}

static void load_chat(const char *path)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        return;
    }
    for (int i = 0; i < ch.n; i++) {
        msg_free(&ch.m[i]);
    }
    ch.n = 0;
    ksnprintf(ch.path, sizeof(ch.path), "%s", path);
    const char *p   = data;
    const char *end = data + len;
    while (p < end && *p != '\n') {
        p++;
    }
    p++;
    while (p < end && ch.n < MSG_MAX) {
        const char     role = *p++;
        const unsigned tl = rnum(&p), cl = rnum(&p), nl = rnum(&p);
        if (*p != '\n' || p + 1 + tl + cl + nl > end) {
            break;
        }
        p++;
        msg_t *m = msg_add(role == 'U' ? CLAUDE_USER : CLAUDE_ASSISTANT, "");
        kfree(m->text);
        m->text = kmalloc(tl + 1);
        if (m->text != NULL) {
            memcpy(m->text, p, tl);
            m->text[tl] = '\0';
        }
        p += tl;
        if (cl > 0) {
            m->content = kmalloc(cl + 1);
            if (m->content != NULL) {
                memcpy(m->content, p, cl);
                m->content[cl] = '\0';
            }
        }
        p += cl;
        ksnprintf(m->note, sizeof(m->note), "%.*s", (int)(nl < sizeof(m->note) - 1 ? nl : sizeof(m->note) - 1), p);
        p += nl + 1;
    }
    kfree(data);
    ch.follow = 1;
    ch.scroll = 1 << 30;
}

static void new_path(void)
{
    rtc_time_t t;
    timer_localtime(&t);
    ksnprintf(ch.path, sizeof(ch.path), CHATS_DIR "/%08x/%04u%02u%02u-%02u%02u%02u.chat", folder_hash(), t.year, t.month,
              t.day, t.hour, t.minute, t.second);
}

void chat_new(void)
{
    if (job != NULL) {
        job_release(&job->job);
        job = NULL;
    }
    save_chat();
    for (int i = 0; i < ch.n; i++) {
        msg_free(&ch.m[i]);
    }
    ch.n      = 0;
    ch.scroll = 0;
    new_path();
    code_redraw();
}

void chat_folder_changed(void)
{
    save_chat();
    for (int i = 0; i < ch.n; i++) {
        msg_free(&ch.m[i]);
    }
    ch.n = 0;
    /* the folder's last conversation, if it has one */
    char dir[VFS_PATH_MAX];
    ksnprintf(dir, sizeof(dir), CHATS_DIR "/%08x", folder_hash());
    vfs_node_t *d;
    char        newest[VFS_NAME_MAX] = "";
    if (vfs_lookup(dir, NULL, &d) == VFS_OK) {
        vfs_dirent_t e;
        for (uint64_t i = 0; vfs_readdir(d, i, &e) > 0; i++) {
            if (ends_with(e.name, ".chat") && strcmp(e.name, newest) > 0) {
                ksnprintf(newest, sizeof(newest), "%s", e.name);
            }
        }
    }
    if (newest[0] != '\0') {
        char path[VFS_PATH_MAX];
        ksnprintf(path, sizeof(path), "%s/%s", dir, newest);
        load_chat(path);
    } else {
        new_path();
    }
}

static void history_picked(int a, int b, const char *text)
{
    (void)a, (void)b;
    char path[VFS_PATH_MAX];
    ksnprintf(path, sizeof(path), CHATS_DIR "/%08x/%s", folder_hash(), text);
    save_chat();
    load_chat(path);
    code_redraw();
}

static void history(void)
{
    char dir[VFS_PATH_MAX];
    ksnprintf(dir, sizeof(dir), CHATS_DIR "/%08x", folder_hash());
    vfs_node_t *d;
    if (vfs_lookup(dir, NULL, &d) != VFS_OK) {
        code_toast(SEV_INFO, "No conversations yet in this folder");
        return;
    }
    qitem_t     items[40];
    int         n = 0;
    vfs_dirent_t e;
    for (uint64_t i = 0; vfs_readdir(d, i, &e) > 0 && n < 40; i++) {
        if (!ends_with(e.name, ".chat")) {
            continue;
        }
        memset(&items[n], 0, sizeof(items[n]));
        ksnprintf(items[n].label, sizeof(items[n].label), "%s", e.name);
        /* the first question, as its description */
        char path[VFS_PATH_MAX], *data;
        uint64_t len;
        ksnprintf(path, sizeof(path), "%s/%s", dir, e.name);
        if (vfs_read_file(path, NULL, &data, &len) == VFS_OK) {
            const char *p = strchr(data, '\n');
            if (p != NULL && p[1] == 'U') {
                p = strchr(p + 1, '\n');
                if (p != NULL) {
                    ksnprintf(items[n].detail, sizeof(items[n].detail), "%.70s", p + 1);
                    char *nl = strchr(items[n].detail, '\n');
                    if (nl != NULL) {
                        *nl = '\0';
                    }
                }
            }
            kfree(data);
        }
        items[n].icon = IC_CHAT;
        n++;
    }
    quick_pick("Conversations in this folder", items, n, history_picked);
}

/* -- asking -------------------------------------------------------------------------------------- */

static void put(char **s, size_t *o, size_t *cap, const char *t, size_t n)
{
    if (*s == NULL) {
        return;
    }
    if (*o + n + 1 > *cap) {
        size_t nc = *cap * 2;
        while (nc < *o + n + 1) {
            nc *= 2;
        }
        char *ns = kmalloc(nc);
        if (ns == NULL) {
            kfree(*s);
            *s = NULL;
            return;
        }
        memcpy(ns, *s, *o);
        kfree(*s);
        *s   = ns;
        *cap = nc;
    }
    memcpy(*s + *o, t, n);
    *o += n;
    (*s)[*o] = '\0';
}

static void puts_(char **s, size_t *o, size_t *cap, const char *t)
{
    put(s, o, cap, t, strlen(t));
}

/* The message as sent: the words, then what they are about. */
static char *with_context(const char *words, int with_file, int with_sel, char *note, size_t note_cap)
{
    size_t cap = 4096, o = 0;
    char  *s   = kmalloc(cap);
    if (s == NULL) {
        return NULL;
    }
    s[0] = '\0';
    puts_(&s, &o, &cap, words);
    view_t *v = code_view();
    doc_t  *d = v != NULL && v->kind == VIEW_TEXT ? v->doc : NULL;
    note[0]   = '\0';
    int any   = 0;
    char head[300];
    if (d != NULL && (with_file || with_sel)) {
        puts_(&s, &o, &cap, "\n\n<context>\n");
        any = 1;
        const sel_t *p    = &v->sel[v->primary];
        const int    line = buf_line_of(&d->b, p->h);
        if (with_file) {
            ksnprintf(head, sizeof(head), "The file in the editor: %s (%s), the cursor on line %d.\n```%s\n",
                      d->path[0] != '\0' ? d->path : d->name, langs[d->lang].name, line + 1, langs[d->lang].id);
            puts_(&s, &o, &cap, head);
            /* the file, round the cursor if it is long */
            uint32_t a = 0, b = d->b.len;
            if (b > CTX_FILE) {
                const uint32_t at = p->h;
                a = at > CTX_FILE / 2 ? at - CTX_FILE / 2 : 0;
                b = a + CTX_FILE < d->b.len ? a + CTX_FILE : d->b.len;
            }
            char *t = buf_dup(&d->b, a, b - a);
            if (t != NULL) {
                puts_(&s, &o, &cap, t);
                kfree(t);
            }
            puts_(&s, &o, &cap, "\n```\n");
            ksnprintf(note, note_cap, "%s", d->name);
        }
        if (with_sel && p->a != p->h) {
            const int l0 = buf_line_of(&d->b, sel_min(p)), l1 = buf_line_of(&d->b, sel_max(p));
            ksnprintf(head, sizeof(head), "The selection, lines %d to %d:\n```%s\n", l0 + 1, l1 + 1, langs[d->lang].id);
            puts_(&s, &o, &cap, head);
            char *t = buf_dup(&d->b, sel_min(p), sel_max(p) - sel_min(p) > CTX_FILE ? CTX_FILE : sel_max(p) - sel_min(p));
            if (t != NULL) {
                puts_(&s, &o, &cap, t);
                kfree(t);
            }
            puts_(&s, &o, &cap, "\n```\n");
            const size_t k = strlen(note);
            ksnprintf(note + k, note_cap - k, "%sselection, lines %d-%d", k > 0 ? ", " : "", l0 + 1, l1 + 1);
        }
        if (d->ndiags > 0) {
            puts_(&s, &o, &cap, "Problems cc reports in it:\n");
            for (int i = 0; i < d->ndiags && i < 20; i++) {
                ksnprintf(head, sizeof(head), "- line %d: %s: %s\n", d->diags[i].line + 1,
                          d->diags[i].sev == SEV_ERROR ? "error" : "warning", d->diags[i].msg);
                puts_(&s, &o, &cap, head);
            }
            const size_t k = strlen(note);
            ksnprintf(note + k, note_cap - k, "%s%d problem%s", k > 0 ? ", " : "", d->ndiags, d->ndiags == 1 ? "" : "s");
        }
    }
    /* files named with @ */
    for (const char *p = words; (p = strchr(p, '@')) != NULL; p++) {
        char name[VFS_PATH_MAX];
        int  k = 0;
        p++;
        while (p[k] != '\0' && p[k] != ' ' && p[k] != '\n' && p[k] != ',' && k < VFS_PATH_MAX - 1) {
            name[k] = p[k];
            k++;
        }
        while (k > 0 && (name[k - 1] == '.' || name[k - 1] == '?' || name[k - 1] == ')')) {
            k--;
        }
        name[k] = '\0';
        if (k == 0) {
            continue;
        }
        char abs[VFS_PATH_MAX];
        if (vfs_absolute(name, C->folder, abs, sizeof(abs)) != VFS_OK) {
            continue;
        }
        char    *data;
        uint64_t len;
        if (vfs_read_file(abs, NULL, &data, &len) != VFS_OK) {
            /* by its name alone, anywhere in the folder */
            char **paths;
            int    n;
            side_files(&paths, &n);
            int found = 0;
            for (int i = 0; i < n && !found; i++) {
                if (strcmp(base_name(paths[i]), name) == 0 && vfs_read_file(paths[i], NULL, &data, &len) == VFS_OK) {
                    ksnprintf(abs, sizeof(abs), "%s", paths[i]);
                    found = 1;
                }
            }
            if (!found) {
                continue;
            }
        }
        if (!any) {
            puts_(&s, &o, &cap, "\n\n<context>\n");
            any = 1;
        }
        ksnprintf(head, sizeof(head), "The file %s:\n```%s\n", abs, langs[lang_for_path(abs, NULL)].id);
        puts_(&s, &o, &cap, head);
        put(&s, &o, &cap, data, len > CTX_FILE ? CTX_FILE : len);
        puts_(&s, &o, &cap, "\n```\n");
        kfree(data);
        const size_t nk = strlen(note);
        ksnprintf(note + nk, note_cap - nk, "%s@%s", nk > 0 ? ", " : "", base_name(abs));
    }
    if (any) {
        puts_(&s, &o, &cap, "</context>");
    }
    return s;
}

static void start_job(void)
{
    cjob_t *j = kzalloc(sizeof(cjob_t));
    if (j == NULL) {
        return;
    }
    j->cfg    = *ai_config();
    j->system = sdup(chat_system);
    for (int i = 0; i < ch.n && j->nturns < MSG_MAX; i++) {
        const msg_t *m = &ch.m[i];
        if (m->error || (m->role == CLAUDE_ASSISTANT && (m->text == NULL || m->text[0] == '\0') && m->content == NULL)) {
            continue;
        }
        /* turns alternate: two of one in a row, the first goes */
        if (j->nturns > 0 && j->turns[j->nturns - 1].role == m->role) {
            j->nturns--;
            kfree(j->texts[j->nturns]);
            kfree(j->contents[j->nturns]);
        }
        const int k   = j->nturns++;
        j->texts[k]   = sdup(m->send != NULL ? m->send : m->text);
        j->contents[k] = sdup(m->content);
        j->turns[k]   = (claude_turn_t){ m->role, j->texts[k], j->contents[k] };
    }
    if (j->nturns > 0 && j->turns[0].role != CLAUDE_USER) {
        /* the first must be the user's */
        kfree(j->texts[0]);
        kfree(j->contents[0]);
        memmove(&j->turns[0], &j->turns[1], (size_t)(j->nturns - 1) * sizeof(claude_turn_t));
        memmove(&j->texts[0], &j->texts[1], (size_t)(j->nturns - 1) * sizeof(char *));
        memmove(&j->contents[0], &j->contents[1], (size_t)(j->nturns - 1) * sizeof(char *));
        j->nturns--;
    }
    j->max_tokens = 16000;
    j->job.run    = cjob_run;
    j->job.free   = cjob_free;
    if (!job_start(&j->job, "code-chat", SCHED_PRIO_SHELL - 1)) {
        cjob_free(&j->job);
        kfree(j);
        return;
    }
    job = j;
    msg_add(CLAUDE_ASSISTANT, "");
    job_msg   = ch.n - 1;
    ch.follow = 1;
}

static void send(const char *words, int with_file, int with_sel)
{
    if (job != NULL || words[0] == '\0') {
        return;
    }
    char   note[120];
    char  *full = with_context(words, with_file, with_sel, note, sizeof(note));
    msg_t *m    = msg_add(CLAUDE_USER, words);
    m->send     = full;
    ksnprintf(m->note, sizeof(m->note), "%s", note);
    start_job();
    code_redraw();
}

void chat_ask(const char *prompt, int with_file, int with_sel)
{
    chat_show(1);
    if (!ai_signed_in()) {
        return;
    }
    if (job != NULL) {
        code_toast(SEV_INFO, "Claude is still answering: wait, or press Stop");
        return;
    }
    send(prompt, with_file, with_sel);
}

static void stop(void)
{
    if (job != NULL) {
        job->job.cancel = 1;
    }
}

/* -- signing in ----------------------------------------------------------------------------------- */

static cjob_t *test_job;

void chat_show_signin(void)
{
    ch.show_signin = 1;
    chat_show(1);
}

static void test_key(void)
{
    if (test_job != NULL || ch.key.n == 0) {
        return;
    }
    cjob_t *j = kzalloc(sizeof(cjob_t));
    if (j == NULL) {
        return;
    }
    j->cfg = *ai_config();
    ksnprintf(j->cfg.key, sizeof(j->cfg.key), "%s", ch.key.s);
    j->system      = sdup("Reply with the single word OK.");
    j->texts[0]    = sdup("Say OK.");
    j->turns[0]    = (claude_turn_t){ CLAUDE_USER, j->texts[0], NULL };
    j->nturns      = 1;
    j->max_tokens  = 16;
    j->test        = 1;
    j->job.run     = cjob_run;
    j->job.free    = cjob_free;
    if (!job_start(&j->job, "code-chat", SCHED_PRIO_SHELL - 1)) {
        cjob_free(&j->job);
        kfree(j);
        return;
    }
    test_job   = j;
    ch.testing = 1;
    ksnprintf(ch.test_result, sizeof(ch.test_result), "Asking %s for a word...", j->cfg.model);
}

static void save_key(void)
{
    if (ch.key.n == 0) {
        return;
    }
    claude_config_t *cfg = ai_config();
    ksnprintf(cfg->key, sizeof(cfg->key), "%s", ch.key.s);
    ai_config_saved();
    ch.show_signin = 0;
    field_set(&ch.key, "");
    code_toast(SEV_INFO, "Signed in to Claude: the key is kept in ~/.config/claude");
    code_focus(F_CHAT);
}

static void sign_out(void)
{
    claude_config_t *cfg = ai_config();
    cfg->key[0]          = '\0';
    ai_config_saved();
    ch.show_signin = 1;
}

/* -- Markdown -------------------------------------------------------------------------------------------------- */

typedef struct {
    face_t  *face;
    int      size;
    uint32_t color;
    int      code;  /* inline code: a pill behind */
    int      link;  /* a link's index, + 1 */
} style_t;

static char links[32][200];
static int  nlinks;

/* One paragraph's inline Markdown, wrapped into width from (x, y). */
static int md_inline(canvas_t *c, int x, int y, int w, const char *s, int n, face_t *face, int size, uint32_t color,
                     int measure, int line_h)
{
    int       px = x, py = y;
    const int base_off = line_h - 5;
    int       bold = 0, em = 0, code = 0;
    int       i    = 0;
    while (i < n) {
        /* the marks that change the style */
        if (!code && i + 1 < n && s[i] == '*' && s[i + 1] == '*') {
            bold = !bold;
            i += 2;
            continue;
        }
        if (!code && (s[i] == '*' || (s[i] == '_' && (i == 0 || s[i - 1] == ' ' || (i + 1 < n && s[i + 1] == ' ') || em)))) {
            if (s[i] == '*' && i + 1 < n && s[i + 1] == ' ' && !em) {
                /* a lone star */
            } else {
                em = !em;
                i++;
                continue;
            }
        }
        if (s[i] == '`') {
            code = !code;
            i++;
            continue;
        }
        if (!code && s[i] == '[') {
            /* [text](url) */
            int k = i + 1;
            while (k < n && s[k] != ']') {
                k++;
            }
            if (k + 1 < n && s[k + 1] == '(') {
                int e = k + 2;
                while (e < n && s[e] != ')') {
                    e++;
                }
                if (e < n) {
                    const int li = nlinks < 32 ? nlinks++ : 31;
                    ksnprintf(links[li], sizeof(links[li]), "%.*s", e - k - 2, s + k + 2);
                    /* the link's words, in the accent */
                    int j = i + 1;
                    while (j < k) {
                        int we = j;
                        while (we < k && s[we] != ' ') {
                            we++;
                        }
                        char word[120];
                        ksnprintf(word, sizeof(word), "%.*s", we - j, s + j);
                        const int ww = text_width(face, size, word);
                        if (px + ww > x + w && px > x) {
                            px = x;
                            py += line_h;
                        }
                        if (!measure) {
                            text_draw(c, face, size, px, py + base_off, GFX_RGB(T->accent), word);
                            gfx_fill(c, px, py + base_off + 2, ww, 1, gfx_rgba(T->accent, 120));
                            hit_add(rect_make(px, py, ww, line_h), H_CHAT_LINK, li, 0, CURSOR_ARROW);
                        }
                        px += ww + text_width(face, size, " ");
                        j = we + 1;
                    }
                    i = e + 1;
                    continue;
                }
            }
        }
        if (s[i] == ' ') {
            px += text_width(face, size, " ");
            i++;
            continue;
        }
        /* a word: to the next space or mark */
        int e = i;
        while (e < n && s[e] != ' ' && s[e] != '`' && !(code == 0 && (s[e] == '*' || s[e] == '['))) {
            if (!code && s[e] == '_' && (e + 1 >= n || s[e + 1] == ' ' || s[e + 1] == '.' || s[e + 1] == ',')) {
                break;
            }
            e++;
        }
        if (e == i) {
            e = i + 1;
        }
        char word[200];
        ksnprintf(word, sizeof(word), "%.*s", e - i < 199 ? e - i : 199, s + i);
        face_t   *f  = code ? NULL : bold ? face_bold : face;
        const int ww = code ? (int)(((int64_t)(int)strlen(word) * M.cell26 * 12 / M.size) >> 6) + 2
                            : text_width(f, size, word);
        if (px + ww > x + w && px > x) {
            px = x;
            py += line_h;
        }
        if (!measure) {
            if (code) {
                gfx_chamfer(c, px - 2, py + 2, ww + 4, line_h - 4, 2, CORNERS_ALL, GFX_RGB(T->input_bg));
                text_draw_cells(c, code_face, 12, (int32_t)(px + 1) << 6, py + base_off - 1, GFX_RGB(T->tok[TK_STRING]), word,
                                (int)strlen(word), M.cell26 * 12 / M.size);
            } else {
                text_draw(c, f, size, px, py + base_off, GFX_RGB(em ? T->fg2 : color), word);
            }
        }
        px += ww;
        i = e;
    }
    return py + line_h - y;
}

/* Fenced code: coloured lines in a box, its language over it with buttons. */
static int md_code(canvas_t *c, int x, int y, int w, const char *s, int n, const char *lang, int measure, int msg, int block)
{
    int lines = 1;
    for (int i = 0; i < n; i++) {
        lines += s[i] == '\n';
    }
    if (n > 0 && s[n - 1] == '\n') {
        lines--;
    }
    const int lh = M.line_h - 2, head = 26;
    const int h  = head + lines * lh + 10;
    if (measure) {
        return h;
    }
    gfx_chamfer(c, x, y, w, h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(T->input_bg));
    gfx_chamfer_stroke(c, x, y, w, h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(T->border));
    gfx_fill(c, x + 1, y + head, w - 2, 1, GFX_RGB(T->border));
    code_caps(c, x + 12, y + 17, GFX_RGB(T->fg3), lang[0] != '\0' ? lang : "code");
    static const char *const labels[3] = { "Copy", "Insert", "Apply" };
    static const uint32_t    icons[3]  = { IC_COPY, IC_INSERT, IC_CHECK };
    int                      bx        = x + w - 8;
    for (int k = 2; k >= 0; k--) {
        const int    bw = code_text_w(labels[k]) + 26;
        const rect_t b  = rect_make(bx - bw, y + 3, bw, head - 6);
        const int hv = hit_hover(H_CHAT_CODE, msg, block * 3 + k);
        if (hv) {
            gfx_chamfer(c, b.x, b.y, b.w, b.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->hover));
        }
        icon(c, icons[k], b.x + 10, b.y + b.h / 2, 14, GFX_RGB(hv ? T->fg : T->fg3));
        text_draw(c, face_regular, 12, b.x + 20, b.y + 14, GFX_RGB(hv ? T->fg : T->fg2), labels[k]);
        hit_add(b, H_CHAT_CODE, msg, block * 3 + k, CURSOR_ARROW);
        bx = b.x - 2;
    }
    const int  lid = lang[0] != '\0' ? lang_by_id(lang) : -1;
    canvas_t   cc  = *c;
    cc.clip        = rect_intersect(c->clip, rect_make(c->ox + x + 1, c->oy + y + head, w - 2, h - head - 1));
    const int32_t cell = M.cell26 * 13 / M.size;
    static tok_t toks[TOKS_MAX];
    uint32_t     st = 0;
    const char  *p  = s;
    for (int l = 0; l < lines; l++) {
        const char *e  = memchr(p, '\n', (size_t)(s + n - p));
        const int   ln = e != NULL ? (int)(e - p) : (int)(s + n - p);
        const int   ly = y + head + 6 + l * lh;
        if (ly > c->clip.y - c->oy + c->clip.h || ly + lh < c->clip.y - c->oy) {
            /* off the screen: the state goes on, the drawing does not */
            if (lid > 0) {
                lang_tokenize(lid, p, ln, &st, toks, TOKS_MAX);
            }
        } else {
            const int nt = lid > 0 ? lang_tokenize(lid, p, ln, &st, toks, TOKS_MAX) : 0;
            int       col = 0;
            if (nt == 0) {
                text_draw_cells(&cc, code_face, 13, (int32_t)(x + 10) << 6, ly + lh - 5, GFX_RGB(T->fg), p, ln, cell);
            }
            for (int t = 0; t < nt; t++) {
                int a = toks[t].x;
                while (a < toks[t].x + toks[t].n) {
                    if (p[a] == '\t') {
                        col = (col / 4 + 1) * 4;
                        a++;
                        continue;
                    }
                    int b = a;
                    while (b < toks[t].x + toks[t].n && p[b] != '\t') {
                        b++;
                    }
                    col += text_draw_cells(&cc, code_face, 13, ((int32_t)(x + 10) << 6) + col * cell, ly + lh - 5,
                                           GFX_RGB(T->tok[toks[t].k == TK_BRACKET ? TK_PUNCT : toks[t].k]), p + a, b - a, cell);
                    a = b;
                }
            }
        }
        if (e == NULL) {
            break;
        }
        p = e + 1;
    }
    return h;
}

int md_code_block(const char *s, size_t n, int which, const char **code, size_t *len, char *lang, size_t lcap)
{
    int         block = 0;
    const char *p     = s;
    const char *end   = s + n;
    while (p < end) {
        const char *e = memchr(p, '\n', (size_t)(end - p));
        e             = e != NULL ? e : end;
        const char *q = p;
        while (q < e && *q == ' ') {
            q++;
        }
        if (e - q >= 3 && memcmp(q, "```", 3) == 0) {
            /* a fence: its body to the closing one */
            ksnprintf(lang, lcap, "%.*s", (int)(e - q - 3), q + 3);
            const char *body = e < end ? e + 1 : end;
            const char *b    = body;
            while (b < end) {
                const char *be = memchr(b, '\n', (size_t)(end - b));
                be             = be != NULL ? be : end;
                const char *bq = b;
                while (bq < be && *bq == ' ') {
                    bq++;
                }
                if (be - bq >= 3 && memcmp(bq, "```", 3) == 0) {
                    break;
                }
                b = be < end ? be + 1 : end;
            }
            if (block == which) {
                *code = body;
                *len  = (size_t)(b - body);
                if (*len > 0 && body[*len - 1] == '\n') {
                    (*len)--;
                }
                return 1;
            }
            block++;
            const char *after = b < end ? memchr(b, '\n', (size_t)(end - b)) : NULL;
            p                 = after != NULL ? after + 1 : end;
            continue;
        }
        p = e < end ? e + 1 : end;
    }
    return 0;
}

/* The whole of a message's Markdown: block by block. Returns the height. */
static int md(canvas_t *c, int x, int y, int w, const char *s, int measure, int msg)
{
    const int y0    = y;
    const char *p   = s;
    int        block = 0;
    char       para[4096];
    int        pn    = 0;
#define FLUSH()                                                                                           \
    do {                                                                                                  \
        if (pn > 0) {                                                                                     \
            y += md_inline(c, x, y, w, para, pn, face_regular, UI_SIZE, T->fg, measure, 20) + 8;        \
            pn = 0;                                                                                       \
        }                                                                                                 \
    } while (0)
    while (*p != '\0') {
        const char *e = strchr(p, '\n');
        e             = e != NULL ? e : p + strlen(p);
        const int   n = (int)(e - p);
        const char *q = p;
        while (q < e && *q == ' ') {
            q++;
        }
        const int qn = (int)(e - q);
        if (qn >= 3 && memcmp(q, "```", 3) == 0) {
            FLUSH();
            char lang[24];
            ksnprintf(lang, sizeof(lang), "%.*s", qn - 3 < 23 ? qn - 3 : 23, q + 3);
            const char *body = *e != '\0' ? e + 1 : e;
            const char *b    = body;
            while (*b != '\0') {
                const char *be = strchr(b, '\n');
                be             = be != NULL ? be : b + strlen(b);
                const char *bq = b;
                while (bq < be && *bq == ' ') {
                    bq++;
                }
                if (be - bq >= 3 && memcmp(bq, "```", 3) == 0) {
                    break;
                }
                b = *be != '\0' ? be + 1 : be;
            }
            int bl = (int)(b - body);
            if (bl > 0 && body[bl - 1] == '\n') {
                bl--;
            }
            y += md_code(c, x, y, w, body, bl, lang, measure, msg, block++) + 10;
            if (*b == '\0') {
                break; /* still coming */
            }
            const char *after = strchr(b, '\n');
            p                 = after != NULL ? after + 1 : b + strlen(b);
            continue;
        }
        if (qn == 0) {
            FLUSH();
            p = *e != '\0' ? e + 1 : e;
            continue;
        }
        if (q[0] == '#') {
            FLUSH();
            int level = 0;
            while (level < qn && q[level] == '#') {
                level++;
            }
            const int size = level == 1 ? 18 : level == 2 ? 16 : 14;
            y += 4;
            y += md_inline(c, x, y, w, q + level + 1, qn - level - 1 > 0 ? qn - level - 1 : 0, face_bold, size, T->fg, measure,
                           size + 8) + 6;
            p = *e != '\0' ? e + 1 : e;
            continue;
        }
        if (qn >= 3 && (memcmp(q, "---", 3) == 0 || memcmp(q, "***", 3) == 0)) {
            FLUSH();
            if (!measure) {
                gfx_fill(c, x, y + 6, w, 1, GFX_RGB(T->widget_border));
            }
            y += 14;
            p = *e != '\0' ? e + 1 : e;
            continue;
        }
        const int bullet = qn >= 2 && (q[0] == '-' || q[0] == '*' || q[0] == '+') && q[1] == ' ';
        int       num    = 0;
        while (num < qn && q[num] >= '0' && q[num] <= '9') {
            num++;
        }
        const int numbered = num > 0 && num + 1 < qn && (q[num] == '.' || q[num] == ')') && q[num + 1] == ' ';
        if (bullet || numbered) {
            FLUSH();
            const int indent = (int)(q - p) / 2 * 14;
            if (!measure) {
                if (bullet) {
                    gfx_circle(c, FX(x + indent + 6), FX(y + 11), FX(2) + 64, GFX_RGB(T->fg2));
                } else {
                    char lab[8];
                    ksnprintf(lab, sizeof(lab), "%.*s", num + 1, q);
                    text_draw(c, face_regular, UI_SIZE, x + indent, y + 15, GFX_RGB(T->fg2), lab);
                }
            }
            const int skip = bullet ? 2 : num + 2;
            y += md_inline(c, x + indent + 18, y, w - indent - 18, q + skip, qn - skip, face_regular, UI_SIZE, T->fg, measure, 20) + 4;
            p = *e != '\0' ? e + 1 : e;
            continue;
        }
        if (q[0] == '>') {
            FLUSH();
            const int qh = md_inline(c, x + 12, y, w - 12, q + 1, qn - 1, face_regular, UI_SIZE, T->fg2, measure, 20);
            if (!measure) {
                gfx_fill(c, x, y, 3, qh, GFX_RGB(T->accent));
            }
            y += qh + 6;
            p = *e != '\0' ? e + 1 : e;
            continue;
        }
        /* a paragraph's line: joined to the last */
        if (pn > 0 && pn < (int)sizeof(para) - 1) {
            para[pn++] = ' ';
        }
        const int take = qn < (int)sizeof(para) - 1 - pn ? qn : (int)sizeof(para) - 1 - pn;
        memcpy(para + pn, q, (size_t)take);
        pn += take;
        (void)n;
        p = *e != '\0' ? e + 1 : e;
    }
    FLUSH();
#undef FLUSH
    return y - y0;
}

int chat_md_draw(canvas_t *c, const char *s, size_t n, md_ctx_t *m)
{
    (void)n;
    return md(c, m->x, m->y, m->w, s, m->measure, m->block_base);
}

/* -- drawing --------------------------------------------------------------------------------------------- */

static int msg_height(msg_t *m, int w, int i)
{
    if (m->h >= 0 && m->w == w && i != job_msg) {
        return m->h;
    }
    int h = 30; /* the name over it */
    if (m->error) {
        h += md(NULL, 0, 0, w - 30, m->text != NULL ? m->text : "", 1, i) + 16;
    } else if (m->role == CLAUDE_USER) {
        h += md_inline(NULL, 0, 0, w, m->text != NULL ? m->text : "", (int)strlen(m->text != NULL ? m->text : ""), face_regular,
                       UI_SIZE, T->fg, 1, 20) + (m->note[0] != '\0' ? 22 : 0) + 8;
    } else {
        h += md(NULL, 0, 0, w, m->text != NULL ? m->text : "", 1, i) + 8;
        if (i == job_msg && (m->text == NULL || m->text[0] == '\0')) {
            h += 20;
        }
    }
    m->h = h;
    m->w = w;
    return h;
}

static void draw_signin(canvas_t *c, rect_t r)
{
    const int x = r.x + PAD, w = r.w - 2 * PAD;
    int       y = r.y + 24;
    icon(c, IC_SPARKLE, x + 14, y + 14, 28, GFX_RGB(UI_FACET2));
    y += 46;
    text_draw(c, face_bold, 16, x, y, GFX_RGB(T->fg), ai_signed_in() ? "Claude is signed in" : "Use Claude in Code");
    y += 14;
    static const char about[] =
        "Code talks to Claude with an API key from the Anthropic Console: completions as you type, edits from a sentence, "
        "answers about your code. A claude.ai subscription can't be used by programs like this one - Anthropic keeps "
        "its sign-in for its own apps - so a key it is.";
    y += md_inline(c, x, y, w, about, (int)strlen(about), face_regular, UI_SIZE, T->fg2, 0, 20) + 10;
    static const char link[] = "[Get an API key at console.anthropic.com](https://console.anthropic.com/settings/keys)";
    y += md_inline(c, x, y, w, link, (int)strlen(link), face_regular, UI_SIZE, T->fg, 0, 20) + 14;
    if (ai_signed_in()) {
        char hint[64];
        claude_key_hint(ai_config(), hint, sizeof(hint));
        char line[120];
        ksnprintf(line, sizeof(line), "The key: %s", hint);
        ui_text(c, x, y + 4, GFX_RGB(T->fg), line, w);
        y += 18;
    }
    code_caps(c, x, y + 10, GFX_RGB(T->fg3), ai_signed_in() ? "A new key" : "API key");
    y += 18;
    ch.key.secret      = 1;
    ch.key.placeholder = "sk-ant-...";
    const rect_t fr    = rect_make(x, y, w, 28);
    field_draw(&ch.key, c, fr, C->focus == F_CHAT);
    hit_add(fr, H_CHAT_KEY, 0, 0, CURSOR_TEXT);
    y += 40;
    const char *labels[3] = { "Save", "Test", ai_signed_in() ? "Sign Out" : NULL };
    int         bx        = x;
    for (int k = 0; k < 3 && labels[k] != NULL; k++) {
        const int    bw = code_text_w(labels[k]) + 28;
        const rect_t b  = rect_make(bx, y, bw, 28);
        code_button(c, b, labels[k], k == 0, hit_hover(H_CHAT_KEY, k + 1, 0));
        hit_add(b, H_CHAT_KEY, k + 1, 0, CURSOR_ARROW);
        bx += bw + 8;
    }
    y += 40;
    if (ch.test_result[0] != '\0') {
        icon(c, ch.testing ? IC_SYNC : ch.test_ok ? IC_PASS : IC_ERROR, x + 8, y + 9, 16,
             GFX_RGB(ch.testing ? T->fg2 : ch.test_ok ? T->ok : T->error));
        md_inline(c, x + 22, y - 2, w - 22, ch.test_result, (int)strlen(ch.test_result), face_regular, UI_SIZE, T->fg, 0, 20);
        y += 30;
    }
    static const char where[] = "The key is kept in ~/.config/claude, shared with the shell's `claude` command; the models are chosen "
                                "in Settings (Haiku is the fastest for completions).";
    md_inline(c, x, y, w, where, (int)strlen(where), face_regular, 12, T->fg2, 0, 18);
    if (ai_signed_in()) {
        const rect_t back = rect_make(x, r.y + r.h - 46, w, 30);
        code_button(c, back, "Back to the conversation", 0, hit_hover(H_CHAT_KEY, 9, 0));
        hit_add(back, H_CHAT_KEY, 9, 0, CURSOR_ARROW);
    }
}

static void draw_empty(canvas_t *c, rect_t r)
{
    const int x = r.x + PAD;
    int       y = r.y + 40;
    icon(c, IC_SPARKLE, x + 10, y - 5, 20, GFX_RGB(UI_FACET2));
    text_draw(c, face_bold, 15, x + 28, y, GFX_RGB(T->fg), "Ask Claude");
    y += 30;
    static const char *const tips[] = {
        "about the file in front: it goes with the question",
        "with a selection: explain it, or write tests for it",
        "@file.c to bring another file in",
        "Ctrl+K in the editor to edit in place",
    };
    for (int i = 0; i < 4; i++) {
        gfx_diamond_stroke(c, x + 10, y + i * 24 - 4, 3, GFX_RGB(UI_FACET2));
        text_draw_ex(c, face_regular, 12, x + 28, y + i * 24, GFX_RGB(T->fg2), tips[i], 0, r.w - 2 * PAD - 28);
    }
}

void chat_draw(canvas_t *c, rect_t r)
{
    ch.r = r;
    gfx_fill(c, r.x, r.y, r.w, r.h, GFX_RGB(T->bar));
    gfx_fill(c, r.x, r.y, 1, r.h, GFX_RGB(T->border));
    hit_add(r, H_CHAT_BODY, -1, 0, CURSOR_ARROW);
    /* the head: Claude's spark and name, then its actions */
    gfx_fill(c, r.x + 1, r.y + HEAD_H - 1, r.w - 1, 1, GFX_RGB(T->border));
    gfx_fill(c, r.x + 1, r.y, r.w - 1, 2, GFX_RGB(UI_FACET2));
    icon(c, IC_SPARKLE, r.x + 22, r.y + HEAD_H / 2, 16, GFX_RGB(UI_FACET2));
    const int nw = text_draw(c, face_bold, UI_SIZE, r.x + 36, ui_baseline(r.y, HEAD_H) - 1, GFX_RGB(T->fg), "Claude");
    if (ai_signed_in()) {
        text_draw_ex(c, face_regular, 12, r.x + 44 + nw, ui_baseline(r.y, HEAD_H) - 1, GFX_RGB(T->fg3), ai_config()->model, 0,
                     r.w - nw - 60 - 4 * 26);
    }
    int ax = r.x + r.w - 32;
    const struct {
        uint32_t ic;
        int      id;
    } acts[] = { { IC_CLOSE, 1 }, { IC_HISTORY, 2 }, { IC_ADD, 3 }, { IC_ACCOUNT, 4 } };
    for (int k = 0; k < 4; k++) {
        const rect_t b  = rect_make(ax, r.y + 6, 24, 24);
        const int    hv = hit_hover(H_CHAT_ACTION, acts[k].id, 0);
        if (hv) {
            gfx_chamfer(c, b.x, b.y, b.w, b.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->hover));
        }
        icon(c, acts[k].ic, b.x + 12, b.y + 12, 16, GFX_RGB(hv ? T->fg : T->fg3));
        hit_add(b, H_CHAT_ACTION, acts[k].id, 0, CURSOR_ARROW);
        ax -= 26;
    }
    const rect_t below = rect_make(r.x, r.y + HEAD_H, r.w, r.h - HEAD_H);
    if (ch.key.s == NULL) {
        field_init(&ch.key, 250);
    }
    if (!ai_signed_in() || ch.show_signin) {
        draw_signin(c, below);
        return;
    }
    /* the input at the bottom: chips, the field, the model */
    if (ch.in.s == NULL) {
        field_init(&ch.in, 4000);
        ch.in.multi = 1;
        ch.with_file = 1;
    }
    ch.in.placeholder = job != NULL ? "Claude is answering..." : "Ask Claude; @ adds a file, Enter sends";
    const int iw = r.w - 2 * PAD;
    const int fh = field_height(&ch.in, iw - 40, 8) + 10;
    const int input_h = 22 + fh + 30;
    const int iy = r.y + r.h - input_h - 8;
    /* chips: the file, the selection */
    int    cx = r.x + PAD;
    view_t *v = code_view();
    if (v != NULL && v->kind == VIEW_TEXT) {
        char chip[80];
        ksnprintf(chip, sizeof(chip), "%s", v->doc->name);
        const int cw = text_width(face_regular, 12, chip) + 34;
        const rect_t b = rect_make(cx, iy, cw, 20);
        gfx_chamfer(c, b.x, b.y, b.w, b.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(ch.with_file ? T->tab_active : T->bar));
        gfx_chamfer_stroke(c, b.x, b.y, b.w, b.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(ch.with_file ? UI_FACET2 : T->border));
        if (ch.with_file) {
            gfx_diamond(c, b.x + 11, b.y + 10, 3, GFX_RGB(UI_FACET2));
        } else {
            gfx_diamond_stroke(c, b.x + 11, b.y + 10, 3, GFX_RGB(T->fg3));
        }
        text_draw(c, face_regular, 12, b.x + 22, b.y + 14, GFX_RGB(ch.with_file ? T->fg : T->fg3), chip);
        hit_add(b, H_CHAT_CHIP, 0, 0, CURSOR_ARROW);
        cx += cw + 6;
        const sel_t *p = &v->sel[v->primary];
        if (p->a != p->h) {
            const int l0 = buf_line_of(&v->doc->b, sel_min(p)), l1 = buf_line_of(&v->doc->b, sel_max(p));
            ksnprintf(chip, sizeof(chip), "selection: lines %d-%d", l0 + 1, l1 + 1);
            const int sw = text_width(face_regular, 12, chip) + 16;
            gfx_chamfer(c, cx, iy, sw, 20, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->tab_active));
            text_draw(c, face_regular, 12, cx + 8, iy + 14, GFX_RGB(T->fg), chip);
            cx += sw + 6;
        }
    }
    const rect_t fr = rect_make(r.x + PAD, iy + 26, iw, fh);
    ch.input_r      = fr;
    field_draw(&ch.in, c, fr, C->focus == F_CHAT);
    hit_add(fr, H_CHAT_INPUT, 0, 0, CURSOR_TEXT);
    /* send, or stop */
    /* the diamond that sends: filled once there is something to send */
    const rect_t sb = rect_make(fr.x + fr.w - 30, fr.y + fr.h - 28, 24, 24);
    const int    shv = hit_hover(H_CHAT_SEND, 0, 0);
    if (job != NULL) {
        gfx_chamfer(c, sb.x + 6, sb.y + 6, 12, 12, 2, CORNERS_ALL, GFX_RGB(T->error));
    } else if (ch.in.n > 0) {
        gfx_diamond(c, sb.x + 12, sb.y + 12, shv ? 9 : 8, GFX_RGB(UI_FACET2));
    } else {
        gfx_diamond_stroke(c, sb.x + 12, sb.y + 12, 8, GFX_RGB(shv ? T->fg2 : T->fg3));
    }
    hit_add(sb, H_CHAT_SEND, 0, 0, CURSOR_ARROW);
    /* the model */
    const char  *model = ai_config()->model;
    const int    mw    = text_width(face_regular, 12, model) + 30;
    const rect_t mb    = rect_make(r.x + PAD, fr.y + fr.h + 5, mw, 22);
    if (hit_hover(H_CHAT_MODEL, 0, 0)) {
        gfx_chamfer(c, mb.x, mb.y, mb.w, mb.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(T->hover));
    }
    text_draw(c, face_regular, 12, mb.x + 6, mb.y + 15, GFX_RGB(T->fg2), model);
    icon(c, IC_CHEVRON_D, mb.x + mw - 12, mb.y + 11, 14, GFX_RGB(T->fg2));
    hit_add(mb, H_CHAT_MODEL, 0, 0, CURSOR_ARROW);
    text_draw_right(c, face_regular, 11, r.x + r.w - PAD, fr.y + fr.h + 20, GFX_RGB(T->fg3), "Shift+Enter: new line");
    /* the conversation */
    ch.body         = rect_make(r.x, r.y + HEAD_H, r.w, iy - 8 - (r.y + HEAD_H));
    canvas_t bc     = *c;
    bc.clip         = rect_intersect(c->clip, rect_make(c->ox + ch.body.x, c->oy + ch.body.y, ch.body.w, ch.body.h));
    const int  mwid = r.w - 2 * PAD;
    if (ch.n == 0) {
        draw_empty(&bc, ch.body);
    }
    int total = 8;
    for (int i = 0; i < ch.n; i++) {
        total += msg_height(&ch.m[i], mwid, i) + 10;
    }
    ch.total_h      = total;
    const int max_s = total - ch.body.h > 0 ? total - ch.body.h : 0;
    if (ch.follow || ch.scroll > max_s) {
        ch.scroll = max_s;
    }
    nlinks = 0;
    int y  = ch.body.y + 8 - ch.scroll;
    for (int i = 0; i < ch.n; i++) {
        msg_t    *m = &ch.m[i];
        const int h = msg_height(m, mwid, i);
        if (y + h >= ch.body.y && y <= ch.body.y + ch.body.h) {
            const int x = r.x + PAD;
            if (m->error) {
                gfx_chamfer(&bc, x - 8, y, mwid + 16, h - 4, FACET_CARD, CORNERS_ALL, gfx_rgba(T->error, 36));
                gfx_fill(&bc, x - 8, y + FACET_CARD, 2, h - 4 - 2 * FACET_CARD, GFX_RGB(T->error));
                gfx_diamond(&bc, x + 8, y + 14, 5, GFX_RGB(T->error));
                text_draw(&bc, face_bold, UI_SIZE, x + 22, y + 19, GFX_RGB(T->fg), "Claude could not answer");
                md(&bc, x + 22, y + 30, mwid - 30, m->text != NULL ? m->text : "", 0, i);
            } else if (m->role == CLAUDE_USER) {
                /* the person's turn: an ink-3 card */
                gfx_chamfer(&bc, x - 8, y, mwid + 16, h - 4, FACET_CARD, CORNER_TL | CORNER_BR, GFX_RGB(T->hover));
                code_caps(&bc, x, y + 17, GFX_RGB(T->fg3), "You");
                const char *t = m->text != NULL ? m->text : "";
                md_inline(&bc, x, y + 26, mwid, t, (int)strlen(t), face_regular, UI_SIZE, T->fg, 0, 20);
                if (m->note[0] != '\0') {
                    char note[140];
                    ksnprintf(note, sizeof(note), "with %s", m->note);
                    text_draw_ex(&bc, face_regular, 11, x, y + h - 14, GFX_RGB(T->fg3), note, 0, mwid);
                }
            } else {
                icon(&bc, IC_SPARKLE, x + 7, y + 11, 14, GFX_RGB(UI_FACET2));
                code_caps(&bc, x + 20, y + 16, GFX_RGB(UI_FACET2), "Claude");
                const char *t = m->text != NULL ? m->text : "";
                if (i == job_msg && t[0] == '\0') {
                    /* thinking: three dots that move */
                    const int k = (int)((code_now() / 300) % 3);
                    for (int d = 0; d < 3; d++) {
                        gfx_diamond(&bc, x + 8 + d * 12, y + 40, 4, gfx_rgba(UI_FACET2, d == k ? 255 : 80));
                    }
                    code_redraw();
                } else {
                    md(&bc, x, y + 28, mwid, t, 0, i);
                    if (i == job_msg) {
                        code_redraw();
                    }
                }
            }

        }
        y += h + 10;
    }
    if (total > ch.body.h) {
        ui_scrollbar(c, rect_make(r.x + r.w - 8, ch.body.y, 6, ch.body.h), total, ch.body.h, ch.scroll);
    }
    /* @: the files that match, over the input */
    if (ch.at_open && ch.at_n > 0) {
        const int    rh = 22;
        const rect_t pr = rect_make(fr.x, fr.y - ch.at_n * rh - 8, fr.w, ch.at_n * rh + 6);
        code_widget_box(c, pr);
        for (int k = 0; k < ch.at_n; k++) {
            const rect_t rr = rect_make(pr.x + 3, pr.y + 3 + k * rh, pr.w - 6, rh);
            if (k == ch.at_sel) {
                gfx_fill(c, rr.x, rr.y, rr.w, rr.h, GFX_RGB(T->select));
                gfx_fill(c, rr.x, rr.y, 3, rr.h, GFX_RGB(UI_FACET2));
            }
            uint32_t col;
            icon(c, code_file_icon(base_name(ch.at_items[k]), &col), rr.x + 12, rr.y + 11, 16, GFX_RGB(col));
            char rel[VFS_PATH_MAX];
            code_display_path(ch.at_items[k], rel, sizeof(rel));
            text_draw_ex(c, face_regular, UI_SIZE, rr.x + 26, ui_baseline(rr.y, rr.h), GFX_RGB(k == ch.at_sel ? T->select_fg : T->fg),
                         rel, 0, rr.w - 34);
            hit_add(rr, H_CHAT_MENTION, k, 0, CURSOR_ARROW);
        }
    }
}

/* -- @ mentions ------------------------------------------------------------------------------------------- */

static void at_update(void)
{
    ch.at_open = 0;
    ch.at_n    = 0;
    int i = ch.in.cur;
    while (i > 0 && ch.in.s[i - 1] != '@' && ch.in.s[i - 1] != ' ' && ch.in.s[i - 1] != '\n') {
        i--;
    }
    if (i == 0 || ch.in.s[i - 1] != '@') {
        return;
    }
    ch.at_start = i - 1;
    char pat[64];
    ksnprintf(pat, sizeof(pat), "%.*s", ch.in.cur - i < 63 ? ch.in.cur - i : 63, ch.in.s + i);
    char **paths;
    int    n;
    side_files(&paths, &n);
    int best[8], scores[8];
    for (int k = 0; k < n; k++) {
        const int sc = fuzzy_score(pat, base_name(paths[k]), NULL, NULL);
        if (sc <= 0) {
            continue;
        }
        int j = ch.at_n < 8 ? ch.at_n++ : 7;
        if (j == 7 && ch.at_n == 8 && sc <= scores[7]) {
            continue;
        }
        while (j > 0 && scores[j - 1] < sc) {
            best[j]   = best[j - 1];
            scores[j] = scores[j - 1];
            j--;
        }
        best[j]   = k;
        scores[j] = sc;
    }
    for (int k = 0; k < ch.at_n; k++) {
        ksnprintf(ch.at_items[k], sizeof(ch.at_items[k]), "%s", paths[best[k]]);
    }
    ch.at_sel  = 0;
    ch.at_open = ch.at_n > 0;
}

static void at_pick(int k)
{
    if (k < 0 || k >= ch.at_n) {
        return;
    }
    char rel[VFS_PATH_MAX], text[VFS_PATH_MAX + 4];
    code_display_path(ch.at_items[k], rel, sizeof(rel));
    ksnprintf(text, sizeof(text), "@%s ", rel);
    /* the @word replaced */
    ch.in.anchor = ch.at_start;
    gui_event_t e = { .type = GUI_KEY, .key = '\b', .mods = 0 };
    field_key(&ch.in, &e);
    for (const char *p = text; *p != '\0'; p++) {
        gui_event_t ke = { .type = GUI_KEY, .key = (uint16_t)(uint8_t)*p, .mods = 0 };
        field_key(&ch.in, &ke);
    }
    ch.at_open = 0;
}

/* -- keys and the mouse -------------------------------------------------------------------------------------- */

void chat_show(int on)
{
    C->chat_open = on;
    if (on) {
        code_focus(F_CHAT);
        if (ch.path[0] == '\0') {
            chat_folder_changed();
        }
    } else if (C->focus == F_CHAT) {
        code_focus(F_EDITOR);
    }
    code_redraw();
}

int chat_key(const gui_event_t *e)
{
    if (!ai_signed_in() || ch.show_signin) {
        if (e->key == '\n') {
            save_key();
            return 1;
        }
        if (e->key == 0x1B) {
            if (ai_signed_in()) {
                ch.show_signin = 0;
                return 1;
            }
            return 0;
        }
        return field_key(&ch.key, e);
    }
    if (ch.at_open) {
        if (e->key == KEY_DOWN || e->key == KEY_UP) {
            ch.at_sel = (ch.at_sel + (e->key == KEY_DOWN ? 1 : ch.at_n - 1)) % ch.at_n;
            return 1;
        }
        if (e->key == '\t' || (e->key == '\n' && !(e->mods & MOD_SHIFT))) {
            at_pick(ch.at_sel);
            return 1;
        }
        if (e->key == 0x1B) {
            ch.at_open = 0;
            return 1;
        }
    }
    if (e->key == 0x1B) {
        if (job != NULL) {
            stop();
            return 1;
        }
        return 0;
    }
    if (e->key == '\n' && !(e->mods & MOD_SHIFT)) {
        if (job == NULL && ch.in.n > 0) {
            char *words = sdup(ch.in.s);
            field_set(&ch.in, "");
            if (words != NULL) {
                send(words, ch.with_file, 1);
                kfree(words);
            }
        }
        return 1;
    }
    if (e->key == KEY_PGUP || e->key == KEY_PGDN) {
        chat_wheel(e->key == KEY_PGUP ? -8 : 8);
        return 1;
    }
    const int took = field_key(&ch.in, e);
    if (took) {
        at_update();
    }
    return took;
}

static void model_picked(void *ctx, int id)
{
    (void)ctx;
    static const char *const ids[] = { "claude-opus-5-5", "claude-sonnet-5-5", "claude-haiku-4-5", "claude-fable-5-1" };
    if (id >= 0 && id < 4) {
        ksnprintf(ai_config()->model, sizeof(ai_config()->model), "%s", ids[id]);
        ai_config_saved();
    }
}

void chat_mouse(const gui_event_t *e, int id, int a, int b)
{
    if (e->type != GUI_MOUSE_DOWN) {
        return;
    }
    code_focus(F_CHAT);
    switch (id) {
    case H_CHAT_ACTION:
        switch (a) {
        case 1: chat_show(0); break;
        case 2: history(); break;
        case 3: chat_new(); break;
        case 4: ch.show_signin = !ch.show_signin; break;
        default: break;
        }
        break;
    case H_CHAT_SEND:
        if (job != NULL) {
            stop();
        } else {
            gui_event_t ke = { .type = GUI_KEY, .key = '\n', .mods = 0 };
            chat_key(&ke);
        }
        break;
    case H_CHAT_INPUT:
        field_click(&ch.in, ch.input_r, e->x, e->y, (input_modifiers() & MOD_SHIFT) != 0);
        break;
    case H_CHAT_CHIP: ch.with_file = !ch.with_file; break;
    case H_CHAT_MODEL: {
        static const menu_item_t items[] = {
            { "claude-opus-5-5", 0, 0 }, { "claude-sonnet-5-5", 1, 0 }, { "claude-haiku-4-5", 2, 0 }, { "claude-fable-5-1", 3, 0 },
        };
        menu_open(C->w->frame.x + e->x, C->w->frame.y + TITLE_H + e->y, items, 4, model_picked, NULL);
        break;
    }
    case H_CHAT_CODE: {
        if (a < 0 || a >= ch.n || ch.m[a].text == NULL) {
            break;
        }
        const char *code;
        size_t      len;
        char        lang[24];
        if (!md_code_block(ch.m[a].text, strlen(ch.m[a].text), b / 3, &code, &len, lang, sizeof(lang))) {
            break;
        }
        switch (b % 3) {
        case 0: {
            clipboard_set(code, len);
            int lines = len > 0 ? 1 : 0;
            for (size_t q = 0; q < len; q++) {
                lines += code[q] == '\n';
            }
            code_toast(SEV_INFO, "Copied %d line%s of %s", lines, lines == 1 ? "" : "s", lang[0] != '\0' ? lang : "code");
            break;
        }
        case 1: ai_apply_code(code, len, 0); break;
        default: ai_apply_code(code, len, 1); break;
        }
        break;
    }
    case H_CHAT_LINK:
        if (a >= 0 && a < 32 && links[a][0] != '\0') {
            web_open_url(links[a]);
        }
        break;
    case H_CHAT_KEY:
        switch (a) {
        case 0: break;
        case 1: save_key(); break;
        case 2: test_key(); break;
        case 3: sign_out(); break;
        case 9: ch.show_signin = 0; break;
        default: break;
        }
        break;
    case H_CHAT_MENTION: at_pick(a); break;
    default: break;
    }
    (void)b;
}

void chat_wheel(int n)
{
    ch.scroll += n * 40;
    ch.scroll = ch.scroll < 0 ? 0 : ch.scroll;
    ch.follow = ch.scroll >= ch.total_h - ch.body.h - 4;
}

void chat_tick(void)
{
    if (test_job != NULL && test_job->job.done) {
        cjob_t *j  = test_job;
        test_job   = NULL;
        ch.testing = 0;
        if (j->result == 0) {
            ch.test_ok = 1;
            ksnprintf(ch.test_result, sizeof(ch.test_result), "Connected: %s answered \"%s\". Save to use the key.",
                      j->model[0] != '\0' ? j->model : j->cfg.model, j->out != NULL ? j->out : "");
        } else {
            ch.test_ok = 0;
            ksnprintf(ch.test_result, sizeof(ch.test_result), "%s%s", j->status == 401 ? "The key was refused: " : "",
                      j->error);
        }
        job_release(&j->job);
        code_redraw();
    }
    if (job == NULL) {
        return;
    }
    if (job->updated && job_msg >= 0 && job_msg < ch.n) {
        sched_preempt_disable();
        job->updated  = 0;
        char *copy    = job->out != NULL ? sdup(job->out) : NULL;
        sched_preempt_enable();
        if (copy != NULL) {
            kfree(ch.m[job_msg].text);
            ch.m[job_msg].text = copy;
            ch.m[job_msg].h    = -1;
        }
        code_redraw();
    }
    if (!job->job.done) {
        return;
    }
    cjob_t *j = job;
    job       = NULL;
    if (job_msg >= 0 && job_msg < ch.n) {
        msg_t *m = &ch.m[job_msg];
        if (j->out != NULL) {
            kfree(m->text);
            m->text = sdup(j->out);
        }
        m->content       = j->reply_content;
        j->reply_content = NULL;
        m->h             = -1;
        if (j->result != 0 && !(j->job.cancel && j->n > 0)) {
            /* nothing came: the message is an error, not a turn */
            char err[260];
            if (j->status == 401) {
                ksnprintf(err, sizeof(err), "The API key was refused: %s. Sign in again with the account button above.", j->error);
            } else if (j->status == 0) {
                ksnprintf(err, sizeof(err), "No answer: %s. Check the network, and try again.", j->error);
            } else if (j->status == 429) {
                ksnprintf(err, sizeof(err), "Rate limited: %s. Wait a moment and try again.", j->error);
            } else if (j->status >= 200 && j->status < 300) {
                ksnprintf(err, sizeof(err), "The reply stopped short: %s. Ask again for the rest.", j->error);
            } else {
                ksnprintf(err, sizeof(err), "%s (HTTP %d)", j->error, j->status);
            }
            if (m->text != NULL && m->text[0] != '\0') {
                /* part of an answer came before the network went: kept, the error after it */
                msg_t *em = msg_add(CLAUDE_ASSISTANT, err);
                em->error = 1;
            } else {
                kfree(m->text);
                m->text  = sdup(err);
                m->error = 1;
            }
        } else if (j->job.cancel) {
            const size_t n  = m->text != NULL ? strlen(m->text) : 0;
            char        *t  = kmalloc(n + 32);
            if (t != NULL) {
                ksnprintf(t, n + 32, "%s\n\n*(stopped)*", m->text != NULL ? m->text : "");
                kfree(m->text);
                m->text = t;
            }
        }
    }
    job_msg = -1;
    job_release(&j->job);
    save_chat();
    code_redraw();
}
