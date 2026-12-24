#!/bin/cc -run
/* run.c: cc's tests, on nyrf.
 *
 *   /usr/src/tests/run.c [dir] [names...]
 *
 * Compiles each test in the folder with cc - a file's first line can say
 * "with: other.c" for a test of two files - runs it, and says PASS or FAIL
 * by its exit status; the checks each one counted are in /tmp/cctests.txt
 * (check.h's done()), and are added up at the end. */
#include <nyrf.h>

static int run(char **argv)
{
    const int pid = spawn(argv[0], argv);
    if (pid < 0) {
        return -1;
    }
    int status = 0;
    wait(pid, &status);
    return status;
}

static int ends_with(const char *s, const char *suffix)
{
    const size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

static int wanted(const char *name, int argc, char **argv, int from)
{
    if (from >= argc) {
        return 1;
    }
    for (int i = from; i < argc; i++) {
        char with_c[80];
        snprintf(with_c, sizeof with_c, "%s.c", argv[i]);
        if (strcmp(argv[i], name) == 0 || strcmp(with_c, name) == 0) {
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *dir  = "/usr/src/tests";
    int         from = 1;
    if (argc > 1 && argv[1][0] == '/') {
        dir  = argv[1];
        from = 2;
    }
    unlink("/tmp/cctests.txt");
    int      tests = 0, passed = 0;
    dirent_t e;
    const uint64_t t0 = uptime_ns();
    for (uint64_t i = 0; readdir(dir, i, &e) > 0; i++) {
        if (e.type != 1 || !ends_with(e.name, ".c") || ends_with(e.name, "_part.c") || strcmp(e.name, "run.c") == 0 ||
            !wanted(e.name, argc, argv, from)) {
            continue;
        }
        char path[256];
        snprintf(path, sizeof path, "%s/%s", dir, e.name);
        /* cc -o /tmp/cctest path [with...] */
        char *ccargv[16] = { "cc", "-w", "-o", "/tmp/cctest", path };
        int   ccargc     = 5;
        char  extra[4][256];
        FILE *f = fopen(path, "r");
        char  first[256] = "";
        if (f != NULL) {
            fgets(first, sizeof first, f);
            fclose(f);
        }
        char *with = strstr(first, "with:");
        if (with != NULL) {
            char *save, *w = strtok_r(with + 5, " \t\n*/", &save);
            for (int k = 0; w != NULL && k < 4; k++) {
                snprintf(extra[k], sizeof extra[k], "%s/%s", dir, w);
                ccargv[ccargc++] = extra[k];
                w                = strtok_r(NULL, " \t\n*/", &save);
            }
        }
        ccargv[ccargc] = NULL;
        tests++;
        char name[64];
        snprintf(name, sizeof name, "%.*s", (int)strlen(e.name) - 2, e.name);
        printf("\x1b[2m%s\x1b[0m\n", name);
        if (run(ccargv) != 0) {
            printf("\x1b[31mFAIL\x1b[0m %s: it did not compile\n", name);
            continue;
        }
        char *targv[] = { "/tmp/cctest", name, NULL };
        const int st  = run(targv);
        if (st == 0) {
            passed++;
        } else {
            printf("\x1b[31mFAIL\x1b[0m %s (status %d)\n", name, st);
        }
    }
    unlink("/tmp/cctest");
    /* the checks, as the tests counted them */
    long  checks = 0, failed = 0;
    FILE *f = fopen("/tmp/cctests.txt", "r");
    if (f != NULL) {
        char tname[64];
        long c, x;
        while (fscanf(f, "%63s %ld %ld", tname, &c, &x) == 3) {
            checks += c;
            failed += x;
        }
        fclose(f);
    }
    const uint64_t ms = (uptime_ns() - t0) / 1000000;
    printf("\n%s%d of %d tests passed\x1b[0m: %ld checks, %ld failed (%lu ms)\n",
           passed == tests ? "\x1b[32m" : "\x1b[31m", passed, tests, checks, failed, (unsigned long)ms);
    return passed == tests ? 0 : 1;
}
