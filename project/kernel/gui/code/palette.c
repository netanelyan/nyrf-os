/* The quick input: the command palette, Quick Open, Go to Line and to
 * Symbol, and every list Code asks something from.
 *
 * It is a Facet card that drops from the chips row of the editors in front,
 * at their left, where the eye already is - not a box in the middle of the
 * top. Its rows are 28 pixels; a command's category is a column of its own
 * at the left, named once at the head of each run of the same category,
 * so the list reads in sections; its keys are plain text at the right.
 *
 * What is typed is matched against each item fuzzily: its
 * letters in order, anywhere, scored higher where they run together and
 * where they start words ("ofi" finds Open FIle, and "app_c" app_code.c),
 * and the letters that matched are drawn bold in the list. A first
 * character switches what is listed: > commands, : a line, @ the symbols
 * of the file, # the symbols of every file indexed; anything else files.
 *
 * The commands are here too, one table: an id, a title as the palette
 * shows it, the keys that do it, and the function - so the palette, the
 * menus and the keyboard shortcuts list all read from one place. Commands
 * used recently come first. */

#include "code.h"

#include <kernel/input.h>
#include <kernel/nysh.h>

#define ROWS_MAX 12
#define ROW_H    28
#define QW_MAX   640
#define CAT_W    84 /* the column of commands' categories */

typedef struct {
    const char *id, *title, *keys;
    void (*fn)(void);
} ccmd_t;

/* -- commands ------------------------------------------------------------------------------- */

static void vc(int c)
{
    view_command(code_view(), c);
}

#define VC(name, c) \
    static void name(void) { vc(c); }
VC(c_undo, VC_UNDO)
VC(c_redo, VC_REDO)
VC(c_select_all, VC_SELECT_ALL)
VC(c_copy, VC_COPY)
VC(c_cut, VC_CUT)
VC(c_paste, VC_PASTE)
VC(c_delete_line, VC_DELETE_LINE)
VC(c_move_up, VC_MOVE_UP)
VC(c_move_down, VC_MOVE_DOWN)
VC(c_copy_up, VC_COPY_UP)
VC(c_copy_down, VC_COPY_DOWN)
VC(c_insert_below, VC_INSERT_BELOW)
VC(c_insert_above, VC_INSERT_ABOVE)
VC(c_comment, VC_COMMENT)
VC(c_block_comment, VC_BLOCK_COMMENT)
VC(c_indent, VC_INDENT)
VC(c_outdent, VC_OUTDENT)
VC(c_add_next, VC_ADD_NEXT)
VC(c_add_all, VC_ADD_ALL)
VC(c_cursor_up, VC_CURSOR_UP)
VC(c_cursor_down, VC_CURSOR_DOWN)
VC(c_fold, VC_FOLD)
VC(c_unfold, VC_UNFOLD)
VC(c_fold_all, VC_FOLD_ALL)
VC(c_unfold_all, VC_UNFOLD_ALL)
VC(c_bracket, VC_JUMP_BRACKET)
VC(c_expand_line, VC_EXPAND_LINE)
VC(c_trim, VC_TRIM)
VC(c_upper, VC_UPPER)
VC(c_lower, VC_LOWER)
VC(c_sort, VC_SORT)
VC(c_join, VC_JOIN)
VC(c_cursors_ends, VC_CURSORS_AT_ENDS)

static void c_palette(void) { quick_open(QUICK_CMDS, ""); }
static void c_quick_open(void) { quick_open(QUICK_FILES, ""); }
static void c_goto_line(void) { quick_open(QUICK_LINE, ":"); }
static void c_goto_symbol(void) { quick_open(QUICK_SYMBOL, "@"); }
static void c_wsymbols(void) { quick_open(QUICK_WSYMBOL, "#"); }
static void c_find(void) { find_open(0); }
static void c_replace(void) { find_open(1); }
static void c_new(void) { code_cmd_new(); }
static void c_save(void) { code_cmd_save(); }
static void c_save_as(void) { code_cmd_save_as(); }
static void c_save_all(void) { code_cmd_save_all(); }
static void c_close(void) { code_cmd_close(); }
static void c_close_all(void) { code_cmd_close_all(); }
static void c_split(void) { code_cmd_split(); }
static void c_zoom_in(void) { code_cmd_zoom(1); }
static void c_zoom_out(void) { code_cmd_zoom(-1); }
static void c_zoom_reset(void) { code_cmd_zoom(0); }
static void c_toggle_side(void) { code_cmd_toggle_side(); }
static void c_toggle_panel(void) { code_cmd_toggle_panel(); }
static void c_max_panel(void) { code_cmd_maximize_panel(); }
static void c_explorer(void) { C->side = SIDE_EXPLORER, C->side_open = 1; code_focus(F_SIDEBAR); }
static void c_search(void) { search_focus(NULL); }
static void c_run_view(void) { C->side = SIDE_RUN, C->side_open = 1; }
static void c_problems(void) { panel_show(PANEL_PROBLEMS); }
static void c_output(void) { panel_show(PANEL_OUTPUT); }
static void c_terminal(void) { panel_show(PANEL_TERMINAL); }
static void c_new_terminal(void) { terminal_new(); }
static void c_settings(void) { settings_open(); }
static void c_settings_file(void) { settings_write(); code_open_file(CODE_SETTINGS, -1, -1, 0); }
static void c_definition(void) { view_t *v = code_view(); if (v) intel_definition(v, v->sel[v->primary].h, 0); }
static void c_peek(void) { view_t *v = code_view(); if (v) intel_definition(v, v->sel[v->primary].h, 1); }
static void c_references(void) { view_t *v = code_view(); if (v) intel_references(v); }
static void c_rename(void) { view_t *v = code_view(); if (v) intel_rename(v); }
static void c_suggest(void) { view_t *v = code_view(); if (v) intel_trigger(v, 1); }
static void c_signature(void) { view_t *v = code_view(); if (v) intel_trigger(v, 2); }
static void c_next_problem(void) { diag_goto_next(0); }
static void c_prev_problem(void) { diag_goto_next(1); }
static void c_inline_edit(void) { view_t *v = code_view(); if (v) ai_inline_open(v); }
static void c_chat(void) { chat_show(1); }
static void c_explain(void) { ai_command("explain"); }
static void c_fix(void) { ai_command("fix"); }
static void c_comments(void) { ai_command("comments"); }
static void c_tests(void) { ai_command("tests"); }
static void c_summary(void) { ai_command("summary"); }
static void c_new_chat(void) { ai_command("newchat"); }
static void c_sign_in(void) { ai_command("signin"); }

static void c_toggle_wrap(void)
{
    S.wrap = !S.wrap;
    settings_write();
    code_settings_changed();
}

static void c_toggle_minimap(void)
{
    S.minimap = !S.minimap;
    settings_write();
    code_settings_changed();
}

static void c_toggle_whitespace(void)
{
    S.whitespace = S.whitespace == 2 ? 1 : 2;
    settings_write();
    code_settings_changed();
}

static void c_toggle_completions(void)
{
    S.ai_complete = !S.ai_complete;
    settings_write();
    code_toast(SEV_INFO, "Claude's inline completions are %s", S.ai_complete ? "on" : "off");
}

static void c_revert(void)
{
    doc_t *d = code_doc();
    if (d != NULL && d->path[0] != '\0') {
        doc_reload(d);
    }
}

static void c_open_folder(void)
{
    quick_open(QUICK_FOLDER, C->folder[0] != '\0' ? C->folder : NYSH_HOME);
}

static void opened_file(int a, int b, const char *text)
{
    (void)a, (void)b;
    if (text != NULL && text[0] != '\0') {
        code_open_file(text, -1, -1, 0);
    }
}

