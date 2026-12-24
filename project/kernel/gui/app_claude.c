/* Claude: conversations with Claude, over Anthropic's API (kernel/net/claude.c).
 *
 * The window is a drawer of chats down the left - newest first, by day,
 * with a search over their titles and words; the button at the top left of
 * the conversation (or Ctrl+B) shows and hides it - and the chat that is
 * open, laid out in Facet (DESIGN.md 6): one column, Claude's turns unboxed
 * under a small facet-2 spark (eight thin diamonds, nyrf's own mark for
 * Claude), laid out from their Markdown (markdown.c); the person's turns in
 * ink-3 chamfered cards on the left with a 2 px accent bar; what Claude
 * thought, when the reply kept it, as a quiet block that opens on a click;
 * and the composer docked at the bottom, a Facet field with the model and
 * effort as chips and a diamond to send. Enter sends, Shift+Enter starts a
 * new line; files are
 * attached with +, a text file as text in the message, a picture as an
 * image block. An answer streams in as it is written, and Esc or the square
 * stops it. Each answer can be copied, the last regenerated, the last
 * message edited and sent again; each chat has its own model, effort and
 * instructions (a system prompt), and says how many tokens it holds.
 *
 * A chat is a file in ~/.config/claude/chats, one JSON object a line: the
 * first says what the chat is, each next one a turn. A turn of Claude's
 * keeps the content blocks its reply came with, thinking and its signature
 * among them, so the next request sends them back byte for byte, as the
 * API asks. The history is only ever added to at its end: regenerating
 * drops the last answer and asks again, editing drops the last message and
 * what came after - nothing in the middle is rewritten, so every thinking
 * block stays valid.
 *
 * The network waits on a task of its own (one per answer): it copies the
 * turns it is given, streams the text into a buffer of its own, and hands
 * the reply back; the window takes what has come every tick. Closing the
 * window while an answer streams lets the task finish alone. */

#include "markdown.h"
#include "widgets.h"

#include <kernel/claude.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/json.h>
#include <kernel/net.h>
#include <kernel/nysh.h>
#include <kernel/png.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>

surface_t *jpeg_decode(const uint8_t *data, size_t len, const char **why);

#define CHATS_DIR   CLAUDE_DIR "/chats"
#define SIDEBAR_W   260
#define HEAD_H      52
#define COL_MAX     740
#define ROW_H       32
#define SECTION_H   30
#define MSG_GAP     20
#define ACTIONS_H   32
#define ENTRIES_MAX 256
#define ATT_MAX     8
#define TURN_HEAD   28 /* the spark and the name over each of Claude's turns */
#define THINK_ROW   30 /* the line that opens what Claude thought */
#define IMAGE_MAX   (3750u * 1024) /* the API's 5 MB, in base64 */
#define TEXT_MAX    (384u * 1024)

static const struct {
    const char *id, *name, *about;
} models[] = {
    { "claude-opus-5-5", "Opus 5.5", "the best for most work" },
    { "claude-sonnet-5-5", "Sonnet 5.5", "fast and capable" },
    { "claude-haiku-4-5", "Haiku 4.5", "the quickest" },
    { "claude-fable-5-1", "Fable 5.1", "for the hardest problems" },
};
#define MODELS 4

static const struct {
    const char *id, *name;
} efforts[] = { { "", "Default effort" }, { "low", "Low effort" }, { "medium", "Medium effort" },
                { "high", "High effort" }, { "xhigh", "Extra high effort" }, { "max", "Max effort" } };
#define EFFORTS 6

/* -- the model of a chat ---------------------------------------------------------------------------- */

typedef struct {
    int      role; /* CLAUDE_USER or CLAUDE_ASSISTANT */
    char    *text; /* what is shown: kmalloc'd */
    size_t   len;
    char    *content; /* the content blocks, a JSON array; NULL for plain text */
    char     files[192]; /* attachments' names, '/' between: no name has one */
    uint32_t tin, tout;
    char     model[48];
    char     stop[24];
    /* Laid out. */
    md_doc_t  *md;
    int        md_w, md_light;
    size_t     md_len;
    int        y, h, bw; /* where, how tall; a card's width */
    surface_t *thumb[ATT_MAX];
    /* What Claude thought, laid out once it is opened. */
    md_doc_t *think;
    int       think_open, think_w;
} msg_t;

typedef struct {
    char     id[40];
    char     title[96];
    uint64_t mtime;
} entry_t;

typedef struct {
    char     id[40]; /* empty: not saved yet */
    char     title[96];
    char     model[64];
    char     effort[12];
    char    *system;
    msg_t   *m;
    int      n, cap;
    uint64_t created;
    char     err[256]; /* why the last message has no answer */
    int      err_kind;
} chat_t;

enum { ERR_NONE, ERR_NET, ERR_KEY, ERR_RATE, ERR_BUSY, ERR_REFUSED, ERR_OTHER, ERR_STOPPED };

/* -- a request, on a task of its own ------------------------------------------------------------------- */

enum { JOB_REPLY, JOB_TEST };

typedef struct {
    volatile int    done, orphan, cancel;
    int             kind;
    claude_config_t cfg;
    char            model[64], effort[12];
    char           *system;
    claude_turn_t  *turns;
    char          **own; /* the strings the turns point at, ours */
    int             nturns, nown;
    char           *buf; /* the answer so far */
    volatile size_t n;
    size_t          cap;
    int             e, status;
    claude_reply_t  r;
    char            error[256];
} job_t;

/* -- the window ------------------------------------------------------------------------------------------ */

typedef struct {
    char       name[64];
    int        image;
    char      *data; /* the image as base64, or the text */
    size_t     len;
    char       media[16];
    surface_t *thumb;
} att_t;

enum { F_COMPOSER, F_SEARCH, F_RENAME, F_KEY, F_INSTR, F_NONE };
enum { V_CHAT, V_SIGNIN };
enum { O_NONE, O_INSTR, O_PICKER };

enum {
    H_NONE, H_NEW, H_SEARCH, H_ROW, H_ACCOUNT, H_INSTR, H_SEND, H_ATTACH, H_MODEL, H_EFFORT, H_ATT_X, H_COPY,
    H_REGEN, H_EDIT, H_RETRY, H_CHANGE_KEY, H_TEST, H_CONSOLE, H_BACK, H_OK, H_CANCEL, H_PICK, H_PLACE, H_UP,
    H_SIGNOUT, H_MD, H_DRAWER, H_THINK
};

typedef struct {
    claude_config_t cfg;
    int             signed_in;
    int             view;
    int             drawer; /* the chats shown at the left */
    chat_t          chat;
    entry_t        *ent;
    int             nent;
    int             sel_entry; /* in the list, or -1 */
    int             sb_scroll;
    textfield_t     input, search, rename, key, instr;
    int             focus;
    int             renaming; /* the entry, or -1 */
    int             overlay;
    /* Searching words, not just titles: every chat's text, read once. */
    char          **search_text;
    int             search_n;
    int             matches[ENTRIES_MAX];
    int             nmatch;
    /* The conversation's view. */
    int      scroll, total, stick;
    job_t   *job;
    int      streaming; /* the index of the message being written */
    uint64_t laid_ms;
    int      hover, hover_i, hover_msg;
    md_hit_t md_hover;
    int      copied_msg, copied_block;
    uint64_t copied_ms;
    /* What is being written. */
    att_t att[ATT_MAX];
    int   natt;
    int   editing; /* the message being edited, or -1 */
    char *edit_prefix; /* its attachments' blocks, kept */
    /* Signing in. */
    char status[200];
    int  status_bad;
    /* The file picker. */
    char         pick_dir[VFS_PATH_MAX];
    vfs_dirent_t pick[128];
    int          npick, pick_scroll;
    char         note[160];
    uint64_t     note_ms;
} cl_t;

static cl_t *A(const window_t *w)
{
    return (cl_t *)w->priv;
}

static uint64_t now_ms(void)
{
    return timer_now_ns() / 1000000;
}

static char *dup_n(const char *s, size_t n)
{
    char *p = kmalloc(n + 1);
    if (p != NULL) {
        memcpy(p, s, n);
        p[n] = '\0';
    }
    return p;
}

static char *dup_s(const char *s)
{
    return s != NULL ? dup_n(s, strlen(s)) : NULL;
}

static const char *model_name(const char *id)
{
    for (int i = 0; i < MODELS; i++) {
        if (strcmp(models[i].id, id) == 0) {
            return models[i].name;
        }
    }
    return id;
}

static const char *effort_name(const char *id)
{
    for (int i = 0; i < EFFORTS; i++) {
        if (strcmp(efforts[i].id, id) == 0) {
            return efforts[i].name;
        }
    }
    return id;
}

static int takes_effort(const char *model)
{
    return strncmp(model, "claude-haiku", 12) != 0;
}

/* 12345 as "12,345". */
static void thousands(char *out, size_t cap, uint64_t v)
{
    char d[24];
    int  n = ksnprintf(d, sizeof(d), "%lu", (unsigned long)v), o = 0;
    for (int i = 0; i < n && o + 2 < (int)cap; i++) {
        if (i > 0 && (n - i) % 3 == 0) {
            out[o++] = ',';
        }
        out[o++] = d[i];
    }
    out[o] = '\0';
}

/* -- base64 ----------------------------------------------------------------------------------------------- */

static char *base64(const uint8_t *p, size_t n, size_t *out_len)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const size_t      len = (n + 2) / 3 * 4;
    char             *o   = kmalloc(len + 1);
    if (o == NULL) {
        return NULL;
    }
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        o[k++]           = t[v >> 18 & 63];
        o[k++]           = t[v >> 12 & 63];
        o[k++]           = i + 1 < n ? t[v >> 6 & 63] : '=';
        o[k++]           = i + 2 < n ? t[v & 63] : '=';
    }
    o[k]     = '\0';
    *out_len = k;
    return o;
}

/* -- chats on disk ---------------------------------------------------------------------------------------- */

static void chat_path(char *out, size_t cap, const char *id)
{
    ksnprintf(out, cap, "%s/%s.jsonl", CHATS_DIR, id);
}

static void msg_free(msg_t *m)
{
    kfree(m->text);
    kfree(m->content);
    md_free(m->md);
    md_free(m->think);
    for (int i = 0; i < ATT_MAX; i++) {
        surface_free(m->thumb[i]);
    }
    memset(m, 0, sizeof(*m));
}

static void chat_clear(chat_t *c)
{
    for (int i = 0; i < c->n; i++) {
        msg_free(&c->m[i]);
    }
    kfree(c->m);
    kfree(c->system);
    memset(c, 0, sizeof(*c));
}

static msg_t *chat_add(chat_t *c)
{
    if (c->n == c->cap) {
        const int cap = c->cap > 0 ? c->cap * 2 : 16;
        msg_t    *m   = kzalloc(sizeof(msg_t) * (size_t)cap);
        if (m == NULL) {
            return NULL;
        }
        if (c->m != NULL) {
            memcpy(m, c->m, sizeof(msg_t) * (size_t)c->n);
            kfree(c->m);
        }
        c->m   = m;
        c->cap = cap;
    }
    msg_t *m = &c->m[c->n++];
    memset(m, 0, sizeof(*m));
    return m;
}

/* The first line: what the chat is. */
static void header_line(const chat_t *c, claude_buf_t *b)
{
    char num[24];
    claude_buf_str(b, "{\"title\":");
    claude_buf_json(b, c->title, strlen(c->title));
    claude_buf_str(b, ",\"model\":");
    claude_buf_json(b, c->model, strlen(c->model));
    claude_buf_str(b, ",\"effort\":");
    claude_buf_json(b, c->effort, strlen(c->effort));
    if (c->system != NULL && c->system[0] != '\0') {
        claude_buf_str(b, ",\"system\":");
        claude_buf_json(b, c->system, strlen(c->system));
    }
    ksnprintf(num, sizeof(num), "%lu", (unsigned long)c->created);
    claude_buf_str(b, ",\"created\":");
    claude_buf_str(b, num);
    claude_buf_str(b, "}\n");
}

static void turn_line(const msg_t *m, claude_buf_t *b)
{
    char num[64];
    claude_buf_str(b, m->role == CLAUDE_USER ? "{\"role\":\"user\",\"text\":" : "{\"role\":\"assistant\",\"text\":");
    claude_buf_json(b, m->text != NULL ? m->text : "", m->len);
    if (m->files[0] != '\0') {
        claude_buf_str(b, ",\"files\":");
        claude_buf_json(b, m->files, strlen(m->files));
    }
    if (m->role == CLAUDE_ASSISTANT) {
        claude_buf_str(b, ",\"model\":");
        claude_buf_json(b, m->model, strlen(m->model));
        claude_buf_str(b, ",\"stop\":");
        claude_buf_json(b, m->stop, strlen(m->stop));
        ksnprintf(num, sizeof(num), ",\"in\":%u,\"out\":%u", m->tin, m->tout);
        claude_buf_str(b, num);
    }
    if (m->content != NULL && m->content[0] == '[') {
        claude_buf_str(b, ",\"content\":");
        claude_buf_str(b, m->content);
    }
    claude_buf_str(b, "}\n");
}

static int write_out(const char *path, claude_buf_t *b, int append)
{
    if (b->oom || b->p == NULL) {
        claude_buf_free(b);
        return -1;
    }
    vfs_mkdir_p(CHATS_DIR, NULL);
    const int e = vfs_write_file(path, NULL, b->p, b->n, append);
    claude_buf_free(b);
    return e;
}

/* The whole file again: a new title, instructions, or a tail let go. */
static void chat_save(chat_t *c)
{
    if (c->id[0] == '\0') {
        return;
    }
    claude_buf_t b = { 0 };
    header_line(c, &b);
    for (int i = 0; i < c->n; i++) {
        turn_line(&c->m[i], &b);
    }
    char path[VFS_PATH_MAX];
    chat_path(path, sizeof(path), c->id);
    write_out(path, &b, 0);
}

/* One more turn, at the end: the file grows, nothing before it is touched. */
static void chat_append(chat_t *c, const msg_t *m)
{
    char path[VFS_PATH_MAX];
    chat_path(path, sizeof(path), c->id);
    vfs_node_t *n;
    if (vfs_lookup(path, NULL, &n) != VFS_OK) {
        chat_save(c);
        return;
    }
    claude_buf_t b = { 0 };
    turn_line(m, &b);
    write_out(path, &b, 1);
}

static char *json_dup_str(json_t doc, const char *key, size_t *len)
{
    json_t v;
    if (!json_get(doc, key, &v)) {
        return NULL;
    }
    char *s = kmalloc(v.n + 8);
    if (s == NULL || !json_str(v, s, v.n + 8)) {
        kfree(s);
        return NULL;
    }
    if (len != NULL) {
        *len = strlen(s);
    }
    return s;
}

static void json_copy(json_t doc, const char *key, char *out, size_t cap)
{
    json_t v;
    out[0] = '\0';
    if (json_get(doc, key, &v)) {
        json_str(v, out, cap);
    }
}

static uint32_t json_u32(json_t doc, const char *key)
{
    json_t  v;
    int64_t x;
    return json_get(doc, key, &v) && json_num100(v, &x) && x > 0 ? (uint32_t)(x / 100) : 0;
}

