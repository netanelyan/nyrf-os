/* The tools around the compiler, run as a person would: cc's messages and
 * options, cc -run, objects, as, make, c -e and a #! script - by their
 * exit statuses, and the files they write. Only on nyrf (it starts /bin's
 * programs); elsewhere it passes with nothing checked. */
#include "check.h"
#include <stdlib.h>
#ifdef __nyrf__
#include <nyrf.h>

static int run(const char *a0, const char *a1, const char *a2, const char *a3, const char *a4, const char *a5)
{
    char *argv[] = { (char *)a0, (char *)a1, (char *)a2, (char *)a3, (char *)a4, (char *)a5, NULL };
    const int pid = spawn(a0, argv);
    if (pid < 0) {
        return -1;
    }
    int status = -1;
    wait(pid, &status);
    return status;
}

static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    fputs(text, f);
    fclose(f);
}

static char *slurp(const char *path)
{
    static char buf[8192];
    buf[0]  = '\0';
    FILE *f = fopen(path, "r");
    if (f != NULL) {
        const size_t n = fread(buf, 1, sizeof buf - 1, f);
        buf[n]         = '\0';
        fclose(f);
    }
    return buf;
}

static int count(const char *s, const char *what)
{
    int n = 0;
    for (const char *p = strstr(s, what); p != NULL; p = strstr(p + 1, what)) {
        n++;
    }
    return n;
}

#endif

