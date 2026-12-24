/* cc: a C compiler for nyrf, that runs on nyrf.
 *
 *   cc [-o out] file.c... [file.o...]   a program: out is the first file's name without .c
 *   cc -c file.c...                     objects, file.o for each, to link later
 *   cc -run file.c [args...]            compile and run at once; its status is cc's
 *   cc -fsyntax-only file.c...          the messages only, nothing made (for an editor)
 *   cc -E file.c                        the preprocessed tokens, to see what came of the macros
 *
 *   -Wall -w -Werror -Dname[=value] -Uname -Idir -v; -O, -g, -std= and -l are taken and ignored
 *   -fdiagnostics-file=path    the messages into a file instead (nyrf has no pipes to read them through)
 *
 * The C is C11 without its optional parts - no complex numbers, atomics or
 * threads - and without variable-length arrays: every integer type,
 * float and double (long double is double), pointers, arrays, structs and
 * unions passed and returned by value, bit-fields, enums, typedefs,
 * function pointers, variadic functions, compound literals, designated
 * initialisers, _Bool, _Generic, _Static_assert, _Alignof and typeof, and
 * from GNU C statement expressions, case ranges, __attribute__((packed))
 * and the __builtin_ functions a C library needs.
 *
 * It is five passes over what it reads, each a file in cc/ (cc/cc.h says
 * which): tokens, the preprocessor, a parser that builds a typed tree,
 * x86-64 machine code made straight from the tree - no assembler - and a
 * linker that writes a static ELF file nyrf can run.
 *
 * Messages are file:line:col: error: what, with the line and a caret, the
 * shape editors read; after an error the parser carries on from the next
 * statement, so one run reports up to twenty. The exit status is 1 if
 * there was one.
 *
 * A program gets nyrf's C library - /usr/lib/nyrf/libc.c, compiled with
 * it, only the parts it uses kept - and its headers from /usr/include.
 * System calls are __syscall(n, a, b, c), which becomes int 0x80. */

#include <nyrf.h>

/* Where /usr is: the root, on nyrf; elsewhere when cc is built to be tried on another system. */
#ifndef CC_ROOT
#define CC_ROOT ""
#endif

#ifndef NYRF_TIME
#define NYRF_TIME() time()
#endif

#include "cc/cc.h"
#include "cc/util.c"
#include "cc/lex.c"
#include "cc/type.c"
#include "cc/pp.c"
#include "cc/parse.c"
#include "cc/init.c"
#include "cc/gen.c"
#include "cc/object.c"
#include "cc/link.c"

/* -- the driver --------------------------------------------------------------------------------- */

static int verbose;

/* Everything one compile made, let go, for the next from nothing: the
 * REPL's, and cc -c's between files. */
static void cc_reset(void)
{
    arena_free();
    globals    = NULL;
    memset(&global_map, 0, sizeof(global_map));
    func_order = NULL;
    nfuncs = cap_funcs = 0;
    tu                 = 0;
    memset(&file_scope, 0, sizeof(file_scope));
    scope = &file_scope;
    memset(&macros, 0, sizeof(macros));
    memset(&once_files, 0, sizeof(once_files));
    conds = NULL;
    files = NULL;
    nfiles_in = cap_files_in = 0;
    nlabels                  = 0;
    nanon                    = 0;
    fn                       = NULL;
    locals                   = NULL;
    gotos = labels = NULL;
    brk_label = cont_label = -1;
    cur_switch   = NULL;
    in_repl_top  = 0;
    sizeof_depth = 0;
    repl_items   = NULL;
    recover      = NULL;
    error_token  = NULL;
    nerrors = nwarnings = 0;
    types_init();
    pp_init();
}

#ifndef CC_LIBRARY /* the driver's own, from here to the next #endif: not the C shell's (c.c) */
static void print_tokens(Token *t)
{
    int   line = 0;
    char *file = NULL;
    for (; t->kind != TK_EOF; t = t->next) {
        Token *w = where(t);
        if (w->fname != file) {
            printf("%s# %d \"%s\"\n", line != 0 ? "\n" : "", w->line, w->fname);
            file = w->fname;
            line = w->line;
        } else if (w->line != line && t->bol) {
            if (w->line > line && w->line - line < 8) {
                for (int i = line; i < w->line; i++) {
                    printf("\n");
                }
            } else {
                printf("\n# %d \"%s\"\n", w->line, w->fname);
            }
            line = w->line;
        } else if (t->space) {
            printf(" ");
        }
        printf("%.*s", t->len, t->loc);
    }
    printf("\n");
}