static int chat_load(chat_t *c, const char *id)
{
    char path[VFS_PATH_MAX];
    chat_path(path, sizeof(path), id);
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        return 0;
    }
    chat_clear(c);
    ksnprintf(c->id, sizeof(c->id), "%s", id);
    int first = 1;
    for (char *line = data; line < data + len;) {
        char *end = line;
        while (end < data + len && *end != '\n') {
            end++;
        }
        const json_t doc = json_doc(line, (size_t)(end - line));
        if (end > line && first) {
            json_copy(doc, "title", c->title, sizeof(c->title));
            json_copy(doc, "model", c->model, sizeof(c->model));
            json_copy(doc, "effort", c->effort, sizeof(c->effort));
            c->system  = json_dup_str(doc, "system", NULL);
            c->created = json_u32(doc, "created");
            first      = 0;
        } else if (end > line) {
            char role[16];
            json_copy(doc, "role", role, sizeof(role));
            msg_t *m = chat_add(c);
            if (m == NULL) {
                break;
            }
            m->role = strcmp(role, "assistant") == 0 ? CLAUDE_ASSISTANT : CLAUDE_USER;
            m->text = json_dup_str(doc, "text", &m->len);
            if (m->text == NULL) {
                m->text = dup_s("");
            }
            json_copy(doc, "files", m->files, sizeof(m->files));
            json_copy(doc, "model", m->model, sizeof(m->model));
            json_copy(doc, "stop", m->stop, sizeof(m->stop));
            m->tin  = json_u32(doc, "in");
            m->tout = json_u32(doc, "out");
            json_t v;
            if (json_get(doc, "content", &v) && v.n > 1 && v.p[0] == '[') {
                m->content = dup_n(v.p, v.n);
            }
        }
        line = end + 1;
    }
    kfree(data);
    if (c->model[0] == '\0') {
        ksnprintf(c->model, sizeof(c->model), "%s", CLAUDE_MODEL);
    }
    return 1;
}

static int entry_cmp(const entry_t *a, const entry_t *b)
{
    return a->mtime > b->mtime ? -1 : a->mtime < b->mtime ? 1 : strcmp(b->id, a->id);
}

/* The list down the side: every chat's id, title and time, newest first. */
static void list_chats(cl_t *a)
{
    vfs_node_t  *dir;
    vfs_dirent_t e;
    a->nent = 0;
    if (vfs_lookup(CHATS_DIR, NULL, &dir) != VFS_OK || dir->type != VFS_DIR) {
        return;
    }
    static char head[2048];
    for (uint64_t i = 0; a->nent < ENTRIES_MAX && vfs_readdir(dir, i, &e) > 0; i++) {
        const size_t nl = strlen(e.name);
        if (e.type != VFS_FILE || nl < 7 || strcmp(e.name + nl - 6, ".jsonl") != 0) {
            continue;
        }
        entry_t *t = &a->ent[a->nent];
        ksnprintf(t->id, sizeof(t->id), "%.*s", (int)(nl - 6), e.name);
        t->mtime = e.mtime;
        /* The title is the first key of the first line: a little is enough. */
        char path[VFS_PATH_MAX];
        chat_path(path, sizeof(path), t->id);
        vfs_node_t *f;
        int64_t     got = 0;
        if (vfs_lookup(path, NULL, &f) == VFS_OK) {
            got = vfs_read(f, 0, head, sizeof(head) - 1);
        }
        head[got > 0 ? got : 0] = '\0';
        char *nl2               = strchr(head, '\n');
        const json_t doc        = json_doc(head, nl2 != NULL ? (size_t)(nl2 - head) : strlen(head));
        json_copy(doc, "title", t->title, sizeof(t->title));
        if (t->title[0] == '\0') {
            ksnprintf(t->title, sizeof(t->title), "Untitled");
        }
        a->nent++;
    }
    for (int i = 1; i < a->nent; i++) {
        entry_t k = a->ent[i];
        int     j = i - 1;
        while (j >= 0 && entry_cmp(&a->ent[j], &k) > 0) {
            a->ent[j + 1] = a->ent[j];
            j--;
        }
        a->ent[j + 1] = k;
    }
    a->sel_entry = -1;
    for (int i = 0; i < a->nent; i++) {
        if (strcmp(a->ent[i].id, a->chat.id) == 0) {
            a->sel_entry = i;
        }
    }
}

/* A title from the first message: its first line, cut at a word. */
static void title_from(char *out, size_t cap, const char *s, const char *files)
{
    while (*s == ' ' || *s == '\n') {
        s++;
    }
    size_t n = 0;
    while (s[n] != '\0' && s[n] != '\n' && n < 60) {
        n++;
    }
    if (s[n] != '\0' && s[n] != '\n') {
        size_t k = n;
        while (k > 20 && s[k] != ' ') {
            k--;
        }
        n = k > 20 ? k : n;
    }
    if (n == 0 && files[0] != '\0') {
        const char *slash = strchr(files, '/');
        ksnprintf(out, cap, "%.*s", slash != NULL ? (int)(slash - files) : (int)strlen(files), files);
        return;
    }
    ksnprintf(out, cap, "%.*s%s", (int)n, s, s[n] != '\0' && s[n] != '\n' ? "\xE2\x80\xA6" : "");
    if (out[0] == '\0') {
        ksnprintf(out, cap, "New chat");
    }
}

/* -- searching -------------------------------------------------------------------------------------------- */

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int contains(const char *hay, const char *needle)
{
    if (needle[0] == '\0') {
        return 1;
    }
    for (; *hay != '\0'; hay++) {
        int k = 0;
        while (needle[k] != '\0' && lower((unsigned char)hay[k]) == lower((unsigned char)needle[k])) {
            k++;
        }
        if (needle[k] == '\0') {
            return 1;
        }
    }
    return 0;
}

static void search_free(cl_t *a)
{
    for (int i = 0; i < a->search_n; i++) {
        kfree(a->search_text[i]);
    }
    kfree(a->search_text);
    a->search_text = NULL;
    a->search_n    = 0;
}

static void search_run(cl_t *a)
{
    const char *q = tf_text(&a->search);
    if (a->search_text == NULL && q[0] != '\0') {
        /* The words of every chat, once, as long as the search is open. */
        a->search_text = kzalloc(sizeof(char *) * (size_t)(a->nent > 0 ? a->nent : 1));
        a->search_n    = a->search_text != NULL ? a->nent : 0;
        for (int i = 0; i < a->search_n; i++) {
            char path[VFS_PATH_MAX];
            chat_path(path, sizeof(path), a->ent[i].id);
            char    *data;
            uint64_t len;
            if (vfs_read_file(path, NULL, &data, &len) == VFS_OK) {
                a->search_text[i] = data;
            }
        }
    }
    a->nmatch = 0;
    for (int i = 0; i < a->nent; i++) {
        if (contains(a->ent[i].title, q) ||
            (i < a->search_n && a->search_text[i] != NULL && contains(a->search_text[i], q))) {
            a->matches[a->nmatch++] = i;
        }
    }
}

static int searching(const cl_t *a)
{
    return tf_text(&a->search)[0] != '\0';
}

/* -- the network ---------------------------------------------------------------------------------------- */

static int on_text(void *ctx, const char *text, size_t n)
{
    job_t *j = ctx;
    if (j->n + n + 1 > j->cap) {
        size_t cap = j->cap > 0 ? j->cap * 2 : 4096;
        while (cap < j->n + n + 1) {
            cap *= 2;
        }
        char *p = kmalloc(cap);
        if (p == NULL) {
            return 1;
        }
        /* Swapped with switching held off: the window copies from it. */
        sched_preempt_disable();
        if (j->buf != NULL) {
            memcpy(p, j->buf, j->n);
        }
        char *old = j->buf;
        j->buf    = p;
        j->cap    = cap;
        sched_preempt_enable();
        kfree(old);
    }
    memcpy(j->buf + j->n, text, n);
    sched_preempt_disable();
    j->n += n;
    sched_preempt_enable();
    return j->cancel;
}

static void job_free(job_t *j)
{
    for (int i = 0; i < j->nown; i++) {
        kfree(j->own[i]);
    }
    kfree(j->own);
    kfree(j->turns);
    kfree(j->system);
    kfree(j->buf);
    claude_reply_free(&j->r);
    kfree(j);
}

static void job_main(void *arg)
{
    job_t *j = arg;
    if (j->kind == JOB_TEST) {
        /* Whether the key opens the door: the list of models costs nothing. */
        char url[224], headers[400];
        ksnprintf(url, sizeof(url), "%s/v1/models?limit=1", j->cfg.base);
        ksnprintf(headers, sizeof(headers), "x-api-key: %s\r\nanthropic-version: 2023-06-01\r\n", j->cfg.key);
        const http_req_t q = { .method = "GET", .url = url, .headers = headers, .max = 64 * 1024, .timeout_ms = 15000 };
        http_response_t  r;
        j->e      = http_send(&q, &r);
        j->status = r.status;
        if (j->e != 0) {
            ksnprintf(j->error, sizeof(j->error), "%s", r.error[0] != '\0' ? r.error : "no answer");
        } else if (r.status != 200 && r.body != NULL) {
            json_t v;
            if (json_get(json_doc((const char *)r.body, r.len), "error.message", &v)) {
                json_str(v, j->error, sizeof(j->error));
            }
        }
        http_free(&r);
    } else {
        const claude_req_t q = {
            .cfg = &j->cfg, .model = j->model, .effort = j->effort, .system = j->system, .turns = j->turns,
            .nturns = j->nturns, .on_text = on_text, .ctx = j, .cancel = &j->cancel,
        };
        j->e = claude_send(&q, &j->r);
    }
    sched_preempt_disable();
    if (j->orphan) {
        sched_preempt_enable();
        job_free(j);
    } else {
        j->done = 1;
        sched_preempt_enable();
    }
    sched_exit();
}

static int job_start(cl_t *a, job_t *j)
{
    if (sched_create("claude", job_main, j, SCHED_PRIO_SHELL) < 0) {
        job_free(j);
        return 0;
    }
    a->job = j;
    return 1;
}

static int own(job_t *j, char *s)
{
    if (s == NULL) {
        return 0;
    }
    j->own[j->nown++] = s;
    return 1;
}

/* A turn's content as blocks, without the brackets: for joining two
 * messages of the person's that came one after the other. */
static void blocks_of(const msg_t *m, claude_buf_t *b)
{
    if (m->content != NULL && m->content[0] == '[') {
        size_t n = strlen(m->content);
        while (n > 0 && m->content[n - 1] != ']') {
            n--;
        }
        claude_buf_put(b, m->content + 1, n > 1 ? n - 2 : 0);
    } else {
        claude_buf_str(b, "{\"type\":\"text\",\"text\":");
        claude_buf_json(b, m->text != NULL ? m->text : "", m->len);
        claude_buf_str(b, "}");
    }
}

/* The chat as turns for the API, in a job of its own. A person's messages
 * that went unanswered and were followed by another are joined into one. */
static job_t *job_for(cl_t *a)
{
    chat_t *c = &a->chat;
    job_t  *j = kzalloc(sizeof(job_t));
    if (j == NULL) {
        return NULL;
    }
    j->kind  = JOB_REPLY;
    j->cfg   = a->cfg;
    j->turns = kzalloc(sizeof(claude_turn_t) * (size_t)(c->n + 1));
    j->own   = kzalloc(sizeof(char *) * (size_t)(c->n * 2 + 2));
    if (j->turns == NULL || j->own == NULL) {
        job_free(j);
        return NULL;
    }
    ksnprintf(j->model, sizeof(j->model), "%s", c->model);
    ksnprintf(j->effort, sizeof(j->effort), "%s", c->effort);
    j->system = c->system != NULL && c->system[0] != '\0' ? dup_s(c->system) : NULL;
    for (int i = 0; i < c->n; i++) {
        const msg_t *m = &c->m[i];
        if (m->role == CLAUDE_ASSISTANT && m->len == 0 && m->content == NULL) {
            continue; /* nothing came: nothing to send */
        }
        if (m->role == CLAUDE_USER && j->nturns > 0 && j->turns[j->nturns - 1].role == CLAUDE_USER) {
            claude_buf_t b = { 0 };
            claude_buf_str(&b, "[");
            blocks_of(&c->m[i - 1], &b);
            claude_buf_str(&b, ",");
            blocks_of(m, &b);
            claude_buf_str(&b, "]");
            if (b.oom || !own(j, b.p)) {
                claude_buf_free(&b);
                job_free(j);
                return NULL;
            }
            j->turns[j->nturns - 1].content = b.p;
            continue;
        }
        claude_turn_t *t = &j->turns[j->nturns++];
        t->role          = m->role;
        char *text       = dup_n(m->text != NULL ? m->text : "", m->len);
        char *content    = m->content != NULL ? dup_s(m->content) : NULL;
        if (text == NULL || (m->content != NULL && content == NULL)) {
            kfree(text);
            kfree(content);
            job_free(j);
            return NULL;
        }
        own(j, text);
        own(j, content);
        t->text    = text;
        t->content = content;
    }
    return j;
}

/* -- laying out ------------------------------------------------------------------------------------------ */

static void area(const window_t *w, int *x, int *aw)
{
    const int cw = w->content->w;
    const int sb = A(w)->view == V_CHAT && A(w)->drawer && cw >= 760 ? SIDEBAR_W : 0;
    *x           = sb;
    *aw          = cw - sb;
}

static void column(const window_t *w, int *cx, int *colw)
{
    int x, aw;
    area(w, &x, &aw);
    const int c = aw - 64 > COL_MAX ? COL_MAX : aw - 64;
    *colw       = c < 300 ? aw - 24 : c;
    *cx         = x + (aw - *colw) / 2;
}

static int text_w(const window_t *w)
{
    int cx, colw;
    column(w, &cx, &colw);
    return colw - 36;
}

static int input_h(window_t *w)
{
    cl_t     *a  = A(w);
    const int lh = tf_line_h(&a->input);
    int       h  = tf_height(&a->input, text_w(w));
    h            = h < lh ? lh : h > lh * 9 ? lh * 9 : h;
    return h;
}

static int chat_empty(const cl_t *a)
{
    return a->chat.n == 0 && a->job == NULL;
}

/* The composer is docked at the bottom of the column, new chat or not. */
static rect_t composer_rect(window_t *w)
{
    cl_t *a = A(w);
    int   cx, colw;
    column(w, &cx, &colw);
    const int chips = a->natt > 0 ? 60 : 0;
    const int h     = 16 + chips + input_h(w) + 8 + 34 + 10;
    return rect_make(cx, w->content->h - h - 16, colw, h);
}

static rect_t input_rect(window_t *w)
{
    const rect_t r = composer_rect(w);
    return rect_make(r.x + 18, r.y + 16 + (A(w)->natt > 0 ? 60 : 0), r.w - 36, input_h(w));
}

static rect_t send_rect(window_t *w)
{
    const rect_t r = composer_rect(w);
    return rect_make(r.x + r.w - 46, r.y + r.h - 44, 34, 34);
}

static rect_t attach_rect(window_t *w)
{
    const rect_t r = composer_rect(w);
    return rect_make(r.x + 10, r.y + r.h - 44, 34, 34);
}

static int chip_w(const char *label)
{
    return text_width(face_regular, 13, label) + 34;
}

static rect_t model_rect(window_t *w)
{
    const rect_t s = send_rect(w);
    const int    cw = chip_w(model_name(A(w)->chat.model));
    return rect_make(s.x - 8 - cw, s.y + 2, cw, 30);
}

static rect_t effort_rect(window_t *w)
{
    cl_t        *a  = A(w);
    const rect_t m  = model_rect(w);
    const int    cw = chip_w(effort_name(a->chat.effort));
    return takes_effort(a->chat.model) ? rect_make(m.x - 6 - cw, m.y, cw, 30) : rect_make(0, 0, 0, 0);
}

static rect_t att_rect(window_t *w, int i)
{
    const rect_t r = composer_rect(w);
    return rect_make(r.x + 14 + i * 196, r.y + 12, 188, 50);
}

static int view_top(void)
{
    return HEAD_H;
}

static int view_bottom(window_t *w)
{
    return composer_rect(w).y;
}

static md_style_t md_user, md_claude, md_think;
static int        area_x_of(const window_t *w);

static void styles(void)
{
    md_style_default(&md_claude);
    md_style_default(&md_user);
    md_style_default(&md_think);
    md_user.plain  = 1;
    md_think.plain = 1;
    md_think.size  = 13;
    md_think.text  = UI_TEXT3;
}

/* Whether a reply kept what Claude thought, as text: its content has a
 * thinking block that is not empty (a redacted one has none to show). */
static int has_think(const msg_t *m)
{
    static const char key[] = "\"thinking\":\"";
    if (m->role != CLAUDE_ASSISTANT || m->content == NULL) {
        return 0;
    }
    for (const char *p = m->content; *p != '\0'; p++) {
        if (p[0] == key[0] && strncmp(p, key, sizeof(key) - 1) == 0) {
            return p[sizeof(key) - 1] != '"';
        }
    }
    return 0;
}

