/* nysh: the main loop and everything that turns a line into commands. See
 * include/kernel/nysh.h for how the shell is split up, and
 * include/kernel/shell.h for its place in the kernel. */

#include <kernel/shell.h>
#include <kernel/nysh.h>
#include <kernel/timer.h>
#include <kernel/cpu.h>
#include <kernel/fmt.h>
#include <kernel/input.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/stats.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/heap.h>
#include <kernel/vfs.h>
#include <kernel/proc.h>

NYSH_STATE nysh_state_t nysh;
int nysh_prompt_theme;

/* -- several shells (nysh.h) -------------------------------------------------- */

struct nysh_instance {
    uint8_t       *image; /* the state region, while another shell has it */
    term_t        *term;
    input_queue_t *queue;
    volatile int   closing;
    void (*on_exit)(void *ctx);
    void          *exit_ctx;
    char           dir[VFS_PATH_MAX]; /* where it starts, if not at home */
    int            quiet;             /* no banner: a terminal inside an app */
};

extern char __nysh_state_start[], __nysh_state_end[];

static nysh_instance_t   primary_shell;
static nysh_instance_t  *loaded;      /* whose state the region holds */
static volatile uint32_t lock_holder; /* a task id + 1; 0 when free */
static waitq_t           lock_waiters;

static nysh_instance_t *self(void)
{
    nysh_instance_t *i = sched_tls[SCHED_TLS_SHELL];
    return i != NULL ? i : &primary_shell;
}

void nysh_lock(void)
{
    const uint32_t me    = sched_current_id() + 1;
    const uint64_t flags = irq_save();
    while (lock_holder != 0 && lock_holder != me) {
        sched_wait(&lock_waiters, 0);
    }
    lock_holder = me;
    irq_restore(flags);

    /* The region to this shell: the last one's saved, this one's loaded -
     * or, for a shell new to it, zeroed, as .bss starts. */
    nysh_instance_t *s    = self();
    const size_t     size = (size_t)(__nysh_state_end - __nysh_state_start);
    if (loaded != s) {
        if (loaded != NULL) {
            if (loaded->image == NULL) {
                loaded->image = kmalloc(size);
            }
            if (loaded->image != NULL) {
                memcpy(loaded->image, __nysh_state_start, size);
            }
        }
        if (s->image != NULL) {
            memcpy(__nysh_state_start, s->image, size);
        } else if (loaded != NULL) {
            memset(__nysh_state_start, 0, size);
        }
        loaded = s;
    }
}

void nysh_unlock(void)
{
    const uint64_t flags = irq_save();
    lock_holder          = 0;
    sched_wake_all(&lock_waiters);
    irq_restore(flags);
}

/* A wait for input, with the lock let go meanwhile: the one place another
 * shell gets to run. */
static int read_unlocked(input_event_t *ev, uint64_t ticks)
{
    nysh_unlock();
    const int got = input_read(ev, ticks);
    nysh_lock();
    return got;
}

/* -- the command table ---------------------------------------------------------- */

static const struct {
    const command_t *table;
    const int       *count;
} tables[] = {
    { cmds_shell, &cmds_shell_count },   { cmds_look, &cmds_look_count },
    { cmds_system, &cmds_system_count }, { cmds_sched, &cmds_sched_count },
    { cmds_fs, &cmds_fs_count },         { cmds_edit, &cmds_edit_count },
    { cmds_text, &cmds_text_count },     { cmds_gui, &cmds_gui_count },
    { cmds_fun, &cmds_fun_count },       { cmds_net, &cmds_net_count },
    { cmds_wifi, &cmds_wifi_count },
    { cmds_archive, &cmds_archive_count },
    { cmds_audio, &cmds_audio_count },
    { cmds_claude, &cmds_claude_count },
    { cmds_disk, &cmds_disk_count },     { cmds_update, &cmds_update_count },
    { cmds_hw, &cmds_hw_count },
    { cmds_pkg, &cmds_pkg_count },
    { cmds_code, &cmds_code_count },
};

#define TABLE_COUNT ((int)(sizeof(tables) / sizeof(tables[0])))

int nysh_command_count(void)
{
    int n = 0;
    for (int t = 0; t < TABLE_COUNT; t++) {
        n += *tables[t].count;
    }
    return n;
}

const command_t *nysh_command_at(int i)
{
    for (int t = 0; t < TABLE_COUNT; t++) {
        if (i < *tables[t].count) {
            return &tables[t].table[i];
        }
        i -= *tables[t].count;
    }
    return NULL;
}

const command_t *nysh_command_find(const char *name)
{
    for (int i = 0; i < nysh_command_count(); i++) {
        if (strcmp(nysh_command_at(i)->name, name) == 0) {
            return nysh_command_at(i);
        }
    }
    return NULL;
}

int nysh_is_runnable(const char *word, size_t len)
{
    char w[64];
    if (len == 0 || len >= sizeof(w)) {
        return 0;
    }
    memcpy(w, word, len);
    w[len] = '\0';
    char prog[VFS_PATH_MAX];
    return nysh_command_find(w) != NULL || alias_lookup(w) != NULL || proc_find_program(w, prog, sizeof(prog));
}

/* -- plugins ----------------------------------------------------------------------- */

const plugin_info_t plugin_info[PLUGIN_COUNT] = {
    [PLUGIN_HIGHLIGHT] = { "syntax-highlighting", "colour the command line as you type" },
    [PLUGIN_SUGGEST]   = { "autosuggestions", "suggest from history in grey; Right accepts" },
    [PLUGIN_TRANSIENT] = { "transient-prompt", "shrink finished prompts to keep history tidy" },
    [PLUGIN_RPROMPT]   = { "right-prompt", "time and status against the right edge" },
    [PLUGIN_CORRECT]   = { "correction", "suggest a command for typos" },
};

static uint8_t plugins_on[PLUGIN_COUNT] = { 1, 1, 1, 1, 1 };

int plugin_enabled(int id)
{
    return id >= 0 && id < PLUGIN_COUNT && plugins_on[id];
}

void plugin_set(int id, int on)
{
    if (id >= 0 && id < PLUGIN_COUNT) {
        plugins_on[id] = (uint8_t)(on != 0);
    }
}

