/* Claude, over the Messages API. See include/kernel/claude.h.
 *
 * The request is built as text, the conversation escaped into it. The
 * answer is a stream of server-sent events - "event: x", "data: {json}",
 * a blank line - that comes over the network in pieces of any size, so the
 * bytes are gathered until a blank line ends an event, and each event's
 * JSON is then read where it lies (json.c).
 *
 * Two things are kept as they come: the text, for the caller to show, and
 * the reply's content blocks, rebuilt as JSON. A reply can open with a
 * thinking block, signed; the API checks that signature when the
 * conversation goes on, so a thinking block goes back byte for byte - or
 * the next turn is refused.
 *
 * Opus and the newest Sonnet are asked with "fallbacks": "default": when
 * the model declines a request on safety grounds, the API tries another
 * model instead of returning nothing. It is a beta; an account without it
 * is told so in a 400, and the request is then made again without it, and
 * never asked with it again until the next boot. */

#include <kernel/claude.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/json.h>
#include <kernel/nysh.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

#define VERSION_HEADER "anthropic-version: 2023-06-01\r\n"
#define FALLBACK_BETA  "anthropic-beta: server-side-fallback-2026-07-01\r\n"

static int no_fallbacks; /* the account refused the beta once */

/* -- a growing buffer ---------------------------------------------------------------------- */

void claude_buf_put(claude_buf_t *b, const char *s, size_t n)
{
    if (b->oom) {
        return;
    }
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap != 0 ? b->cap : 1024;
        while (cap < b->n + n + 1) {
            cap *= 2;
        }
        char *p = kmalloc(cap);
        if (p == NULL) {
            b->oom = 1;
            return;
        }
        if (b->p != NULL) {
            memcpy(p, b->p, b->n);
            kfree(b->p);
        }
        b->p   = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = '\0';
}

void claude_buf_str(claude_buf_t *b, const char *s)
{
    claude_buf_put(b, s, strlen(s));
}

void claude_buf_json(claude_buf_t *b, const char *s, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    claude_buf_put(b, "\"", 1);
    size_t run = 0; /* bytes copied as they are, put in one go */
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)s[i];
        const char         *esc = NULL;
        char                u[7];
        switch (c) {
        case '"': esc = "\\\""; break;
        case '\\': esc = "\\\\"; break;
        case '\n': esc = "\\n"; break;
        case '\r': esc = "\\r"; break;
        case '\t': esc = "\\t"; break;
        default:
            if (c < 0x20) {
                u[0] = '\\', u[1] = 'u', u[2] = '0', u[3] = '0', u[4] = hex[c >> 4], u[5] = hex[c & 15], u[6] = 0;
                esc  = u;
            }
        }
        if (esc != NULL) {
            claude_buf_put(b, s + i - run, run);
            run = 0;
            claude_buf_str(b, esc);
        } else {
            run++;
        }
    }
    claude_buf_put(b, s + n - run, run);
    claude_buf_put(b, "\"", 1);
}

void claude_buf_free(claude_buf_t *b)
{
    kfree(b->p);
    b->p   = NULL;
    b->n   = 0;
    b->cap = 0;
    b->oom = 0;
}

/* -- the configuration --------------------------------------------------------------------- */

static void set(char *dst, size_t cap, const char *v, size_t n)
{
    while (n > 0 && (v[n - 1] == ' ' || v[n - 1] == '\r')) {
        n--;
    }
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(dst, v, n);
    dst[n] = '\0';
}