/* The thinking block's text, unescaped: kmalloc'd, or NULL. */
static char *think_text(const msg_t *m)
{
    const json_t doc = json_doc(m->content, strlen(m->content));
    const int    n   = json_count(doc);
    for (int k = 0; k < n; k++) {
        char   path[32], type[24];
        json_t v;
        ksnprintf(path, sizeof(path), "%d.type", k);
        if (!json_get(doc, path, &v) || !json_str(v, type, sizeof(type)) || strcmp(type, "thinking") != 0) {
            continue;
        }
        ksnprintf(path, sizeof(path), "%d.thinking", k);
        if (json_get(doc, path, &v)) {
            char *out = kmalloc(v.n + 1);
            if (out != NULL && json_str(v, out, v.n + 1)) {
                return out;
            }
            kfree(out);
        }
    }
    return NULL;
}

/* How much the thinking takes above the answer: its line, and the block
 * when it is open. */
static int think_h(const msg_t *m)
{
    if (!has_think(m)) {
        return 0;
    }
    return THINK_ROW + (m->think_open && m->think != NULL ? md_height(m->think) + 32 : 0);
}

/* Where an answer's Markdown starts, below the spark and the thinking. */
static int md_top(const msg_t *m)
{
    return TURN_HEAD + think_h(m);
}

/* Every message laid out at the column's width, and where each one is. */
static void layout(window_t *w)
{
    cl_t     *a = A(w);
    chat_t   *c = &a->chat;
    int       cx, colw;
    column(w, &cx, &colw);
    styles();
    int       y    = 28;
    const int card = colw - 40;
    for (int i = 0; i < c->n; i++) {
        msg_t    *m      = &c->m[i];
        const int user   = m->role == CLAUDE_USER;
        const int wanted = user ? card : colw;
        if (m->md == NULL || m->md_w != wanted || m->md_len != m->len || m->md_light != ui_light) {
            /* The answer as it streams: laid out again at most ten times a second. */
            if (m->md != NULL && i == a->streaming && a->job != NULL && m->md_w == wanted && now_ms() - a->laid_ms < 100) {
                goto placed;
            }
            md_free(m->md);
            m->md       = md_layout(m->text != NULL ? m->text : "", m->len, wanted, user ? &md_user : &md_claude);
            m->md_w     = wanted;
            m->md_len   = m->len;
            m->md_light = ui_light;
            md_free(m->think);
            m->think = NULL; /* laid out again too, at the new width or in the new colours */
            if (i == a->streaming) {
                a->laid_ms = now_ms();
            }
        }
    placed:;
        if (m->think_open && m->think == NULL && has_think(m)) {
            char *t = think_text(m);
            if (t != NULL) {
                m->think   = md_layout(t, strlen(t), colw - 32, &md_think);
                m->think_w = colw - 32;
                kfree(t);
            }
        }
        const int files = m->files[0] != '\0' ? 64 : 0;
        if (user) {
            int bw = md_width(m->md) + 40;
            bw     = bw < 64 ? 64 : bw > colw ? colw : bw;
            m->bw  = bw;
            m->h   = files + (m->len > 0 ? md_height(m->md) + 24 : 0);
        } else {
            const int empty = m->len == 0;
            m->h            = md_top(m) + (empty ? 30 : md_height(m->md)) + ACTIONS_H;
        }
        m->y = y;
        y += m->h + MSG_GAP;
    }
    if (c->err_kind != ERR_NONE && c->n > 0 && c->m[c->n - 1].role == CLAUDE_USER) {
        y += 92;
    }
    a->total = y;
}

static int view_h(window_t *w)
{
    return view_bottom(w) - view_top() - 8;
}

static void clamp_scroll(window_t *w)
{
    cl_t     *a   = A(w);
    const int max = a->total - view_h(w);
    a->scroll     = a->scroll > max ? max : a->scroll;
    a->scroll     = a->scroll < 0 ? 0 : a->scroll;
}

static void to_bottom(window_t *w)
{
    cl_t *a   = A(w);
    a->scroll = a->total - view_h(w);
    clamp_scroll(w);
}

/* -- drawing: pieces ------------------------------------------------------------------------------------- */

static int32_t segs[1024][4];

/* The mark: rays of two lengths about a centre, turned by phase/1024 of a
 * turn - a sunburst, in the colour given. */
static void spark(canvas_t *c, int cx, int cy, int r, uint32_t color, int phase)
{
    path_t p;
    path_init(&p, segs, 1024);
    const int32_t x = FX(cx) + 128, y = FX(cy) + 128;
    for (int k = 0; k < 8; k++) {
        /* Each ray a thin diamond: from near the centre out to its tip,
         * widest a third of the way; the diagonals shorter than the four
         * on the axes. */
        const int     ang = phase + k * 1024 / 8;
        const int32_t len = (k % 2) ? FX(r) * 68 / 100 : FX(r);
        const int32_t in  = FX(r) * 12 / 100, mid = in + (len - in) / 3;
        const int32_t hw  = FX(r) * 13 / 100 > 150 ? FX(r) * 13 / 100 : 150;
        const int32_t cs = gfx_cos(ang), sn = gfx_sin(ang);
#define AT(d, s) x + (int32_t)(((int64_t)(d) * cs - (int64_t)(s) * sn) / 16384), \
                 y + (int32_t)(((int64_t)(d) * sn + (int64_t)(s) * cs) / 16384)
        path_move(&p, AT(in, 0));
        path_line(&p, AT(mid, hw));
        path_line(&p, AT(len, 0));
        path_line(&p, AT(mid, -hw));
        path_close(&p);
#undef AT
    }
    path_fill(c, &p, color);
}

/* Facet's pieces, drawn here: a field's box, a chip, progress as pips. */
static void facet_field(canvas_t *c, rect_t r, int focused)
{
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_FIELD));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(focused ? ui_accent : UI_LINE));
    if (focused) {
        gfx_fill(c, r.x + 1, r.y + FACET_BUTTON, 2, r.h - 2 * FACET_BUTTON, GFX_RGB(ui_accent));
    }
}

static void facet_chip(canvas_t *c, rect_t r, int hover)
{
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(hover ? UI_HOVER : UI_CARD));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(UI_LINE));
}

/* n diamonds from x, one after another lit in turn: work going on. */
static void pips_busy(canvas_t *c, int x, int cy, int n, uint32_t color)
{
    const int at = (int)(now_ms() / 140) % (n + 2);
    for (int k = 0; k < n; k++) {
        if (k == at || k == at - 1) {
            gfx_diamond(c, x + 4 + k * 11, cy, 4, GFX_RGB(color));
        } else {
            gfx_diamond_stroke(c, x + 4 + k * 11, cy, 4, GFX_RGB(UI_TEXT3));
        }
    }
}

static void chevron_down(canvas_t *c, int cx, int cy, uint32_t color)
{
    path_t p;
    path_init(&p, segs, 1024);
    path_stroke(&p, FX(cx - 4), FX(cy - 2), FX(cx), FX(cy + 2), 330);
    path_stroke(&p, FX(cx), FX(cy + 2), FX(cx + 4), FX(cy - 2), 330);
    path_fill(c, &p, color);
}

static void chip(canvas_t *c, rect_t r, const char *label, int hover)
{
    facet_chip(c, r, hover);
    text_draw(c, face_regular, 13, r.x + 12, r.y + r.h / 2 + 5, GFX_RGB(hover ? UI_TEXT : UI_TEXT2), label);
    chevron_down(c, r.x + r.w - 14, r.y + r.h / 2, GFX_RGB(UI_TEXT3));
}

static void small_button(canvas_t *c, rect_t r, const char *label, int hover)
{
    if (hover) {
        gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(UI_CARD));
    }
    text_draw_centered(c, face_regular, 12, r.x + r.w / 2, r.y + r.h / 2 + 4, GFX_RGB(hover ? UI_TEXT : UI_TEXT3), label);
}

/* The actions under a message: Copy, and for the last answer Regenerate;
 * for the person's last message Edit. */
static rect_t action_rect(window_t *w, const msg_t *m, int k)
{
    int cx, colw;
    column(w, &cx, &colw);
    const int y = view_top() + m->y + m->h - ACTIONS_H + 4 - A(w)->scroll;
    if (m->role == CLAUDE_USER) {
        return rect_make(cx + k * 58, view_top() + m->y + m->h + 2 - A(w)->scroll, 54, 22);
    }
    return rect_make(cx - 6 + k * 92, y, 86, 26);
}

/* The line that opens and closes what Claude thought. */
static rect_t think_rect(window_t *w, const msg_t *m)
{
    int cx, colw;
    column(w, &cx, &colw);
    return rect_make(cx, view_top() + m->y + TURN_HEAD - A(w)->scroll, 220, THINK_ROW - 4);
}

static int last_of(const chat_t *c, int role)
{
    for (int i = c->n - 1; i >= 0; i--) {
        if (c->m[i].role == role) {
            return i;
        }
    }
    return -1;
}

/* A picture's thumbnail, s pixels square: the middle of it, scaled to cover. */
static void thumb_draw(canvas_t *c, const surface_t *t, int x, int y, int s)
{
    const int side = t->w < t->h ? t->w : t->h;
    gfx_blit_scaled(c, rect_make(x, y, s, s), t, rect_make((t->w - side) / 2, (t->h - side) / 2, side, side), 255);
    gfx_chamfer_stroke(c, x, y, s, s, 2, CORNERS_ALL, GFX_RGB(UI_LINE));
}

static void file_chips(canvas_t *c, int x, int y, const msg_t *m)
{
    /* The attachments' names, left-aligned above the message, as its card is. */
    char      names[sizeof(m->files)];
    ksnprintf(names, sizeof(names), "%s", m->files);
    char     *name[ATT_MAX];
    int       count = 0;
    for (char *p = names; *p != '\0' && count < ATT_MAX;) {
        char *slash = strchr(p, '/');
        if (slash != NULL) {
            *slash = '\0';
        }
        name[count++] = p;
        if (slash == NULL) {
            break;
        }
        p = slash + 1;
    }
    int xx = x;
    for (int k = 0; k < count; k++) {
        const char *p  = name[k];
        const int   tw = text_width(face_regular, 12, p);
        const int   cw = (tw < 150 ? tw : 150) + 54;
        gfx_chamfer(c, xx, y, cw, 52, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_CARD));
        gfx_chamfer_stroke(c, xx, y, cw, 52, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_LINE));
        if (m->thumb[k] != NULL) {
            thumb_draw(c, m->thumb[k], xx + 8, y + 8, 36);
        } else {
            const char *dot = strrchr(p, '.');
            const int   pic = dot != NULL && (strcmp(dot, ".png") == 0 || strcmp(dot, ".jpg") == 0 || strcmp(dot, ".jpeg") == 0);
            icon_draw(c, pic ? ICON_PICTURE : ICON_DOCUMENT, xx + 8, y + 8, 36);
        }
        text_draw_ex(c, face_regular, 12, xx + 48, y + 30, GFX_RGB(UI_TEXT2), p, 0, 150);
        xx += cw + 8;
    }
}

static const char *err_title(int kind)
{
    switch (kind) {
    case ERR_NET: return "Claude could not be reached";
    case ERR_KEY: return "The API key was not accepted";
    case ERR_RATE: return "Too many requests for now";
    case ERR_BUSY: return "Claude is overloaded right now";
    case ERR_REFUSED: return "Claude declined to answer";
    case ERR_STOPPED: return "Stopped before an answer came";
    default: return "Something went wrong";
    }
}

static void draw_messages(window_t *w, canvas_t *c)
{
    cl_t     *a  = A(w);
    chat_t   *ch = &a->chat;
    int       cx, colw;
    column(w, &cx, &colw);
    const int top = view_top(), bottom = view_bottom(w);
    canvas_t  vc  = canvas_sub(c, 0, top, w->content->w, bottom - top);
    const int last_user = last_of(ch, CLAUDE_USER), last_claude = last_of(ch, CLAUDE_ASSISTANT);
    for (int i = 0; i < ch->n; i++) {
        msg_t    *m = &ch->m[i];
        const int y = m->y - a->scroll;
        if (y > bottom - top + 20 || y + m->h + MSG_GAP < -20) {
            continue;
        }
        const int hov = a->hover_msg == i;
        if (m->role == CLAUDE_USER) {
            /* The person's: an ink-3 card on the left, its accent bar. */
            int yy = y;
            if (m->files[0] != '\0') {
                file_chips(&vc, cx, yy, m);
                yy += 64;
            }
            if (m->len > 0) {
                const int bh = md_height(m->md) + 24;
                gfx_chamfer(&vc, cx, yy, m->bw, bh, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_CARD));
                gfx_fill(&vc, cx, yy + FACET_CARD, 2, bh - 2 * FACET_CARD, GFX_RGB(ui_accent));
                md_draw(&vc, m->md, cx + 20, yy + 12, NULL, -1);
            }
            if (hov || (i == last_user && a->editing == i)) {
                const rect_t r0 = action_rect(w, m, 0), r1 = action_rect(w, m, 1);
                const int    copied = a->copied_msg == i && now_ms() - a->copied_ms < 1500;
                small_button(&vc, rect_make(r0.x, r0.y - top, r0.w, r0.h), copied ? "Copied" : "Copy",
                             a->hover == H_COPY && a->hover_i == i);
                if (i == last_user && a->job == NULL) {
                    small_button(&vc, rect_make(r1.x, r1.y - top, r1.w, r1.h), "Edit", a->hover == H_EDIT);
                }
            }
            continue;
        }
        /* Claude's: unboxed, under the spark and the name. */
        const int streaming = i == a->streaming && a->job != NULL;
        spark(&vc, cx + 8, y + 9, 8, GFX_RGB(UI_FACET2), streaming ? (int)(now_ms() / 6) & 1023 : 0);
        const int nw = text_draw(&vc, face_bold, 13, cx + 24, y + 14, GFX_RGB(UI_TEXT), "Claude");
        text_draw(&vc, face_regular, 12, cx + 24 + nw + 8, y + 14, GFX_RGB(UI_TEXT3),
                  model_name(m->model[0] ? m->model : ch->model));
        if (has_think(m)) {
            /* What it thought: one quiet line, and the block when open. */
            const int    ty = y + TURN_HEAD;
            const int    on = a->hover == H_THINK && a->hover_i == i;
            gfx_diamond_stroke(&vc, cx + 5, ty + 12, 4, GFX_RGB(on ? UI_FACET2 : UI_TEXT3));
            if (m->think_open) {
                gfx_diamond(&vc, cx + 5, ty + 12, 2, GFX_RGB(UI_FACET2));
            }
            const int lw = text_draw(&vc, face_regular, 12, cx + 18, ty + 16, GFX_RGB(on ? UI_TEXT : UI_TEXT2),
                                     "What Claude thought");
            text_draw(&vc, face_regular, 12, cx + 18 + lw + 10, ty + 16, GFX_RGB(UI_TEXT3),
                      m->think_open ? "hide" : "show");
            if (m->think_open && m->think != NULL) {
                const int bh = md_height(m->think) + 24;
                gfx_chamfer(&vc, cx, ty + THINK_ROW - 2, colw, bh, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_BAR));
                gfx_chamfer_stroke(&vc, cx, ty + THINK_ROW - 2, colw, bh, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_LINE));
                md_draw(&vc, m->think, cx + 16, ty + THINK_ROW + 10, NULL, -1);
            }
        }
        if (m->len == 0 && streaming) {
            const int ty = y + md_top(m);
            pips_busy(&vc, cx, ty + 12, 5, UI_FACET2);
            text_draw(&vc, face_regular, 13, cx + 66, ty + 17, GFX_RGB(UI_TEXT3), "Thinking\xE2\x80\xA6");
            continue;
        }
        md_draw(&vc, m->md, cx, y + md_top(m), hov ? &a->md_hover : NULL, a->copied_msg == i ? a->copied_block : -1);
        const int ay = y + m->h - ACTIONS_H + 4;
        if (streaming) {
            pips_busy(&vc, cx, ay + 13, 3, UI_FACET2);
            continue;
        }
        if (hov || i == last_claude) {
            const int copied = a->copied_msg == i && a->copied_block < 0 && now_ms() - a->copied_ms < 1500;
            const rect_t r0 = action_rect(w, m, 0), r1 = action_rect(w, m, 1);
            small_button(&vc, rect_make(r0.x, r0.y - top, r0.w, r0.h), copied ? "Copied" : "Copy",
                         a->hover == H_COPY && a->hover_i == i);
            int mx = r0.x + r0.w + 6;
            if (i == last_claude && i == ch->n - 1) {
                small_button(&vc, rect_make(r1.x, r1.y - top, r1.w, r1.h), "Regenerate", a->hover == H_REGEN);
                mx = r1.x + r1.w + 10;
            }
            char line[160], tin[24], tout[24];
            thousands(tin, sizeof(tin), m->tin);
            thousands(tout, sizeof(tout), m->tout);
            const char *note = strcmp(m->stop, "stopped") == 0     ? "  \xC2\xB7  stopped"
                               : strcmp(m->stop, "max_tokens") == 0 ? "  \xC2\xB7  reached its length limit"
                               : strcmp(m->stop, "refusal") == 0    ? "  \xC2\xB7  declined"
                                                                    : "";
            ksnprintf(line, sizeof(line), "%s in, %s out%s", tin, tout, note);
            text_draw_ex(&vc, face_regular, 12, mx, ay + 17, GFX_RGB(UI_TEXT3), line, 0, cx + colw - mx);
        }
    }
    /* No answer to the last message: why, and what can be done. */
    if (ch->err_kind != ERR_NONE && ch->n > 0 && ch->m[ch->n - 1].role == CLAUDE_USER) {
        const int y = ch->m[ch->n - 1].y + ch->m[ch->n - 1].h + MSG_GAP - a->scroll;
        const rect_t r = rect_make(cx, y, colw, 76);
        const uint32_t tint = ch->err_kind == ERR_STOPPED || ch->err_kind == ERR_REFUSED ? UI_TEXT3 : UI_EMBER;
        gfx_chamfer(&vc, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_BAR));
        gfx_chamfer_stroke(&vc, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(tint));
        gfx_diamond(&vc, r.x + 22, r.y + 22, 4, GFX_RGB(tint));
        text_draw(&vc, face_bold, 13, r.x + 36, r.y + 27, GFX_RGB(UI_TEXT), err_title(ch->err_kind));
        text_draw_ex(&vc, face_regular, 12, r.x + 36, r.y + 49, GFX_RGB(UI_TEXT2), ch->err, 0, r.w - 170);
        const rect_t b = rect_make(r.x + r.w - 116, r.y + 22, 100, 32);
        ui_button(&vc, b, ch->err_kind == ERR_KEY ? "Change key" : "Retry", 1, a->hover == H_RETRY);
    }
    ui_scrollbar(c, rect_make(w->content->w - 8, top + 4, 4, bottom - top - 8), a->total, view_h(w), a->scroll);
}