int plugin_by_name(const char *name)
{
    for (int i = 0; i < PLUGIN_COUNT; i++) {
        if (strcmp(plugin_info[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

/* -- history ------------------------------------------------------------------------- */

#define HISTORY_MAX  128
#define HISTORY_LINE 256

static NYSH_STATE struct {
    char     line[HISTORY_LINE];
    int      status;
    uint64_t number;
} history[HISTORY_MAX];
static NYSH_STATE uint64_t history_total; /* entries ever added; the newest is number history_total */

int history_count(void)
{
    return history_total < HISTORY_MAX ? (int)history_total : HISTORY_MAX;
}

static int history_slot(int back)
{
    return (int)((history_total - (uint64_t)back) % HISTORY_MAX);
}

const char *history_get(int back)
{
    return (back >= 1 && back <= history_count()) ? history[history_slot(back)].line : NULL;
}

int history_status(int back)
{
    return (back >= 1 && back <= history_count()) ? history[history_slot(back)].status : 0;
}

uint64_t history_number(int back)
{
    return (back >= 1 && back <= history_count()) ? history[history_slot(back)].number : 0;
}

const char *history_by_number(uint64_t n)
{
    if (n == 0 || n > history_total || history_total - n >= (uint64_t)history_count()) {
        return NULL;
    }
    return history_get((int)(history_total - n + 1));
}

void history_add(const char *line, int status)
{
    if (line[0] == '\0' || line[0] == ' ') {
        return; /* a leading space keeps a line out of history, as in zsh */
    }
    if (history_count() > 0 && strcmp(history_get(1), line) == 0) {
        history[history_slot(1)].status = status;
        return;
    }
    history_total++;
    const int slot = (int)(history_total % HISTORY_MAX);
    size_t    n    = strlen(line);
    if (n >= HISTORY_LINE) {
        n = HISTORY_LINE - 1;
    }
    memcpy(history[slot].line, line, n);
    history[slot].line[n] = '\0';
    history[slot].status  = status;
    history[slot].number  = history_total;
}

/* History in a file, ~/.nysh_history, a line per command, as zsh keeps it. */
#define HISTORY_FILE NYSH_HOME "/.nysh_history"

static void history_load(void)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(HISTORY_FILE, NULL, &data, &len) != VFS_OK) {
        return;
    }
    uint64_t pos = 0;
    while (pos < len) {
        char line[HISTORY_LINE];
        int  n = 0;
        while (pos < len && data[pos] != '\n') {
            if (n + 1 < (int)sizeof(line)) {
                line[n++] = data[pos];
            }
            pos++;
        }
        pos++;
        line[n] = '\0';
        if (n > 0) {
            history_add(line, 0);
        }
    }
    kfree(data);
}

static void history_save(const char *line)
{
    if (line[0] == '\0' || line[0] == ' ') {
        return;
    }
    char   entry[HISTORY_LINE + 1];
    size_t n = strlen(line);
    n        = n < HISTORY_LINE - 1 ? n : HISTORY_LINE - 1;
    memcpy(entry, line, n);
    entry[n++] = '\n';
    vfs_write_file(HISTORY_FILE, NULL, entry, n, 1);
}

/* -- aliases and variables ------------------------------------------------------- */

#define ALIAS_MAX 32
#define NAME_MAX  24
#define VALUE_MAX 96

typedef struct {
    char name[NAME_MAX];
    char value[VALUE_MAX];
} pair_t;

static NYSH_STATE pair_t aliases[ALIAS_MAX];
static NYSH_STATE int    aliases_n;
static NYSH_STATE pair_t vars[ALIAS_MAX];
static NYSH_STATE int    vars_n;

static int pair_set(pair_t *set, int *n, const char *name, const char *value)
{
    if (strlen(name) >= NAME_MAX || strlen(value) >= VALUE_MAX || name[0] == '\0') {
        return 0;
    }
    int i = 0;
    while (i < *n && strcmp(set[i].name, name) != 0) {
        i++;
    }
    if (i == *n) {
        if (*n == ALIAS_MAX) {
            return 0;
        }
        (*n)++;
    }
    memcpy(set[i].name, name, strlen(name) + 1);
    memcpy(set[i].value, value, strlen(value) + 1);
    return 1;
}

static int pair_unset(pair_t *set, int *n, const char *name)
{
    for (int i = 0; i < *n; i++) {
        if (strcmp(set[i].name, name) == 0) {
            set[i] = set[--(*n)];
            return 1;
        }
    }
    return 0;
}

const char *alias_lookup(const char *name)
{
    for (int i = 0; i < aliases_n; i++) {
        if (strcmp(aliases[i].name, name) == 0) {
            return aliases[i].value;
        }
    }
    return NULL;
}

int  alias_set(const char *name, const char *value) { return pair_set(aliases, &aliases_n, name, value); }
int  alias_unset(const char *name) { return pair_unset(aliases, &aliases_n, name); }
int  alias_count(void) { return aliases_n; }
void alias_at(int i, const char **name, const char **value)
{
    *name  = aliases[i].name;
    *value = aliases[i].value;
}

int var_set(const char *name, const char *value)
{
    if (strcmp(name, "PATH") == 0) {
        proc_set_path(value); /* the programs' own, not a copy */
        return 1;
    }
    return pair_set(vars, &vars_n, name, value);
}
int  var_count(void) { return vars_n; }
void var_at(int i, const char **name, const char **value)
{
    *name  = vars[i].name;
    *value = vars[i].value;
}

int var_get(const char *name, char *out, size_t cap)
{
    for (int i = 0; i < vars_n; i++) {
        if (strcmp(vars[i].name, name) == 0) {
            ksnprintf(out, cap, "%s", vars[i].value);
            return 1;
        }
    }
    /* The built-in ones, computed when read. */
    if (strcmp(name, "?") == 0) {
        ksnprintf(out, cap, "%d", nysh.last_status);
    } else if (strcmp(name, "THEME") == 0) {
        ksnprintf(out, cap, "%s", term_theme()->name);
    } else if (strcmp(name, "FONT") == 0) {
        ksnprintf(out, cap, "%s", term_font_name());
    } else if (strcmp(name, "PROMPT") == 0) {
        ksnprintf(out, cap, "%s", prompt_themes[nysh_prompt_theme].name);
    } else if (strcmp(name, "COLUMNS") == 0) {
        ksnprintf(out, cap, "%d", term_cols());
    } else if (strcmp(name, "LINES") == 0) {
        ksnprintf(out, cap, "%d", term_rows());
    } else if (strcmp(name, "UPTIME") == 0) {
        ksnprintf(out, cap, "%lu", timer_ticks() / TIMER_HZ);
    } else if (strcmp(name, "SHELL") == 0) {
        ksnprintf(out, cap, "nysh");
    } else if (strcmp(name, "USER") == 0) {
        ksnprintf(out, cap, "root");
    } else if (strcmp(name, "HOST") == 0) {
        ksnprintf(out, cap, "nyrf");
    } else if (strcmp(name, "PWD") == 0) {
        ksnprintf(out, cap, "%s", nysh_cwd());
    } else if (strcmp(name, "HOME") == 0) {
        ksnprintf(out, cap, "%s", NYSH_HOME);
    } else if (strcmp(name, "PATH") == 0) {
        ksnprintf(out, cap, "%s", proc_path());
    } else {
        return 0;
    }
    return 1;
}

/* -- the working directory --------------------------------------------------------- */

static NYSH_STATE char cwd_path[VFS_PATH_MAX];

const char *nysh_cwd(void)
{
    return cwd_path;
}

vfs_node_t *nysh_cwd_node(void)
{
    /* By path, every time: the directory may have been removed or moved
     * since, and then the nearest one that still exists is where we are. */
    vfs_node_t *n;
    while (vfs_lookup(cwd_path, NULL, &n) != VFS_OK || n->type != VFS_DIR) {
        char *slash = cwd_path;
        for (char *c = cwd_path; *c != '\0'; c++) {
            if (*c == '/') {
                slash = c;
            }
        }
        if (slash == cwd_path) {
            ksnprintf(cwd_path, sizeof(cwd_path), "/");
            return vfs_root();
        }
        *slash = '\0';
    }
    return n;
}

int nysh_chdir(const char *path)
{
    char        target[VFS_PATH_MAX];
    vfs_node_t *n;
    /* ~ and ~/x, as every shell has them. */
    if (path[0] == '~' && (path[1] == '\0' || path[1] == '/')) {
        ksnprintf(target, sizeof(target), "%s%s", NYSH_HOME, path + 1);
        path = target;
    }
    int r = vfs_lookup(path, nysh_cwd_node(), &n);
    if (r == VFS_OK && n->type != VFS_DIR) {
        r = VFS_ENOTDIR;
    }
    if (r == VFS_OK) {
        vfs_path(n, cwd_path, sizeof(cwd_path));
    }
    return r;
}

void nysh_display_path(const char *abs, char *out, size_t cap)
{
    const size_t home = sizeof(NYSH_HOME) - 1;
    if (strncmp(abs, NYSH_HOME, home) == 0 && (abs[home] == '\0' || abs[home] == '/')) {
        ksnprintf(out, cap, "~%s", abs + home);
    } else {
        ksnprintf(out, cap, "%s", abs);
    }
}

int nysh_source(const char *path)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, nysh_cwd_node(), &data, &len) != VFS_OK) {
        return -1;
    }
    /* Line by line, comments and blank lines skipped; a line longer than
     * the editor takes is cut, as typing it would be. */
    int      status = 0;
    uint64_t pos    = 0;
    while (pos < len && !nysh_interrupted()) {
        char line[NYSH_LINE_MAX];
        int  n = 0;
        while (pos < len && data[pos] != '\n') {
            if (n + 1 < (int)sizeof(line) && data[pos] != '\r') {
                line[n++] = data[pos];
            }
            pos++;
        }
        pos++;
        line[n] = '\0';
        const char *s = line;
        while (*s == ' ' || *s == '\t') {
            s++;
        }
        if (*s != '\0' && *s != '#') {
            status = nysh_exec(s);
        }
    }
    kfree(data);
    return status;
}

/* -- files as input -------------------------------------------------------------------- */

static NYSH_STATE char        *input_files_data;
static NYSH_STATE nysh_input_t input_saved;