int claude_config_load(claude_config_t *c)
{
    memset(c, 0, sizeof(*c));
    ksnprintf(c->model, sizeof(c->model), "%s", CLAUDE_MODEL);
    ksnprintf(c->complete_model, sizeof(c->complete_model), "%s", CLAUDE_MODEL);
    ksnprintf(c->base, sizeof(c->base), "%s", CLAUDE_BASE);
    char    *data;
    uint64_t len;
    /* Where it was before the chats needed a directory beside it: the
     * directory's own name, as a file. */
    if (vfs_read_file(CLAUDE_CONFIG, NULL, &data, &len) == VFS_OK ||
        vfs_read_file(CLAUDE_DIR, NULL, &data, &len) == VFS_OK) {
        for (const char *line = data; line < data + len;) {
            const char *end = line;
            while (end < data + len && *end != '\n') {
                end++;
            }
            const char *eq = line;
            while (eq < end && *eq != '=') {
                eq++;
            }
            if (eq < end) {
                const size_t k = (size_t)(eq - line), n = (size_t)(end - eq - 1);
                if (k == 3 && memcmp(line, "key", 3) == 0) {
                    set(c->key, sizeof(c->key), eq + 1, n);
                } else if (k == 5 && memcmp(line, "model", 5) == 0) {
                    set(c->model, sizeof(c->model), eq + 1, n);
                } else if (k == 14 && memcmp(line, "complete_model", 14) == 0) {
                    set(c->complete_model, sizeof(c->complete_model), eq + 1, n);
                } else if (k == 6 && memcmp(line, "effort", 6) == 0) {
                    set(c->effort, sizeof(c->effort), eq + 1, n);
                } else if (k == 4 && memcmp(line, "base", 4) == 0) {
                    set(c->base, sizeof(c->base), eq + 1, n);
                }
            }
            line = end + 1;
        }
        kfree(data);
    }
    if (c->model[0] == '\0') {
        ksnprintf(c->model, sizeof(c->model), "%s", CLAUDE_MODEL);
    }
    if (c->complete_model[0] == '\0') {
        ksnprintf(c->complete_model, sizeof(c->complete_model), "%s", c->model);
    }
    if (c->base[0] == '\0') {
        ksnprintf(c->base, sizeof(c->base), "%s", CLAUDE_BASE);
    }
    return c->key[0] != '\0';
}

int claude_config_save(const claude_config_t *c)
{
    char text[640];
    const int n = ksnprintf(text, sizeof(text), "key=%s\nmodel=%s\ncomplete_model=%s\neffort=%s\nbase=%s\n", c->key,
                            c->model, c->complete_model, c->effort, c->base);
    vfs_node_t *old;
    if (vfs_lookup(CLAUDE_DIR, NULL, &old) == VFS_OK && old->type == VFS_FILE) {
        vfs_remove(CLAUDE_DIR, NULL); /* read already, by the load before this save */
    }
    vfs_mkdir_p(CLAUDE_DIR, NULL);
    return vfs_write_file(CLAUDE_CONFIG, NULL, text, (uint64_t)n, 0);
}

void claude_key_hint(const claude_config_t *c, char *out, size_t cap)
{
    const size_t n = strlen(c->key);
    if (n == 0) {
        ksnprintf(out, cap, "not set");
    } else if (n < 16) {
        ksnprintf(out, cap, "set");
    } else {
        ksnprintf(out, cap, "%.7s...%s", c->key, c->key + n - 4);
    }
}

/* -- the request --------------------------------------------------------------------------- */

static int starts(const char *s, const char *p)
{
    return strncmp(s, p, strlen(p)) == 0;
}

/* Effort is for the models that think adaptively; Haiku 4.5 refuses it. */
static int takes_effort(const char *model)
{
    return !starts(model, "claude-haiku") && !starts(model, "claude-3");
}

static int takes_fallbacks(const char *model)
{
    return starts(model, "claude-opus-5") || starts(model, "claude-sonnet-5-5") || starts(model, "claude-fable");
}