static void c_open_file(void)
{
    char initial[VFS_PATH_MAX];
    ksnprintf(initial, sizeof(initial), "%s/", C->folder[0] != '\0' ? C->folder : NYSH_HOME);
    quick_input("Open File", "The file's path; Tab completes", initial, opened_file, 0);
}

static void theme_picked(int a, int b, const char *text)
{
    (void)b, (void)text;
    S.theme = a;
    settings_write();
    code_settings_changed();
}

static void c_theme(void)
{
    qitem_t items[3];
    memset(items, 0, sizeof(items));
    static const char *const names[] = { "Follow the Desktop", "Dark", "Light" };
    static const char *const about[] = { "light or dark as Settings say", "", "" };
    for (int i = 0; i < 3; i++) {
        ksnprintf(items[i].label, sizeof(items[i].label), "%s", names[i]);
        ksnprintf(items[i].detail, sizeof(items[i].detail), "%s%s", about[i], S.theme == i ? "  (current)" : "");
        items[i].a = i;
    }
    quick_pick("Dark or Light", items, 3, theme_picked);
}

static void lang_picked(int a, int b, const char *text)
{
    (void)b, (void)text;
    doc_t *d = code_doc();
    if (d != NULL) {
        doc_set_lang(d, a);
        code_redraw();
    }
}

static void c_language(void)
{
    qitem_t items[LANG_COUNT];
    memset(items, 0, sizeof(items));
    for (int i = 0; i < LANG_COUNT; i++) {
        ksnprintf(items[i].label, sizeof(items[i].label), "%s", langs[i].name);
        ksnprintf(items[i].detail, sizeof(items[i].detail), "(%s)", langs[i].id);
        items[i].a = i;
    }
    quick_pick("Select Language Mode", items, LANG_COUNT, lang_picked);
}

static void indent_picked(int a, int b, const char *text)
{
    (void)b, (void)text;
    doc_t *d = code_doc();
    if (d == NULL) {
        return;
    }
    if (a == 0) {
        d->spaces = 1;
    } else if (a == 1) {
        d->spaces = 0;
    } else {
        d->tab_size = a - 10;
    }
    for (int i = 0; i < C->ngroups; i++) {
        for (int k = 0; k < C->groups[i].n; k++) {
            if (C->groups[i].tab[k]->doc == d) {
                view_layout_dirty(C->groups[i].tab[k]);
            }
        }
    }
}

static void c_indentation(void)
{
    qitem_t items[8];
    memset(items, 0, sizeof(items));
    ksnprintf(items[0].label, sizeof(items[0].label), "Indent Using Spaces");
    items[0].a = 0;
    ksnprintf(items[1].label, sizeof(items[1].label), "Indent Using Tabs");
    items[1].a = 1;
    static const int sizes[] = { 2, 4, 8 };
    for (int i = 0; i < 3; i++) {
        ksnprintf(items[2 + i].label, sizeof(items[2 + i].label), "Tab Size: %d", sizes[i]);
        items[2 + i].a = 10 + sizes[i];
    }
    quick_pick("Edit: Indentation", items, 5, indent_picked);
}

static void c_bench(void)
{
    extern void code_bench(void);
    code_bench();
}

static void c_build(void)
{
    extern void run_build(void);
    run_build();
}

static void c_run(void)
{
    extern void run_file(void);
    run_file();
}

static void c_keyboard(void);
static void c_claude_menu(void);
static void c_reopen(void);
static void c_model(void);