int nysh_input_files(int argc, char **argv, int from, const char *who)
{
    if (from >= argc) {
        return 0;
    }
    /* All of them into one buffer, as cat would join them. */
    uint64_t total = 0;
    char    *parts[NYSH_ARGV_MAX];
    uint64_t sizes[NYSH_ARGV_MAX];
    int      n = 0;
    for (int i = from; i < argc && n < NYSH_ARGV_MAX; i++) {
        const int r = vfs_read_file(argv[i], nysh_cwd_node(), &parts[n], &sizes[n]);
        if (r != VFS_OK) {
            term_printf(C_RED "%s: %s: %s" C_RESET "\n", who, argv[i], vfs_strerror(r));
            for (int k = 0; k < n; k++) {
                kfree(parts[k]);
            }
            return 2;
        }
        total += sizes[n++];
    }
    char *all = kmalloc((size_t)total + 1);
    if (all == NULL) {
        for (int k = 0; k < n; k++) {
            kfree(parts[k]);
        }
        term_printf(C_RED "%s: out of memory" C_RESET "\n", who);
        return 2;
    }
    uint64_t o = 0;
    for (int k = 0; k < n; k++) {
        memcpy(all + o, parts[k], (size_t)sizes[k]);
        o += sizes[k];
        kfree(parts[k]);
    }
    all[o]           = '\0';
    input_files_data = all;
    input_saved      = nysh_stdin;
    nysh_stdin       = (nysh_input_t){ .data = all, .len = o, .truncated = 0 };
    return 0;
}

void nysh_input_release(void)
{
    if (input_files_data != NULL) {
        kfree(input_files_data);
        input_files_data = NULL;
        nysh_stdin       = input_saved;
    }
}

/* -- waiting for keys, with the status bar and the blink kept going --------------- */

#define BLINK_MS  530
#define STATUS_MS 1000

static NYSH_STATE uint64_t next_blink_tick;
static NYSH_STATE uint64_t next_status_tick;
static NYSH_STATE uint64_t last_irq_tsc;

/* Type-ahead: keys that arrived while a command was checking for Ctrl+C,
 * kept for whoever reads keys next. */
#define AHEAD_MAX 64

static NYSH_STATE uint16_t ahead[AHEAD_MAX];
static NYSH_STATE int      ahead_first, ahead_count;
static NYSH_STATE int      interrupt_seen;

static void ahead_push(uint16_t k)
{
    if (ahead_count < AHEAD_MAX) {
        ahead[(ahead_first + ahead_count++) % AHEAD_MAX] = k;
    }
}

/* -- the mouse ----------------------------------------------------------------------
 *
 * Handled here, in the shell task, because the terminal has one writer. The
 * wheel scrolls back - or, while a full-screen program runs, sends it arrow
 * keys, the "alternate scroll" every terminal does, so less and top scroll
 * with it. Dragging selects; a double click selects a word, a triple click
 * the line; letting go copies. The middle or right button pastes. */

static char     clipboard[4096];
static size_t   clipboard_len;
static NYSH_STATE uint8_t  mouse_held;
static NYSH_STATE int      drag_row, drag_col, dragging;
static NYSH_STATE uint64_t click_tick;
static NYSH_STATE int      click_row, click_col, clicks;

static NYSH_STATE char     toast_text[80];
static NYSH_STATE uint64_t toast_until;

void nysh_toast(const char *text)
{
    ksnprintf(toast_text, sizeof(toast_text), "%s", text);
    toast_until = timer_ticks() + timer_ms_to_ticks(2500);
    nysh_status_update();
}

const char *nysh_clipboard(size_t *len)
{
    *len = clipboard_len;
    return clipboard;
}

void nysh_set_clipboard(const char *s, size_t n)
{
    n = n < sizeof(clipboard) ? n : sizeof(clipboard);
    memcpy(clipboard, s, n);
    clipboard_len = n;
}

static void copy_selection(void)
{
    clipboard_len = term_select_text(clipboard, sizeof(clipboard));
    if (clipboard_len > 0) {
        int chars = 0;
        for (size_t i = 0; i < clipboard_len; i++) {
            chars += ((unsigned char)clipboard[i] & 0xC0) != 0x80;
        }
        char msg[48];
        ksnprintf(msg, sizeof(msg), G_CHECK " copied %d character%s", chars, chars == 1 ? "" : "s");
        nysh_toast(msg);
    }
}

/* A mouse event. Returns a key for whoever is reading keys, or 0 when the
 * event was the terminal's own business. */
static uint16_t mouse_event(const input_event_t *ev)
{
    const int     x = MOUSE_X(ev->data), y = MOUSE_Y(ev->data), wheel = MOUSE_WHEEL(ev->data);
    const uint8_t now = ev->pressed, was = mouse_held;
    mouse_held        = now;
    term_pointer(x, y);

    if (wheel != 0) {
        if (term_alt_screen()) {
            const uint16_t k = wheel < 0 ? KEY_UP : KEY_DOWN;
            for (int i = 1; i < 3 * (wheel < 0 ? -wheel : wheel); i++) {
                ahead_push(k);
            }
            return k;
        }
        term_scroll_view(-3 * wheel); /* up, negative, goes back */
        return 0;
    }

    int       row, col;
    const int inside = term_cell_at(x, y, &row, &col);

    if ((now & MOUSE_LEFT) && !(was & MOUSE_LEFT)) {
        if (!inside) {
            return 0;
        }
        const uint64_t t = timer_ticks();
        clicks = t - click_tick < timer_ms_to_ticks(400) && row == click_row && col == click_col ? clicks + 1 : 1;
        click_tick = t;
        click_row  = row;
        click_col  = col;
        dragging   = 0;
        if (clicks == 2) {
            int from, to;
            term_word_at(row, col, &from, &to);
            term_select(row, from, row, to);
            copy_selection();
        } else if (clicks >= 3) {
            term_select(row, 0, row, term_cols() - 1);
            copy_selection();
        } else {
            term_select_clear();
            drag_row = row;
            drag_col = col;
            dragging = 1;
        }
        return 0;
    }
    if ((now & MOUSE_LEFT) && dragging) {
        if (row != drag_row || col != drag_col || term_selecting()) {
            term_select(drag_row, drag_col, row, col);
        }
        return 0;
    }
    if (!(now & MOUSE_LEFT) && (was & MOUSE_LEFT)) {
        if (dragging && term_selecting()) {
            copy_selection();
        }
        dragging = 0;
        return 0;
    }
    const uint8_t pressed = now & ~was;
    if ((pressed & (MOUSE_MIDDLE | MOUSE_RIGHT)) && clipboard_len > 0) {
        return KEY_PASTE;
    }
    return 0;
}

/* One event from the queue: Ctrl+C returns 1 and, as a terminal does on an
 * interrupt, throws away what was typed ahead; anything else is kept. */
static int take_event(const input_event_t *ev)
{
    if (ev->key == KEY_MOUSE) {
        const uint16_t k = mouse_event(ev);
        if (k != 0) {
            ahead_push(k);
        }
        term_flush(); /* the pointer moves even while a command runs */
        return 0;
    }
    if (ev->key == KEY_RESIZE || ev->key == KEY_WAKE) {
        term_flush(); /* the window changed size: the flush lays it out again */
        return 0;
    }
    if (ev->key == KEY_CLOSE) {
        self()->closing = 1;
        ahead_count     = 0;
        interrupt_seen  = 1;
        return 1;
    }
    if (!ev->pressed) {
        return 0;
    }
    if (ev->key == 0x03) {
        ahead_count    = 0;
        interrupt_seen = 1;
        return 1;
    }
    if (ahead_count < AHEAD_MAX) {
        ahead[(ahead_first + ahead_count++) % AHEAD_MAX] = ev->key;
    }
    return 0;
}

int nysh_interrupted(void)
{
    if (interrupt_seen) {
        return 1;
    }
    input_event_t ev;
    while (input_read(&ev, 0)) {
        if (take_event(&ev)) {
            return 1;
        }
    }
    return 0;
}

int nysh_sleep_ms(uint64_t ms)
{
    /* One tick more than the conversion gives: the tick in progress is
     * already partly gone, and the promise is at least `ms`. */
    return nysh_sleep_until(timer_ticks() + timer_ms_to_ticks(ms) + 1);
}

