/* The shell's own commands: help, history, aliases, variables, and the
 * builtins every shell has. */

#include <kernel/nysh.h>
#include <kernel/timer.h>
#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/string.h>
#include <kernel/terminal.h>

static const char *const groups[] = { "shell", "files", "text", "desktop", "look", "system", "scheduler", "fun" };

static const char *group_color(const char *g)
{
    if (strcmp(g, "shell") == 0)     return C_BLUE;
    if (strcmp(g, "look") == 0)      return C_MAGENTA;
    if (strcmp(g, "system") == 0)    return C_CYAN;
    if (strcmp(g, "scheduler") == 0) return C_YELLOW;
    if (strcmp(g, "text") == 0)      return C_RED;
    if (strcmp(g, "files") == 0)     return C_BOLD C_BLUE;
    if (strcmp(g, "desktop") == 0)   return C_BOLD C_MAGENTA;
    return C_GREEN;
}

static void complete_commands(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi != 1) {
        return;
    }
    for (int i = 0; i < nysh_command_count(); i++) {
        completion_add(out, nysh_command_at(i)->name, nysh_command_at(i)->help);
    }
}

void complete_runnable(int argi, char **argv, completion_t *out)
{
    complete_commands(argi, argv, out);
    if (argi == 1) {
        for (int i = 0; i < alias_count(); i++) {
            const char *n, *v;
            alias_at(i, &n, &v);
            completion_add(out, n, v);
        }
    }
}

static void help_one(const command_t *c)
{
    term_printf("\n  " C_BOLD C_GREEN "%s" C_RESET " " C_CYAN "%s" C_RESET "\n", c->name, c->usage);
    term_printf("  %s\n", c->help);
    term_printf("  " C_GREY "group: " C_RESET "%s%s" C_RESET, group_color(c->group), c->group);
    int first = 1;
    for (int i = 0; i < alias_count(); i++) {
        const char *n, *v;
        alias_at(i, &n, &v);
        if (strncmp(v, c->name, strlen(c->name)) == 0 && (v[strlen(c->name)] == '\0' || v[strlen(c->name)] == ' ')) {
            term_printf("%s" C_BOLD "%s" C_RESET, first ? C_GREY "   aliases: " C_RESET : ", ", n);
            first = 0;
        }
    }
    term_puts("\n\n");
}

static int cmd_help(int argc, char **argv)
{
    if (argc > 1) {
        const command_t *c = nysh_command_find(argv[1]);
        if (c == NULL) {
            term_printf(C_RED "help: no such command: %s" C_RESET "\n", argv[1]);
            return 1;
        }
        help_one(c);
        return 0;
    }

    term_puts("\n");
    for (unsigned g = 0; g < sizeof(groups) / sizeof(groups[0]); g++) {
        const char *col = group_color(groups[g]);
        term_printf("  %s" C_BOLD G_DIAMOND " %s" C_RESET "\n", col, groups[g]);
        for (int i = 0; i < nysh_command_count(); i++) {
            const command_t *c = nysh_command_at(i);
            if (strcmp(c->group, groups[g]) != 0) {
                continue;
            }
            char head[64];
            ksnprintf(head, sizeof(head), C_BOLD "%s" C_RESET " " C_CYAN "%s" C_RESET, c->name, c->usage);
            term_printf("    %s", head);
            for (int pad = ui_width(head); pad < 26; pad++) {
                term_puts(" ");
            }
            /* A description that would wrap is cut short instead: on a
             * narrow screen the column layout matters more than the end of
             * a sentence. */
            const int room = term_cols() - 31;
            const int hw   = ui_width(c->help);
            if (hw <= room || room < 8) {
                term_printf(C_GREY "%s" C_RESET "\n", c->help);
            } else {
                term_printf(C_GREY "%.*s" G_ELLIPSIS C_RESET "\n", room - 1, c->help);
            }
        }
        term_puts("\n");
    }
    static const char *const keys[] = {
        "Tab complete", G_UP G_DOWN " history by prefix", G_RIGHTARROW " accept suggestion", "Ctrl+R search",
        "Ctrl+A/E/K/U/W/Y edit", "Ctrl+L clear", "Shift+PgUp/PgDn scroll back",
    };
    static const char *const syntax[] = {
        "a ; b", "a && b", "a || b", "a | grep x", "$VAR", "$?", "!!", "!n", "!prefix", "# comment",
    };
    ui_flow("keys", 9, keys, (int)(sizeof(keys) / sizeof(keys[0])));
    ui_flow("syntax", 9, syntax, (int)(sizeof(syntax) / sizeof(syntax[0])));
    term_puts("\n");
    return 0;
}