static const ccmd_t commands[] = {
    { "workbench.palette", "Go: Every Command", "Ctrl+Shift+P", c_palette },
    { "workbench.quickOpen", "Go: File...", "Ctrl+P", c_quick_open },
    { "file.new", "File: New File", "Ctrl+N", c_new },
    { "file.open", "File: Open File...", "Ctrl+O", c_open_file },
    { "file.openFolder", "File: Open Folder...", "Ctrl+K Ctrl+O", c_open_folder },
    { "file.save", "File: Save", "Ctrl+S", c_save },
    { "file.saveAs", "File: Save As...", "Ctrl+Shift+S", c_save_as },
    { "file.saveAll", "File: Save All", "Ctrl+K S", c_save_all },
    { "file.revert", "File: Back to the Saved Text", "", c_revert },
    { "file.close", "File: Close", "Ctrl+W", c_close },
    { "file.closeAll", "File: Close All", "Ctrl+K Ctrl+W", c_close_all },
    { "file.reopen", "File: Reopen the Last Closed", "Ctrl+Shift+T", c_reopen },
    { "workbench.split", "View: Split the Editors", "Ctrl+\\", c_split },
    { "workbench.toggleSidebar", "View: Show or Hide the Drawer", "Ctrl+B", c_toggle_side },
    { "workbench.togglePanel", "Console: Show or Hide", "Ctrl+J", c_toggle_panel },
    { "workbench.maximizePanel", "Console: Full Height or Back", "", c_max_panel },
    { "workbench.explorer", "View: Files", "Ctrl+Shift+E", c_explorer },
    { "workbench.search", "View: Find in the Folder", "Ctrl+Shift+F", c_search },
    { "workbench.runView", "View: Run and Build", "", c_run_view },
    { "workbench.problems", "Console: Problems", "Ctrl+Shift+M", c_problems },
    { "workbench.output", "Console: Output", "Ctrl+Shift+U", c_output },
    { "workbench.terminal", "Console: Terminal", "Ctrl+`", c_terminal },
    { "terminal.new", "Console: New Terminal", "Ctrl+Shift+`", c_new_terminal },
    { "workbench.zoomIn", "View: Larger Text", "Ctrl+=", c_zoom_in },
    { "workbench.zoomOut", "View: Smaller Text", "Ctrl+-", c_zoom_out },
    { "workbench.zoomReset", "View: Text at Its Own Size", "Ctrl+0", c_zoom_reset },
    { "editor.toggleWrap", "View: Wrap Long Lines", "Alt+Z", c_toggle_wrap },
    { "editor.toggleMinimap", "View: Overview Strip", "", c_toggle_minimap },
    { "editor.toggleWhitespace", "View: Show Spaces and Tabs", "", c_toggle_whitespace },
    { "workbench.theme", "Settings: Dark or Light", "Ctrl+K Ctrl+T", c_theme },
    { "code.settings", "Settings: Open Settings", "Ctrl+,", c_settings },
    { "code.openSettingsFile", "Settings: Open the Settings File", "", c_settings_file },
    { "code.keyboard", "Settings: Keyboard Shortcuts", "Ctrl+K Ctrl+S", c_keyboard },
    { "editor.language", "Edit: Language of the File", "Ctrl+K M", c_language },
    { "editor.indentation", "Edit: Indentation", "", c_indentation },
    { "editor.find", "Edit: Find", "Ctrl+F", c_find },
    { "editor.replace", "Edit: Replace", "Ctrl+H", c_replace },
    { "editor.gotoLine", "Go: Line and Column...", "Ctrl+G", c_goto_line },
    { "editor.gotoSymbol", "Go: Symbol in the File...", "Ctrl+Shift+O", c_goto_symbol },
    { "workbench.symbols", "Go: Symbol in the Folder...", "Ctrl+T", c_wsymbols },
    { "editor.definition", "Go: Definition", "F12", c_definition },
    { "editor.peek", "Go: Peek at the Definition", "Alt+F12", c_peek },
    { "editor.references", "Go: References", "Shift+F12", c_references },
    { "editor.rename", "Edit: Rename Symbol", "F2", c_rename },
    { "editor.suggest", "Edit: Suggest", "Ctrl+Space", c_suggest },
    { "editor.signature", "Edit: Parameter Hints", "Ctrl+Shift+Space", c_signature },
    { "editor.nextProblem", "Go: Next Problem", "F8", c_next_problem },
    { "editor.prevProblem", "Go: Previous Problem", "Shift+F8", c_prev_problem },
    { "editor.undo", "Edit: Undo", "Ctrl+Z", c_undo },
    { "editor.redo", "Edit: Redo", "Ctrl+Y", c_redo },
    { "editor.selectAll", "Edit: Select All", "Ctrl+A", c_select_all },
    { "editor.copy", "Edit: Copy", "Ctrl+C", c_copy },
    { "editor.cut", "Edit: Cut", "Ctrl+X", c_cut },
    { "editor.paste", "Edit: Paste", "Ctrl+V", c_paste },
    { "editor.deleteLine", "Edit: Delete Line", "Ctrl+Shift+K", c_delete_line },
    { "editor.moveUp", "Edit: Move Line Up", "Alt+Up", c_move_up },
    { "editor.moveDown", "Edit: Move Line Down", "Alt+Down", c_move_down },
    { "editor.copyUp", "Edit: Copy Line Up", "Shift+Alt+Up", c_copy_up },
    { "editor.copyDown", "Edit: Copy Line Down", "Shift+Alt+Down", c_copy_down },
    { "editor.insertBelow", "Edit: Insert Line Below", "Ctrl+Enter", c_insert_below },
    { "editor.insertAbove", "Edit: Insert Line Above", "Ctrl+Shift+Enter", c_insert_above },
    { "editor.comment", "Edit: Comment Lines", "Ctrl+/", c_comment },
    { "editor.blockComment", "Edit: Comment as a Block", "Shift+Alt+A", c_block_comment },
    { "editor.indent", "Edit: Indent", "Ctrl+]", c_indent },
    { "editor.outdent", "Edit: Outdent", "Ctrl+[", c_outdent },
    { "editor.addNext", "Edit: Add the Next Match", "Ctrl+D", c_add_next },
    { "editor.addAll", "Edit: Select Every Match", "Ctrl+Shift+L", c_add_all },
    { "editor.cursorUp", "Edit: Add a Cursor Above", "Ctrl+Alt+Up", c_cursor_up },
    { "editor.cursorDown", "Edit: Add a Cursor Below", "Ctrl+Alt+Down", c_cursor_down },
    { "editor.cursorsEnds", "Edit: Cursors at Line Ends", "Shift+Alt+I", c_cursors_ends },
    { "editor.fold", "Edit: Fold", "Ctrl+Shift+[", c_fold },
    { "editor.unfold", "Edit: Unfold", "Ctrl+Shift+]", c_unfold },
    { "editor.foldAll", "Edit: Fold All", "Ctrl+K Ctrl+0", c_fold_all },
    { "editor.unfoldAll", "Edit: Unfold All", "Ctrl+K Ctrl+J", c_unfold_all },
    { "editor.bracket", "Go: Matching Bracket", "Ctrl+Shift+\\", c_bracket },
    { "editor.expandLine", "Edit: Select the Line", "", c_expand_line },
    { "editor.trim", "Edit: Trim Trailing Spaces", "Ctrl+K Ctrl+X", c_trim },
    { "editor.upper", "Edit: Uppercase", "", c_upper },
    { "editor.lower", "Edit: Lowercase", "", c_lower },
    { "editor.sort", "Edit: Sort Lines", "", c_sort },
    { "editor.join", "Edit: Join Lines", "", c_join },
    { "run.file", "Run: The File", "F5", c_run },
    { "run.build", "Run: Build with make", "Ctrl+Shift+B", c_build },
    { "claude.chat", "Claude: Open Chat", "Ctrl+L", c_chat },
    { "claude.newChat", "Claude: New Chat", "", c_new_chat },
    { "claude.inlineEdit", "Claude: Edit with Claude...", "Ctrl+K", c_inline_edit },
    { "claude.explain", "Claude: Explain This", "", c_explain },
    { "claude.fix", "Claude: Fix This", "", c_fix },
    { "claude.comments", "Claude: Add Comments", "", c_comments },
    { "claude.tests", "Claude: Generate Tests", "", c_tests },
    { "claude.summary", "Claude: Summarize Changes in This File", "", c_summary },
    { "claude.signIn", "Claude: Connect Your Anthropic Account", "", c_sign_in },
    { "claude.toggleCompletions", "Claude: Toggle Inline Completions", "", c_toggle_completions },
    { "claude.model", "Claude: Choose Model", "", c_model },
    { "claude.menu", "Claude: Show Status Menu", "", c_claude_menu },
    { "dev.bench", "Developer: Measure Typing Speed", "", c_bench },
};
#define NCOMMANDS ((int)(sizeof(commands) / sizeof(commands[0])))

/* Recently used, most recent first. */
static const char *recent_cmds[8];
static int         nrecent_cmds;

static void note_used(const char *id)
{
    int k = 0;
    while (k < nrecent_cmds && strcmp(recent_cmds[k], id) != 0) {
        k++;
    }
    if (k == nrecent_cmds) {
        k = nrecent_cmds < 8 ? nrecent_cmds++ : 7;
    }
    memmove(&recent_cmds[1], &recent_cmds[0], (size_t)k * sizeof(recent_cmds[0]));
    recent_cmds[0] = id;
}

void code_run_command(const char *id)
{
    for (int i = 0; i < NCOMMANDS; i++) {
        if (strcmp(commands[i].id, id) == 0) {
            note_used(commands[i].id);
            commands[i].fn();
            code_redraw();
            return;
        }
    }
}

static void model_picked(int a, int b, const char *text)
{
    (void)text;
    claude_config_t *cfg = ai_config();
    static const char *const ids[] = { "claude-opus-5-5", "claude-sonnet-5-5", "claude-haiku-4-5", "claude-fable-5-1" };
    if (a < 0 || a > 3) {
        return;
    }
    if (b == 0) {
        ksnprintf(cfg->model, sizeof(cfg->model), "%s", ids[a]);
    } else {
        ksnprintf(cfg->complete_model, sizeof(cfg->complete_model), "%s", ids[a]);
    }
    ai_config_saved();
    code_toast(SEV_INFO, "%s now uses %s", b == 0 ? "The chat" : "Completions", ids[a]);
}

static void c_model(void)
{
    claude_config_t *cfg = ai_config();
    qitem_t          items[8];
    memset(items, 0, sizeof(items));
    static const char *const ids[]   = { "claude-opus-5-5", "claude-sonnet-5-5", "claude-haiku-4-5", "claude-fable-5-1" };
    static const char *const notes[] = { "the most capable", "fast and capable", "the fastest: best for completions",
                                         "" };
    for (int k = 0; k < 2; k++) {
        for (int i = 0; i < 4; i++) {
            qitem_t *it = &items[k * 4 + i];
            ksnprintf(it->label, sizeof(it->label), "%s", ids[i]);
            const char *cur = k == 0 ? cfg->model : cfg->complete_model;
            ksnprintf(it->detail, sizeof(it->detail), "%s%s", notes[i], strcmp(cur, ids[i]) == 0 ? "  \xE2\x9C\x93" : "");
            it->a = i;
            it->b = k;
            if (i == 0) {
                it->separator = 1;
                ksnprintf(it->keys, sizeof(it->keys), "%s", k == 0 ? "chat and edits" : "inline completions");
            }
        }
    }
    quick_pick("Choose the model for the chat, or for completions", items, 8, model_picked);
}

static void claude_menu_picked(int a, int b, const char *text)
{
    (void)b, (void)text;
    static const char *const ids[] = { "claude.chat", "claude.toggleCompletions", "claude.model", "claude.signIn", "claude.newChat" };
    if (a >= 0 && a < 5) {
        code_run_command(ids[a]);
    }
}