int nysh_sleep_until(uint64_t deadline)
{
    term_flush();
    for (uint64_t now; (now = timer_ticks()) < deadline;) {
        input_event_t ev;
        if (read_unlocked(&ev, deadline - now) && take_event(&ev)) {
            return 1;
        }
        if (interrupt_seen) {
            return 1;
        }
    }
    return 0;
}

void nysh_interrupt_clear(void)
{
    interrupt_seen = 0;
}

uint16_t nysh_getkey(int64_t timeout_ms)
{
    const uint64_t start    = timer_ticks();
    const uint64_t deadline = timeout_ms < 0 ? ~0ULL : start + timer_ms_to_ticks((uint64_t)timeout_ms);

    for (;;) {
        term_flush(); /* nothing written may stay undrawn while we wait */
        if (ahead_count > 0) {
            const uint16_t k = ahead[ahead_first];
            ahead_first      = (ahead_first + 1) % AHEAD_MAX;
            ahead_count--;
            term_cursor_wake();
            return k;
        }
        const uint64_t now = timer_ticks();
        if (now >= next_status_tick) {
            nysh_status_update();
            next_status_tick = now + timer_ms_to_ticks(STATUS_MS);
        }
        if (now >= next_blink_tick) {
            term_blink();
            next_blink_tick = now + timer_ms_to_ticks(BLINK_MS);
        }
        if (now >= deadline) {
            return 0;
        }

        uint64_t until = next_blink_tick < next_status_tick ? next_blink_tick : next_status_tick;
        until          = until < deadline ? until : deadline;
        const uint64_t t = timer_ticks();

        input_event_t ev;
        if (!read_unlocked(&ev, until > t ? until - t : 1)) {
            continue;
        }
        if (ev.key == KEY_MOUSE) {
            const uint16_t k = mouse_event(&ev);
            if (k != 0) {
                return k;
            }
            continue;
        }
        if (ev.key == KEY_CLOSE) {
            self()->closing = 1;
            interrupt_seen  = 1;
            return 0x03; /* as Ctrl+C: whatever is running stops, and the line ends */
        }
        if (!ev.pressed || ev.key == KEY_RESIZE || ev.key == KEY_WAKE) {
            continue; /* a resize is applied by the flush at the loop's top */
        }
        /* Typing hides the pointer, which would sit over the text being
         * typed; moving the mouse brings it back. */
        term_pointer(-1, -1);

        /* Interrupt-to-shell latency, once per interrupt: several bytes in one
         * serial interrupt share a timestamp, and only the first measures the
         * wake-up rather than the shell's own work. */
        if (ev.tsc != last_irq_tsc) {
            hist_record(&stat_input_latency, rdtsc() - ev.tsc);
            last_irq_tsc = ev.tsc;
        }
        term_cursor_wake();
        next_blink_tick = timer_ticks() + timer_ms_to_ticks(BLINK_MS);
        return ev.key;
    }
}

/* -- the status bar ------------------------------------------------------------------- */

#define LOAD_HISTORY 10

static NYSH_STATE uint64_t load_history[LOAD_HISTORY];
static NYSH_STATE uint64_t status_last_ticks, status_last_idle;
static NYSH_STATE uint64_t status_worst_ns;

static void status_right(pl_t *r, char *right, size_t cap, int level, int ntasks, uint64_t load);

void nysh_status_update(void)
{
    const uint64_t now  = timer_ticks();
    const uint64_t idle = sched_idle_ticks();
    const uint64_t dt   = now - status_last_ticks;
    const uint64_t di   = idle - status_last_idle;

    if (dt >= TIMER_HZ / 2) {
        uint64_t load = dt ? 1000 - (di * 1000 / dt > 1000 ? 1000 : di * 1000 / dt) : 0;
        for (int i = 0; i + 1 < LOAD_HISTORY; i++) {
            load_history[i] = load_history[i + 1];
        }
        load_history[LOAD_HISTORY - 1] = load;
        status_last_ticks = now;
        status_last_idle  = idle;
    }
    const uint64_t load = load_history[LOAD_HISTORY - 1];

    /* Static, like the buffers below: the bar is redrawn from inside
     * nysh_getkey(), on top of whatever command is waiting for a key, and
     * never from inside itself. */
    static task_info_t tasks[SCHED_SNAPSHOT_MAX];
    const int          ntasks = sched_snapshot(tasks, SCHED_SNAPSHOT_MAX);
    const uint64_t     secs   = now / TIMER_HZ;

    /* The bar is built at the richest level that fits, dropping detail as
     * the screen narrows - with the 16x32 font there are only 78 columns:
     *   0  everything
     *   1  no CPU history, just the percentage
     *   2  no task count either
     *   3  no title on the left */
    const int cols = term_cols();
    static char left[512], right[640];
    for (int level = 0; level <= 3; level++) {
        pl_t l, r;
        pl_init(&l, left, sizeof(left), PL_ARROW);
        pl_seg(&l, ANSI_BLUE, PL_AUTO, C_BOLD " " G_DIAMOND " nysh " C_NOBOLD);
        pl_seg(&l, PL_SURFACE2, PL_FG, " " G_UP " %lu:%02lu:%02lu ", secs / 3600, (secs / 60) % 60, secs % 60);
        if (now < toast_until) {
            pl_seg(&l, ANSI_GREEN, PL_AUTO, " %s ", toast_text); /* a passing note wins */
        } else if (level < 3) {
            pl_seg(&l, PL_SURFACE, PL_FG, " %s ", term_title());
        }
        pl_end(&l);

        status_right(&r, right, sizeof(right), level, ntasks, load);
        if (ui_width(left) + ui_width(right) + 1 <= cols || level == 3) {
            break;
        }
    }
    term_status(left, right);
}

/* The right-hand half of the status bar, at a level of detail (see above). */
static void status_right(pl_t *r, char *right, size_t cap, int level, int ntasks, uint64_t load)
{
    rtc_time_t wall;
    timer_localtime(&wall);

    /* The CPU history, each bar in the colour of its own load. */
    static char spark[320];
    size_t sl = 0;
    spark[0]  = '\0';
    for (int i = 0; i < LOAD_HISTORY; i++) {
        const uint64_t v     = load_history[i];
        const char    *color = v >= 800 ? "\x1b[91m" : v >= 400 ? "\x1b[93m" : "\x1b[92m";
        for (const char *c = color; *c != '\0'; c++) {
            spark[sl++] = *c;
        }
        spark[sl] = '\0';
        ui_put_cp(spark, sizeof(spark), &sl, 0x2581 + (v * 8 / 1000 > 7 ? 7 : (unsigned)(v * 8 / 1000)));
    }

    /* The tick: the worst error since the bar was last drawn, its segment
     * green, yellow or red by how far the tick strayed. Taken once per real
     * update, not once per level tried. */
    if (level == 0) {
        status_worst_ns = timer_cycles_to_ns(timer_take_window_max());
    }
    const uint64_t worst = status_worst_ns;
    char           jitter[24];
    ui_duration(jitter, sizeof(jitter), worst);
    const int tick_bg = worst < 50000 ? ANSI_GREEN : worst < 500000 ? ANSI_YELLOW : ANSI_RED;

    pl_init(r, right, cap, PL_ARROW);
    if (level < 2) {
        pl_rseg(r, PL_SURFACE, PL_FG, " " G_TRIGRAM " %d ", ntasks);
    }
    if (level < 1) {
        pl_rseg(r, PL_SURFACE2, PL_FG, " cpu %s\x1b[39m %3lu%% ", spark, load / 10);
    } else {
        pl_rseg(r, PL_SURFACE2, PL_FG, " cpu %lu%% ", load / 10);
    }
    pl_rseg(r, tick_bg, PL_AUTO, " " G_PLUSMINUS "%s ", jitter);
    pl_rseg(r, ANSI_CYAN, PL_AUTO, C_BOLD " %02u:%02u:%02u " C_NOBOLD, wall.hour, wall.minute,
            wall.second);
}

/* -- running a line --------------------------------------------------------------- */

/* -- $( ... ) and $(( ... )) --------------------------------------------------- */