static int cmd_history(int argc, char **argv)
{
    int show = history_count();
    if (argc > 1) {
        int n = 0;
        for (const char *p = argv[1]; *p >= '0' && *p <= '9'; p++) {
            n = n * 10 + (*p - '0');
        }
        if (n > 0 && n < show) {
            show = n;
        }
    }
    for (int b = show; b >= 1; b--) {
        const int st = history_status(b);
        if (st == 0) {
            term_printf(C_GREY "%5lu " C_RESET C_GREEN G_CHECK C_RESET "      ", history_number(b));
        } else {
            term_printf(C_GREY "%5lu " C_RESET C_RED G_CROSS " %-4d" C_RESET " ", history_number(b), st);
        }
        term_printf("%s\n", history_get(b));
    }
    return 0;
}

static int cmd_alias(int argc, char **argv)
{
    if (argc == 1) {
        for (int i = 0; i < alias_count(); i++) {
            const char *n, *v;
            alias_at(i, &n, &v);
            term_printf("  " C_BOLD C_GREEN "%-10s" C_RESET C_GREY " " G_RIGHTARROW " " C_RESET "%s\n", n, v);
        }
        return 0;
    }

    /* alias name=value, or alias name value */
    char        name[32];
    const char *value = NULL;
    const char *eq    = argv[1];
    while (*eq != '\0' && *eq != '=') {
        eq++;
    }
    size_t n = (size_t)(eq - argv[1]);
    if (n >= sizeof(name)) {
        n = sizeof(name) - 1;
    }
    memcpy(name, argv[1], n);
    name[n] = '\0';
    if (*eq == '=') {
        value = eq + 1;
    } else if (argc > 2) {
        value = argv[2];
    } else {
        const char *v = alias_lookup(name);
        if (v == NULL) {
            term_printf(C_RED "alias: %s: not found" C_RESET "\n", name);
            return 1;
        }
        term_printf("%s=%s\n", name, v);
        return 0;
    }
    if (!alias_set(name, value)) {
        term_puts(C_RED "alias: no room, or the name or value is too long" C_RESET "\n");
        return 1;
    }
    return 0;
}

static void complete_aliases(int argi, char **argv, completion_t *out)
{
    (void)argv;
    if (argi == 1) {
        for (int i = 0; i < alias_count(); i++) {
            const char *n, *v;
            alias_at(i, &n, &v);
            completion_add(out, n, v);
        }
    }
}

static int cmd_unalias(int argc, char **argv)
{
    int status = 0;
    for (int i = 1; i < argc; i++) {
        if (!alias_unset(argv[i])) {
            term_printf(C_RED "unalias: %s: not found" C_RESET "\n", argv[i]);
            status = 1;
        }
    }
    return status;
}

static int cmd_export(int argc, char **argv)
{
    if (argc == 1) {
        term_puts(C_RED "usage: export NAME=value" C_RESET "\n");
        return 1;
    }
    for (int i = 1; i < argc; i++) {
        char        name[32];
        const char *eq = argv[i];
        while (*eq != '\0' && *eq != '=') {
            eq++;
        }
        size_t n = (size_t)(eq - argv[i]);
        if (*eq != '=' || n == 0 || n >= sizeof(name)) {
            term_printf(C_RED "export: expected NAME=value, got %s" C_RESET "\n", argv[i]);
            return 1;
        }
        memcpy(name, argv[i], n);
        name[n] = '\0';
        if (!var_set(name, eq + 1)) {
            term_puts(C_RED "export: no room" C_RESET "\n");
            return 1;
        }
    }
    return 0;
}