int main(void)
{
#ifdef __nyrf__
    mkdir("/tmp/cct");
    /* cc's messages: file:line:col, the line, a caret, and on after an error */
    put("/tmp/cct/bad.c", "#include <stdio.h>\n"
                          "int main(void)\n"
                          "{\n"
                          "    int x = nope;\n"
                          "    pritnf(\"%d\\n\", x);\n"
                          "    return y\n"
                          "}\n");
    CHECK_INT(run("cc", "-fsyntax-only", "-fdiagnostics-file=/tmp/cct/diag.txt", "/tmp/cct/bad.c", NULL, NULL), 1);
    char *d = slurp("/tmp/cct/diag.txt");
    CHECK(strstr(d, "/tmp/cct/bad.c:4:13: error: 'nope' is not declared") != NULL);
    CHECK(strstr(d, "    4 |     int x = nope;") != NULL);
    CHECK(strstr(d, "      |             ^~~~") != NULL);
    CHECK(strstr(d, "/tmp/cct/bad.c:5:5: warning: implicit declaration of function 'pritnf' (did you mean 'printf'?)") != NULL);
    CHECK(strstr(d, "/tmp/cct/bad.c:6:12: error: 'y' is not declared") != NULL);
    CHECK_INT(count(d, ": error: "), 2);
    put("/tmp/cct/good.c", "int main(void) { return 0; }\n");
    CHECK_INT(run("cc", "-fsyntax-only", "-fdiagnostics-file=/tmp/cct/diag.txt", "/tmp/cct/good.c", NULL, NULL), 0);
    CHECK_STR(slurp("/tmp/cct/diag.txt"), "");
    put("/tmp/cct/warn.c", "int main(void) { int unused; if (unused = 1) {} return 0; }\n");
    CHECK_INT(run("cc", "-fsyntax-only", "-Wall", "-fdiagnostics-file=/tmp/cct/diag.txt", "/tmp/cct/warn.c", NULL), 0);
    CHECK(strstr(slurp("/tmp/cct/diag.txt"), "warning: an assignment used as a condition") != NULL);
    CHECK_INT(run("cc", "-fsyntax-only", "-Wall", "-Werror", "-fdiagnostics-file=/tmp/cct/diag.txt", "/tmp/cct/warn.c"), 1);
    CHECK_INT(run("cc", "-fsyntax-only", "-w", "-fdiagnostics-file=/tmp/cct/diag.txt", "/tmp/cct/warn.c", NULL), 0);
    CHECK_STR(slurp("/tmp/cct/diag.txt"), "");

    /* cc -run: arguments in, the status out */
    put("/tmp/cct/args.c", "int main(int argc, char **argv) { return argc * 10 + (argv[1][0] - '0'); }\n");
    CHECK_INT(run("cc", "-run", "/tmp/cct/args.c", "7", "x", NULL), 37);

    /* a #! script */
    put("/tmp/cct/script.c", "#!/bin/cc -run\nint main(int argc, char **argv) { return argc; }\n");
    CHECK_INT(run("/tmp/cct/script.c", "a", "b", NULL, NULL, NULL), 3);

    /* objects: compiled apart, linked together */
    put("/tmp/cct/lib.c", "static int base = 40; int answer(int k) { return base + k; }\n");
    put("/tmp/cct/use.c", "int answer(int k); int main(void) { return answer(2); }\n");
    CHECK_INT(run("cc", "-c", "-o", "/tmp/cct/lib.o", "/tmp/cct/lib.c", NULL), 0);
    CHECK_INT(run("cc", "-c", "-o", "/tmp/cct/use.o", "/tmp/cct/use.c", NULL), 0);
    CHECK_INT(run("cc", "-o", "/tmp/cct/linked", "/tmp/cct/use.o", "/tmp/cct/lib.o", NULL), 0);
    CHECK_INT(run("/tmp/cct/linked", NULL, NULL, NULL, NULL, NULL), 42);
    CHECK_INT(run("cc", "-o", "/tmp/cct/linked2", "/tmp/cct/use.c", "/tmp/cct/lib.o", NULL), 0);
    CHECK_INT(run("/tmp/cct/linked2", NULL, NULL, NULL, NULL, NULL), 42);
    CHECK_INT(run("cc", "-fdiagnostics-file=/tmp/cct/diag.txt", "-o", "/tmp/cct/x", "/tmp/cct/use.c", NULL), 1);
    CHECK(strstr(slurp("/tmp/cct/diag.txt"), "undefined reference to 'answer'") != NULL);

    /* as: a program, and a function for C */
    put("/tmp/cct/exit.asm", "section .text\nglobal _start\n_start:\n    mov edi, 42\n    xor eax, eax\n    int 0x80\n");
    CHECK_INT(run("as", "-o", "/tmp/cct/exit", "/tmp/cct/exit.asm", NULL, NULL), 0);
    CHECK_INT(run("/tmp/cct/exit", NULL, NULL, NULL, NULL, NULL), 42);
    put("/tmp/cct/sq.asm", "section .text\nglobal square\nsquare:\n    mov rax, [rsp + 8]\n    imul rax, rax\n    ret\n");
    put("/tmp/cct/sq.c", "long square(long); int main(void) { return (int)square(9) - 70; }\n");
    CHECK_INT(run("as", "-c", "-o", "/tmp/cct/sq.o", "/tmp/cct/sq.asm", NULL), 0);
    CHECK_INT(run("cc", "-o", "/tmp/cct/sq", "/tmp/cct/sq.c", "/tmp/cct/sq.o", NULL), 0);
    CHECK_INT(run("/tmp/cct/sq", NULL, NULL, NULL, NULL, NULL), 11);
    put("/tmp/cct/badop.asm", "section .text\n_start:\n    mvo rax, 1\n");
    CHECK_INT(run("as", "-o", "/tmp/cct/badop", "/tmp/cct/badop.asm", NULL, NULL), 1);

    /* make: built once, then nothing to do, then again after a change */
    mkdir("/tmp/cct/mk");
    put("/tmp/cct/mk/Makefile", "prog: main.o\n\tcc -o $@ $^\n\techo built >> log\n"
                                "%.o: %.c\n\tcc -c -o $@ $<\n"
                                "clean:\n\trm -f prog main.o log\n");
    put("/tmp/cct/mk/main.c", "int main(void) { return 9; }\n");
    CHECK_INT(run("make", "-s", "-C", "/tmp/cct/mk", NULL, NULL), 0);
    CHECK_INT(run("/tmp/cct/mk/prog", NULL, NULL, NULL, NULL, NULL), 9);
    CHECK_INT(run("make", "-s", "-C", "/tmp/cct/mk", NULL, NULL), 0);
    CHECK_STR(slurp("/tmp/cct/mk/log"), "built\n"); /* the second make built nothing */
    CHECK_INT(run("make", "-s", "-C", "/tmp/cct/mk", "-B", NULL), 0);
    CHECK_STR(slurp("/tmp/cct/mk/log"), "built\nbuilt\n");
    CHECK_INT(run("make", "-s", "-C", "/tmp/cct/mk", "clean", NULL), 0);
    CHECK(fopen("/tmp/cct/mk/prog", "r") == NULL);
    CHECK_INT(run("make", "-s", "-C", "/tmp/cct/mk", "no-such-target", NULL), 2);

    /* c -e: one entry, its status the program's */
    CHECK_INT(run("c", "-e", "exit(5)", NULL, NULL, NULL), 5);
    CHECK_INT(run("c", "-e", "6 * 7", NULL, NULL, NULL), 0);
    CHECK_INT(run("c", "-e", "nope(", NULL, NULL, NULL), 1);
#endif
    return done("tools");
}