static void build(const claude_req_t *q, const char *model, const char *effort, int fallbacks, claude_buf_t *b)
{
    char num[24];
    claude_buf_str(b, "{\"model\":");
    claude_buf_json(b, model, strlen(model));
    ksnprintf(num, sizeof(num), "%d", q->max_tokens > 0 ? q->max_tokens : 64000);
    claude_buf_str(b, ",\"max_tokens\":");
    claude_buf_str(b, num);
    claude_buf_str(b, ",\"stream\":true");
    if (effort != NULL && effort[0] != '\0' && takes_effort(model)) {
        claude_buf_str(b, ",\"output_config\":{\"effort\":");
        claude_buf_json(b, effort, strlen(effort));
        claude_buf_str(b, "}");
    }
    if (fallbacks) {
        claude_buf_str(b, ",\"fallbacks\":\"default\"");
    }
    if (q->system != NULL && q->system[0] != '\0') {
        claude_buf_str(b, ",\"system\":");
        claude_buf_json(b, q->system, strlen(q->system));
    }
    claude_buf_str(b, ",\"messages\":[");
    for (int i = 0; i < q->nturns; i++) {
        const claude_turn_t *t = &q->turns[i];
        claude_buf_str(b, i > 0 ? ",{\"role\":" : "{\"role\":");
        claude_buf_str(b, t->role == CLAUDE_ASSISTANT ? "\"assistant\"" : "\"user\"");
        claude_buf_str(b, ",\"content\":");
        if (t->content != NULL && t->content[0] == '[') {
            claude_buf_str(b, t->content);
        } else {
            const char *text = t->text != NULL ? t->text : "";
            claude_buf_json(b, text, strlen(text));
        }
        claude_buf_str(b, "}");
    }
    claude_buf_str(b, "]}");
}

/* -- the answer, as events ----------------------------------------------------------------- */

enum { BLOCK_NONE, BLOCK_TEXT, BLOCK_THINKING, BLOCK_VERBATIM };

typedef struct {
    const claude_req_t *q;
    claude_reply_t     *r;
    claude_buf_t        pending; /* bytes of an event not yet ended by a blank line */
    claude_buf_t        text;
    claude_buf_t        content; /* "[block,block" - closed when the reply ends */
    int                 blocks;
    int                 block;   /* BLOCK_*: the one open */
    claude_buf_t        b_text, b_sig; /* the open block's text (or thinking) and signature */
    int                 failed;
    int                 done;
} stream_t;

/* A JSON string value into a buffer of its own size: kmalloc'd, or NULL. */
static char *str_of(json_t v, size_t *len)
{
    /* json_str keeps a few bytes of room for a character it is writing. */
    char *s = kmalloc(v.n + 8);
    if (s == NULL) {
        return NULL;
    }
    if (!json_str(v, s, v.n + 8)) {
        kfree(s);
        return NULL;
    }
    if (len != NULL) {
        *len = strlen(s);
    }
    return s;
}

static void get_str(json_t doc, const char *path, char *out, size_t cap)
{
    json_t v;
    if (json_get(doc, path, &v)) {
        json_str(v, out, cap);
    }
}

static uint32_t get_num(json_t doc, const char *path)
{
    json_t  v;
    int64_t n;
    if (json_get(doc, path, &v) && json_num100(v, &n) && n > 0) {
        return (uint32_t)(n / 100);
    }
    return 0;
}

static void block_close(stream_t *s)
{
    if (s->block == BLOCK_TEXT || s->block == BLOCK_THINKING) {
        claude_buf_t *c = &s->content;
        claude_buf_str(c, s->blocks++ > 0 ? "," : "[");
        if (s->block == BLOCK_TEXT) {
            claude_buf_str(c, "{\"type\":\"text\",\"text\":");
            claude_buf_json(c, s->b_text.p != NULL ? s->b_text.p : "", s->b_text.n);
        } else {
            claude_buf_str(c, "{\"type\":\"thinking\",\"thinking\":");
            claude_buf_json(c, s->b_text.p != NULL ? s->b_text.p : "", s->b_text.n);
            claude_buf_str(c, ",\"signature\":");
            claude_buf_json(c, s->b_sig.p != NULL ? s->b_sig.p : "", s->b_sig.n);
        }
        claude_buf_str(c, "}");
    }
    claude_buf_free(&s->b_text);
    claude_buf_free(&s->b_sig);
    s->block = BLOCK_NONE;
}