static int cmd_env(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static const char *const builtin[] = { "SHELL", "USER", "HOST", "THEME", "FONT", "PROMPT",
                                           "COLUMNS", "LINES", "UPTIME", "?" };
    for (unsigned i = 0; i < sizeof(builtin) / sizeof(builtin[0]); i++) {
        char v[96];
        var_get(builtin[i], v, sizeof(v));
        term_printf("  " C_CYAN "%-8s" C_RESET C_GREY "=" C_RESET "%s\n", builtin[i], v);
    }
    for (int i = 0; i < var_count(); i++) {
        const char *n, *v;
        var_at(i, &n, &v);
        term_printf("  " C_BOLD C_CYAN "%-8s" C_RESET C_GREY "=" C_RESET "%s\n", n, v);
    }
    return 0;
}

static int cmd_which(int argc, char **argv)
{
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = alias_lookup(argv[i]);
        if (a != NULL) {
            term_printf(C_BOLD "%s" C_RESET " is an alias for " C_GREEN "%s" C_RESET "\n", argv[i], a);
        } else if (nysh_command_find(argv[i]) != NULL) {
            term_printf(C_BOLD "%s" C_RESET " is a nysh builtin (%s)\n", argv[i],
                        nysh_command_find(argv[i])->group);
        } else {
            term_printf(C_RED "%s not found" C_RESET "\n", argv[i]);
            status = 1;
        }
    }
    return status;
}

static void join_args(char *out, size_t cap, int argc, char **argv, int from)
{
    size_t n = 0;
    out[0]   = '\0';
    for (int i = from; i < argc && n + 1 < cap; i++) {
        n += (size_t)ksnprintf(out + n, cap - n, "%s'%s'", i > from ? " " : "", argv[i]);
    }
}

static int cmd_time(int argc, char **argv)
{
    if (argc < 2) {
        term_puts(C_RED "usage: time command..." C_RESET "\n");
        return 1;
    }
    char line[NYSH_LINE_MAX];
    join_args(line, sizeof(line), argc, argv, 1);

    const uint64_t t0 = rdtsc();
    const int      st = nysh_exec(line);
    char           d[24];
    ui_duration(d, sizeof(d), timer_cycles_to_ns(rdtsc() - t0));
    term_printf(C_GREY "%s" C_RESET " took " C_BOLD C_YELLOW "%s" C_RESET C_GREY " (exit %d)" C_RESET "\n",
                argv[1], d, st);
    return st;
}

static void complete_time(int argi, char **argv, completion_t *out)
{
    complete_runnable(argi, argv, out);
}

static int cmd_repeat(int argc, char **argv)
{
    int n = 0;
    if (argc < 3) {
        term_puts(C_RED "usage: repeat count command..." C_RESET "\n");
        return 1;
    }
    for (const char *p = argv[1]; *p >= '0' && *p <= '9'; p++) {
        n = n * 10 + (*p - '0');
    }
    char line[NYSH_LINE_MAX];
    join_args(line, sizeof(line), argc, argv, 2);
    int st = 0;
    for (int i = 0; i < n; i++) {
        st = nysh_exec(line);
        if (nysh_interrupted()) {
            /* Said once: by the command, if it was the one interrupted. */
            if (st != NYSH_INTERRUPTED) {
                term_printf(C_GREY "^C" C_RESET C_YELLOW " stopped after %d of %d" C_RESET "\n", i + 1, n);
            }
            return NYSH_INTERRUPTED;
        }
    }
    return st;
}

