/* code: a file or a folder in Code, the desktop's code editor.
 *
 *   code              Code, as it was left
 *   code .            the working directory as Code's folder
 *   code file.c       the file, in an editor; a new one is made if need be
 *   code file.c:42    and at its line 42
 *
 * As `open` does, it asks the desktop (gui_request) rather than reaching
 * into it: the desktop's task opens the window. */

#include <kernel/fmt.h>
#include <kernel/gui.h>
#include <kernel/nysh.h>
#include <kernel/string.h>
#include <kernel/vfs.h>

static int cmd_code(int argc, char **argv)
{
    if (!gui_active()) {
        term_puts(C_RED "code: the desktop is off" C_RESET C_GREY " (desktop on)" C_RESET "\n");
        return 1;
    }
    if (argc < 2) {
        gui_request(GUI_REQ_OPEN, 0, "code", NULL);
        return 0;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        char abs[VFS_PATH_MAX];
        if (vfs_absolute(argv[i], nysh_cwd(), abs, sizeof(abs)) != VFS_OK) {
            term_printf(C_RED "code: %s: not a path" C_RESET "\n", argv[i]);
            status = 1;
            continue;
        }
        if (strlen(abs) >= 96) {
            term_printf(C_RED "code: %s: the path is too long to hand over" C_RESET "\n", argv[i]);
            status = 1;
            continue;
        }
        gui_request(GUI_REQ_CODE, 0, abs, NULL);
    }
    return status;
}

static void complete_code(int argi, char **argv, completion_t *out)
{
    (void)argi;
    (void)argv;
    nysh_complete_path(nysh_completing_word(), out);
}

const command_t cmds_code[] = {
    { "code", "[file|folder]...", "a file or a folder in Code, the code editor", "desktop", cmd_code, complete_code, 0 },
};
const int cmds_code_count = (int)(sizeof(cmds_code) / sizeof(cmds_code[0]));