static void c_claude_menu(void)
{
    qitem_t items[5];
    memset(items, 0, sizeof(items));
    static const char *const labels[] = { "Open Chat", "Inline Completions", "Choose Model", "Anthropic Account", "New Chat" };
    for (int i = 0; i < 5; i++) {
        ksnprintf(items[i].label, sizeof(items[i].label), "%s", labels[i]);
        items[i].a = i;
    }
    ksnprintf(items[1].detail, sizeof(items[1].detail), "%s", S.ai_complete ? "on" : "off");
    ksnprintf(items[2].detail, sizeof(items[2].detail), "%s", ai_config()->model);
    char hint[48];
    claude_key_hint(ai_config(), hint, sizeof(hint));
    ksnprintf(items[3].detail, sizeof(items[3].detail), "%s", hint);
    quick_pick("Claude", items, 5, claude_menu_picked);
}

static void keyboard_picked(int a, int b, const char *text)
{
    (void)b, (void)text;
    if (a >= 0 && a < NCOMMANDS) {
        note_used(commands[a].id);
        commands[a].fn();
    }
}

static void c_keyboard(void)
{
    qitem_t *items = kzalloc(NCOMMANDS * sizeof(qitem_t));
    if (items == NULL) {
        return;
    }
    int n = 0;
    for (int i = 0; i < NCOMMANDS; i++) {
        if (commands[i].keys[0] == '\0') {
            continue;
        }
        ksnprintf(items[n].label, sizeof(items[n].label), "%s", commands[i].title);
        ksnprintf(items[n].keys, sizeof(items[n].keys), "%s", commands[i].keys);
        items[n].a = i;
        n++;
    }
    quick_pick("Keyboard Shortcuts", items, n, keyboard_picked);
    kfree(items);
}

extern int code_reopen_closed(void);

static void c_reopen(void)
{
    gui_event_t e = { .type = GUI_KEY, .key = 0x14, .mods = MOD_CTRL | MOD_SHIFT | MOD_LETTER };
    (void)e;
    code_reopen_closed();
}

/* -- matching ------------------------------------------------------------------------------------ */

/* The pattern's letters in s, in order: a score, and where they matched. */
int fuzzy_score(const char *pat, const char *s, uint8_t *hl, int *nhl)
{
    if (nhl != NULL) {
        *nhl = 0;
    }
    if (*pat == '\0') {
        return 1;
    }
    const int pn = (int)strlen(pat), sn = (int)strlen(s);
    /* A contiguous match first: the best there is. */
    for (int i = 0; i + pn <= sn; i++) {
        int k = 0;
        while (k < pn && lower_c((unsigned char)s[i + k]) == lower_c((unsigned char)pat[k])) {
            k++;
        }
        if (k == pn) {
            if (hl != NULL) {
                for (int q = 0; q < pn && q < 64; q++) {
                    hl[q] = (uint8_t)(i + q);
                }
                *nhl = pn < 64 ? pn : 64;
            }
            const int start = i == 0 || !is_word((unsigned char)s[i - 1]) || (s[i] >= 'A' && s[i] <= 'Z');
            return 1000 + pn * 20 + (start ? 300 : 0) - i - sn / 4;
        }
    }
    int score = 0, si = 0, run = 0, n = 0;
    for (int pi = 0; pi < pn; pi++) {
        const int want = lower_c((unsigned char)pat[pi]);
        int       found = -1;
        /* prefer the start of a word for this letter */
        for (int k = si; k < sn; k++) {
            if (lower_c((unsigned char)s[k]) != want) {
                continue;
            }
            const int start = k == 0 || !is_word((unsigned char)s[k - 1]) || (s[k] >= 'A' && s[k] <= 'Z' && !(s[k - 1] >= 'A' && s[k - 1] <= 'Z'));
            if (found < 0) {
                found = k;
            }
            if (start && k > si) {
                found = k;
                break;
            }
            if (k == si) {
                break;
            }
        }
        if (found < 0) {
            return 0;
        }
        const int start = found == 0 || !is_word((unsigned char)s[found - 1]) || (s[found] >= 'A' && s[found] <= 'Z');
        run   = found == si && pi > 0 ? run + 1 : 0;
        score += 10 + run * 15 + (start ? 25 : 0);
        if (hl != NULL && n < 64) {
            hl[n++] = (uint8_t)found;
        }
        si = found + 1;
    }
    if (nhl != NULL) {
        *nhl = n;
    }
    return score - sn / 8;
}

/* -- the list ------------------------------------------------------------------------------------ */

static quick_t *Q(void)
{
    return &C->quick;
}

static qitem_t *given;        /* the items a pick was given */
static int      ngiven;
static int      mru_mode;
static view_t  *mru_views[64];
static void   (*input_done)(int a, int b, const char *text);
static int      input_ctx;
static int      quick_mode_open; /* the mode before a prefix changed it */
static char     recent_files[16][VFS_PATH_MAX];
static int      nrecent_files;

void quick_close(void)
{
    quick_t *q = Q();
    q->open    = 0;
    mru_mode   = 0;
    kfree(given);
    given  = NULL;
    ngiven = 0;
    if (C->focus == F_QUICK) {
        C->focus = F_EDITOR;
    }
    code_redraw();
}

static int add_item(const qitem_t *it)
{
    quick_t *q = Q();
    if (q->n == q->cap) {
        const int nc = q->cap ? q->cap * 2 : 128;
        qitem_t  *n  = kmalloc((size_t)nc * sizeof(qitem_t));
        if (n == NULL) {
            return 0;
        }
        memcpy(n, q->items, (size_t)q->n * sizeof(qitem_t));
        kfree(q->items);
        q->items = n;
        q->cap   = nc;
    }
    q->items[q->n++] = *it;
    return 1;
}

static void sort_items(int from)
{
    quick_t *q = Q();
    /* insertion sort by score, stable: what was first stays first in a tie */
    for (int i = from + 1; i < q->n; i++) {
        qitem_t x = q->items[i];
        int     j = i - 1;
        while (j >= from && q->items[j].score < x.score) {
            q->items[j + 1] = q->items[j];
            j--;
        }
        q->items[j + 1] = x;
    }
}

typedef struct {
    const char *pat;
} sym_ctx_t;

static void sym_emit(const char *name, const char *detail, int kind, int line, int depth, void *ctx)
{
    (void)depth;
    sym_ctx_t *k = ctx;
    qitem_t    it;
    memset(&it, 0, sizeof(it));
    ksnprintf(it.label, sizeof(it.label), "%s", name);
    ksnprintf(it.detail, sizeof(it.detail), "%s", detail != NULL ? detail : "");
    it.icon  = kind_icon(kind);
    it.a     = line;
    it.b     = kind;
    it.score = fuzzy_score(k->pat, it.label, it.hl, &it.nhl);
    if (it.score > 0) {
        add_item(&it);
    }
}

static void note_recent_file(const char *path)
{
    int k = 0;
    while (k < nrecent_files && strcmp(recent_files[k], path) != 0) {
        k++;
    }
    if (k == nrecent_files) {
        k = nrecent_files < 16 ? nrecent_files++ : 15;
    }
    memmove(&recent_files[1], &recent_files[0], (size_t)k * sizeof(recent_files[0]));
    ksnprintf(recent_files[0], sizeof(recent_files[0]), "%s", path);
}