static void complete_repeat(int argi, char **argv, completion_t *out)
{
    if (argi == 2) {
        complete_runnable(1, argv, out);
    }
}

static int cmd_echo(int argc, char **argv)
{
    int newline = 1, escapes = 0, first = 1;
    while (first < argc && argv[first][0] == '-' && argv[first][1] != '\0' && argv[first][2] == '\0' &&
           (argv[first][1] == 'n' || argv[first][1] == 'e')) {
        if (argv[first][1] == 'n') {
            newline = 0;
        } else {
            escapes = 1;
        }
        first++;
    }
    for (int i = first; i < argc; i++) {
        if (i > first) {
            term_puts(" ");
        }
        if (!escapes) {
            term_puts(argv[i]);
            continue;
        }
        /* -e: \n \t \e \\ and \033 */
        char   out[NYSH_LINE_MAX];
        size_t o = 0;
        for (const char *p = argv[i]; *p != '\0' && o + 1 < sizeof(out); p++) {
            if (*p != '\\' || p[1] == '\0') {
                out[o++] = *p;
                continue;
            }
            p++;
            switch (*p) {
            case 'n': out[o++] = '\n'; break;
            case 't': out[o++] = '\t'; break;
            case 'e': out[o++] = 0x1B; break;
            case '\\': out[o++] = '\\'; break;
            case '0':
                if (p[1] == '3' && p[2] == '3') {
                    out[o++] = 0x1B;
                    p += 2;
                }
                break;
            default: out[o++] = '\\'; out[o++] = *p; break;
            }
        }
        out[o] = '\0';
        term_puts(out);
    }
    if (newline) {
        term_puts("\n");
    }
    return 0;
}

static int cmd_clear(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    term_puts("\x1b[H\x1b[2J\x1b[3J");
    return 0;
}

static int cmd_reset(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    term_puts("\x1b" "c");
    return 0;
}

static int cmd_true(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return 0;
}

static int cmd_false(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return 1;
}

static int cmd_exit(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    term_puts(C_GREY "There is nowhere to exit to: this shell is the whole of userspace. "
              "Try " C_RESET C_BOLD "reboot" C_RESET C_GREY "." C_RESET "\n");
    return 1;
}

const command_t cmds_shell[] = {
    { "help",    "[command]",      "this list, or one command in detail", "shell", cmd_help, complete_commands, 0 },
    { "history", "[n]",            "what was run, with how it went",      "shell", cmd_history, NULL, 0 },
    { "alias",   "[name=value]",   "list or define short names",          "shell", cmd_alias, complete_aliases, 0 },
    { "unalias", "name...",        "forget aliases",                      "shell", cmd_unalias, complete_aliases, 0 },
    { "export",  "NAME=value",     "set a variable for $NAME",            "shell", cmd_export, NULL, 0 },
    { "env",     "",               "every variable",                      "shell", cmd_env, NULL, 0 },
    { "which",   "name...",        "what a name runs",                    "shell", cmd_which, complete_runnable, 0 },
    { "time",    "command...",     "run it and say how long it took",     "shell", cmd_time, complete_time, 0 },
    { "repeat",  "n command...",   "run it n times",                      "shell", cmd_repeat, complete_repeat, 0 },
    { "echo",    "[-n] [-e] text", "print text; -e understands \\n \\e",  "shell", cmd_echo, NULL, 0 },
    { "clear",   "",               "clear the screen and scrollback",     "shell", cmd_clear, NULL, 0 },
    { "reset",   "",               "reset the terminal",                  "shell", cmd_reset, NULL, 0 },
    { "true",    "",               "succeed",                             "shell", cmd_true, NULL, 0 },
    { "false",   "",               "fail",                                "shell", cmd_false, NULL, 0 },
    { "exit",    "",               "explain why there is no exit",        "shell", cmd_exit, NULL, 0 },
};
const int cmds_shell_count = (int)(sizeof(cmds_shell) / sizeof(cmds_shell[0]));