static void draw_composer(window_t *w, canvas_t *c)
{
    cl_t        *a = A(w);
    const rect_t r = composer_rect(w);
    /* What scrolls under the composer stops short of it. */
    gfx_fill(c, area_x_of(w), r.y - 12, w->content->w - area_x_of(w), w->content->h - r.y + 12, GFX_RGB(UI_WINDOW));
    if (a->editing >= 0) {
        text_draw(c, face_regular, 12, r.x + 6, r.y - 10, GFX_RGB(UI_AMBER),
                  "Editing your last message \xC2\xB7 Enter sends it again \xC2\xB7 Esc cancels");
    }
    facet_field(c, r, a->focus == F_COMPOSER && gui_focused(w));
    for (int i = 0; i < a->natt; i++) {
        const rect_t ar = att_rect(w, i);
        const att_t *t  = &a->att[i];
        gfx_chamfer(c, ar.x, ar.y, ar.w, ar.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_CARD));
        gfx_chamfer_stroke(c, ar.x, ar.y, ar.w, ar.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_LINE));
        if (t->thumb != NULL) {
            thumb_draw(c, t->thumb, ar.x + 7, ar.y + 7, 36);
        } else {
            icon_draw(c, ICON_DOCUMENT, ar.x + 7, ar.y + 7, 36);
        }
        text_draw_ex(c, face_regular, 12, ar.x + 50, ar.y + 22, GFX_RGB(UI_TEXT), t->name, 0, ar.w - 78);
        char size[32];
        ksnprintf(size, sizeof(size), "%s \xC2\xB7 %lu KB", t->image ? "Image" : "Text",
                  (unsigned long)((t->image ? t->len * 3 / 4 : t->len) + 1023) / 1024);
        text_draw(c, face_regular, 11, ar.x + 50, ar.y + 38, GFX_RGB(UI_TEXT3), size);
        /* Taking it off: an outlined diamond with a cross. */
        const int hx = a->hover == H_ATT_X && a->hover_i == i;
        const int xc = ar.x + ar.w - 12, yc = ar.y + 12;
        gfx_diamond_stroke(c, xc, yc, 7, GFX_RGB(hx ? UI_EMBER : UI_TEXT3));
        path_t p;
        path_init(&p, segs, 1024);
        path_stroke(&p, FX(xc - 2), FX(yc - 2), FX(xc + 2), FX(yc + 2), 280);
        path_stroke(&p, FX(xc + 2), FX(yc - 2), FX(xc - 2), FX(yc + 2), 280);
        path_fill(c, &p, GFX_RGB(hx ? UI_EMBER : UI_TEXT2));
    }
    tf_draw(c, &a->input, input_rect(w), a->chat.n == 0 ? "Ask Claude anything" : "Reply\xE2\x80\xA6",
            a->focus == F_COMPOSER && gui_focused(w));
    /* +, the model, the effort, and the diamond that sends (or stops). */
    const rect_t ar = attach_rect(w);
    if (a->hover == H_ATTACH) {
        gfx_chamfer(c, ar.x, ar.y, ar.w, ar.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(UI_CARD));
    }
    ui_glyph(c, GLYPH_PLUS, ar.x + ar.w / 2, ar.y + ar.h / 2, 16, GFX_RGB(UI_TEXT2));
    chip(c, model_rect(w), model_name(a->chat.model), a->hover == H_MODEL);
    if (takes_effort(a->chat.model)) {
        chip(c, effort_rect(w), effort_name(a->chat.effort), a->hover == H_EFFORT);
    }
    const rect_t   s    = send_rect(w);
    const int      can  = a->job != NULL || tf_text(&a->input)[0] != '\0' || a->natt > 0;
    const int      dcx  = s.x + 17, dcy = s.y + 17;
    const uint32_t ink  = ui_light ? UI_WINDOW : UI_GLASS; /* on facet-2 */
    if (can) {
        gfx_diamond(c, dcx, dcy, 17, a->hover == H_SEND ? gfx_lerp(GFX_RGB(UI_FACET2), GFX_RGB(UI_TEXT), 50)
                                                        : GFX_RGB(UI_FACET2));
    } else {
        gfx_diamond_stroke(c, dcx, dcy, 17, GFX_RGB(UI_TEXT3));
    }
    if (a->job != NULL && a->job->kind == JOB_REPLY) {
        gfx_fill(c, dcx - 4, dcy - 4, 8, 8, GFX_RGB(ink));
    } else {
        path_t p;
        path_init(&p, segs, 1024);
        path_stroke(&p, FX(dcx), FX(dcy + 6), FX(dcx), FX(dcy - 6), 440);
        path_stroke(&p, FX(dcx - 5), FX(dcy - 1), FX(dcx), FX(dcy - 6), 440);
        path_stroke(&p, FX(dcx + 5), FX(dcy - 1), FX(dcx), FX(dcy - 6), 440);
        path_fill(c, &p, can ? GFX_RGB(ink) : GFX_RGB(UI_TEXT3));
    }
}

/* -- drawing: the sidebar --------------------------------------------------------------------------------- */

static rect_t new_rect(void)
{
    return rect_make(12, 54, SIDEBAR_W - 24, 34);
}

static rect_t search_rect(void)
{
    return rect_make(12, 96, SIDEBAR_W - 24, 32);
}

static rect_t account_rect(const window_t *w)
{
    return rect_make(8, w->content->h - 54, SIDEBAR_W - 16, 46);
}

#define LIST_TOP 140

/* The list's rows: sections and chats, in order, with their place. */
typedef struct {
    int         entry; /* -1 for a section */
    const char *label;
    int         y, h;
} row_t;

static row_t rows[ENTRIES_MAX + 8];

static int build_rows(cl_t *a)
{
    int            n = 0, y = 0, section = -1;
    rtc_time_t     t;
    timer_localtime(&t);
    const uint64_t now      = timer_unix_time();
    const uint64_t midnight = now - (uint64_t)(t.hour * 3600 + t.minute * 60 + t.second);
    static const char *const names[] = { "Today", "Yesterday", "Previous 7 days", "Previous 30 days", "Older" };
    const int count = searching(a) ? a->nmatch : a->nent;
    if (searching(a)) {
        rows[n++] = (row_t){ -1, a->nmatch > 0 ? "Results" : "Nothing found", y, SECTION_H };
        y += SECTION_H;
    }
    for (int k = 0; k < count; k++) {
        const int       i  = searching(a) ? a->matches[k] : k;
        const uint64_t  mt = a->ent[i].mtime;
        const int       s  = mt >= midnight ? 0 : mt + 86400 >= midnight ? 1 : mt + 7 * 86400 >= midnight ? 2
                             : mt + 30 * 86400 >= midnight ? 3 : 4;
        if (!searching(a) && s != section) {
            rows[n++] = (row_t){ -1, names[s], y + (section >= 0 ? 8 : 0), SECTION_H };
            y += SECTION_H + (section >= 0 ? 8 : 0);
            section = s;
        }
        rows[n++] = (row_t){ i, a->ent[i].title, y, ROW_H };
        y += ROW_H + 2;
    }
    return n;
}

static void draw_sidebar(window_t *w, canvas_t *c)
{
    cl_t     *a  = A(w);
    const int ch = w->content->h;
    ui_sidebar(c, rect_make(0, 0, SIDEBAR_W, ch));
    spark(c, 24, 28, 9, GFX_RGB(UI_FACET2), 0);
    text_draw(c, face_bold, 15, 42, 33, GFX_RGB(UI_TEXT), "Claude");
    const rect_t nr = new_rect();
    gfx_chamfer(c, nr.x, nr.y, nr.w, nr.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(a->hover == H_NEW ? UI_HOVER : UI_CARD));
    gfx_chamfer_stroke(c, nr.x, nr.y, nr.w, nr.h, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_LINE));
    gfx_diamond(c, nr.x + 18, nr.y + 17, 9, GFX_RGB(UI_FACET2));
    ui_glyph(c, GLYPH_PLUS, nr.x + 18, nr.y + 17, 9, GFX_RGB(ui_light ? UI_WINDOW : UI_GLASS));
    text_draw(c, face_bold, 13, nr.x + 36, nr.y + 22, GFX_RGB(UI_TEXT), "New chat");
    text_draw_right(c, face_regular, 11, nr.x + nr.w - 10, nr.y + 22, GFX_RGB(UI_TEXT3), "Ctrl+N");
    const rect_t sr = search_rect();
    facet_field(c, sr, a->focus == F_SEARCH && gui_focused(w));
    /* The search mark: a diamond for a lens, with a short handle. */
    gfx_diamond_stroke(c, sr.x + 15, sr.y + 15, 5, GFX_RGB(UI_TEXT3));
    gfx_fill(c, sr.x + 18, sr.y + 20, 2, 2, GFX_RGB(UI_TEXT3));
    gfx_fill(c, sr.x + 20, sr.y + 22, 2, 2, GFX_RGB(UI_TEXT3));
    tf_draw(c, &a->search, rect_make(sr.x + 28, sr.y, sr.w - 36, sr.h), "Search chats  Ctrl+K",
            a->focus == F_SEARCH && gui_focused(w));

    const rect_t acc = account_rect(w);
    canvas_t     lc  = canvas_sub(c, 0, LIST_TOP, SIDEBAR_W, acc.y - 6 - LIST_TOP);
    const int    n   = build_rows(a);
    for (int k = 0; k < n; k++) {
        const row_t *r = &rows[k];
        const int    y = r->y - a->sb_scroll;
        if (y + r->h < 0 || y > acc.y) {
            continue;
        }
        if (r->entry < 0) {
            /* A day's heading, in small capitals. */
            char up[32];
            int  k = 0;
            for (; r->label[k] != '\0' && k < (int)sizeof(up) - 1; k++) {
                up[k] = r->label[k] >= 'a' && r->label[k] <= 'z' ? (char)(r->label[k] - 32) : r->label[k];
            }
            up[k] = '\0';
            text_draw(&lc, face_bold, 11, 22, y + 20, GFX_RGB(UI_TEXT3), up);
            continue;
        }
        const rect_t rr = rect_make(10, y, SIDEBAR_W - 20, r->h);
        if (a->renaming == r->entry) {
            facet_field(&lc, rr, 1);
            tf_draw(&lc, &a->rename, rect_make(rr.x + 10, rr.y, rr.w - 20, rr.h), "Name", 1);
            continue;
        }
        ui_sidebar_item(&lc, rr, 0, r->label, r->entry == a->sel_entry, a->hover == H_ROW && a->hover_i == r->entry);
    }
    if (a->nent == 0) {
        text_draw(&lc, face_regular, 12, 22, 24, GFX_RGB(UI_TEXT3), "Your chats will be listed here.");
    }
    gfx_fill(c, 12, acc.y - 4, SIDEBAR_W - 24, 1, GFX_RGB(UI_LINE));
    if (a->hover == H_ACCOUNT) {
        gfx_chamfer(c, acc.x, acc.y + 2, acc.w, acc.h - 4, FACET_BUTTON, CORNERS_ALL, GFX_RGB(UI_CARD));
    }
    char hint[48], line[80];
    claude_key_hint(&a->cfg, hint, sizeof(hint));
    /* The key: a diamond, filled when there is one. */
    gfx_diamond_stroke(c, acc.x + 20, acc.y + 23, 9, GFX_RGB(UI_FACET2));
    if (a->signed_in) {
        gfx_diamond(c, acc.x + 20, acc.y + 23, 4, GFX_RGB(UI_FACET2));
    }
    text_draw(c, face_bold, 12, acc.x + 42, acc.y + 20, GFX_RGB(UI_TEXT), "API key");
    ksnprintf(line, sizeof(line), "%s", hint);
    text_draw_ex(c, face_regular, 11, acc.x + 42, acc.y + 36, GFX_RGB(UI_TEXT3), line, 0, acc.w - 50);
}

static int area_x_of(const window_t *w)
{
    int x, aw;
    area(w, &x, &aw);
    return x;
}

/* -- drawing: signing in ---------------------------------------------------------------------------------- */

static rect_t card_rect(const window_t *w)
{
    const int cw = w->content->w, ch = w->content->h;
    const int ww = cw - 80 < 560 ? cw - 80 : 560;
    return rect_make((cw - ww) / 2, ch / 2 - 250 > 20 ? ch / 2 - 250 : 20, ww, 480);
}

static rect_t key_rect(const window_t *w)
{
    const rect_t r = card_rect(w);
    return rect_make(r.x + 32, r.y + 274, r.w - 64, 40);
}

static rect_t test_rect(const window_t *w)
{
    const rect_t r = card_rect(w);
    return rect_make(r.x + 32, r.y + 330, 150, 36);
}

static rect_t console_rect(const window_t *w)
{
    const rect_t r = card_rect(w);
    return rect_make(r.x + 192, r.y + 330, 220, 36);
}

static rect_t back_rect(const window_t *w)
{
    const rect_t r = card_rect(w);
    return rect_make(r.x + r.w - 32 - 90, r.y + 330, 90, 36);
}