/* The list again, for what is typed now. */
static void refill(void)
{
    quick_t    *q    = Q();
    const char *text = q->f.s;
    q->n             = 0;
    q->sel           = 0;
    q->top           = 0;
    int mode         = quick_mode_open;
    if (mode == QUICK_FILES || mode == QUICK_CMDS || mode == QUICK_LINE || mode == QUICK_SYMBOL || mode == QUICK_WSYMBOL) {
        mode = text[0] == '>' ? QUICK_CMDS : text[0] == ':' ? QUICK_LINE : text[0] == '@' ? QUICK_SYMBOL
             : text[0] == '#' ? QUICK_WSYMBOL : QUICK_FILES;
        if (quick_mode_open == QUICK_CMDS && text[0] != '>') {
            mode = QUICK_CMDS; /* the palette opened with nothing typed yet */
        }
    }
    q->mode = mode;
    const char *pat = text;
    if (mode == QUICK_CMDS || mode == QUICK_LINE || mode == QUICK_SYMBOL || mode == QUICK_WSYMBOL) {
        pat = text[0] == '>' || text[0] == ':' || text[0] == '@' || text[0] == '#' ? text + 1 : text;
        while (*pat == ' ') {
            pat++;
        }
    }
    switch (mode) {
    case QUICK_CMDS: {
        ksnprintf(q->prompt, sizeof(q->prompt), "Type the name of a command to run.");
        /* recently used, then the rest */
        for (int r = 0; r < nrecent_cmds && pat[0] == '\0'; r++) {
            for (int i = 0; i < NCOMMANDS; i++) {
                if (strcmp(commands[i].id, recent_cmds[r]) == 0) {
                    qitem_t it;
                    memset(&it, 0, sizeof(it));
                    ksnprintf(it.label, sizeof(it.label), "%s", commands[i].title);
                    ksnprintf(it.keys, sizeof(it.keys), "%s", commands[i].keys);
                    it.a = i;
                    it.separator = r == 0;
                    ksnprintf(it.detail, sizeof(it.detail), "%s", "");
                    if (r == 0) {
                        ksnprintf(it.detail, sizeof(it.detail), "recently used");
                    }
                    it.score = 1;
                    add_item(&it);
                }
            }
        }
        const int first = q->n;
        for (int i = 0; i < NCOMMANDS; i++) {
            int dup = 0;
            for (int r = 0; r < nrecent_cmds && pat[0] == '\0'; r++) {
                dup |= strcmp(commands[i].id, recent_cmds[r]) == 0;
            }
            if (dup || strcmp(commands[i].id, "workbench.palette") == 0 || strcmp(commands[i].id, "claude.menu") == 0) {
                continue;
            }
            qitem_t it;
            memset(&it, 0, sizeof(it));
            ksnprintf(it.label, sizeof(it.label), "%s", commands[i].title);
            ksnprintf(it.keys, sizeof(it.keys), "%s", commands[i].keys);
            it.a     = i;
            it.score = fuzzy_score(pat, it.label, it.hl, &it.nhl);
            if (it.score > 0) {
                if (q->n == first && first > 0 && pat[0] == '\0') {
                    it.separator = 1;
                    ksnprintf(it.detail, sizeof(it.detail), "other commands");
                }
                add_item(&it);
            }
        }
        if (pat[0] != '\0') {
            sort_items(first);
        }
        break;
    }
    case QUICK_LINE: {
        view_t *v = code_view();
        if (v == NULL || v->kind != VIEW_TEXT) {
            ksnprintf(q->prompt, sizeof(q->prompt), "Open a text editor first to go to a line.");
            break;
        }
        const int line = buf_line_of(&v->doc->b, v->sel[v->primary].h);
        if (pat[0] == '\0') {
            ksnprintf(q->prompt, sizeof(q->prompt), "Current Line: %d, Character: %d. Type a line number between 1 and %d to navigate to.",
                      line + 1, view_col_of(v, line, v->sel[v->primary].h) + 1, v->doc->b.nlines);
            break;
        }
        int l = 0, c = 0;
        const char *p = pat;
        while (*p >= '0' && *p <= '9') {
            l = l * 10 + (*p++ - '0');
        }
        if (*p == ':' || *p == ',') {
            p++;
            while (*p >= '0' && *p <= '9') {
                c = c * 10 + (*p++ - '0');
            }
        }
        qitem_t it;
        memset(&it, 0, sizeof(it));
        if (c > 0) {
            ksnprintf(it.label, sizeof(it.label), "Go to line %d, character %d.", l, c);
        } else {
            ksnprintf(it.label, sizeof(it.label), "Go to line %d.", l);
        }
        it.a = l - 1;
        it.b = c > 0 ? c - 1 : 0;
        add_item(&it);
        ksnprintf(q->prompt, sizeof(q->prompt), " ");
        break;
    }
    case QUICK_SYMBOL: {
        doc_t *d = code_doc();
        if (d == NULL) {
            break;
        }
        sym_ctx_t k = { pat };
        intel_outline(d, sym_emit, &k);
        if (pat[0] != '\0') {
            sort_items(0);
        }
        ksnprintf(q->prompt, sizeof(q->prompt), q->n == 0 ? "No symbols found in %s." : "Go to a symbol in %s.", d->name);
        break;
    }
    case QUICK_WSYMBOL: {
        qitem_t *ws;
        int      nw;
        intel_workspace_symbols(&ws, &nw);
        for (int i = 0; i < nw && q->n < 4000; i++) {
            qitem_t it = ws[i];
            it.score   = fuzzy_score(pat, it.label, it.hl, &it.nhl);
            if (it.score > 0 && pat[0] != '\0') {
                add_item(&it);
            }
        }
        kfree(ws);
        sort_items(0);
        ksnprintf(q->prompt, sizeof(q->prompt), pat[0] == '\0' ? "Type to search the symbols of the workspace." : "");
        break;
    }
    case QUICK_FILES: {
        char **paths;
        int    n;
        side_files(&paths, &n);
        ksnprintf(q->prompt, sizeof(q->prompt), "Search files by name (append : to go to a line or @ to go to a symbol)");
        /* Recently opened first, when nothing is typed. */
        if (pat[0] == '\0') {
            for (int i = 0; i < nrecent_files; i++) {
                qitem_t it;
                memset(&it, 0, sizeof(it));
                ksnprintf(it.label, sizeof(it.label), "%s", base_name(recent_files[i]));
                char dir[VFS_PATH_MAX];
                path_dir(recent_files[i], dir, sizeof(dir));
                code_display_path(dir, it.detail, sizeof(it.detail));
                uint32_t col;
                it.icon = code_file_icon(it.label, &col);
                it.a    = -1 - i;
                it.score = 1;
                if (i == 0) {
                    it.separator = 1;
                    ksnprintf(it.keys, sizeof(it.keys), "recently opened");
                }
                add_item(&it);
            }
        }
        const int first = q->n;
        for (int i = 0; i < n && q->n < 3000; i++) {
            char rel[VFS_PATH_MAX];
            code_display_path(paths[i], rel, sizeof(rel));
            const char *name = base_name(paths[i]);
            qitem_t     it;
            memset(&it, 0, sizeof(it));
            ksnprintf(it.label, sizeof(it.label), "%s", name);
            /* the name first; failing that, the whole relative path */
            int score = fuzzy_score(pat, name, it.hl, &it.nhl);
            if (score > 0) {
                score += 500;
            } else {
                uint8_t hl[64];
                int     nh;
                score = fuzzy_score(pat, rel, hl, &nh);
                /* letters in the name part only are drawn */
                const int off = (int)(strlen(rel) - strlen(name));
                it.nhl        = 0;
                for (int k = 0; k < nh; k++) {
                    if (hl[k] >= off) {
                        it.hl[it.nhl++] = (uint8_t)(hl[k] - off);
                    }
                }
            }
            if (score <= 0) {
                continue;
            }
            for (int r = 0; r < nrecent_files; r++) {
                if (strcmp(recent_files[r], paths[i]) == 0) {
                    score += 200 - r * 10;
                    if (pat[0] == '\0') {
                        score = -1;
                    }
                }
            }
            if (score < 0) {
                continue;
            }
            char dir[VFS_PATH_MAX];
            ksnprintf(dir, sizeof(dir), "%s", rel);
            char *slash = strrchr(dir, '/');
            if (slash != NULL) {
                *slash = '\0';
            } else {
                dir[0] = '\0';
            }
            ksnprintf(it.detail, sizeof(it.detail), "%s", dir);
            uint32_t col;
            it.icon  = code_file_icon(name, &col);
            it.a     = i;
            it.score = score;
            add_item(&it);
        }
        if (pat[0] != '\0') {
            sort_items(first);
        }
        if (n == 0) {
            ksnprintf(q->prompt, sizeof(q->prompt), "Reading the folder...");
        }
        break;
    }
    case QUICK_PICK: {
        for (int i = 0; i < ngiven; i++) {
            qitem_t it = given[i];
            it.score   = fuzzy_score(pat, it.label, it.hl, &it.nhl);
            if (it.score > 0) {
                if (pat[0] != '\0') {
                    it.separator = 0;
                }
                add_item(&it);
            }
        }
        if (pat[0] != '\0' && !mru_mode) {
            sort_items(0);
        }
        break;
    }
    case QUICK_FOLDER:
    case QUICK_INPUT: {
        /* The directories (and, to open a file, the files) under what is typed. */
        char dir[VFS_PATH_MAX], part[VFS_NAME_MAX];
        const char *slash = strrchr(text, '/');
        if (slash == NULL) {
            break;
        }
        ksnprintf(dir, sizeof(dir), "%.*s", (int)(slash - text) > 0 ? (int)(slash - text) : 1, text);
        ksnprintf(part, sizeof(part), "%s", slash + 1);
        vfs_node_t *d;
        if (vfs_lookup(dir, NULL, &d) != VFS_OK || d->type != VFS_DIR) {
            break;
        }
        vfs_dirent_t e;
        for (uint64_t i = 0; vfs_readdir(d, i, &e) > 0 && q->n < 500; i++) {
            if (strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0 || (mode == QUICK_FOLDER && e.type != VFS_DIR)) {
                continue;
            }
            qitem_t it;
            memset(&it, 0, sizeof(it));
            ksnprintf(it.label, sizeof(it.label), "%s%s", e.name, e.type == VFS_DIR ? "/" : "");
            uint32_t col;
            it.icon  = e.type == VFS_DIR ? IC_FOLDER : code_file_icon(e.name, &col);
            it.score = fuzzy_score(part, e.name, it.hl, &it.nhl);
            it.a     = e.type == VFS_DIR;
            if (it.score > 0) {
                add_item(&it);
            }
        }
        if (part[0] != '\0') {
            sort_items(0);
        }
        break;
    }
    default: break;
    }
    if (mru_mode && q->n > 1) {
        q->sel = 1;
    }
}