int nysh_subst_len(const char *p, int n)
{
    if (n < 2 || p[0] != '$' || p[1] != '(') {
        return 0;
    }
    int  depth = 0;
    char quote = 0;
    for (int i = 1; i < n && p[i] != '\0'; i++) {
        const char c = p[i];
        if (quote) {
            quote = c == quote ? 0 : quote;
        } else if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '(') {
            depth++;
        } else if (c == ')' && --depth == 0) {
            return i + 1;
        }
    }
    return 0;
}

/* Substitutions nest - $(echo $(uptime)) - but not deeply: each level is a
 * whole command line on the stack. */
#define SUBST_DEPTH 2
#define SUBST_SIZE  4096

static NYSH_STATE char subst_buf[SUBST_DEPTH][SUBST_SIZE];
static NYSH_STATE int  subst_depth;
static NYSH_STATE int  expand_failed; /* set by tokenize(): the command must not run */

static int tokenize(const char *cmd, char **argv, char *scratch, size_t cap);

/* $(( inner )) into text: its length, or -1 after saying what was wrong. As
 * in sh, the expression is expanded first - $N and $( ) in it become what
 * they stand for - and then evaluated. Not inlined, so these buffers are on
 * the stack only while there is arithmetic to do (see run_alias()). */
__attribute__((noinline)) static int arith_expand(const char *inner, char *text, size_t cap)
{
    static int arith_depth;
    if (arith_depth == 4) {
        term_puts(C_RED "nysh: $(( )) nested too deep" C_RESET "\n");
        return -1;
    }
    char  expanded[NYSH_LINE_MAX];
    char *words[NYSH_ARGV_MAX + 1];
    arith_depth++;
    const int nw = tokenize(inner, words, expanded, sizeof(expanded));
    arith_depth--;
    if (expand_failed) {
        return -1;
    }
    char   expr[NYSH_LINE_MAX];
    size_t el = 0;
    expr[0]   = '\0';
    for (int i = 0; i < nw && el + 1 < sizeof(expr); i++) {
        el += (size_t)ksnprintf(expr + el, sizeof(expr) - el, "%s%s", i > 0 ? " " : "", words[i]);
    }
    int64_t     v;
    const char *err = nysh_arith(expr, &v);
    if (err != NULL) {
        term_printf(C_RED "nysh: $((%s)): %s" C_RESET "\n", inner, err);
        return -1;
    }
    return ksnprintf(text, cap, "%ld", v);
}

/* Appends what the substitution at p (len bytes) expands to. */
static void substitute(const char *p, int len, char *scratch, size_t *o, size_t cap)
{
    const int arith = len >= 5 && p[2] == '(' && p[len - 2] == ')';
    char      inner[NYSH_LINE_MAX];
    const int skip = arith ? 3 : 2;
    int       n    = len - skip - (arith ? 2 : 1);
    n              = n < 0 ? 0 : n < (int)sizeof(inner) - 1 ? n : (int)sizeof(inner) - 1;
    memcpy(inner, p + skip, (size_t)n);
    inner[n] = '\0';

    static char text[SUBST_SIZE];
    int         tl = 0;
    if (arith) {
        tl = arith_expand(inner, text, sizeof(text));
        if (tl < 0) {
            expand_failed = 1;
            return;
        }
    } else {
        if (subst_depth == SUBST_DEPTH) {
            term_puts(C_RED "nysh: $( ) nested too deep" C_RESET "\n");
            expand_failed = 1;
            return;
        }
        char *buf = subst_buf[subst_depth++];
        term_capture_begin(buf, SUBST_SIZE);
        const int    st  = nysh_exec(inner);
        const size_t got = term_capture_end(NULL);
        subst_depth--;
        nysh.last_status = st;

        /* What the command printed, as text: colours off, lines joined by
         * spaces, the trailing newline gone - as sh does. Into text[] only
         * now, after the inner command, which may itself have used it. */
        size_t      pos = 0;
        const char *line;
        int         ln;
        while ((ln = text_next_line(buf, got, &pos, &line)) >= 0 && tl < (int)sizeof(text) - 2) {
            if (tl > 0) {
                text[tl++] = ' ';
            }
            tl += text_strip(line, ln, text + tl, (int)sizeof(text) - tl, NULL);
        }
        while (tl > 0 && (text[tl - 1] == ' ' || text[tl - 1] == '\t')) {
            tl--;
        }
    }
    for (int i = 0; i < tl && *o + 1 < cap; i++) {
        scratch[(*o)++] = text[i];
    }
}

/* Splits `cmd` into words in place: whitespace separates, quotes group and are
 * removed, $NAME is replaced by its value, $( ) by a command's output and
 * $(( )) by a number. Expanded text goes into `scratch`, which must outlive
 * argv. */
static int tokenize(const char *cmd, char **argv, char *scratch, size_t cap)
{
    int    argc = 0;
    size_t o    = 0;
    const char *p = cmd;

    while (*p != '\0' && argc < NYSH_ARGV_MAX) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        argv[argc++] = scratch + o;

        /* ~ at the start of a word is the home directory. */
        if (*p == '~' && (p[1] == '/' || p[1] == ' ' || p[1] == '\t' || p[1] == '\0')) {
            for (const char *h = NYSH_HOME; *h != '\0' && o + 1 < cap; h++) {
                scratch[o++] = *h;
            }
            p++;
        }

        char quote = 0;
        while (*p != '\0' && (quote || (*p != ' ' && *p != '\t'))) {
            if (quote == 0 && (*p == '\'' || *p == '"')) {
                quote = *p++;
                continue;
            }
            if (*p == quote) {
                quote = 0;
                p++;
                continue;
            }
            if (*p == '$' && p[1] == '(' && quote != '\'') {
                const int sl = nysh_subst_len(p, NYSH_LINE_MAX);
                if (sl > 0) {
                    substitute(p, sl, scratch, &o, cap);
                    p += sl;
                    continue;
                }
            }
            if (*p == '$' && quote != '\'' && (p[1] == '?' || (p[1] >= 'A' && p[1] <= 'Z') ||
                                                (p[1] >= 'a' && p[1] <= 'z') || p[1] == '_')) {
                char name[NAME_MAX];
                int  n = 0;
                p++;
                if (*p == '?') {
                    name[n++] = *p++;
                } else {
                    while (n < NAME_MAX - 1 && ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                                                (*p >= '0' && *p <= '9') || *p == '_')) {
                        name[n++] = *p++;
                    }
                }
                name[n] = '\0';
                char value[VALUE_MAX];
                if (var_get(name, value, sizeof(value))) {
                    for (const char *v = value; *v != '\0' && o + 1 < cap; v++) {
                        scratch[o++] = *v;
                    }
                }
                continue;
            }
            if (o + 1 < cap) {
                scratch[o++] = *p;
            }
            p++;
        }
        if (o + 1 < cap) {
            scratch[o++] = '\0';
        }
    }
    return argc;
}

static void suggest_correction(const char *word)
{
    const char *best  = NULL;
    int         bestd = 3;
    for (int i = 0; i < nysh_command_count(); i++) {
        const int d = ui_distance(word, nysh_command_at(i)->name);
        if (d < bestd) {
            bestd = d;
            best  = nysh_command_at(i)->name;
        }
    }
    if (best != NULL) {
        term_printf(C_GREY "  did you mean " C_RESET C_BOLD C_GREEN "%s" C_RESET C_GREY "?" C_RESET "\n",
                    best);
    }
}

static int run_simple(const char *cmd, int depth);

/* The alias's text with the arguments after it, run again. A function of
 * its own, and not inlined, so its line buffer is on the stack only when an
 * alias is being expanded: a compiler reserves room for every local of a
 * function on entry, and run_simple() is entered once per level of every
 * nested command - time, repeat, $( ), watch. */
__attribute__((noinline)) static int run_alias(const char *expansion, int argc, char **argv, int depth)
{
    char   line[NYSH_LINE_MAX];
    size_t n = (size_t)ksnprintf(line, sizeof(line), "%s", expansion);
    for (int i = 1; i < argc && n + 1 < sizeof(line); i++) {
        n += (size_t)ksnprintf(line + n, sizeof(line) - n, " '%s'", argv[i]);
    }
    return run_simple(line, depth + 1);
}