static rect_t signout_rect(const window_t *w)
{
    const rect_t r = card_rect(w);
    return rect_make(r.x + 32, r.y + r.h - 50, 120, 30);
}

static void wrap_text(canvas_t *c, int x, int y, int w, int size, uint32_t color, const char *text, int lh)
{
    md_style_t st;
    md_style_default(&st);
    st.plain = 1;
    st.size  = size;
    st.text  = color;
    md_doc_t *d = md_layout(text, strlen(text), w, &st);
    md_draw(c, d, x, y, NULL, -1);
    (void)lh;
    md_free(d);
}

static void draw_signin(window_t *w, canvas_t *c)
{
    cl_t        *a = A(w);
    const rect_t r = card_rect(w);
    gfx_chamfer(c, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_BAR));
    gfx_chamfer_stroke(c, r.x, r.y, r.w, r.h, FACET_CARD, CORNERS_ALL, GFX_RGB(UI_LINE));
    gfx_fill(c, r.x + 1, r.y + 40, 2, 40, GFX_RGB(UI_FACET2));
    spark(c, r.x + 50, r.y + 56, 18, GFX_RGB(UI_FACET2), 0);
    text_draw(c, face_bold, 22, r.x + 86, r.y + 64, GFX_RGB(UI_TEXT), a->signed_in ? "Your API key" : "Sign in to Claude");
    wrap_text(c, r.x + 32, r.y + 96, r.w - 64, 13, UI_TEXT2,
              "nyrf talks to Claude through Anthropic's API, with an API key from console.anthropic.com. "
              "Make one there under API Keys, then paste it below - it starts sk-ant-. The API is paid for "
              "by use, in the Console's billing.",
              20);
    wrap_text(c, r.x + 32, r.y + 178, r.w - 64, 13, UI_TEXT3,
              "A claude.ai Pro or Max subscription cannot be used here: Anthropic lets only its own apps sign "
              "in with one, so programs like this one use the API.",
              20);
    ui_section(c, r.x + 32, r.y + 262, "API KEY");
    const rect_t kr = key_rect(w);
    facet_field(c, kr, a->focus == F_KEY);
    tf_draw(c, &a->key, rect_make(kr.x + 12, kr.y, kr.w - 24, kr.h), "sk-ant-api03-\xE2\x80\xA6  (Ctrl+V pastes)",
            a->focus == F_KEY && gui_focused(w));
    ui_button(c, test_rect(w), a->job != NULL && a->job->kind == JOB_TEST ? "Testing\xE2\x80\xA6" : "Test and save", 1,
              a->hover == H_TEST);
    ui_button(c, console_rect(w), "Open console.anthropic.com", 0, a->hover == H_CONSOLE);
    if (a->signed_in) {
        ui_button(c, back_rect(w), "Back", 0, a->hover == H_BACK);
        const rect_t so = signout_rect(w);
        small_button(c, so, "Sign out", a->hover == H_SIGNOUT);
    }
    if (a->status[0] != '\0') {
        text_draw_ex(c, face_regular, 13, r.x + 32, r.y + 396, GFX_RGB(a->status_bad ? UI_EMBER : UI_LEAF), a->status, 0,
                     r.w - 64);
    }
    /* Typing a key of a hundred letters is no fun: the home partition
     * opens in Windows, and the file can be written there instead. */
    text_draw_ex(c, face_regular, 12, r.x + 32, r.y + 428, GFX_RGB(UI_TEXT3),
                 "Or, from Windows: write key=sk-ant-... into .config\\claude\\config on nyrf's home drive.", 0, r.w - 64);
    char line[200], hint[48];
    claude_key_hint(&a->cfg, hint, sizeof(hint));
    ksnprintf(line, sizeof(line), "Kept in ~/.config/claude/config \xC2\xB7 now %s", hint);
    text_draw_ex(c, face_regular, 11, r.x + (a->signed_in ? 168 : 32), r.y + r.h - 30, GFX_RGB(UI_TEXT3), line, 0,
                 r.w - 200);
}

/* -- drawing: overlays ----------------------------------------------------------------------------------- */

static rect_t sheet_rect(const window_t *w)
{
    int x, aw;
    area(w, &x, &aw);
    const int sw = aw - 60 < 600 ? aw - 60 : 600;
    return rect_make(x + (aw - sw) / 2, 70, sw, w->content->h - 140 < 460 ? w->content->h - 140 : 460);
}

static rect_t sheet_button(const window_t *w, int k)
{
    const rect_t s = sheet_rect(w);
    return rect_make(s.x + s.w - 20 - (k + 1) * 100 - k * 8, s.y + s.h - 54, 100, 34);
}

static rect_t instr_field(const window_t *w)
{
    const rect_t s = sheet_rect(w);
    return rect_make(s.x + 24, s.y + 92, s.w - 48, s.h - 92 - 74);
}

#define PICK_ROW 30

static const struct {
    const char *label, *path;
} places[] = { { "Home", NYSH_HOME }, { "Documents", NYSH_HOME "/Documents" }, { "Downloads", NYSH_HOME "/Downloads" },
               { "Pictures", NYSH_HOME "/Pictures" }, { "Desktop", NYSH_HOME "/Desktop" } };

static rect_t place_rect(const window_t *w, int i)
{
    const rect_t s = sheet_rect(w);
    return rect_make(s.x + 20 + i * 104, s.y + 58, 98, 28);
}

static rect_t pick_list(const window_t *w)
{
    const rect_t s = sheet_rect(w);
    return rect_make(s.x + 12, s.y + 128, s.w - 24, s.h - 128 - 70);
}

static void draw_overlay(window_t *w, canvas_t *c)
{
    cl_t        *a = A(w);
    const rect_t s = sheet_rect(w);
    gfx_fill(c, 0, 0, w->content->w, w->content->h, gfx_rgba(UI_GLASS, 150));
    gfx_chamfer(c, s.x, s.y, s.w, s.h, FACET_WINDOW, CORNER_TL | CORNER_BR, GFX_RGB(UI_WINDOW));
    gfx_chamfer_stroke(c, s.x, s.y, s.w, s.h, FACET_WINDOW, CORNER_TL | CORNER_BR, GFX_RGB(UI_LINE));
    gfx_fill(c, s.x + FACET_WINDOW, s.y, s.w - FACET_WINDOW, 2, GFX_RGB(UI_FACET2));
    if (a->overlay == O_INSTR) {
        text_draw(c, face_bold, 17, s.x + 24, s.y + 38, GFX_RGB(UI_TEXT), "Instructions for this chat");
        text_draw_ex(c, face_regular, 12, s.x + 24, s.y + 62, GFX_RGB(UI_TEXT3),
                     "Claude follows these in every answer here: a role, a tone, what to keep in mind.", 0, s.w - 48);
        const rect_t f = instr_field(w);
        facet_field(c, rect_make(f.x - 10, f.y - 10, f.w + 20, f.h + 20), 1);
        tf_draw(c, &a->instr, f, "For example: answer briefly, and in British English.", gui_focused(w));
        ui_button(c, sheet_button(w, 0), "Save", 1, a->hover == H_OK);
        ui_button(c, sheet_button(w, 1), "Cancel", 0, a->hover == H_CANCEL);
        return;
    }
    text_draw(c, face_bold, 17, s.x + 24, s.y + 38, GFX_RGB(UI_TEXT), "Attach a file");
    char shown[VFS_PATH_MAX];
    nysh_display_path(a->pick_dir, shown, sizeof(shown));
    text_draw_right(c, face_regular, 12, s.x + s.w - 24, s.y + 38, GFX_RGB(UI_TEXT3), shown);
    for (int i = 0; i < (int)(sizeof(places) / sizeof(places[0])); i++) {
        const rect_t pr = place_rect(w, i);
        const int    on = strcmp(a->pick_dir, places[i].path) == 0;
        facet_chip(c, pr, a->hover == H_PLACE && a->hover_i == i);
        if (on) {
            gfx_fill(c, pr.x + FACET_CHIP, pr.y + pr.h - 2, pr.w - 2 * FACET_CHIP, 2, GFX_RGB(ui_accent));
        }
        text_draw_centered(c, face_regular, 12, pr.x + pr.w / 2, pr.y + 18, GFX_RGB(on ? ui_accent : UI_TEXT), places[i].label);
    }
    const rect_t l  = pick_list(w);
    canvas_t     lc = canvas_sub(c, l.x, l.y, l.w, l.h);
    gfx_fill(c, l.x, l.y - 6, l.w, 1, GFX_RGB(UI_LINE));
    int row = 0;
    if (strcmp(a->pick_dir, "/") != 0) {
        const int y = -a->pick_scroll;
        if (a->hover == H_UP) {
            gfx_fill(&lc, 0, y, l.w, PICK_ROW, GFX_RGB(UI_CARD));
        }
        ui_glyph(&lc, GLYPH_UP, 22, y + PICK_ROW / 2, 12, GFX_RGB(UI_TEXT2));
        text_draw(&lc, face_regular, 13, 40, y + 20, GFX_RGB(UI_TEXT2), "Up a folder");
        row = 1;
    }
    for (int i = 0; i < a->npick; i++) {
        const int y = (row + i) * PICK_ROW - a->pick_scroll;
        if (y + PICK_ROW < 0 || y > l.h) {
            continue;
        }
        const vfs_dirent_t *e = &a->pick[i];
        if (a->hover == H_PICK && a->hover_i == i) {
            gfx_fill(&lc, 0, y, l.w, PICK_ROW, GFX_RGB(UI_CARD));
        }
        const char *dot = strrchr(e->name, '.');
        const int   pic = dot != NULL && (strcmp(dot, ".png") == 0 || strcmp(dot, ".jpg") == 0 || strcmp(dot, ".jpeg") == 0);
        icon_draw(&lc, e->type == VFS_DIR ? ICON_FOLDER : pic ? ICON_PICTURE : ICON_DOCUMENT, 12, y + 5, 20);
        text_draw_ex(&lc, face_regular, 13, 40, y + 20, GFX_RGB(UI_TEXT), e->name, 0, l.w - 140);
        if (e->type == VFS_FILE) {
            char size[24];
            ksnprintf(size, sizeof(size), "%lu KB", (unsigned long)((e->size + 1023) / 1024));
            text_draw_right(&lc, face_regular, 12, l.w - 12, y + 20, GFX_RGB(UI_TEXT3), size);
        }
    }
    if (a->npick == 0) {
        text_draw(&lc, face_regular, 13, 40, (row + 1) * PICK_ROW, GFX_RGB(UI_TEXT3), "Nothing here.");
    }
    if (a->note[0] != '\0') {
        text_draw_ex(c, face_regular, 12, s.x + 24, s.y + s.h - 32, GFX_RGB(UI_EMBER), a->note, 0, s.w - 160);
    } else {
        text_draw_ex(c, face_regular, 12, s.x + 24, s.y + s.h - 32, GFX_RGB(UI_TEXT3),
                     "A text file goes in as text; a PNG or JPEG as a picture.", 0, s.w - 160);
    }
    ui_button(c, sheet_button(w, 0), "Cancel", 0, a->hover == H_CANCEL);
}

static void c_draw(window_t *w, canvas_t *c)
{
    cl_t     *a  = A(w);
    const int cw = w->content->w, ch = w->content->h;
    if (a == NULL) {
        return;
    }
    gfx_fill(c, 0, 0, cw, ch, GFX_RGB(UI_WINDOW));
    if (a->view == V_SIGNIN) {
        draw_signin(w, c);
        return;
    }
    int ax, aw;
    area(w, &ax, &aw);
    if (ax > 0) {
        draw_sidebar(w, c);
    }
    layout(w);
    clamp_scroll(w);
    if (chat_empty(a)) {
        /* A new chat: at the top of the column, left-aligned like the turns
         * that will follow it - the spark, what it is, which model. */
        int cx, colw;
        column(w, &cx, &colw);
        const int y = view_top() + 36;
        spark(c, cx + 14, y + 14, 14, GFX_RGB(UI_FACET2), 0);
        text_draw(c, face_light, 28, cx + 40, y + 24, GFX_RGB(UI_TEXT), "A new conversation");
        char line[160];
        int  mi = 0;
        for (int i = 0; i < MODELS; i++) {
            mi = strcmp(models[i].id, a->chat.model) == 0 ? i : mi;
        }
        ksnprintf(line, sizeof(line), "%s, %s", models[mi].name, models[mi].about);
        text_draw_ex(c, face_regular, 13, cx + 40, y + 50, GFX_RGB(UI_TEXT2), line, 0, colw - 40);
        text_draw_ex(c, face_regular, 12, cx + 40, y + 74, GFX_RGB(UI_TEXT3),
                     "Enter sends \xC2\xB7 Shift+Enter starts a new line \xC2\xB7 + attaches a file or a picture", 0,
                     colw - 40);
        if (!a->signed_in) {
            gfx_diamond(c, cx + 44, y + 100, 4, GFX_RGB(UI_AMBER));
            text_draw_ex(c, face_regular, 12, cx + 56, y + 104, GFX_RGB(UI_TEXT2),
                         "Sign in with an API key first: API key, at the foot of the drawer.", 0, colw - 56);
        }
    } else {
        draw_messages(w, c);
    }
    /* The bar at the top: the drawer's button, the chat's name, its size,
     * its instructions. */
    gfx_fill(c, ax, 0, aw, HEAD_H, GFX_RGB(UI_WINDOW));
    {
        const rect_t dr = rect_make(ax + 12, 11, 30, 30);
        if (a->hover == H_DRAWER) {
            gfx_chamfer(c, dr.x, dr.y, dr.w, dr.h, FACET_CHIP, CORNERS_ALL, GFX_RGB(UI_CARD));
        }
        /* A panel with its left part filled: the drawer, open or not. */
        const uint32_t ink = GFX_RGB(a->hover == H_DRAWER ? UI_TEXT : UI_TEXT2);
        gfx_chamfer_stroke(c, dr.x + 7, dr.y + 8, 16, 14, 2, CORNERS_ALL, ink);
        gfx_fill(c, dr.x + 9, dr.y + 10, ax > 0 ? 5 : 2, 10, ink);
    }
    if (!chat_empty(a)) {
        text_draw_ex(c, face_bold, 14, ax + 52, 31, GFX_RGB(UI_TEXT), a->chat.title[0] ? a->chat.title : "New chat", 0,
                     aw - 390);
        const int li = last_of(&a->chat, CLAUDE_ASSISTANT);
        if (li >= 0 && a->chat.m[li].tin + a->chat.m[li].tout > 0) {
            char tok[32], line[64];
            thousands(tok, sizeof(tok), a->chat.m[li].tin + a->chat.m[li].tout);
            ksnprintf(line, sizeof(line), "%s tokens", tok);
            text_draw_right(c, face_regular, 12, ax + aw - 150, 31, GFX_RGB(UI_TEXT3), line);
        }
    }
    const rect_t ir = rect_make(ax + aw - 136, 11, 120, 30);
    facet_chip(c, ir, a->hover == H_INSTR);
    const int has = a->chat.system != NULL && a->chat.system[0] != '\0';
    if (has) {
        gfx_diamond(c, ir.x + 14, ir.y + 15, 3, GFX_RGB(UI_FACET2));
    } else {
        gfx_diamond_stroke(c, ir.x + 14, ir.y + 15, 3, GFX_RGB(UI_TEXT3));
    }
    text_draw(c, face_regular, 12, ir.x + 26, ir.y + 20, GFX_RGB(UI_TEXT2), "Instructions");
    if (!chat_empty(a)) {
        gfx_fill(c, ax, HEAD_H - 1, aw, 1, GFX_RGB(UI_LINE));
    }
    draw_composer(w, c);
    if (a->overlay != O_NONE) {
        draw_overlay(w, c);
    }
}

/* -- doing ------------------------------------------------------------------------------------------------ */

static void set_title(window_t *w)
{
    cl_t *a = A(w);
    gui_set_title(w, a->view == V_SIGNIN ? "Claude" : a->chat.title[0] ? a->chat.title : "Claude");
}