static void open_box(int mode, const char *initial)
{
    quick_t *q = Q();
    if (q->f.s == NULL) {
        field_init(&q->f, 190);
    }
    q->open         = 1;
    quick_mode_open = mode;
    q->mode         = mode;
    q->title[0]     = '\0';
    q->prompt[0]    = '\0';
    field_set(&q->f, initial != NULL ? initial : "");
    C->focus = F_QUICK;
    refill();
    code_redraw();
}

void quick_open(int mode, const char *initial)
{
    kfree(given);
    given  = NULL;
    ngiven = 0;
    mru_mode = 0;
    open_box(mode, initial);
    if (mode == QUICK_FOLDER) {
        ksnprintf(Q()->title, sizeof(Q()->title), "Open Folder");
        char t[VFS_PATH_MAX];
        ksnprintf(t, sizeof(t), "%s/", initial);
        field_set(&Q()->f, t);
        refill();
    }
}

void quick_pick(const char *title, const qitem_t *items, int n, void (*pick)(int a, int b, const char *text))
{
    kfree(given);
    given = kmalloc((size_t)(n > 0 ? n : 1) * sizeof(qitem_t));
    if (given == NULL) {
        return;
    }
    memcpy(given, items, (size_t)n * sizeof(qitem_t));
    ngiven   = n;
    mru_mode = 0;
    open_box(QUICK_PICK, "");
    ksnprintf(Q()->title, sizeof(Q()->title), "%s", title);
    Q()->pick = pick;
}

void quick_input(const char *title, const char *prompt, const char *initial,
                 void (*done)(int a, int b, const char *text), int ctx)
{
    kfree(given);
    given      = NULL;
    ngiven     = 0;
    input_done = done;
    input_ctx  = ctx;
    open_box(QUICK_INPUT, initial);
    ksnprintf(Q()->title, sizeof(Q()->title), "%s", title);
    ksnprintf(Q()->prompt, sizeof(Q()->prompt), "%s", prompt);
}

void quick_files_ready(void)
{
    if (Q()->open && Q()->mode == QUICK_FILES) {
        refill();
        code_redraw();
    }
}

/* Ctrl+Tab: the open editors, most recent first, the second picked. */
static void mru_picked(int a, int b, const char *text)
{
    (void)b, (void)text;
    if (a >= 0 && a < 64 && mru_views[a] != NULL) {
        code_activate_view(mru_views[a]);
        code_focus(F_EDITOR);
    }
}

void quick_mru(int back)
{
    quick_t *q = Q();
    if (q->open && mru_mode) {
        q->sel = (q->sel + (back ? q->n - 1 : 1)) % (q->n > 0 ? q->n : 1);
        return;
    }
    const int n = code_mru_views(mru_views, 64);
    if (n < 2) {
        return;
    }
    qitem_t *items = kzalloc((size_t)n * sizeof(qitem_t));
    if (items == NULL) {
        return;
    }
    for (int i = 0; i < n; i++) {
        view_t *v = mru_views[i];
        ksnprintf(items[i].label, sizeof(items[i].label), "%s", v->kind == VIEW_SETTINGS ? "Settings" : v->doc->name);
        if (v->kind == VIEW_TEXT && v->doc->path[0] != '\0') {
            char dir[VFS_PATH_MAX];
            path_dir(v->doc->path, dir, sizeof(dir));
            code_display_path(dir, items[i].detail, sizeof(items[i].detail));
        }
        uint32_t col;
        items[i].icon = v->kind == VIEW_SETTINGS ? IC_GEAR : code_file_icon(items[i].label, &col);
        items[i].a    = i;
    }
    quick_pick("", items, n, mru_picked);
    kfree(items);
    mru_mode = 1;
    q->sel   = back ? n - 1 : 1;
}

void quick_tick(void)
{
    /* Ctrl let go: Ctrl+Tab's choice is made. */
    if (Q()->open && mru_mode && !(input_modifiers() & MOD_CTRL)) {
        const int sel = Q()->sel;
        if (sel >= 0 && sel < Q()->n) {
            const qitem_t it = Q()->items[sel];
            quick_close();
            mru_picked(it.a, it.b, it.label);
        } else {
            quick_close();
        }
    }
}

/* -- accepting --------------------------------------------------------------------------------------- */