#endif

/* -D and -U, for each file. */
static const char **cmd_defs;
static int          ncmd_defs;

static void apply_defs(void)
{
    for (int i = 0; i < ncmd_defs; i++) {
        const char *d = cmd_defs[i];
        if (d[0] == '-') {
            undef_macro(d + 1);
            continue;
        }
        const char *eq = strchr(d, '=');
        if (eq != NULL) {
            define_macro(xstrndup(d, (int)(eq - d)), eq + 1);
        } else {
            define_macro(d, "1");
        }
    }
}

/* One file's declarations into the program being built. */
static void compile_file(const char *path)
{
    /* Each file starts with only the built-in macros and the command line's. */
    memset(&macros, 0, sizeof(macros));
    pp_init();
    apply_defs();
    Token *t = tokenize_file(path);
    if (t == NULL) {
        fatal("%s: no such file", path);
    }
    conds = NULL;
    tu++;
    /* A file's own tags, typedefs and statics: a fresh top scope; the globals are shared, by name. */
    memset(&file_scope, 0, sizeof(file_scope));
    scope = &file_scope;
    parse(preprocess(t));
}

#ifndef CC_LIBRARY
static int ends_with(const char *s, const char *suffix)
{
    const size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

/* name.c as name.o, or as name: out of the folder too, as gcc does for -c. */
static char *output_name(const char *src, const char *ext)
{
    const char *base = strrchr(src, '/');
    base             = base != NULL ? base + 1 : src;
    char *n          = format("%s", base);
    char *dot        = strrchr(n, '.');
    if (dot != NULL && dot != n) {
        *dot = '\0';
    } else if (ext[0] == '\0') {
        return format("a.out");
    }
    return format("%s%s", n, ext);
}

static void usage(void)
{
    printf("usage: cc [-o out] file.c...      a program\n"
           "       cc -c file.c...            objects, to link later: cc a.o b.o\n"
           "       cc -run file.c [args...]   compile and run it\n"
           "       cc -fsyntax-only file.c    the messages only\n"
           "       cc -E file.c               the preprocessed text\n"
           "options: -Wall -w -Werror -Dname[=value] -Uname -Idir -v -fdiagnostics-file=path\n");
}

#endif

static void add_include_dir(const char *d)
{
    char **g = malloc(sizeof(char *) * (size_t)(ninclude_dirs + 2));
    for (int i = 0; i < ninclude_dirs; i++) {
        g[i] = include_dirs[i];
    }
    g[ninclude_dirs++] = hstrdup(d);
    free(include_dirs);
    include_dirs = g;
}

#ifndef CC_LIBRARY /* from here to the end: the driver, which the C shell has its own of */
static long build_program(const char **srcs, int nsrcs, Object **objs, int nobjs, const char *out, int nostdlib)
{
    for (int i = 0; i < nsrcs; i++) {
        compile_file(srcs[i]);
    }
    if (!nostdlib) {
        compile_file(CC_ROOT "/usr/lib/nyrf/libc.c");
    }
    if (nerrors > 0) {
        return -1;
    }
    /* What is kept: what main and the objects need, and exit, which the entry calls. */
    mark_live_name("main");
    mark_live_name("exit");
    for (int i = 0; i < nobjs; i++) {
        for (int k = 0; k < objs[i]->nrels; k++) {
            mark_live_name(objs[i]->rels[k].label);
        }
    }
    Object *o = new_object("<program>");
    cur_obj   = o;
    codegen_functions(1);
    emit_data(o);
    if (nerrors > 0) {
        return -1;
    }
    Object **all = malloc(sizeof(Object *) * (size_t)(nobjs + 1));
    all[0]       = o;
    for (int i = 0; i < nobjs; i++) {
        all[i + 1] = objs[i];
    }
    long code = 0, data = 0;
    const long size = link_program(all, nobjs + 1, out, &code, &data);
    free(all);
    if (verbose && size > 0) {
        printf("cc: %s, %ld bytes (%ld KiB of code, %ld of data)\n", out, size, (code + 1023) / 1024, (data + 1023) / 1024);
    }
    return size > 0 ? size : -1;
}

int main(int argc, char **argv)
{
    const char *out = NULL;
    const char **srcs = malloc(sizeof(char *) * (size_t)(argc + 1));
    const char **objs_in = malloc(sizeof(char *) * (size_t)(argc + 1));
    int          nsrcs = 0, nobjs = 0, only_pp = 0, only_c = 0, syntax_only = 0, run = 0, nostdlib = 0;
    int          run_argc = 0;
    char       **run_argv = NULL;
    int          colour_mode = -1;
    const char **defs = malloc(sizeof(char *) * (size_t)(argc + 1));
    int          ndefs = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-o") == 0 && i + 1 < argc) {
            out = argv[++i];
        } else if (strcmp(a, "-E") == 0) {
            only_pp = 1;
        } else if (strcmp(a, "-c") == 0) {
            only_c = 1;
        } else if (strcmp(a, "-fsyntax-only") == 0) {
            syntax_only = 1;
        } else if (strcmp(a, "-run") == 0) {
            run = 1;
        } else if (strcmp(a, "-Wall") == 0 || strcmp(a, "-Wextra") == 0) {
            warnings |= W_ALL;
        } else if (strcmp(a, "-w") == 0) {
            warnings = 0;
        } else if (strcmp(a, "-Werror") == 0) {
            werror = 1;
        } else if (strncmp(a, "-Wno-", 5) == 0 || strncmp(a, "-W", 2) == 0) {
            /* a single warning on or off: the common ones by name */
            const int   off = strncmp(a, "-Wno-", 5) == 0;
            const char *w   = a + (off ? 5 : 2);
            int         bit = !strcmp(w, "implicit-function-declaration") || !strcmp(w, "implicit") ? W_IMPLICIT
                            : !strcmp(w, "return-type")                                             ? W_RETURN
                            : !strcmp(w, "int-conversion")                                          ? W_CONVERSION
                            : !strcmp(w, "incompatible-pointer-types")                              ? W_POINTER
                            : !strcmp(w, "format")                                                  ? W_FORMAT
                            : !strcmp(w, "unused-variable") || !strcmp(w, "unused")                 ? W_UNUSED
                            : !strcmp(w, "parentheses")                                             ? W_PARENTHESES
                            : !strcmp(w, "unused-value")                                            ? W_UNUSED_VALUE
                            : !strcmp(w, "unused-function")                                         ? W_UNUSED_FUNC
                            : !strcmp(w, "shift-count-overflow")                                    ? W_SHIFT
                            : !strcmp(w, "div-by-zero")                                             ? W_DIV_ZERO
                                                                                                    : 0;
            warnings = off ? warnings & ~bit : warnings | bit;
        } else if (strncmp(a, "-D", 2) == 0) {
            defs[ndefs++] = a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : "");
        } else if (strncmp(a, "-U", 2) == 0) {
            defs[ndefs++] = format("-%s", a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : ""));
        } else if (strncmp(a, "-I", 2) == 0) {
            add_include_dir(a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : "."));
        } else if (strcmp(a, "-v") == 0 || strcmp(a, "--version") == 0) {
            verbose = 1;
            if (argc == 2) {
                printf("cc for nyrf %d: C11, x86-64, static ELF\n", 2);
                return 0;
            }
        } else if (strcmp(a, "-nostdlib") == 0) {
            nostdlib = 1;
        } else if (strncmp(a, "-fdiagnostics-file=", 19) == 0) {
            diag_fd = open(a + 19, O_WRITE);
            if (diag_fd < 0) {
                printf("cc: %s cannot be written\n", a + 19);
                return 2;
            }
            colour_mode = 0;
        } else if (strncmp(a, "-fdiagnostics-color", 19) == 0) {
            colour_mode = strstr(a, "never") != NULL ? 0 : 1;
        } else if (strcmp(a, "-fno-color-diagnostics") == 0) {
            colour_mode = 0;
        } else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage();
            return 0;
        } else if (a[0] == '-' && (a[1] == 'O' || a[1] == 'g' || a[1] == 'l' || a[1] == 'L' || strncmp(a, "-std=", 5) == 0 ||
                                   strcmp(a, "-pedantic") == 0 || strcmp(a, "-static") == 0 || strncmp(a, "-m", 2) == 0 ||
                                   strncmp(a, "-f", 2) == 0)) {
            /* taken, and nothing to do: there is one machine and one way */
        } else if (a[0] == '-' && a[1] != '\0') {
            printf("cc: %s: an option this does not have (cc --help)\n", a);
            return 2;
        } else if (ends_with(a, ".o") || is_object_file(a)) {
            objs_in[nobjs++] = a;
        } else {
            srcs[nsrcs++] = a;
            if (run) {
                /* cc -run file.c args...: the rest are the program's */
                run_argv    = &argv[i];
                run_argc    = argc - i;
                break;
            }
        }
    }
    if (nsrcs == 0 && nobjs == 0) {
        usage();
        return 2;
    }
    colour = colour_mode >= 0 ? colour_mode : isatty(2);
    types_init();
    pp_init();
    add_include_dir(CC_ROOT "/usr/include");
    cmd_defs  = defs;
    ncmd_defs = ndefs;
    apply_defs();

    if (only_pp) {
        Token *t = tokenize_file(srcs[0]);
        if (t == NULL) {
            fatal("%s: no such file", srcs[0]);
        }
        print_tokens(preprocess(t));
        return nerrors > 0;
    }
    if (syntax_only) {
        for (int i = 0; i < nsrcs; i++) {
            compile_file(srcs[i]);
        }
        return nerrors > 0;
    }
    if (only_c) {
        int status = 0;
        for (int i = 0; i < nsrcs; i++) {
            if (i > 0) {
                cc_reset();
            }
            compile_file(srcs[i]);
            if (nerrors > 0) {
                status = 1;
                continue;
            }
            mark_all_live(0);
            for (Obj *g = globals; g != NULL; g = g->next) {
                if (g->is_static && g->is_func && g->is_definition && !g->live && !is_system_tok(g->tok)) {
                    UWARN(W_UNUSED_FUNC, g->tok, "the static function '%s' is never used", g->src_name);
                }
            }
            Object *o = new_object(srcs[i]);
            cur_obj   = o;
            codegen_functions(0);
            emit_data(o);
            const char *name = out != NULL && nsrcs == 1 ? out : output_name(srcs[i], ".o");
            if (nerrors > 0 || !write_object(o, name)) {
                if (nerrors == 0) {
                    printf("cc: %s cannot be written\n", name);
                }
                status = 1;
            }
            free_object(o);
        }
        return status;
    }
    Object **objs = malloc(sizeof(Object *) * (size_t)(nobjs + 1));
    for (int i = 0; i < nobjs; i++) {
        objs[i] = read_object(objs_in[i]);
        if (objs[i] == NULL) {
            printf("cc: %s: not an object cc made (cc -c)\n", objs_in[i]);
            return 1;
        }
    }
    char *prog;
    if (run) {
        prog = format("/tmp/.cc-run-%d", getpid());
    } else if (out != NULL) {
        prog = (char *)out;
    } else {
        prog = output_name(nsrcs > 0 ? srcs[0] : objs_in[0], "");
    }
    if (build_program(srcs, nsrcs, objs, nobjs, prog, nostdlib) < 0) {
        return 1;
    }
    if (!run) {
        return 0;
    }
    /* Run it: its arguments after the file's name, its status as cc's. */
    char **v = malloc(sizeof(char *) * (size_t)(run_argc + 1));
    for (int i = 0; i < run_argc; i++) {
        v[i] = run_argv[i];
    }
    v[run_argc] = NULL;
    const int pid = spawn(prog, v);
    if (pid < 0) {
        printf("cc: %s could not be started\n", prog);
        unlink(prog);
        return 1;
    }
    int status = 0;
    wait(pid, &status);
    unlink(prog);
    return status;
}
#endif