static void clear_attachments(cl_t *a)
{
    for (int i = 0; i < a->natt; i++) {
        kfree(a->att[i].data);
        surface_free(a->att[i].thumb);
    }
    a->natt = 0;
    kfree(a->edit_prefix);
    a->edit_prefix = NULL;
}

static void new_chat(window_t *w)
{
    cl_t *a = A(w);
    if (a->job != NULL && a->job->kind == JOB_REPLY) {
        a->job->cancel = 1;
    }
    chat_clear(&a->chat);
    ksnprintf(a->chat.model, sizeof(a->chat.model), "%s", a->cfg.model);
    ksnprintf(a->chat.effort, sizeof(a->chat.effort), "%s", a->cfg.effort);
    a->sel_entry = -1;
    a->editing   = -1;
    a->scroll    = 0;
    a->focus     = F_COMPOSER;
    tf_set(&a->input, "");
    clear_attachments(a);
    set_title(w);
    gui_redraw(w);
}

static void open_chat(window_t *w, int entry)
{
    cl_t *a = A(w);
    if (entry < 0 || entry >= a->nent) {
        return;
    }
    if (a->job != NULL && a->job->kind == JOB_REPLY) {
        return; /* one answer at a time, in the chat it belongs to */
    }
    if (chat_load(&a->chat, a->ent[entry].id)) {
        a->sel_entry = entry;
        a->editing   = -1;
        a->streaming = -1;
        layout(w);
        to_bottom(w);
        a->stick = 1;
        a->focus = F_COMPOSER;
        set_title(w);
    }
    gui_redraw(w);
}

/* Claude's answer to what the chat holds now. */
static void ask(window_t *w)
{
    cl_t   *a = A(w);
    chat_t *c = &a->chat;
    if (a->job != NULL || c->n == 0) {
        return;
    }
    /* The key and the address as they are now: `claude key` may have changed them. */
    a->signed_in = claude_config_load(&a->cfg);
    if (!a->signed_in) {
        a->view = V_SIGNIN;
        a->focus = F_KEY;
        set_title(w);
        gui_redraw(w);
        return;
    }
    c->err_kind = ERR_NONE;
    c->err[0]   = '\0';
    job_t *j    = job_for(a);
    if (j == NULL) {
        ksnprintf(c->err, sizeof(c->err), "out of memory");
        c->err_kind = ERR_OTHER;
        return;
    }
    msg_t *m = chat_add(c);
    if (m == NULL) {
        job_free(j);
        return;
    }
    m->role = CLAUDE_ASSISTANT;
    m->text = dup_s("");
    ksnprintf(m->model, sizeof(m->model), "%s", c->model);
    a->streaming = c->n - 1;
    if (!job_start(a, j)) {
        msg_free(m);
        c->n--;
        a->streaming = -1;
        return;
    }
    a->stick = 1;
    layout(w);
    to_bottom(w);
    gui_redraw(w);
}

/* A content array for what is being sent: attachments, then the words. */
static char *content_for(cl_t *a, const char *text)
{
    if (a->natt == 0 && a->edit_prefix == NULL) {
        return NULL;
    }
    claude_buf_t b = { 0 };
    claude_buf_str(&b, "[");
    int first = 1;
    if (a->edit_prefix != NULL && a->edit_prefix[0] != '\0') {
        claude_buf_str(&b, a->edit_prefix);
        first = 0;
    }
    for (int i = 0; i < a->natt; i++) {
        const att_t *t = &a->att[i];
        claude_buf_str(&b, first ? "" : ",");
        first = 0;
        if (t->image) {
            claude_buf_str(&b, "{\"type\":\"image\",\"source\":{\"type\":\"base64\",\"media_type\":\"");
            claude_buf_str(&b, t->media);
            claude_buf_str(&b, "\",\"data\":\"");
            claude_buf_put(&b, t->data, t->len);
            claude_buf_str(&b, "\"}}");
        } else {
            claude_buf_t f = { 0 };
            claude_buf_str(&f, "<file name=\"");
            claude_buf_str(&f, t->name);
            claude_buf_str(&f, "\">\n");
            claude_buf_put(&f, t->data, t->len);
            claude_buf_str(&f, t->len > 0 && t->data[t->len - 1] == '\n' ? "</file>" : "\n</file>");
            claude_buf_str(&b, "{\"type\":\"text\",\"text\":");
            claude_buf_json(&b, f.p != NULL ? f.p : "", f.n);
            claude_buf_str(&b, "}");
            claude_buf_free(&f);
        }
    }
    if (text[0] != '\0') {
        claude_buf_str(&b, first ? "{\"type\":\"text\",\"text\":" : ",{\"type\":\"text\",\"text\":");
        claude_buf_json(&b, text, strlen(text));
        claude_buf_str(&b, "}");
    }
    claude_buf_str(&b, "]");
    if (b.oom) {
        claude_buf_free(&b);
        return NULL;
    }
    return b.p;
}

static void make_id(char *out, size_t cap)
{
    rtc_time_t t;
    timer_walltime(&t);
    ksnprintf(out, cap, "%04u%02u%02u-%02u%02u%02u-%04x", (unsigned)t.year, (unsigned)t.month, (unsigned)t.day,
              (unsigned)t.hour, (unsigned)t.minute, (unsigned)t.second, (unsigned)(timer_now_ns() >> 10) & 0xffff);
}

/* Drops message i and everything after it, from the chat and its file. */
static void truncate_from(cl_t *a, int i)
{
    chat_t *c = &a->chat;
    while (c->n > i) {
        msg_free(&c->m[--c->n]);
    }
    c->err_kind = ERR_NONE;
    chat_save(c);
}

static void send(window_t *w)
{
    cl_t       *a    = A(w);
    chat_t     *c    = &a->chat;
    const char *text = tf_text(&a->input);
    if (a->job != NULL) {
        return;
    }
    int only_space = 1;
    for (const char *p = text; *p != '\0'; p++) {
        only_space &= *p == ' ' || *p == '\n';
    }
    if (only_space && a->natt == 0 && a->edit_prefix == NULL) {
        return;
    }
    if (!a->signed_in) {
        a->view  = V_SIGNIN;
        a->focus = F_KEY;
        set_title(w);
        gui_redraw(w);
        return;
    }
    char files[sizeof(c->m[0].files)] = "";
    if (a->editing >= 0 && a->editing < c->n) {
        ksnprintf(files, sizeof(files), "%s", c->m[a->editing].files);
        truncate_from(a, a->editing);
    }
    char *content = content_for(a, only_space ? "" : text);
    if ((a->natt > 0 || a->edit_prefix != NULL) && content == NULL) {
        gui_notify("Claude", "Out of memory for the attachments.");
        return;
    }
    msg_t *m = chat_add(c);
    if (m == NULL) {
        kfree(content);
        return;
    }
    m->role    = CLAUDE_USER;
    m->text    = dup_s(only_space ? "" : text);
    m->len     = m->text != NULL ? strlen(m->text) : 0;
    m->content = content;
    ksnprintf(m->files, sizeof(m->files), "%s", files);
    for (int i = 0; i < a->natt; i++) {
        const size_t at = strlen(m->files);
        ksnprintf(m->files + at, sizeof(m->files) - at, "%s%s", at > 0 ? "/" : "", a->att[i].name);
        m->thumb[i < ATT_MAX ? i : ATT_MAX - 1] = a->att[i].thumb;
        a->att[i].thumb = NULL;
    }
    if (c->id[0] == '\0') {
        make_id(c->id, sizeof(c->id));
        c->created = timer_unix_time();
        title_from(c->title, sizeof(c->title), m->text, m->files);
        chat_save(c);
        list_chats(a);
        set_title(w);
    } else {
        chat_append(c, m);
        list_chats(a);
    }
    tf_set(&a->input, "");
    clear_attachments(a);
    a->editing = -1;
    ask(w);
}

/* What came back, into the chat and its file. */
static void finish(window_t *w)
{
    cl_t   *a = A(w);
    job_t  *j = a->job;
    chat_t *c = &a->chat;
    a->job    = NULL;
    if (j->kind == JOB_TEST) {
        if (j->e == 0 && j->status == 200) {
            ksnprintf(a->cfg.key, sizeof(a->cfg.key), "%s", tf_text(&a->key));
            claude_config_save(&a->cfg);
            a->signed_in = 1;
            a->status_bad = 0;
            ksnprintf(a->status, sizeof(a->status), "The key works. You are signed in.");
            tf_set(&a->key, "");
            a->view  = V_CHAT;
            a->focus = F_COMPOSER;
            set_title(w);
        } else if (j->e != 0) {
            /* No answer at all: kept, since it may well be right. */
            ksnprintf(a->cfg.key, sizeof(a->cfg.key), "%s", tf_text(&a->key));
            claude_config_save(&a->cfg);
            a->signed_in  = 1;
            a->status_bad = 1;
            ksnprintf(a->status, sizeof(a->status), "Saved, but not tested: the API did not answer (%s).", j->error);
        } else {
            a->status_bad = 1;
            ksnprintf(a->status, sizeof(a->status), "%s",
                      j->status == 401 ? "That key was not accepted. Check it was copied whole."
                                       : j->error[0] != '\0' ? j->error : "The API refused the key.");
        }
        job_free(j);
        gui_redraw(w);
        return;
    }
    msg_t *m = a->streaming >= 0 && a->streaming < c->n ? &c->m[a->streaming] : NULL;
    a->streaming = -1;
    if (m == NULL) {
        job_free(j);
        return;
    }
    claude_reply_t *r = &j->r;
    kfree(m->text);
    m->text = r->text != NULL ? r->text : dup_n(j->buf != NULL ? j->buf : "", j->n);
    m->len  = m->text != NULL ? strlen(m->text) : 0;
    r->text = NULL;
    m->tin  = r->input_tokens;
    m->tout = r->output_tokens;
    if (r->model[0] != '\0') {
        ksnprintf(m->model, sizeof(m->model), "%s", r->model);
    }
    const int stopped = j->cancel;
    if (j->e == 0 && !stopped) {
        /* Whole: kept as the API wrote it, for the next turn. */
        m->content = r->content;
        r->content = NULL;
        ksnprintf(m->stop, sizeof(m->stop), "%s", r->stop_reason);
        if (strcmp(r->stop_reason, "refusal") == 0 && m->len == 0) {
            c->err_kind = ERR_REFUSED;
            ksnprintf(c->err, sizeof(c->err), "%s", r->error[0] ? r->error : "Its safeguards stopped this request. Try asking another way.");
        }
    } else {
        /* Cut short: what came is kept as text; with no text, nothing is. */
        ksnprintf(m->stop, sizeof(m->stop), "%s", stopped ? "stopped" : "error");
        if (!stopped) {
            net_info_t ni;
            net_info(&ni);
            c->err_kind = !ni.up || r->status == 0 ? ERR_NET
                          : r->status == 401 || r->status == 403 ? ERR_KEY
                          : r->status == 429                      ? ERR_RATE
                          : r->status == 529 || r->status >= 500  ? ERR_BUSY
                                                                  : ERR_OTHER;
            /* What to do about it, then the words of whoever said no. */
            static const char *const advice[] = { "", "Check the network, then retry.", "Change it, or check it at console.anthropic.com.",
                                                   "Wait a minute, then retry.", "Retry in a little while.", "", "" };
            const char *said = r->error[0] ? r->error : "no answer";
            if (!ni.up) {
                ksnprintf(c->err, sizeof(c->err), "There is no network: nyrf has no address yet.");
            } else if (c->err_kind < (int)(sizeof(advice) / sizeof(advice[0])) && advice[c->err_kind][0] != '\0') {
                ksnprintf(c->err, sizeof(c->err), "%s It said: %s", advice[c->err_kind], said);
            } else {
                ksnprintf(c->err, sizeof(c->err), "%s", said);
            }
        } else if (m->len == 0) {
            c->err_kind = ERR_STOPPED;
            ksnprintf(c->err, sizeof(c->err), "Retry to ask again, or write something else.");
        }
    }
    if (m->len == 0 && m->content == NULL) {
        msg_free(m);
        c->n--;
    } else {
        chat_append(c, m);
        if (!stopped && j->e != 0) {
            c->err_kind = ERR_NONE; /* the partial answer says enough */
        }
    }
    job_free(j);
    list_chats(a);
    layout(w);
    if (a->stick) {
        to_bottom(w);
    }
    gui_redraw(w);
}

static void stop(window_t *w)
{
    cl_t *a = A(w);
    if (a->job != NULL && a->job->kind == JOB_REPLY) {
        a->job->cancel = 1;
    }
}

static void regenerate(window_t *w)
{
    cl_t   *a = A(w);
    chat_t *c = &a->chat;
    if (a->job != NULL || c->n == 0 || c->m[c->n - 1].role != CLAUDE_ASSISTANT) {
        return;
    }
    truncate_from(a, c->n - 1);
    ask(w);
}

/* The person's last message, back in the box to change and send again. */
static void edit_last(window_t *w)
{
    cl_t     *a = A(w);
    chat_t   *c = &a->chat;
    const int i = last_of(c, CLAUDE_USER);
    if (a->job != NULL || i < 0) {
        return;
    }
    const msg_t *m = &c->m[i];
    tf_set(&a->input, m->text != NULL ? m->text : "");
    clear_attachments(a);
    if (m->content != NULL) {
        /* The attachments' blocks stay as they were: all but the last, the words. */
        const json_t doc = json_doc(m->content, strlen(m->content));
        const int    n   = json_count(doc);
        json_t       last;
        char         key[16];
        ksnprintf(key, sizeof(key), "%d", n - 1);
        const int words = m->len > 0;
        if (n > 0 && json_get(doc, key, &last)) {
            const char *end = words ? last.p : last.p + last.n;
            const char *s   = m->content + 1;
            while (end > s && (end[-1] == ',' || end[-1] == ' ')) {
                end--;
            }
            a->edit_prefix = dup_n(s, (size_t)(end - s));
        }
    }
    a->editing = i;
    a->focus   = F_COMPOSER;
    gui_redraw(w);
}

static void copy_msg(window_t *w, int i)
{
    cl_t *a = A(w);
    if (i < 0 || i >= a->chat.n) {
        return;
    }
    nysh_set_clipboard(a->chat.m[i].text != NULL ? a->chat.m[i].text : "", a->chat.m[i].len);
    a->copied_msg   = i;
    a->copied_block = -1;
    a->copied_ms    = now_ms();
}

/* -- attachments ----------------------------------------------------------------------------------------- */

static surface_t *thumb_of(surface_t *s)
{
    /* Halved until small, then squared off by the corner it is drawn from. */
    surface_t *cur = s;
    while (cur != NULL && (cur->w > 96 || cur->h > 96)) {
        surface_t *h = gfx_half(cur);
        if (cur != s) {
            surface_free(cur);
        }
        cur = h;
    }
    if (cur == s) {
        surface_t *copy = surface_new(s->w, s->h);
        if (copy != NULL) {
            canvas_t cc = canvas_of(copy);
            gfx_copy(&cc, 0, 0, s, rect_make(0, 0, s->w, s->h));
        }
        return copy;
    }
    return cur;
}