static void accept(int i)
{
    quick_t *q = Q();
    const int mode = q->mode;
    if (mode == QUICK_INPUT || mode == QUICK_FOLDER) {
        char text[VFS_PATH_MAX];
        if (i >= 0 && i < q->n && q->items[i].a == 1 && mode == QUICK_FOLDER && q->sel >= 0 && q->items[i].nhl > 0) {
            /* a folder in the list, chosen: into it */
            const char *slash = strrchr(q->f.s, '/');
            const int   keep  = slash != NULL ? (int)(slash - q->f.s) + 1 : 0;
            ksnprintf(text, sizeof(text), "%.*s%s", keep, q->f.s, q->items[i].label);
        } else {
            ksnprintf(text, sizeof(text), "%s", q->f.s);
        }
        /* no trailing slash */
        size_t n = strlen(text);
        while (n > 1 && text[n - 1] == '/') {
            text[--n] = '\0';
        }
        void (*done)(int, int, const char *) = input_done;
        const int ctx = input_ctx;
        quick_close();
        if (mode == QUICK_FOLDER) {
            code_open_folder(text);
        } else if (done != NULL) {
            done(ctx, 0, text);
        }
        return;
    }
    if (i < 0 || i >= q->n) {
        return;
    }
    const qitem_t it = q->items[i];
    switch (mode) {
    case QUICK_CMDS:
        quick_close();
        if (it.a >= 0 && it.a < NCOMMANDS) {
            note_used(commands[it.a].id);
            commands[it.a].fn();
        }
        break;
    case QUICK_LINE: {
        quick_close();
        view_t *v = code_view();
        if (v != NULL) {
            view_goto(v, it.a, it.b, 1);
            code_focus(F_EDITOR);
        }
        break;
    }
    case QUICK_SYMBOL: {
        quick_close();
        view_t *v = code_view();
        if (v != NULL) {
            view_goto(v, it.a, 0, 1);
            code_focus(F_EDITOR);
        }
        break;
    }
    case QUICK_WSYMBOL: {
        quick_close();
        extern const char *intel_symbol_path(int index);
        const char *path = intel_symbol_path(it.b);
        if (path != NULL) {
            code_open_file(path, it.a, 0, 0);
        }
        break;
    }
    case QUICK_FILES: {
        char path[VFS_PATH_MAX];
        if (it.a < 0) {
            ksnprintf(path, sizeof(path), "%s", recent_files[-1 - it.a]);
        } else {
            char **paths;
            int    n;
            side_files(&paths, &n);
            if (it.a >= n) {
                quick_close();
                return;
            }
            ksnprintf(path, sizeof(path), "%s", paths[it.a]);
        }
        /* file:42 goes to its line */
        const char *colon = strchr(q->f.s, ':');
        int         line  = -1;
        if (colon != NULL) {
            line = 0;
            for (const char *p = colon + 1; *p >= '0' && *p <= '9'; p++) {
                line = line * 10 + (*p - '0');
            }
            line--;
        }
        quick_close();
        code_open_file(path, line, 0, 0);
        break;
    }
    case QUICK_PICK: {
        void (*pick)(int, int, const char *) = q->pick;
        char label[160];
        ksnprintf(label, sizeof(label), "%s", it.label);
        quick_close();
        if (pick != NULL) {
            pick(it.a, it.b, label);
        }
        break;
    }
    default: quick_close(); break;
    }
}

int quick_key(const gui_event_t *e)
{
    quick_t *q = Q();
    if (!q->open) {
        return 0;
    }
    switch (e->key) {
    case 0x1B: quick_close(); return 1;
    case '\n': accept(q->sel); return 1;
    case KEY_DOWN: q->sel = q->n > 0 ? (q->sel + 1) % q->n : 0; break;
    case KEY_UP: q->sel = q->n > 0 ? (q->sel + q->n - 1) % q->n : 0; break;
    case KEY_PGDN: q->sel = q->sel + ROWS_MAX < q->n ? q->sel + ROWS_MAX : q->n - 1; break;
    case KEY_PGUP: q->sel = q->sel > ROWS_MAX ? q->sel - ROWS_MAX : 0; break;
    case '\t':
        if ((q->mode == QUICK_FOLDER || q->mode == QUICK_INPUT) && q->sel < q->n) {
            /* completes the path to the one chosen */
            const char *slash = strrchr(q->f.s, '/');
            const int   keep  = slash != NULL ? (int)(slash - q->f.s) + 1 : 0;
            char        text[VFS_PATH_MAX];
            ksnprintf(text, sizeof(text), "%.*s%s", keep, q->f.s, q->items[q->sel].label);
            field_set(&q->f, text);
            refill();
        }
        return 1;
    default: {
        if ((e->mods & MOD_CTRL) && !(e->mods & MOD_LETTER) && (e->key == '\t' || e->key == KEY_SHIFT_TAB)) {
            quick_mru(e->key == KEY_SHIFT_TAB || (e->mods & MOD_SHIFT));
            return 1;
        }
        char before[200];
        memcpy(before, q->f.s, (size_t)q->f.n + 1);
        if (!field_key(&q->f, e)) {
            return (e->mods & MOD_CTRL) ? 0 : 1;
        }
        if (strcmp(before, q->f.s) != 0) {
            refill();
        }
        return 1;
    }
    }
    if (q->sel < q->top) {
        q->top = q->sel;
    } else if (q->sel >= q->top + ROWS_MAX) {
        q->top = q->sel - ROWS_MAX + 1;
    }
    return 1;
}

/* -- drawing ------------------------------------------------------------------------------------------- */

static int box_x, box_y, box_w;

/* A label with its matched letters bold and in the highlight colour. */
static void label_hl(canvas_t *c, int x, int y, const qitem_t *it, uint32_t fg, int max_w, int from)
{
    const uint32_t hl = T->accent;
    const char    *s  = it->label;
    const int      n  = (int)strlen(s);
    int            px = x;
    for (int i = from; i < n;) {
        int on = 0;
        for (int k = 0; k < it->nhl; k++) {
            on |= it->hl[k] == i;
        }
        int j = i + 1;
        while (j < n && ((unsigned char)s[j] & 0xC0) == 0x80) {
            j++;
        }
        /* a run of the same kind */
        while (j < n) {
            int on2 = 0;
            for (int k = 0; k < it->nhl; k++) {
                on2 |= it->hl[k] == j;
            }
            if (on2 != on) {
                break;
            }
            j++;
        }
        char piece[160];
        ksnprintf(piece, sizeof(piece), "%.*s", j - i, s + i);
        if (px - x > max_w) {
            break;
        }
        px += text_draw(c, on ? face_bold : face_regular, UI_SIZE, px, y, GFX_RGB(on ? hl : fg), piece);
        i = j;
    }
}

/* A command's category: what is before ": " in its title, and where the
 * rest starts. */
static int category(const char *label, char *out, size_t cap)
{
    const char *colon = strstr(label, ": ");
    if (colon == NULL || colon - label > 12) {
        out[0] = '\0';
        return 0;
    }
    ksnprintf(out, cap, "%.*s", (int)(colon - label), label);
    return (int)(colon - label) + 2;
}

static int field_y(void)
{
    return box_y + 10 + (Q()->title[0] != '\0' ? 28 : 0);
}

