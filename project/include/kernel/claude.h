/* Claude, over Anthropic's Messages API (kernel/net/claude.c): for the
 * chat app, the code editor's assistant and completions, and the shell's
 * `claude` command.
 *
 * A request is one POST to /v1/messages with "stream": true; the answer
 * comes as server-sent events, and its text is handed to the caller as it
 * arrives. The model's reply is also kept the way the API wrote it - its
 * content blocks, thinking blocks and their signatures included - because
 * the next turn of a conversation has to send those back unchanged.
 *
 * It connects with an API key from console.anthropic.com, kept in
 * ~/.config/claude/config (the chat app keeps its conversations beside it,
 * in chats/). A claude.ai subscription has no way in for a program of our
 * own: Anthropic's terms keep that sign-in for its own apps. The key can
 * be pasted (the connect sheet, kernel/gui/connect.c), set with `claude
 * key`, or left in the home's root as claude-key.txt from Windows.
 *
 * Calls wait on the network: run them on a task that may block, never the
 * desktop's. */
#ifndef NYRF_CLAUDE_H
#define NYRF_CLAUDE_H

#include <stddef.h>
#include <stdint.h>

#define CLAUDE_MODEL    "claude-opus-5-5"
#define CLAUDE_BASE     "https://api.anthropic.com"
#define CLAUDE_DIR      "/home/root/.config/claude"
#define CLAUDE_CONFIG   CLAUDE_DIR "/config" /* was CLAUDE_DIR itself, a file: read and moved */

typedef struct {
    char key[256];          /* x-api-key; empty until signed in */
    char model[64];         /* for conversations */
    char complete_model[64]; /* for the editor's completions as you type */
    char effort[12];        /* low, medium, high, xhigh, max; empty: the model's own */
    char base[160];         /* where the API is; a test server, say */
} claude_config_t;

/* ~/.config/claude, or the defaults: 1 if there is a key. */
int  claude_config_load(claude_config_t *c);
int  claude_config_save(const claude_config_t *c); /* 0, or a VFS error */
/* The key as it is safe to show: "sk-ant-...wxyz", or "not set". */
void claude_key_hint(const claude_config_t *c, char *out, size_t cap);

/* -- connecting: a key brought in and checked ------------------------------------------ */

/* Whether s looks like an API key - sk-ant-, then letters, digits, - and _
 * - without asking anyone: 1 or 0. */
int claude_key_plausible(const char *s);

/* What the API made of a key (claude_check). */
typedef struct {
    int  status;    /* HTTP's: 200 when it works; 0 when nothing answered */
    char error[200]; /* why not, in words: the API's, or the network's */
    char org[64];   /* the organisation the key belongs to, its id - the API tells no more */
    char model[64]; /* the newest model it may use, by its name: "Claude Opus 5.5" */
    int  models;    /* how many it may use */
} claude_check_t;

/* Asks the API whether it knows key (GET /v1/models, which costs nothing):
 * 0 if it does, -1 and out->error if not. Waits on the network. */
int claude_check(const claude_config_t *cfg, const char *key, claude_check_t *out);

/* A key left as a file in the home's root - claude-key.txt or
 * anthropic-key.txt, written from Windows, where the home partition is a
 * drive of its own - taken in: checked to look like a key, put into the
 * configuration, and the file deleted, so the key is not left lying about
 * in plain sight. At boot, and when Claude or Code opens. 1 when a key
 * came in (from is the file's name), 0 when there is no such file, -1 when
 * there is one with no key in it (left where it is; from names it). */
#define CLAUDE_KEY_FILE "claude-key.txt"
int claude_key_import(char *from, size_t cap);
/* The file the last key came in from since boot, or "": for the apps to say so. */
const char *claude_key_imported(void);

#define CLAUDE_USER      0
#define CLAUDE_ASSISTANT 1

/* One turn of a conversation. A user's is text, or content blocks - a
 * picture and the words about it - when its content is a JSON array; a
 * model's is the content its reply came back with (claude_reply_t.content),
 * or plain text when there is none - a reply cut off before it finished,
 * say. Either way content, when it starts with '[', is sent as it is. */
typedef struct {
    int         role;
    const char *text;
    const char *content; /* JSON: the array of content blocks */
} claude_turn_t;

typedef struct {
    const claude_config_t *cfg;
    const char            *model;      /* NULL: cfg->model */
    const char            *effort;     /* NULL: cfg->effort */
    const char            *system;     /* NULL for none */
    const claude_turn_t   *turns;
    int                    nturns;
    int                    max_tokens; /* 0: 64000 */
    /* The reply's text, a piece at a time, as it comes: nonzero stops it. */
    int (*on_text)(void *ctx, const char *text, size_t n);
    void          *ctx;
    volatile int  *cancel;             /* set to stop, from another task; may be NULL */
} claude_req_t;

typedef struct {
    int      status;          /* HTTP's; 200 */
    char    *text;            /* the reply's text, all of it, kmalloc'd */
    size_t   text_len;
    char    *content;         /* its content blocks as JSON, for the next turn; kmalloc'd */
    char     stop_reason[24]; /* end_turn, max_tokens, refusal ... */
    char     model[64];       /* the one that answered - a fallback, perhaps */
    uint32_t input_tokens, output_tokens;
    char     error[256];      /* why there is no reply: the API's words, or the network's */
} claude_reply_t;

/* 0 when a reply came (it may still have been stopped or refused - see
 * stop_reason); -1 and r->error otherwise. */
int  claude_send(const claude_req_t *q, claude_reply_t *r);
void claude_reply_free(claude_reply_t *r);

/* s as a JSON string, quotes included, appended to a growing buffer: for
 * the editor, which puts files into requests. */
typedef struct {
    char  *p;
    size_t n, cap;
    int    oom;
} claude_buf_t;
void claude_buf_put(claude_buf_t *b, const char *s, size_t n);
void claude_buf_str(claude_buf_t *b, const char *s); /* a C string as it is */
void claude_buf_json(claude_buf_t *b, const char *s, size_t n); /* quoted and escaped */
void claude_buf_free(claude_buf_t *b);

#endif /* NYRF_CLAUDE_H */