static void event(stream_t *s, const char *data, size_t n)
{
    const json_t doc = json_doc(data, n);
    char         type[40] = "";
    get_str(doc, "type", type, sizeof(type));
    if (strcmp(type, "message_start") == 0) {
        s->r->input_tokens = get_num(doc, "message.usage.input_tokens");
        get_str(doc, "message.model", s->r->model, sizeof(s->r->model));
    } else if (strcmp(type, "content_block_start") == 0) {
        block_close(s);
        char kind[32] = "";
        get_str(doc, "content_block.type", kind, sizeof(kind));
        if (strcmp(kind, "text") == 0) {
            s->block = BLOCK_TEXT;
        } else if (strcmp(kind, "thinking") == 0) {
            s->block = BLOCK_THINKING;
        } else if (strcmp(kind, "redacted_thinking") == 0) {
            /* Whole in its start event, and sent back as it came. */
            json_t v;
            if (json_get(doc, "content_block", &v)) {
                claude_buf_str(&s->content, s->blocks++ > 0 ? "," : "[");
                claude_buf_put(&s->content, v.p, v.n);
            }
            s->block = BLOCK_VERBATIM;
        }
    } else if (strcmp(type, "content_block_delta") == 0) {
        char   kind[32] = "";
        json_t v;
        get_str(doc, "delta.type", kind, sizeof(kind));
        const char *field = strcmp(kind, "text_delta") == 0       ? "delta.text"
                            : strcmp(kind, "thinking_delta") == 0  ? "delta.thinking"
                            : strcmp(kind, "signature_delta") == 0 ? "delta.signature"
                                                                   : NULL;
        if (field == NULL || !json_get(doc, field, &v)) {
            return;
        }
        size_t len;
        char  *piece = str_of(v, &len);
        if (piece == NULL) {
            return;
        }
        if (field[6] == 's') {
            claude_buf_put(&s->b_sig, piece, len);
        } else {
            claude_buf_put(&s->b_text, piece, len);
            if (field[6] == 't' && field[7] == 'e') { /* text, shown; thinking is not */
                claude_buf_put(&s->text, piece, len);
                if (s->q->on_text != NULL && s->q->on_text(s->q->ctx, piece, len) != 0) {
                    s->done = 1;
                }
            }
        }
        kfree(piece);
    } else if (strcmp(type, "content_block_stop") == 0) {
        block_close(s);
    } else if (strcmp(type, "message_delta") == 0) {
        get_str(doc, "delta.stop_reason", s->r->stop_reason, sizeof(s->r->stop_reason));
        const uint32_t out = get_num(doc, "usage.output_tokens");
        if (out > 0) {
            s->r->output_tokens = out;
        }
        if (strcmp(s->r->stop_reason, "refusal") == 0) {
            get_str(doc, "delta.stop_details.explanation", s->r->error, sizeof(s->r->error));
        }
    } else if (strcmp(type, "message_stop") == 0) {
        s->done = 1;
    } else if (strcmp(type, "error") == 0) {
        get_str(doc, "error.message", s->r->error, sizeof(s->r->error));
        if (s->r->error[0] == '\0') {
            ksnprintf(s->r->error, sizeof(s->r->error), "the API reported an error mid-reply");
        }
        s->failed = 1;
        s->done   = 1;
    }
}