static int run_simple(const char *cmd, int depth)
{
    char  scratch[NYSH_LINE_MAX * 2];
    char *argv[NYSH_ARGV_MAX + 1];
    expand_failed = 0;
    int   argc    = tokenize(cmd, argv, scratch, sizeof(scratch));

    if (expand_failed) {
        return 1;
    }
    if (interrupt_seen) {
        return NYSH_INTERRUPTED; /* Ctrl+C during a $( ) */
    }
    if (argc == 0) {
        return nysh.last_status;
    }

    /* Aliases expand the first word, once per level, at most four levels
     * deep - enough for an alias of an alias, and a stop for a loop. */
    const char *expansion = alias_lookup(argv[0]);
    if (expansion != NULL && depth < 4) {
        return run_alias(expansion, argc, argv, depth);
    }

    const command_t *c = nysh_command_find(argv[0]);
    if (c == NULL) {
        /* A program: a name along $PATH, or a path to one. */
        char prog[VFS_PATH_MAX];
        if (strchr(argv[0], '/') != NULL) {
            if (vfs_absolute(argv[0], nysh_cwd(), prog, sizeof(prog)) != VFS_OK) {
                prog[0] = '\0';
            }
        } else if (!proc_find_program(argv[0], prog, sizeof(prog))) {
            prog[0] = '\0';
        }
        if (prog[0] != '\0' && proc_is_program(prog)) {
            char    err[128];
            proc_t *p = proc_spawn(prog, argc, argv, nysh_cwd(), err, sizeof(err));
            if (p == NULL) {
                term_printf(C_RED "nysh: %s: %s" C_RESET "\n", argv[0], err);
                return 126;
            }
            return proc_wait(p);
        }
        term_printf(C_RED "nysh: command not found: " C_BOLD "%s" C_RESET "\n", argv[0]);
        if (plugin_enabled(PLUGIN_CORRECT)) {
            suggest_correction(argv[0]);
        }
        return 127;
    }
    if ((c->flags & CMD_FULLSCREEN) && term_capturing()) {
        /* In a $( ), or under watch: it would take over a screen no one
         * can see, and wait there for keys. */
        term_printf(C_RED "nysh: " C_BOLD "%s" C_NOBOLD " is full-screen; it cannot run where its output"
                    " is captured" C_RESET "\n", argv[0]);
        return 1;
    }
    argv[argc] = NULL;
    return c->fn(argc, argv);
}

/* -- pipes ------------------------------------------------------------------------ */

#define PIPE_SIZE   (64 * 1024)
#define PIPE_STAGES 8

NYSH_STATE nysh_input_t nysh_stdin;

/* Two buffers, used in turn: a stage reads one while writing the other. */
static NYSH_STATE char pipe_buf[2][PIPE_SIZE];
static NYSH_STATE int  pipe_running;

/* The first word of a stage, for checking it before anything runs. */
static void first_word(const char *s, char *out, size_t cap)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    size_t n = 0;
    while (*s != '\0' && *s != ' ' && *s != '\t' && n + 1 < cap) {
        out[n++] = *s++;
    }
    out[n] = '\0';
}

/* Takes "> file", ">> file" and "< file" out of a stage - outside quotes
 * and $( ) - into out/in, blanking them in place. 0, or -1 for a
 * redirection with no file after it. A ~ at the start of the file name is
 * the home directory. */
static int take_redirects(char *stage, char *out, size_t out_cap, int *append, char *in, size_t in_cap)
{
    char quote = 0;
    for (char *p = stage; *p != '\0'; p++) {
        int sl;
        if (quote) {
            quote = *p == quote ? 0 : quote;
            continue;
        }
        if (*p == '\'' || *p == '"') {
            quote = *p;
            continue;
        }
        if ((sl = nysh_subst_len(p, NYSH_LINE_MAX)) > 0) {
            p += sl - 1;
            continue;
        }
        if (*p != '>' && *p != '<') {
            continue;
        }
        char  *start  = p;
        char  *target = *p == '>' ? out : in;
        size_t cap    = *p == '>' ? out_cap : in_cap;
        if (*p == '>') {
            *append = p[1] == '>';
            p += *append ? 2 : 1;
        } else {
            p++;
        }
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        size_t n = 0;
        if (*p == '~' && (p[1] == '/' || p[1] == ' ' || p[1] == '\0')) {
            n = (size_t)ksnprintf(target, cap, "%s", NYSH_HOME);
            p++;
        }
        char q = 0;
        while (*p != '\0' && (q || (*p != ' ' && *p != '\t' && *p != '>' && *p != '<'))) {
            if (!q && (*p == '\'' || *p == '"')) {
                q = *p++;
                continue;
            }
            if (q && *p == q) {
                q = 0;
                p++;
                continue;
            }
            if (n + 1 < cap) {
                target[n++] = *p;
            }
            p++;
        }
        target[n] = '\0';
        if (n == 0) {
            return -1;
        }
        for (char *c = start; c < p; c++) {
            *c = ' ';
        }
        p--; /* the loop's p++ */
    }
    return 0;
}

/* Writes what a command printed to a file, as text: the colours a terminal
 * would show are escape sequences a file should not keep. */
static void write_redirect(const char *path, const char *data, size_t len, int append)
{
    char *text = kmalloc(len + 1);
    if (text == NULL) {
        term_puts(C_RED "nysh: out of memory for the redirection" C_RESET "\n");
        return;
    }
    size_t      o   = 0;
    size_t      pos = 0;
    const char *line;
    int         n;
    while ((n = text_next_line(data, len, &pos, &line)) >= 0) {
        o += (size_t)text_strip(line, n, text + o, (int)(len + 1 - o), NULL);
        if (o < len) {
            text[o++] = '\n';
        }
    }
    const int r = vfs_write_file(path, nysh_cwd_node(), text, o, append);
    if (r != VFS_OK) {
        term_printf(C_RED "nysh: %s: %s" C_RESET "\n", path, vfs_strerror(r));
    }
    kfree(text);
}

/* Whether word is a program - a name along $PATH, or a path to one - and where. */
static int program_path(const char *word, char *out, size_t cap)
{
    char prog[VFS_PATH_MAX];
    if (strchr(word, '/') != NULL) {
        if (vfs_absolute(word, nysh_cwd(), prog, sizeof(prog)) != VFS_OK) {
            return 0;
        }
    } else if (!proc_find_program(word, prog, sizeof(prog))) {
        return 0;
    }
    if (!proc_is_program(prog)) {
        return 0;
    }
    if (out != NULL) {
        ksnprintf(out, cap, "%s", prog);
    }
    return 1;
}

/* a | b | c. Every stage but the last has its output captured, and the next
 * reads it as nysh_stdin; the status is the last stage's, as in sh. There is
 * no stderr, so the stages are checked first: an unknown command, or one
 * that takes over the screen, is reported rather than piped into silence.
 * "< file" feeds the first stage a file, and "> file" or ">> file" sends
 * the last one's output to one. */