static void attach(window_t *w, const char *path)
{
    cl_t *a = A(w);
    if (a->natt >= ATT_MAX) {
        ksnprintf(a->note, sizeof(a->note), "Eight attachments at most.");
        return;
    }
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        ksnprintf(a->note, sizeof(a->note), "That file could not be read.");
        return;
    }
    att_t      *t    = &a->att[a->natt];
    const char *base = strrchr(path, '/') != NULL ? strrchr(path, '/') + 1 : path;
    memset(t, 0, sizeof(*t));
    ksnprintf(t->name, sizeof(t->name), "%s", base);
    const uint8_t *b   = (const uint8_t *)data;
    const int      png = len > 8 && b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G';
    const int      jpg = len > 3 && b[0] == 0xFF && b[1] == 0xD8;
    if (png || jpg) {
        const char *why = NULL;
        surface_t  *s   = png ? png_decode(b, len, &why) : jpeg_decode(b, len, &why);
        if (s == NULL) {
            kfree(data);
            ksnprintf(a->note, sizeof(a->note), "That picture could not be read: %s.", why != NULL ? why : "damaged");
            return;
        }
        uint8_t *bytes = b == NULL ? NULL : (uint8_t *)data;
        size_t   n     = len;
        ksnprintf(t->media, sizeof(t->media), "%s", png ? "image/png" : "image/jpeg");
        if (len > IMAGE_MAX || s->w > 4000 || s->h > 4000) {
            /* Too big to send: halved until it is not, and sent as a PNG. */
            surface_t *cur = s;
            uint8_t   *enc = NULL;
            int64_t    el  = -1;
            for (int k = 0; k < 6; k++) {
                if (cur->w > 1568 || cur->h > 1568 || el > (int64_t)IMAGE_MAX || k > 0) {
                    surface_t *h = gfx_half(cur);
                    if (cur != s) {
                        surface_free(cur);
                    }
                    cur = h;
                    if (cur == NULL) {
                        break;
                    }
                    if (cur->w > 1568 || cur->h > 1568) {
                        continue;
                    }
                }
                kfree(enc);
                el = png_encode(cur, &enc);
                if (el > 0 && el <= (int64_t)IMAGE_MAX) {
                    break;
                }
            }
            if (cur != s) {
                surface_free(cur);
            }
            if (el <= 0 || el > (int64_t)IMAGE_MAX) {
                kfree(enc);
                kfree(data);
                surface_free(s);
                ksnprintf(a->note, sizeof(a->note), "That picture is too large to send.");
                return;
            }
            kfree(data);
            data  = (char *)enc;
            bytes = enc;
            n     = (size_t)el;
            ksnprintf(t->media, sizeof(t->media), "image/png");
        }
        t->data  = base64(bytes, n, &t->len);
        t->image = 1;
        t->thumb = thumb_of(s);
        surface_free(s);
        kfree(data);
        if (t->data == NULL) {
            surface_free(t->thumb);
            ksnprintf(a->note, sizeof(a->note), "Out of memory for that picture.");
            return;
        }
    } else {
        /* Text: no NULs, and not too much of it. */
        if (len > TEXT_MAX || memchr(data, 0, len) != NULL) {
            kfree(data);
            ksnprintf(a->note, sizeof(a->note), len > TEXT_MAX ? "That file is too long to send as text."
                                                               : "Only text files and PNG or JPEG pictures can be attached.");
            return;
        }
        t->data = data;
        t->len  = len;
    }
    a->natt++;
    a->overlay = O_NONE;
    a->focus   = F_COMPOSER;
    a->note[0] = '\0';
}

static int dirent_cmp(const vfs_dirent_t *x, const vfs_dirent_t *y)
{
    if (x->type != y->type) {
        return x->type == VFS_DIR ? -1 : 1;
    }
    const char *p = x->name, *q = y->name;
    for (;; p++, q++) {
        const int c1 = lower((unsigned char)*p), c2 = lower((unsigned char)*q);
        if (c1 != c2 || c1 == 0) {
            return c1 - c2;
        }
    }
}

static void pick_list_dir(cl_t *a, const char *dir)
{
    vfs_node_t  *d;
    vfs_dirent_t e;
    ksnprintf(a->pick_dir, sizeof(a->pick_dir), "%s", dir);
    a->npick       = 0;
    a->pick_scroll = 0;
    if (vfs_lookup(dir, NULL, &d) != VFS_OK || d->type != VFS_DIR) {
        return;
    }
    for (uint64_t i = 0; a->npick < 128 && vfs_readdir(d, i, &e) > 0; i++) {
        if (e.name[0] != '.') {
            a->pick[a->npick++] = e;
        }
    }
    for (int i = 1; i < a->npick; i++) {
        vfs_dirent_t k = a->pick[i];
        int          j = i - 1;
        while (j >= 0 && dirent_cmp(&a->pick[j], &k) > 0) {
            a->pick[j + 1] = a->pick[j];
            j--;
        }
        a->pick[j + 1] = k;
    }
}

/* -- menus ------------------------------------------------------------------------------------------------ */

static window_t *menu_win;

enum { M_MODEL = 100, M_EFFORT = 200, M_RENAME = 300, M_DELETE, M_DELETE_SURE, M_ATTACH };

static int menu_entry; /* the chat a menu is about */

static void pick(void *ctx, int id)
{
    window_t *w = ctx;
    cl_t     *a = A(w);
    if (a == NULL || w != menu_win) {
        return;
    }
    if (id >= M_MODEL && id < M_MODEL + MODELS) {
        ksnprintf(a->chat.model, sizeof(a->chat.model), "%s", models[id - M_MODEL].id);
        ksnprintf(a->cfg.model, sizeof(a->cfg.model), "%s", a->chat.model);
        claude_config_save(&a->cfg);
        chat_save(&a->chat);
    } else if (id >= M_EFFORT && id < M_EFFORT + EFFORTS) {
        ksnprintf(a->chat.effort, sizeof(a->chat.effort), "%s", efforts[id - M_EFFORT].id);
        ksnprintf(a->cfg.effort, sizeof(a->cfg.effort), "%s", a->chat.effort);
        claude_config_save(&a->cfg);
        chat_save(&a->chat);
    } else if (id == M_RENAME && menu_entry >= 0 && menu_entry < a->nent) {
        a->renaming = menu_entry;
        tf_set(&a->rename, a->ent[menu_entry].title);
        a->rename.anchor = 0;
        a->focus         = F_RENAME;
    } else if (id == M_DELETE && menu_entry >= 0 && menu_entry < a->nent) {
        /* Asked again, in red: a chat deleted is gone. */
        static char        label[140];
        ksnprintf(label, sizeof(label), "Delete \xE2\x80\x9C%.80s\xE2\x80\x9D for good", a->ent[menu_entry].title);
        const menu_item_t items[] = { { label, M_DELETE_SURE, MENU_DANGER }, { "Keep it", 0, 0 } };
        int               mx, my;
        gui_mouse_pos(&mx, &my);
        menu_open(mx, my, items, 2, pick, w);
    } else if (id == M_DELETE_SURE && menu_entry >= 0 && menu_entry < a->nent) {
        char path[VFS_PATH_MAX];
        chat_path(path, sizeof(path), a->ent[menu_entry].id);
        const int open = strcmp(a->ent[menu_entry].id, a->chat.id) == 0;
        if (open && a->job != NULL && a->job->kind == JOB_REPLY) {
            a->job->cancel = 1;
        }
        vfs_remove(path, NULL);
        search_free(a);
        list_chats(a);
        if (open) {
            new_chat(w);
        }
        if (searching(a)) {
            search_run(a);
        }
    }
    gui_redraw(w);
}

static void open_menu(window_t *w, int kind, rect_t at)
{
    cl_t       *a = A(w);
    menu_item_t items[EFFORTS + 1];
    static char labels[8][96];
    int         n = 0;
    menu_win      = w;
    if (kind == M_MODEL) {
        for (int i = 0; i < MODELS; i++) {
            const int on = strcmp(models[i].id, a->chat.model) == 0;
            ksnprintf(labels[i], sizeof(labels[i]), "%s%s  \xE2\x80\x94  %s", on ? "\xE2\x9C\x93 " : "    ", models[i].name,
                      models[i].about);
            items[n++] = (menu_item_t){ labels[i], M_MODEL + i, 0 };
        }
    } else {
        for (int i = 0; i < EFFORTS; i++) {
            const int on = strcmp(efforts[i].id, a->chat.effort) == 0;
            ksnprintf(labels[i], sizeof(labels[i]), "%s%s", on ? "\xE2\x9C\x93 " : "    ", efforts[i].name);
            items[n++] = (menu_item_t){ labels[i], M_EFFORT + i, 0 };
        }
    }
    /* Above the chip: the box is at the bottom of the window. */
    const int h = n * 28 + 12;
    menu_open(w->frame.x + at.x, w->frame.y + TITLE_H + at.y - h - 6, items, n, pick, w);
}

/* -- input ------------------------------------------------------------------------------------------------ */

static int hit_sidebar(window_t *w, int x, int y, int *index)
{
    cl_t *a = A(w);
    if (area_x_of(w) == 0 || x >= SIDEBAR_W) {
        return H_NONE;
    }
    if (rect_contains(new_rect(), x, y)) {
        return H_NEW;
    }
    if (rect_contains(search_rect(), x, y)) {
        return H_SEARCH;
    }
    const rect_t acc = account_rect(w);
    if (rect_contains(acc, x, y)) {
        return H_ACCOUNT;
    }
    if (y >= LIST_TOP && y < acc.y - 6) {
        const int n = build_rows(a);
        for (int k = 0; k < n; k++) {
            const int ry = LIST_TOP + rows[k].y - a->sb_scroll;
            if (rows[k].entry >= 0 && y >= ry && y < ry + rows[k].h) {
                *index = rows[k].entry;
                return H_ROW;
            }
        }
    }
    return H_NONE;
}

static int hit(window_t *w, int x, int y, int *index)
{
    cl_t *a = A(w);
    *index  = -1;
    if (a->view == V_SIGNIN) {
        if (rect_contains(key_rect(w), x, y)) {
            return H_NONE;
        }
        if (rect_contains(test_rect(w), x, y)) {
            return H_TEST;
        }
        if (rect_contains(console_rect(w), x, y)) {
            return H_CONSOLE;
        }
        if (a->signed_in && rect_contains(back_rect(w), x, y)) {
            return H_BACK;
        }
        if (a->signed_in && rect_contains(signout_rect(w), x, y)) {
            return H_SIGNOUT;
        }
        return H_NONE;
    }
    if (a->overlay == O_INSTR) {
        return rect_contains(sheet_button(w, 0), x, y) ? H_OK : rect_contains(sheet_button(w, 1), x, y) ? H_CANCEL : H_NONE;
    }
    if (a->overlay == O_PICKER) {
        if (rect_contains(sheet_button(w, 0), x, y)) {
            return H_CANCEL;
        }
        for (int i = 0; i < (int)(sizeof(places) / sizeof(places[0])); i++) {
            if (rect_contains(place_rect(w, i), x, y)) {
                *index = i;
                return H_PLACE;
            }
        }
        const rect_t l = pick_list(w);
        if (rect_contains(l, x, y)) {
            const int up  = strcmp(a->pick_dir, "/") != 0;
            const int row = (y - l.y + a->pick_scroll) / PICK_ROW - up;
            if (row == -1) {
                return H_UP;
            }
            if (row >= 0 && row < a->npick) {
                *index = row;
                return H_PICK;
            }
        }
        return H_NONE;
    }
    const int sb = hit_sidebar(w, x, y, index);
    if (sb != H_NONE || (area_x_of(w) > 0 && x < SIDEBAR_W)) {
        return sb;
    }
    int ax, aw;
    area(w, &ax, &aw);
    if (rect_contains(rect_make(ax + 12, 11, 30, 30), x, y)) {
        return H_DRAWER;
    }
    if (rect_contains(rect_make(ax + aw - 136, 11, 120, 30), x, y)) {
        return H_INSTR;
    }
    if (rect_contains(send_rect(w), x, y)) {
        return H_SEND;
    }
    if (rect_contains(attach_rect(w), x, y)) {
        return H_ATTACH;
    }
    if (rect_contains(model_rect(w), x, y)) {
        return H_MODEL;
    }
    if (takes_effort(a->chat.model) && rect_contains(effort_rect(w), x, y)) {
        return H_EFFORT;
    }
    for (int i = 0; i < a->natt; i++) {
        const rect_t ar = att_rect(w, i);
        if (rect_contains(rect_make(ar.x + ar.w - 22, ar.y, 22, 22), x, y)) {
            *index = i;
            return H_ATT_X;
        }
    }
    if (y < view_top() || y >= view_bottom(w)) {
        return H_NONE;
    }
    chat_t   *c  = &a->chat;
    const int lu = last_of(c, CLAUDE_USER), lc = last_of(c, CLAUDE_ASSISTANT);
    if (c->err_kind != ERR_NONE && c->n > 0 && c->m[c->n - 1].role == CLAUDE_USER) {
        int cx, colw;
        column(w, &cx, &colw);
        const int    ey = view_top() + c->m[c->n - 1].y + c->m[c->n - 1].h + MSG_GAP - a->scroll;
        const rect_t b  = rect_make(cx + colw - 116, ey + 22, 100, 32);
        if (rect_contains(b, x, y)) {
            return H_RETRY;
        }
    }
    for (int i = 0; i < c->n; i++) {
        const msg_t *m = &c->m[i];
        if (has_think(m) && rect_contains(think_rect(w, m), x, y)) {
            *index = i;
            return H_THINK;
        }
        if (a->hover_msg == i || i == lc) {
            if (rect_contains(action_rect(w, m, 0), x, y)) {
                *index = i;
                return H_COPY;
            }
            if (m->role == CLAUDE_ASSISTANT && i == lc && i == c->n - 1 && rect_contains(action_rect(w, m, 1), x, y)) {
                return H_REGEN;
            }
            if (m->role == CLAUDE_USER && i == lu && a->job == NULL && rect_contains(action_rect(w, m, 1), x, y)) {
                return H_EDIT;
            }
        }
    }
    return H_NONE;
}

/* The message under a point of the view, and the Markdown under it. */
static int msg_at(window_t *w, int x, int y, md_hit_t *mh)
{
    cl_t *a = A(w);
    int   cx, colw;
    column(w, &cx, &colw);
    mh->kind = MD_HIT_NONE;
    if (y < view_top() || y >= view_bottom(w) || x < area_x_of(w)) {
        return -1;
    }
    const int vy = y - view_top() + a->scroll;
    for (int i = 0; i < a->chat.n; i++) {
        const msg_t *m = &a->chat.m[i];
        if (vy >= m->y && vy < m->y + m->h + MSG_GAP) {
            if (m->role == CLAUDE_ASSISTANT) {
                md_hit(m->md, x - cx, vy - m->y - md_top(m), mh);
            }
            return i;
        }
    }
    return -1;
}

static void open_picker(window_t *w)
{
    cl_t *a = A(w);
    if (a->pick_dir[0] == '\0') {
        ksnprintf(a->pick_dir, sizeof(a->pick_dir), "%s", NYSH_HOME);
    }
    pick_list_dir(a, a->pick_dir);
    a->overlay = O_PICKER;
    a->note[0] = '\0';
}

static void open_signin(window_t *w)
{
    cl_t *a       = A(w);
    a->view       = V_SIGNIN;
    a->focus      = F_KEY;
    a->status[0]  = '\0';
    a->status_bad = 0;
    tf_set(&a->key, "");
    set_title(w);
}

static void test_key(window_t *w)
{
    cl_t       *a   = A(w);
    const char *key = tf_text(&a->key);
    if (a->job != NULL) {
        return;
    }
    if (key[0] == '\0') {
        a->status_bad = 1;
        ksnprintf(a->status, sizeof(a->status), "Paste a key first: Ctrl+V, or the middle button.");
        return;
    }
    if (strncmp(key, "sk-", 3) != 0) {
        a->status_bad = 1;
        ksnprintf(a->status, sizeof(a->status), "That does not look like an API key: they start sk-ant-.");
        return;
    }
    job_t *j = kzalloc(sizeof(job_t));
    if (j == NULL) {
        return;
    }
    j->kind = JOB_TEST;
    j->cfg  = a->cfg;
    ksnprintf(j->cfg.key, sizeof(j->cfg.key), "%s", key);
    if (job_start(a, j)) {
        a->status_bad = 0;
        ksnprintf(a->status, sizeof(a->status), "Asking the API whether it knows this key\xE2\x80\xA6");
    }
}