/* The bytes of the stream, as the network hands them over. */
static int on_data(void *ctx, const uint8_t *p, size_t n)
{
    stream_t *s = ctx;
    claude_buf_put(&s->pending, (const char *)p, n);
    if (s->pending.oom) {
        ksnprintf(s->r->error, sizeof(s->r->error), "out of memory");
        s->failed = 1;
        return 1;
    }
    /* Every complete event: up to a blank line. Lines may end in CRLF. */
    size_t start = 0;
    for (size_t i = 0; i < s->pending.n && !s->done; i++) {
        if (s->pending.p[i] != '\n') {
            continue;
        }
        const int blank = (i >= 1 && s->pending.p[i - 1] == '\n') ||
                          (i >= 2 && s->pending.p[i - 1] == '\r' && s->pending.p[i - 2] == '\n');
        if (!blank) {
            continue;
        }
        /* The event's data lines, joined: in practice there is one. */
        char  *ev  = s->pending.p + start;
        size_t len = i + 1 - start;
        for (size_t k = 0; k < len;) {
            size_t e = k;
            while (e < len && ev[e] != '\n') {
                e++;
            }
            if (e - k > 5 && memcmp(ev + k, "data:", 5) == 0) {
                size_t d = k + 5;
                while (d < e && ev[d] == ' ') {
                    d++;
                }
                event(s, ev + d, e - d);
            }
            k = e + 1;
        }
        start = i + 1;
    }
    if (start > 0) {
        memmove(s->pending.p, s->pending.p + start, s->pending.n - start);
        s->pending.n -= start;
    }
    if (s->q->cancel != NULL && *s->q->cancel) {
        s->done = 1;
    }
    return s->done;
}

/* -- one exchange -------------------------------------------------------------------------- */

static int attempt(const claude_req_t *q, claude_reply_t *r, int fallbacks, int *retry_beta)
{
    const claude_config_t *cfg    = q->cfg;
    const char            *model  = q->model != NULL ? q->model : cfg->model;
    const char            *effort = q->effort != NULL ? q->effort : cfg->effort;
    claude_buf_t           body   = { 0 };
    build(q, model, effort, fallbacks, &body);
    char url[224], *headers;
    ksnprintf(url, sizeof(url), "%s/v1/messages", cfg->base);
    const size_t hcap = strlen(cfg->key) + 256;
    headers = kmalloc(hcap);
    if (body.oom || headers == NULL) {
        claude_buf_free(&body);
        kfree(headers);
        ksnprintf(r->error, sizeof(r->error), "out of memory");
        return -1;
    }
    ksnprintf(headers, hcap, "x-api-key: %s\r\n" VERSION_HEADER "%saccept: text/event-stream\r\n", cfg->key,
              fallbacks ? FALLBACK_BETA : "");

    stream_t s = { .q = q, .r = r };
    http_req_t hq = {
        .method = "POST", .url = url, .headers = headers, .body = body.p, .body_len = body.n,
        .content_type = "application/json", .max = 1u << 20, .timeout_ms = 90000,
        .on_data = on_data, .ctx = &s, .no_redirects = 1,
    };
    http_response_t hr;
    const int e = http_send(&hq, &hr);
    claude_buf_free(&body);
    kfree(headers);

    int result = 0;
    r->status  = hr.status;
    if (e != 0) {
        ksnprintf(r->error, sizeof(r->error), "%s", hr.error[0] != '\0' ? hr.error : "no answer");
        result = -1;
    } else if (hr.status < 200 || hr.status >= 300) {
        /* {"type":"error","error":{"type":"...","message":"..."}} */
        if (hr.body != NULL) {
            const json_t doc = json_doc((const char *)hr.body, hr.len);
            get_str(doc, "error.message", r->error, sizeof(r->error));
        }
        if (r->error[0] == '\0') {
            ksnprintf(r->error, sizeof(r->error), "the API answered %d", hr.status);
        }
        if (fallbacks && hr.status == 400 && (strstr(r->error, "anthropic-beta") != NULL || strstr(r->error, "fallbacks") != NULL)) {
            *retry_beta = 1;
        }
        result = -1;
    } else if (s.failed) {
        result = -1;
    } else if (!s.done) {
        /* No message_stop: the connection went before the reply was over. */
        ksnprintf(r->error, sizeof(r->error), "the connection was lost before the reply was finished");
        result = -1;
    }
    http_free(&hr);

    block_close(&s);
    if (s.blocks > 0) {
        claude_buf_str(&s.content, "]");
    }
    claude_buf_free(&s.pending);
    r->text     = s.text.p;
    r->text_len = s.text.n;
    r->content  = s.content.p;
    if (s.text.oom || s.content.oom) {
        kfree(r->text);
        kfree(r->content);
        r->text = r->content = NULL;
        ksnprintf(r->error, sizeof(r->error), "out of memory");
        return -1;
    }
    return result;
}