static int run_pipeline(char *cmd)
{
    /* Split in place: cmd is run_sequence()'s own copy of this part of the
     * line, and a second copy here would be another 512 bytes on a stack
     * that every nested command adds to. */
    char *stages[PIPE_STAGES];
    int   n = 0;

    stages[n++] = cmd;
    char quote  = 0;
    for (char *p = cmd; *p != '\0'; p++) {
        int sl;
        if (quote) {
            quote = *p == quote ? 0 : quote;
        } else if (*p == '\'' || *p == '"') {
            quote = *p;
        } else if ((sl = nysh_subst_len(p, NYSH_LINE_MAX)) > 0) {
            p += sl - 1;
        } else if (*p == '|') {
            if (n == PIPE_STAGES) {
                term_printf(C_RED "nysh: at most %d commands in a pipe" C_RESET "\n", PIPE_STAGES);
                return 1;
            }
            *p          = '\0';
            stages[n++] = p + 1;
        }
    }
    /* Redirections are looked for only if a > or < is there at all: the
     * paths live in static buffers - a whole path on the stack of every
     * nested command would be too much - and a nested command that has
     * none must not clear the ones of the command it runs inside, as in
     * `time help > f`. Static is safe because a pipe or redirection inside
     * one is refused below. */
    static char out_path[VFS_PATH_MAX], in_path[VFS_PATH_MAX];
    int         maybe = 0;
    for (int i = 0; i < n; i++) {
        maybe |= strchr(stages[i], '>') != NULL || strchr(stages[i], '<') != NULL;
    }
    int append = 0;
    if (maybe) {
        if (pipe_running) {
            term_puts(C_RED "nysh: a redirection cannot run inside a pipe" C_RESET "\n");
            return 1;
        }
        out_path[0] = in_path[0] = '\0';
        for (int i = 0; i < n; i++) {
            const int had_in = in_path[0] != '\0';
            if (take_redirects(stages[i], out_path, sizeof(out_path), &append, in_path, sizeof(in_path)) < 0) {
                term_puts(C_RED "nysh: a redirection needs a file name after it" C_RESET "\n");
                return 2;
            }
            if ((out_path[0] != '\0' && i + 1 < n) || (in_path[0] != '\0' && i > 0 && !had_in)) {
                term_puts(C_RED "nysh: < belongs before a pipe's first command, > after its last" C_RESET "\n");
                return 2;
            }
        }
    }
    /* Locals from here on: the static buffers may hold a previous line's. */
    const char *out_file   = maybe && out_path[0] != '\0' ? out_path : NULL;
    const char *in_file    = maybe && in_path[0] != '\0' ? in_path : NULL;
    const int   redirected = out_file != NULL || in_file != NULL;

    if (n == 1 && !redirected) {
        return run_simple(cmd, 0);
    }
    if (pipe_running) {
        /* From a stage of a pipe, as in  ps | time 'help | wc': the buffers
         * are in use. */
        term_puts(C_RED "nysh: a pipe cannot run inside another pipe" C_RESET "\n");
        return 1;
    }

    for (int i = 0; i < n; i++) {
        char word[64];
        first_word(stages[i], word, sizeof(word));
        if (word[0] == '\0') {
            term_puts(C_RED "nysh: a pipe needs a command on each side" C_RESET "\n");
            return 2;
        }
        if (alias_lookup(word) != NULL) {
            continue;
        }
        const command_t *c = nysh_command_find(word);
        if (c == NULL && program_path(word, NULL, 0)) {
            continue; /* a program: its output is captured, the text before it is its fd 0 */
        }
        if (c == NULL) {
            return run_simple(stages[i], 0); /* reports it, with did-you-mean */
        }
        if ((c->flags & CMD_FULLSCREEN) && (i + 1 < n || out_file != NULL)) {
            term_printf(C_RED "nysh: " C_BOLD "%s" C_NOBOLD " is full-screen; its output cannot be piped"
                        C_RESET "\n", word);
            return 1;
        }
    }

    int          status = 0;
    nysh_input_t in     = { 0 };
    char        *file_in = NULL;
    if (in_file != NULL) {
        uint64_t  len;
        const int r = vfs_read_file(in_file, nysh_cwd_node(), &file_in, &len);
        if (r != VFS_OK) {
            term_printf(C_RED "nysh: %s: %s" C_RESET "\n", in_file, vfs_strerror(r));
            return 1;
        }
        in = (nysh_input_t){ .data = file_in, .len = (size_t)len, .truncated = 0 };
    }

    pipe_running = 1;
    for (int i = 0; i < n && !interrupt_seen; i++) {
        nysh_stdin = in;
        if (i + 1 < n || out_file != NULL) {
            /* A stage's output into the buffer the next one does not read
             * from: the last stage of a redirected pipe too, whose output
             * then goes to the file. */
            char *out = pipe_buf[i % 2];
            int   truncated;
            term_capture_begin(out, PIPE_SIZE);
            status = run_simple(stages[i], 0);
            const size_t len = term_capture_end(&truncated);
            in = (nysh_input_t){ .data = out, .len = len, .truncated = truncated | in.truncated };
        } else {
            status = run_simple(stages[i], 0);
        }
    }
    nysh_stdin   = (nysh_input_t){ 0 };
    pipe_running = 0;
    if (out_file != NULL && !interrupt_seen) {
        write_redirect(out_file, in.data, in.len, append);
    }
    if (file_in != NULL) {
        kfree(file_in);
    }
    if (in.truncated) {
        term_printf(C_YELLOW "nysh: the pipe held only the first %d KiB" C_RESET "\n", PIPE_SIZE / 1024);
    }
    return status;
}

/* Runs a line of commands joined by ; && ||, outside quotes. */
static int run_sequence(const char *line)
{
    char cmd[NYSH_LINE_MAX];
    int  status = nysh.last_status;
    int  skip   = 0; /* set when && or || decided the next command must not run */
    const char *p = line;

    while (*p != '\0') {
        size_t n     = 0;
        char   quote = 0;
        int    op    = 0; /* 0 end, ';', '&', '|' */
        while (*p != '\0') {
            int sl;
            if (quote) {
                if (*p == quote) {
                    quote = 0;
                }
            } else if (*p == '\'' || *p == '"') {
                quote = *p;
            } else if ((sl = nysh_subst_len(p, NYSH_LINE_MAX)) > 0) {
                for (int k = 0; k < sl; k++) {
                    if (n + 1 < sizeof(cmd)) {
                        cmd[n++] = *p;
                    }
                    p++;
                }
                continue;
            } else if (*p == ';') {
                op = ';';
                p++;
                break;
            } else if ((p[0] == '&' && p[1] == '&') || (p[0] == '|' && p[1] == '|')) {
                op = p[0];
                p += 2;
                break;
            } else if (*p == '#' && (n == 0 || cmd[n - 1] == ' ')) {
                while (*p != '\0') {
                    p++; /* a comment runs to the end of the line */
                }
                break;
            }
            if (n + 1 < sizeof(cmd)) {
                cmd[n++] = *p;
            }
            p++;
        }
        cmd[n] = '\0';

        if (!skip) {
            status           = run_pipeline(cmd);
            nysh.last_status = status;
        }
        skip = (op == '&' && status != 0) || (op == '|' && status == 0);
        if (op == 0 || interrupt_seen) {
            break; /* Ctrl+C ends the whole line, as in sh */
        }
    }
    return status;
}

/* !! is the last command, !n command number n, !word the latest starting
 * with word. Returns 0 if a reference could not be resolved. */
static int expand_history(const char *in, char *out, size_t cap, int *changed)
{
    size_t o = 0;
    *changed = 0;
    for (const char *p = in; *p != '\0';) {
        if (p[0] == '!' && p[1] != '\0' && p[1] != ' ' && p[1] != '=') {
            const char *ref = NULL;
            const char *q   = p + 1;
            if (*q == '!') {
                ref = history_get(1);
                q++;
            } else if (*q >= '0' && *q <= '9') {
                uint64_t n = 0;
                while (*q >= '0' && *q <= '9') {
                    n = n * 10 + (uint64_t)(*q++ - '0');
                }
                ref = history_by_number(n);
            } else {
                const char *start = q;
                while (*q != '\0' && *q != ' ') {
                    q++;
                }
                for (int b = 1; b <= history_count() && ref == NULL; b++) {
                    if (strncmp(history_get(b), start, (size_t)(q - start)) == 0) {
                        ref = history_get(b);
                    }
                }
            }
            if (ref == NULL) {
                return 0;
            }
            for (const char *r = ref; *r != '\0' && o + 1 < cap; r++) {
                out[o++] = *r;
            }
            *changed = 1;
            p = q;
            continue;
        }
        if (o + 1 < cap) {
            out[o++] = *p;
        }
        p++;
    }
    out[o] = '\0';
    return 1;
}

#define NOTIFY_NS (5 * 1000000000ULL)

static int last_was_fullscreen(const char *line)
{
    char word[64];
    first_word(line, word, sizeof(word));
    const command_t *c = nysh_command_find(word);
    return c != NULL && (c->flags & CMD_FULLSCREEN);
}

/* How deep commands may run commands: time repeat 3 'echo $(help | wc)' is
 * three. Each level is a whole line's worth of buffers on the shell's 16 KiB
 * stack - about 2.3 KiB - and that case peaks at 11.9 KiB; without a limit,
 * time time time ... would run off the end. */
#define EXEC_DEPTH 3

static int exec_line(const char *line);

int nysh_exec(const char *line)
{
    static int depth;
    if (depth == EXEC_DEPTH) {
        term_printf(C_RED "nysh: commands nested more than %d deep" C_RESET "\n", EXEC_DEPTH);
        return 1;
    }
    depth++;
    const int st = exec_line(line);
    depth--;
    return st;
}

