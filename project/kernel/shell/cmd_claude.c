/* claude: Claude from the shell - a question answered as it is written,
 * and the settings the Claude app and the code editor share.
 *
 *   claude                    the key, the models, whether it is signed in
 *   claude key sk-ant-...     the API key, kept in ~/.config/claude
 *   claude model [id]         the model for answers (claude-opus-5-5)
 *   claude effort [level]     low ... max, or "default"
 *   claude base [url]         where the API is, for a test server
 *   claude question...        ask; the answer streams into the terminal
 *
 * The request waits on the network for as long as the model writes, so it
 * runs with the shell lock let go (as cmd_net.c does), and the lock is
 * taken again only to print each piece. */

#include <kernel/claude.h>
#include <kernel/fmt.h>
#include <kernel/net.h>
#include <kernel/nysh.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/vfs.h>

typedef struct {
    volatile int stop;
    int          printed;
    char         last;
} ask_t;

static int on_text(void *ctx, const char *text, size_t n)
{
    ask_t *a = ctx;
    nysh_lock();
    term_write(text, n);
    a->printed = 1;
    a->last    = text[n - 1];
    if (nysh_interrupted()) {
        a->stop = 1;
    }
    nysh_unlock();
    return a->stop;
}

static void show(const claude_config_t *c)
{
    char hint[48];
    claude_key_hint(c, hint, sizeof(hint));
    term_printf("  key      %s%s" C_RESET "\n", c->key[0] != '\0' ? C_GREEN : C_YELLOW, hint);
    term_printf("  model    %s\n", c->model);
    term_printf("  complete %s\n", c->complete_model);
    term_printf("  effort   %s\n", c->effort[0] != '\0' ? c->effort : C_GREY "the model's own" C_RESET);
    term_printf("  api      %s\n", c->base);
    if (c->key[0] == '\0') {
        term_puts(C_GREY "  an API key comes from console.anthropic.com: claude key sk-ant-..." C_RESET "\n");
    }
}

static int setting(claude_config_t *c, const char *what, char *field, size_t cap, int argc, char **argv)
{
    if (argc < 3) {
        term_printf("%s\n", field[0] != '\0' ? field : "(default)");
        return 0;
    }
    ksnprintf(field, cap, "%s", strcmp(argv[2], "default") == 0 ? "" : argv[2]);
    if (claude_config_save(c) != VFS_OK) {
        term_printf(C_RED "claude: could not write " CLAUDE_CONFIG C_RESET "\n");
        return 1;
    }
    term_printf(C_GREEN G_CHECK C_RESET " %s saved\n", what);
    return 0;
}

static int cmd_claude(int argc, char **argv)
{
    claude_config_t c;
    claude_config_load(&c);
    if (argc < 2) {
        show(&c);
        return 0;
    }
    if (strcmp(argv[1], "key") == 0) {
        if (argc >= 3 && strncmp(argv[2], "sk-", 3) != 0 && strcmp(argv[2], "default") != 0) {
            term_puts(C_YELLOW "claude: that does not look like an API key (they start sk-ant-)" C_RESET "\n");
        }
        if (argc < 3) {
            char hint[48];
            claude_key_hint(&c, hint, sizeof(hint));
            term_printf("%s\n", hint);
            return 0;
        }
        return setting(&c, "key", c.key, sizeof(c.key), argc, argv);
    }
    if (strcmp(argv[1], "model") == 0) {
        return setting(&c, "model", c.model, sizeof(c.model), argc, argv);
    }
    if (strcmp(argv[1], "effort") == 0) {
        return setting(&c, "effort", c.effort, sizeof(c.effort), argc, argv);
    }
    if (strcmp(argv[1], "base") == 0) {
        return setting(&c, "API address", c.base, sizeof(c.base), argc, argv);
    }

    char question[NYSH_LINE_MAX];
    size_t n = 0;
    question[0] = '\0';
    for (int i = 1; i < argc; i++) {
        n += (size_t)ksnprintf(question + n, sizeof(question) - n, "%s%s", i > 1 ? " " : "", argv[i]);
    }
    if (c.key[0] == '\0') {
        term_puts(C_RED "claude: no API key yet" C_RESET C_GREY " - claude key sk-ant-... (from console.anthropic.com)" C_RESET "\n");
        return 1;
    }
    net_info_t ni;
    net_info(&ni);
    if (!ni.up) {
        int up;
        nysh_unlock();
        up = net_wait_up(5000);
        nysh_lock();
        if (!up) {
            term_puts(C_RED "claude: no network" C_RESET "\n");
            return 1;
        }
    }

    const claude_turn_t turn = { .role = CLAUDE_USER, .text = question };
    ask_t               a    = { 0 };
    const claude_req_t  q    = {
        .cfg = &c, .turns = &turn, .nturns = 1, .on_text = on_text, .ctx = &a, .cancel = &a.stop,
        .system = "You are answering in a text terminal on nyrf, a small operating system. Plain text: no "
                  "Markdown tables or headings; short paragraphs.",
    };
    claude_reply_t r;
    int            e;
    nysh_unlock();
    e = claude_send(&q, &r);
    nysh_lock();
    if (a.printed && a.last != '\n') {
        term_puts("\n");
    }
    int status = 0;
    if (e != 0) {
        term_printf(C_RED "claude: %s" C_RESET "\n", r.error);
        status = 1;
    } else if (a.stop) {
        status = NYSH_INTERRUPTED;
    } else if (strcmp(r.stop_reason, "refusal") == 0) {
        term_printf(C_YELLOW "claude declined to answer%s%s" C_RESET "\n", r.error[0] ? ": " : "", r.error);
        status = 1;
    } else if (strcmp(r.stop_reason, "max_tokens") == 0) {
        term_puts(C_GREY "(the answer reached its length limit)" C_RESET "\n");
    }
    if (e == 0) {
        term_printf(C_GREY "%s · %u in, %u out" C_RESET "\n", r.model[0] ? r.model : c.model, r.input_tokens,
                    r.output_tokens);
    }
    claude_reply_free(&r);
    return status;
}

const command_t cmds_claude[] = {
    { "claude", "[question...] | key|model|effort|base [value]", "ask Claude; its answer streams in", "network", cmd_claude, NULL, 0 },
};
const int cmds_claude_count = (int)(sizeof(cmds_claude) / sizeof(cmds_claude[0]));