void quick_draw(canvas_t *c)
{
    quick_t *q = Q();
    if (!q->open) {
        return;
    }
    /* Under the chips of the editors in front, at their left. */
    const rect_t g = C->ngroups > 0 ? C->groups[C->active].r : rect_make(0, 0, C->cw, C->ch);
    box_w = g.w - 24 < QW_MAX ? g.w - 24 : QW_MAX;
    box_w = box_w < 360 ? (C->cw - 24 < 360 ? C->cw - 24 : 360) : box_w;
    box_x = g.x + 12;
    box_y = g.y + 36 + 4;
    const int title_h  = q->title[0] != '\0' ? 28 : 0;
    const int rows     = q->n < ROWS_MAX ? q->n : ROWS_MAX;
    const int prompt_h = q->n == 0 && q->prompt[0] != '\0' ? 34 : 0;
    const int h        = 10 + title_h + 30 + 8 + rows * ROW_H + prompt_h + (rows > 0 ? 8 : 2);
    const rect_t r     = rect_make(box_x, box_y, box_w, h);
    code_widget_box(c, r);
    gfx_fill(c, r.x + FACET_BUTTON, r.y, r.w - 2 * FACET_BUTTON, 2, GFX_RGB(T->accent));
    hit_add(r, H_QUICK_FIELD, -1, 0, CURSOR_ARROW);
    int y = r.y + 10;
    if (title_h) {
        text_draw(c, face_bold, UI_SIZE, r.x + 14, y + 18, GFX_RGB(T->fg), q->title);
        y += title_h;
    }
    const rect_t fr = rect_make(r.x + 10, y, r.w - 20, 30);
    q->f.placeholder = q->mode == QUICK_FILES ? "A file by name;  > commands,  : a line,  @ a symbol"
                       : q->mode == QUICK_CMDS ? "A command"
                       : q->prompt[0] != '\0' && q->mode == QUICK_INPUT ? q->prompt
                                                                         : NULL;
    field_draw(&q->f, c, fr, 1);
    hit_add(fr, H_QUICK_FIELD, 0, 0, CURSOR_TEXT);
    y += 38;
    if (prompt_h) {
        ui_text(c, r.x + 16, y + 18, GFX_RGB(T->fg2), q->prompt, r.w - 32);
    }
    if (q->top > q->n - rows) {
        q->top = q->n - rows > 0 ? q->n - rows : 0;
    }
    /* Commands have their category in a column; the others their glyph. */
    const int cats = q->mode == QUICK_CMDS;
    char      prev_cat[24] = "";
    int       recent = 0; /* in the run of the recently used, which comes first */
    for (int j = 0; j < q->top && cats; j++) {
        if (q->items[j].separator) {
            recent = strcmp(q->items[j].detail, "recently used") == 0;
        }
        char cat[24];
        category(q->items[j].label, cat, sizeof(cat));
        ksnprintf(prev_cat, sizeof(prev_cat), "%s", recent ? "Recent" : cat);
    }
    for (int k = 0; k < rows; k++) {
        const int      i  = q->top + k;
        const qitem_t *it = &q->items[i];
        const rect_t   rr = rect_make(r.x + 1, y + k * ROW_H, r.w - 2, ROW_H);
        const int      on = i == q->sel;
        if (on) {
            gfx_fill(c, rr.x, rr.y, rr.w, rr.h, GFX_RGB(T->select));
            gfx_fill(c, rr.x, rr.y, 3, rr.h, GFX_RGB(T->accent));
        } else if (hit_hover(H_QUICK_ITEM, i, 0)) {
            gfx_fill(c, rr.x, rr.y, rr.w, rr.h, GFX_RGB(T->hover));
        }
        int        x    = rr.x + 14;
        const int  base = ui_baseline(rr.y, rr.h);
        int        from = 0;
        if (cats) {
            char cat[24];
            from = category(it->label, cat, sizeof(cat));
            if (it->separator && it->detail[0] != '\0' && k > 0) {
                gfx_fill(c, rr.x + 12, rr.y, rr.w - 24, 1, GFX_RGB(T->border));
            }
            /* the recently used are one run; after them, each category is
             * named where its run starts */
            if (it->separator) {
                recent = strcmp(it->detail, "recently used") == 0;
            }
            const char *shown = recent ? "Recent" : cat;
            if (recent && cat[0] != '\0') {
                text_draw_right(c, face_regular, 12, rr.x + rr.w - 14 - (it->keys[0] != '\0' ? text_width(face_regular, 12, it->keys) + 12 : 0),
                                base, GFX_RGB(T->fg3), cat);
            }
            if (strcmp(shown, prev_cat) != 0 || k == 0) {
                code_caps(c, x, base - 1, GFX_RGB(on ? T->fg2 : T->fg3), shown);
            }
            ksnprintf(prev_cat, sizeof(prev_cat), "%s", shown);
            x += CAT_W;
        } else if (it->icon != 0) {
            uint32_t col = T->fg3;
            if (q->mode == QUICK_FILES || q->mode == QUICK_FOLDER || q->mode == QUICK_INPUT || mru_mode) {
                code_file_icon(it->label, &col);
            } else if (q->mode == QUICK_SYMBOL || q->mode == QUICK_WSYMBOL) {
                col = kind_color(it->b < 0 ? 0 : (q->mode == QUICK_WSYMBOL ? it->score : it->b));
            }
            if (it->icon == IC_FOLDER) {
                gfx_diamond_stroke(c, x + 8, rr.y + rr.h / 2, 4, GFX_RGB(T->fg2));
            } else {
                icon(c, it->icon, x + 8, rr.y + rr.h / 2, 16, GFX_RGB(col));
            }
            x += 24;
        }
        const uint32_t fg = on ? T->select_fg : T->fg;
        label_hl(c, x, base, it, fg, rr.w - (x - rr.x) - 130, from);
        const int lw = text_width(face_regular, UI_SIZE, it->label + from);
        int right = rr.x + rr.w - 14;
        if (it->keys[0] != '\0') {
            right -= text_draw_right(c, face_regular, 12, right, base, GFX_RGB(on ? T->fg2 : T->fg3), it->keys) + 12;
        }
        if (it->detail[0] != '\0' && !(cats && it->separator)) {
            const int dx = x + lw + 10;
            if (dx < right - 20) {
                text_draw_ex(c, face_regular, 12, dx, base, GFX_RGB(on ? T->fg2 : T->fg3), it->detail, 0, right - dx - 6);
            }
        }
        hit_add(rr, H_QUICK_ITEM, i, 0, CURSOR_ARROW);
    }
    if (q->n > ROWS_MAX) {
        ui_scrollbar(c, rect_make(r.x + r.w - 8, y, 6, rows * ROW_H), q->n, ROWS_MAX, q->top);
    }
}

void quick_mouse(const gui_event_t *e, int id, int a)
{
    quick_t *q = Q();
    if (id == H_QUICK_ITEM) {
        q->sel = a;
        accept(a);
    } else if (id == H_QUICK_FIELD && a == 0) {
        field_click(&q->f, rect_make(box_x + 10, field_y(), box_w - 20, 30), e->x, e->y, (input_modifiers() & MOD_SHIFT) != 0);
    }
}

/* -- the editor's menu -------------------------------------------------------------------------------- */

static void context_picked(void *ctx, int id)
{
    (void)ctx;
    static const char *const ids[] = {
        "", "editor.definition", "editor.peek", "editor.references", "editor.rename", "claude.inlineEdit",
        "claude.explain", "claude.fix", "claude.comments", "claude.tests", "editor.cut", "editor.copy", "editor.paste",
        "workbench.palette", "editor.comment", "run.file",
    };
    if (id > 0 && id < (int)(sizeof(ids) / sizeof(ids[0]))) {
        code_run_command(ids[id]);
    }
}

void editor_context_menu(int sx, int sy)
{
    view_t *v   = code_view();
    int     fix = 0;
    if (v != NULL && v->kind == VIEW_TEXT) {
        fix = diag_at(v->doc, v->sel[v->primary].h) != NULL;
    }
    const menu_item_t items[] = {
        { "Go: Definition", 1, 0 },           { "Go: Peek at the Definition", 2, 0 },         { "Go: References", 3, 0 },
        { "Edit: Rename Symbol", 4, 0 },              { "", 0, MENU_SEPARATOR },           { "Edit with Claude...", 5, 0 },
        { "Explain with Claude", 6, 0 },        { "Fix with Claude", 7, fix ? 0 : MENU_DISABLED },
        { "Add Comments with Claude", 8, 0 },   { "", 0, MENU_SEPARATOR },           { "Cut", 10, 0 },
        { "Copy", 11, 0 },                      { "Paste", 12, 0 },                  { "", 0, MENU_SEPARATOR },
        { "Edit: Comment Lines", 14, 0 },       { "Command Palette...", 13, 0 },
    };
    menu_open(sx, sy, items, (int)(sizeof(items) / sizeof(items[0])), context_picked, NULL);
}

/* What was opened, for Quick Open's recent list. */
void quick_note_opened(const char *path)
{
    if (path != NULL && path[0] != '\0') {
        note_recent_file(path);
    }
}