static int exec_line(const char *line)
{
    /* A pipe inside a pipe - watch 'ps | grep shell' - would capture into
     * the buffer the outer one is reading from: the inner line runs with
     * the outer stdin set aside. */
    const nysh_input_t saved = nysh_stdin;
    const int          st    = run_sequence(line);
    nysh_stdin               = saved;
    return st;
}

int nysh_run_line(const char *line)
{
    char expanded[NYSH_LINE_MAX];
    int  changed;

    if (!expand_history(line, expanded, sizeof(expanded), &changed)) {
        term_puts(C_RED "nysh: event not found" C_RESET "\n");
        nysh.last_status = 1;
        return 1;
    }
    if (changed) {
        term_printf(C_GREY "%s" C_RESET "\n", expanded);
    }

    /* OSC 133 marks the output and its exit status for anything watching the
     * serial line - tools/check.py uses them to find each command's output.
     * The terminal itself ignores them. */
    term_puts("\x1b]133;C\x07");

    nysh_interrupt_clear();
    const uint64_t t0     = rdtsc();
    const int      status = run_sequence(expanded);
    nysh.last_duration_ns = timer_cycles_to_ns(rdtsc() - t0);
    nysh.commands_run++;

    /* A command that took a while says so when it ends, in the status bar -
     * oh-my-zsh's bgnotify - for whoever looked away. Full-screen programs
     * ran for as long as they were looked at, so they do not count. */
    if (nysh.last_duration_ns >= NOTIFY_NS && !last_was_fullscreen(expanded)) {
        char took[24], msg[80], word[24];
        ui_duration(took, sizeof(took), nysh.last_duration_ns);
        first_word(expanded, word, sizeof(word));
        ksnprintf(msg, sizeof(msg), "%s %s finished in %s", status == 0 ? G_CHECK : G_CROSS, word, took);
        nysh_toast(msg);
    }

    term_printf("\x1b]133;D;%d\x07", status);
    term_flush();
    return status;
}

/* -- start-up --------------------------------------------------------------------- */

static void default_aliases(void)
{
    /* The oh-my-zsh habit of short names for common things - but not c,
     * which is the C shell (/bin/c); cls clears. */
    alias_set("h", "history");
    alias_set("ll", "ps");
    alias_set("la", "ps");
    alias_set("neofetch", "fetch");
    alias_set("htop", "top");
    alias_set("cls", "clear");
    alias_set("please", "echo you are already root");
}

/* The logo, as pixels: "NYRF" in a 5x5 face. ui_pixels() draws it two pixel
 * rows per text row with half blocks, coloured down a gradient. */
const char *const nysh_logo[] = {
    "#...#.#...#.####..#####",
    "##..#.#...#.#...#.#....",
    "##..#..#.#..#...#.#....",
    "#.#.#...#...####..####.",
    "#..##...#...#.#...#....",
    "#..##...#...#..#..#....",
    "#...#...#...#...#.#....",
};
const int nysh_logo_rows = 7;

static void banner(void)
{
    const theme_t *t = term_theme();
    char           lines[3][160];

    const timer_info_t *ci = timer_info();
    ksnprintf(lines[0], sizeof(lines[0]), C_BOLD "nyrf OS" C_RESET C_GREY "  POC 2 " G_MIDDOT " x86_64 " G_MIDDOT
              " nysh " NYSH_VERSION C_RESET);
    ksnprintf(lines[1], sizeof(lines[1]), C_GREY "%s " G_RIGHTARROW " TSC %lu MHz " G_MIDDOT
              " %d Hz " G_MIDDOT " %d priorities" C_RESET,
              ci->source, ci->tsc_hz / 1000000, TIMER_HZ, SCHED_PRIORITIES);
    ksnprintf(lines[2], sizeof(lines[2]), C_GREY "oh-my-nysh: theme " C_RESET C_CYAN "%s" C_RESET C_GREY
              ", prompt " C_RESET C_CYAN "%s" C_RESET, t->name, prompt_themes[nysh_prompt_theme].name);
    const char *side[3] = { lines[0], lines[1], lines[2] };

    term_puts("\n");
    ui_pixels(nysh_logo, nysh_logo_rows, 1, t->ansi[ANSI_CYAN], t->ansi[ANSI_MAGENTA], 2, side, 3);
    term_puts("\n  " C_GREY "Try " C_RESET C_BOLD "help" C_RESET C_GREY ", " C_RESET C_BOLD "fetch"
              C_RESET C_GREY ", " C_RESET C_BOLD "top" C_RESET C_GREY ", " C_RESET C_BOLD "theme"
              C_RESET C_GREY " or " C_RESET C_BOLD "bench" C_RESET C_GREY
              ". Tab completes; " G_UP " searches history." C_RESET "\n\n");
}

void shell_main(void *arg)
{
    nysh_instance_t *me = arg != NULL ? arg : &primary_shell;
    sched_tls[SCHED_TLS_SHELL] = me;
    if (me->term != NULL) {
        term_bind(me->term);
    }
    if (me->queue != NULL) {
        input_bind_queue(me->queue);
    }
    nysh_lock();

    default_aliases();
    status_last_ticks = timer_ticks();
    status_last_idle  = sched_idle_ticks();

    /* Start where a shell starts: at home, with the system's settings and
     * then the user's - /etc/nyshrc and ~/.nyshrc, the way zsh reads its
     * own - and last session's history, so the arrow keys remember. */
    nysh_chdir(NYSH_HOME);
    nysh_source("/etc/nyshrc");
    nysh_source(NYSH_HOME "/.nyshrc");
    history_load();
    if (me->dir[0] != '\0') {
        nysh_chdir(me->dir);
    }

    term_puts("\x1b]0;shell\x07");
    if (!me->quiet) {
        banner();
    }
    nysh_status_update();
    next_status_tick = timer_ticks() + timer_ms_to_ticks(STATUS_MS);
    next_blink_tick  = timer_ticks() + timer_ms_to_ticks(BLINK_MS);

    if (me == &primary_shell) {
        serial_printf("[shell] ready %u ms after power-on (by the TSC)\n",
                      timer_cycles_to_ns(rdtsc()) / 1000000);
    }

    char line[NYSH_LINE_MAX];
    while (!me->closing) {
        /* The window's title: where this shell is. */
        char where[VFS_PATH_MAX], title[VFS_PATH_MAX + 24];
        nysh_display_path(nysh_cwd(), where, sizeof(where));
        const int tl = ksnprintf(title, sizeof(title), "\x1b]0;root@nyrf: %s\x07", where);
        term_write_local(title, (size_t)tl);

        const int n = editor_read(line, sizeof(line));
        if (me->closing) {
            break;
        }
        if (n < 0) {
            nysh.last_status = 130; /* Ctrl+C, as a shell reports it */
            continue;
        }
        if (n == 0) {
            continue;
        }
        const int status = nysh_run_line(line);
        history_add(line, status);
        history_save(line);
    }

    /* The window is gone: nothing more is drawn, the region is no one's,
     * and what was made for this shell is given back. */
    term_set_damage(NULL, NULL);
    if (loaded == me) {
        loaded = NULL;
    }
    nysh_unlock();
    if (me->on_exit != NULL) {
        me->on_exit(me->exit_ctx);
    }
    kfree(me->image);
    if (me != &primary_shell) {
        kfree(me);
    }
    sched_exit();
}

int nysh_spawn(term_t *t, input_queue_t *q, void (*on_exit)(void *ctx), void *ctx)
{
    return nysh_spawn_in(t, q, NULL, 0, on_exit, ctx);
}

int nysh_spawn_in(term_t *t, input_queue_t *q, const char *dir, int quiet, void (*on_exit)(void *ctx), void *ctx)
{
    nysh_instance_t *i = kzalloc(sizeof(*i));
    if (i == NULL) {
        return -1;
    }
    if (dir != NULL) {
        ksnprintf(i->dir, sizeof(i->dir), "%s", dir);
    }
    i->quiet    = quiet;
    i->term     = t;
    i->queue    = q;
    i->on_exit  = on_exit;
    i->exit_ctx = ctx;
    const int id = sched_create("shell", shell_main, i, SCHED_PRIO_SHELL);
    if (id < 0) {
        kfree(i);
    }
    return id;
}