static void click(window_t *w, int k, int index, const gui_event_t *e)
{
    cl_t   *a = A(w);
    chat_t *c = &a->chat;
    switch (k) {
    case H_DRAWER: a->drawer = !a->drawer; break;
    case H_THINK:
        if (index >= 0 && index < c->n) {
            c->m[index].think_open = !c->m[index].think_open;
        }
        break;
    case H_NEW: new_chat(w); break;
    case H_SEARCH: a->focus = F_SEARCH; break;
    case H_ROW:
        if (e->button & MOUSE_RIGHT) {
            menu_entry = index;
            menu_win   = w;
            const menu_item_t items[] = { { "Rename", M_RENAME, 0 }, { "", 0, MENU_SEPARATOR }, { "Delete", M_DELETE, MENU_DANGER } };
            int               mx, my;
            gui_mouse_pos(&mx, &my);
            menu_open(mx, my, items, 3, pick, w);
        } else if (e->clicks >= 2) {
            menu_entry = index;
            menu_win   = w;
            pick(w, M_RENAME);
        } else {
            open_chat(w, index);
        }
        break;
    case H_ACCOUNT: open_signin(w); break;
    case H_INSTR:
        a->overlay = O_INSTR;
        tf_set(&a->instr, c->system != NULL ? c->system : "");
        a->focus = F_INSTR;
        break;
    case H_SEND:
        if (a->job != NULL) {
            stop(w);
        } else {
            send(w);
        }
        break;
    case H_ATTACH: open_picker(w); break;
    case H_MODEL: open_menu(w, M_MODEL, model_rect(w)); break;
    case H_EFFORT: open_menu(w, M_EFFORT, effort_rect(w)); break;
    case H_ATT_X:
        if (index >= 0 && index < a->natt) {
            kfree(a->att[index].data);
            surface_free(a->att[index].thumb);
            memmove(&a->att[index], &a->att[index + 1], sizeof(att_t) * (size_t)(a->natt - index - 1));
            a->natt--;
        }
        break;
    case H_COPY: copy_msg(w, index); break;
    case H_REGEN: regenerate(w); break;
    case H_EDIT: edit_last(w); break;
    case H_RETRY:
        if (c->err_kind == ERR_KEY) {
            open_signin(w);
        } else {
            ask(w);
        }
        break;
    case H_TEST: test_key(w); break;
    case H_CONSOLE: web_open_url("https://console.anthropic.com/settings/keys"); break;
    case H_BACK:
        a->view  = V_CHAT;
        a->focus = F_COMPOSER;
        set_title(w);
        break;
    case H_SIGNOUT:
        a->cfg.key[0] = '\0';
        claude_config_save(&a->cfg);
        a->signed_in = 0;
        a->status_bad = 0;
        ksnprintf(a->status, sizeof(a->status), "Signed out: the key is gone from this computer.");
        break;
    case H_OK: {
        kfree(c->system);
        c->system  = dup_s(tf_text(&a->instr));
        a->overlay = O_NONE;
        a->focus   = F_COMPOSER;
        chat_save(c);
        break;
    }
    case H_CANCEL:
        a->overlay = O_NONE;
        a->focus   = F_COMPOSER;
        break;
    case H_PLACE: pick_list_dir(a, places[index].path); break;
    case H_UP: {
        char  up[VFS_PATH_MAX];
        ksnprintf(up, sizeof(up), "%s", a->pick_dir);
        char *slash = strrchr(up, '/');
        if (slash != NULL) {
            *slash = slash == up ? (slash[1] = '\0', '/') : '\0';
        }
        pick_list_dir(a, up[0] != '\0' ? up : "/");
        break;
    }
    case H_PICK: {
        const vfs_dirent_t *ent = &a->pick[index];
        char                path[VFS_PATH_MAX];
        ksnprintf(path, sizeof(path), "%s%s%s", a->pick_dir, strcmp(a->pick_dir, "/") == 0 ? "" : "/", ent->name);
        if (ent->type == VFS_DIR) {
            pick_list_dir(a, path);
        } else {
            attach(w, path);
        }
        break;
    }
    default: break;
    }
}

static void finish_rename(window_t *w, int keep)
{
    cl_t *a = A(w);
    if (a->renaming < 0) {
        return;
    }
    const char *name = tf_text(&a->rename);
    if (keep && name[0] != '\0' && a->renaming < a->nent) {
        entry_t *e = &a->ent[a->renaming];
        if (strcmp(e->id, a->chat.id) == 0) {
            ksnprintf(a->chat.title, sizeof(a->chat.title), "%s", name);
            chat_save(&a->chat);
            set_title(w);
        } else {
            chat_t other;
            memset(&other, 0, sizeof(other));
            if (chat_load(&other, e->id)) {
                ksnprintf(other.title, sizeof(other.title), "%s", name);
                chat_save(&other);
            }
            chat_clear(&other);
        }
        list_chats(a);
    }
    a->renaming = -1;
    a->focus    = F_COMPOSER;
}

static void key(window_t *w, const gui_event_t *e)
{
    cl_t          *a = A(w);
    const uint16_t k = e->key;
    if (a->view == V_SIGNIN) {
        const int r = tf_key(&a->key, e);
        if (r == TF_ENTER) {
            test_key(w);
        } else if (r == TF_ESCAPE && a->signed_in) {
            a->view = V_CHAT;
            a->focus = F_COMPOSER;
            set_title(w);
        }
        return;
    }
    if (a->overlay == O_INSTR) {
        if (tf_key(&a->instr, e) == TF_ESCAPE) {
            a->overlay = O_NONE;
            a->focus   = F_COMPOSER;
        }
        return;
    }
    if (a->overlay == O_PICKER) {
        if (k == 0x1B) {
            a->overlay = O_NONE;
        }
        return;
    }
    if (k == 0x0E) { /* Ctrl+N */
        new_chat(w);
        return;
    }
    if (k == 0x02) { /* Ctrl+B: the drawer */
        a->drawer = !a->drawer;
        return;
    }
    if (k == 0x0B) { /* Ctrl+K */
        a->focus = F_SEARCH;
        a->search.anchor = 0;
        a->search.cur    = a->search.n;
        return;
    }
    if (a->focus == F_RENAME) {
        const int r = tf_key(&a->rename, e);
        if (r == TF_ENTER || r == TF_ESCAPE) {
            finish_rename(w, r == TF_ENTER);
        }
        return;
    }
    if (a->focus == F_SEARCH) {
        const int r = tf_key(&a->search, e);
        if (r == TF_CHANGED) {
            a->sb_scroll = 0;
            search_run(a);
        } else if (r == TF_ESCAPE) {
            tf_set(&a->search, "");
            search_free(a);
            a->focus = F_COMPOSER;
        } else if (r == TF_ENTER && a->nmatch > 0) {
            open_chat(w, a->matches[0]);
            tf_set(&a->search, "");
            search_free(a);
            a->focus = F_COMPOSER;
        } else if (r == TF_IGNORED && k == KEY_DOWN && a->nmatch > 0) {
            open_chat(w, a->matches[0]);
        }
        return;
    }
    if (k == 0x1B) {
        if (a->job != NULL) {
            stop(w);
        } else if (a->editing >= 0) {
            a->editing = -1;
            tf_set(&a->input, "");
            clear_attachments(a);
        }
        return;
    }
    a->focus = F_COMPOSER;
    if (k == KEY_UP && a->input.n == 0 && a->natt == 0) {
        edit_last(w);
        return;
    }
    if (k == KEY_PGUP || k == KEY_PGDN) {
        a->scroll += (k == KEY_PGUP ? -1 : 1) * view_h(w) * 9 / 10;
        a->stick = 0;
        clamp_scroll(w);
        return;
    }
    const int r = tf_key(&a->input, e);
    if (r == TF_ENTER) {
        send(w);
    }
}

static void c_event(window_t *w, const gui_event_t *e)
{
    cl_t *a = A(w);
    if (a == NULL) {
        return;
    }
    switch (e->type) {
    case GUI_MOUSE_DOWN: {
        if (a->renaming >= 0) {
            finish_rename(w, 1);
        }
        int       index;
        const int k = hit(w, e->x, e->y, &index);
        if (a->view == V_SIGNIN && rect_contains(key_rect(w), e->x, e->y)) {
            a->focus = F_KEY;
            const rect_t kr = key_rect(w);
            tf_mouse(&a->key, rect_make(kr.x + 12, kr.y, kr.w - 24, kr.h), e);
        } else if (a->overlay == O_INSTR && rect_contains(instr_field(w), e->x, e->y)) {
            tf_mouse(&a->instr, instr_field(w), e);
        } else if (a->overlay == O_NONE && a->view == V_CHAT && rect_contains(input_rect(w), e->x, e->y)) {
            a->focus = F_COMPOSER;
            tf_mouse(&a->input, input_rect(w), e);
        } else if (k == H_SEARCH) {
            a->focus = F_SEARCH;
            const rect_t sr = search_rect();
            tf_mouse(&a->search, rect_make(sr.x + 28, sr.y, sr.w - 36, sr.h), e);
        } else if (k != H_NONE) {
            click(w, k, index, e);
        } else if (a->overlay == O_NONE && a->view == V_CHAT) {
            /* In an answer: a link, or a code block's Copy. */
            md_hit_t  mh;
            const int i = msg_at(w, e->x, e->y, &mh);
            if (i >= 0 && mh.kind == MD_HIT_LINK) {
                web_open_url(md_link_url(a->chat.m[i].md, mh.index));
            } else if (i >= 0 && mh.kind == MD_HIT_COPY) {
                const char *t;
                size_t      n;
                if (md_code(a->chat.m[i].md, mh.index, &t, &n)) {
                    nysh_set_clipboard(t, n);
                    a->copied_msg   = i;
                    a->copied_block = mh.index;
                    a->copied_ms    = now_ms();
                }
            } else if (rect_contains(composer_rect(w), e->x, e->y)) {
                a->focus = F_COMPOSER;
            }
        }
        gui_redraw(w);
        break;
    }
    case GUI_MOUSE_MOVE: {
        if (a->input.drag) {
            tf_mouse(&a->input, input_rect(w), e);
            gui_redraw(w);
            break;
        }
        if (a->key.drag) {
            const rect_t kr = key_rect(w);
            tf_mouse(&a->key, rect_make(kr.x + 12, kr.y, kr.w - 24, kr.h), e);
            gui_redraw(w);
            break;
        }
        if (a->instr.drag) {
            tf_mouse(&a->instr, instr_field(w), e);
            gui_redraw(w);
            break;
        }
        int       index;
        const int k   = hit(w, e->x, e->y, &index);
        md_hit_t  mh  = { 0, -1 };
        const int msg = a->overlay == O_NONE && a->view == V_CHAT ? msg_at(w, e->x, e->y, &mh) : -1;
        if (k != a->hover || index != a->hover_i || msg != a->hover_msg || mh.kind != a->md_hover.kind ||
            mh.index != a->md_hover.index) {
            a->hover     = k;
            a->hover_i   = index;
            a->hover_msg = msg;
            a->md_hover  = mh;
            gui_redraw(w);
        }
        const int text = (a->view == V_CHAT && a->overlay == O_NONE && rect_contains(input_rect(w), e->x, e->y)) ||
                         (a->view == V_SIGNIN && rect_contains(key_rect(w), e->x, e->y)) ||
                         (a->overlay == O_INSTR && rect_contains(instr_field(w), e->x, e->y));
        gui_set_cursor(text ? CURSOR_TEXT : CURSOR_ARROW);
        break;
    }
    case GUI_MOUSE_UP:
        tf_mouse(&a->input, input_rect(w), e);
        tf_mouse(&a->instr, instr_field(w), e);
        a->key.drag = 0;
        gui_redraw(w);
        break;
    case GUI_LEAVE:
        a->hover     = H_NONE;
        a->hover_msg = -1;
        gui_set_cursor(CURSOR_ARROW);
        gui_redraw(w);
        break;
    case GUI_WHEEL: {
        int mx, my;
        gui_mouse_pos(&mx, &my);
        const int x = mx - w->frame.x;
        if (a->overlay == O_PICKER) {
            a->pick_scroll += e->wheel * PICK_ROW * 2;
            const int max = (a->npick + 1) * PICK_ROW - pick_list(w).h;
            a->pick_scroll = a->pick_scroll > max ? max : a->pick_scroll;
            a->pick_scroll = a->pick_scroll < 0 ? 0 : a->pick_scroll;
        } else if (area_x_of(w) > 0 && x < SIDEBAR_W) {
            const int n = build_rows(a);
            const int max = n > 0 ? rows[n - 1].y + rows[n - 1].h - (account_rect(w).y - 6 - LIST_TOP) : 0;
            a->sb_scroll += e->wheel * 48;
            a->sb_scroll = a->sb_scroll > max ? max : a->sb_scroll;
            a->sb_scroll = a->sb_scroll < 0 ? 0 : a->sb_scroll;
        } else {
            a->scroll += e->wheel * 60;
            clamp_scroll(w);
            a->stick = a->scroll >= a->total - view_h(w) - 4;
        }
        gui_redraw(w);
        break;
    }
    case GUI_KEY:
        key(w, e);
        gui_redraw(w);
        break;
    default: break;
    }
}

static void c_tick(window_t *w)
{
    cl_t *a = A(w);
    if (a == NULL) {
        return;
    }
    job_t *j = a->job;
    if (j != NULL && j->kind == JOB_REPLY && a->streaming >= 0 && a->streaming < a->chat.n) {
        msg_t *m = &a->chat.m[a->streaming];
        /* What has come since the last tick. */
        sched_preempt_disable();
        const size_t n = j->n;
        if (n > m->len) {
            char *t = kmalloc(n + 1);
            if (t != NULL) {
                memcpy(t, j->buf, n);
                t[n] = '\0';
                kfree(m->text);
                m->text = t;
                m->len  = n;
            }
        }
        sched_preempt_enable();
        layout(w);
        if (a->stick) {
            to_bottom(w);
        }
        gui_redraw(w); /* the spark turns while it writes */
    }
    if (j != NULL && j->done) {
        finish(w);
    }
    if (a->copied_msg >= 0 && now_ms() - a->copied_ms > 1500 && now_ms() - a->copied_ms < 1700) {
        gui_redraw(w);
    }
}

static void c_open(window_t *w)
{
    cl_t *a = kzalloc(sizeof(cl_t));
    w->priv = a;
    if (a == NULL) {
        return;
    }
    a->ent = kzalloc(sizeof(entry_t) * ENTRIES_MAX);
    if (a->ent == NULL) {
        kfree(a);
        w->priv = NULL;
        return;
    }
    a->signed_in = claude_config_load(&a->cfg);
    tf_init(&a->input, 1, 64 * 1024);
    tf_init(&a->search, 0, 80);
    tf_init(&a->rename, 0, 90);
    tf_init(&a->key, 0, 250);
    tf_init(&a->instr, 1, 16 * 1024);
    a->key.secret  = 1;
    a->drawer      = 1;
    a->renaming    = -1;
    a->editing     = -1;
    a->streaming   = -1;
    a->hover_msg   = -1;
    a->copied_msg  = -1;
    a->copied_block = -1;
    a->sel_entry   = -1;
    list_chats(a);
    new_chat(w);
    if (!a->signed_in) {
        open_signin(w);
    }
}

void claude_signin(void)
{
    window_t *w = gui_open(&app_claude);
    if (w != NULL && A(w) != NULL) {
        open_signin(w);
        gui_redraw(w);
    }
}

static void c_close(window_t *w)
{
    cl_t *a = A(w);
    if (a == NULL) {
        return;
    }
    if (a->job != NULL) {
        /* Still talking: the task lets it go when it is done. */
        a->job->cancel = 1;
        sched_preempt_disable();
        if (a->job->done) {
            sched_preempt_enable();
            job_free(a->job);
        } else {
            a->job->orphan = 1;
            sched_preempt_enable();
        }
    }
    chat_clear(&a->chat);
    clear_attachments(a);
    search_free(a);
    tf_free(&a->input);
    tf_free(&a->search);
    tf_free(&a->rename);
    tf_free(&a->key);
    tf_free(&a->instr);
    kfree(a->ent);
    kfree(a);
    w->priv  = NULL;
    menu_win = menu_win == w ? NULL : menu_win;
}

const app_t app_claude = {
    .name = "Claude", .icon = ICON_CLAUDE, .w = 1080, .h = 700, .min_w = 640, .min_h = 480, .flags = APP_SEAMLESS,
    .open = c_open, .draw = c_draw, .event = c_event, .tick = c_tick, .tick_ms = 50, .close = c_close,
};