int claude_send(const claude_req_t *q, claude_reply_t *r)
{
    memset(r, 0, sizeof(*r));
    if (q->cfg->key[0] == '\0') {
        ksnprintf(r->error, sizeof(r->error), "not connected: connect your Anthropic account in Claude, or `claude key sk-ant-...`");
        return -1;
    }
    const char *model = q->model != NULL ? q->model : q->cfg->model;
    for (int tries = 0; tries < 4; tries++) {
        int retry_beta = 0;
        const int fallbacks = !no_fallbacks && takes_fallbacks(model);
        const int e = attempt(q, r, fallbacks, &retry_beta);
        if (e == 0) {
            return 0;
        }
        if (retry_beta) {
            serial_printf("[claude] the fallbacks beta was refused; asking without it from now on\n");
            no_fallbacks = 1;
        } else if (r->status == 429 || r->status == 529 || r->status >= 500) {
            /* Busy or overloaded: worth another try, a little later -
             * unless part of the reply already came. */
            if (r->text_len > 0 || (q->cancel != NULL && *q->cancel)) {
                return -1;
            }
            sched_sleep((uint64_t)(1000u << tries));
        } else {
            return -1;
        }
        char error[sizeof(r->error)];
        ksnprintf(error, sizeof(error), "%s", r->error);
        claude_reply_free(r);
        memset(r, 0, sizeof(*r));
        ksnprintf(r->error, sizeof(r->error), "%s", error);
    }
    return -1;
}

void claude_reply_free(claude_reply_t *r)
{
    kfree(r->text);
    kfree(r->content);
    r->text    = NULL;
    r->content = NULL;
}

/* -- connecting ---------------------------------------------------------------------------- */

static int key_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

int claude_key_plausible(const char *s)
{
    if (strncmp(s, "sk-ant-", 7) != 0) {
        return 0;
    }
    size_t n = 0;
    for (; s[n] != '\0'; n++) {
        if (!key_char(s[n])) {
            return 0;
        }
    }
    return n >= 20 && n < sizeof(((claude_config_t *)0)->key);
}

int claude_check(const claude_config_t *cfg, const char *key, claude_check_t *out)
{
    memset(out, 0, sizeof(*out));
    char       url[224], *headers;
    const size_t hcap = strlen(key) + 128;
    headers = kmalloc(hcap);
    if (headers == NULL) {
        ksnprintf(out->error, sizeof(out->error), "out of memory");
        return -1;
    }
    /* The list of models costs nothing, and says what the key may use. */
    ksnprintf(url, sizeof(url), "%s/v1/models?limit=100", cfg->base);
    ksnprintf(headers, hcap, "x-api-key: %s\r\n" VERSION_HEADER, key);
    const http_req_t q = { .method = "GET", .url = url, .headers = headers, .max = 256 * 1024, .timeout_ms = 15000,
                           .no_redirects = 1 };
    http_response_t r;
    const int       e = http_send(&q, &r);
    kfree(headers);
    out->status = e == 0 ? r.status : 0;
    int result = -1;
    if (e != 0) {
        ksnprintf(out->error, sizeof(out->error), "%s could not be reached: %s", cfg->base + (starts(cfg->base, "https://") ? 8 : 0),
                  r.error[0] != '\0' ? r.error : "no answer");
    } else if (r.status != 200) {
        if (r.body != NULL) {
            get_str(json_doc((const char *)r.body, r.len), "error.message", out->error, sizeof(out->error));
        }
        if (out->error[0] == '\0') {
            ksnprintf(out->error, sizeof(out->error), "the API answered %d", r.status);
        }
    } else {
        const json_t doc = json_doc((const char *)r.body, r.len);
        json_t       data;
        if (json_get(doc, "data", &data)) {
            out->models = json_count(data);
        }
        get_str(doc, "data.0.display_name", out->model, sizeof(out->model));
        if (out->model[0] == '\0') {
            get_str(doc, "data.0.id", out->model, sizeof(out->model));
        }
        http_header(&r, "anthropic-organization-id", out->org, sizeof(out->org));
        result = 0;
    }
    http_free(&r);
    return result;
}

static char imported[48];

const char *claude_key_imported(void)
{
    return imported;
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

/* The names a key file goes by, in any case - with the second .txt that
 * Windows adds when it hides extensions and the name was typed with one. */
static int key_file(const char *name)
{
    static const char *const names[] = { "claude-key.txt", "anthropic-key.txt", "claude-key.txt.txt",
                                         "anthropic-key.txt.txt", "claude-key", "anthropic-key" };
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
        size_t i = 0;
        while (names[k][i] != '\0' && lower((unsigned char)name[i]) == names[k][i]) {
            i++;
        }
        if (names[k][i] == '\0' && name[i] == '\0') {
            return 1;
        }
    }
    return 0;
}

/* The key in what a person wrote: the first sk-ant-... anywhere in it -
 * alone, as key=..., as ANTHROPIC_API_KEY="...", after a BOM or a line of
 * their own. */
static int key_in(const char *text, size_t len, char *out, size_t cap)
{
    for (size_t i = 0; i + 7 <= len; i++) {
        if (memcmp(text + i, "sk-ant-", 7) != 0 || (i > 0 && key_char(text[i - 1]))) {
            continue;
        }
        size_t n = 0;
        while (i + n < len && key_char(text[i + n]) && n + 1 < cap) {
            n++;
        }
        memcpy(out, text + i, n);
        out[n] = '\0';
        return claude_key_plausible(out);
    }
    return 0;
}

int claude_key_import(char *from, size_t cap)
{
    vfs_node_t  *home;
    vfs_dirent_t e;
    if (vfs_lookup(NYSH_HOME, NULL, &home) != VFS_OK) {
        return 0;
    }
    for (uint64_t i = 0; vfs_readdir(home, i, &e) > 0; i++) {
        if (e.type != VFS_FILE || !key_file(e.name) || e.size > 4096) {
            continue;
        }
        char     path[VFS_PATH_MAX], key[256];
        char    *data;
        uint64_t len;
        ksnprintf(path, sizeof(path), "%s/%s", NYSH_HOME, e.name);
        if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
            continue;
        }
        const int found = key_in(data, (size_t)len, key, sizeof(key));
        kfree(data);
        if (from != NULL) {
            ksnprintf(from, cap, "%s", e.name);
        }
        if (!found) {
            serial_printf("[claude] ~/%s has no API key in it (they start sk-ant-): left as it is\n", e.name);
            return -1;
        }
        claude_config_t c;
        claude_config_load(&c);
        ksnprintf(c.key, sizeof(c.key), "%s", key);
        if (claude_config_save(&c) != VFS_OK) {
            serial_printf("[claude] the key in ~/%s could not be saved: the file is kept\n", e.name);
            return -1;
        }
        vfs_remove(path, NULL);
        ksnprintf(imported, sizeof(imported), "%s", e.name);
        serial_printf("[claude] the API key in ~/%s is now in ~/.config/claude/config; the file is deleted\n", e.name);
        return 1;
    }
    return 0;
}
