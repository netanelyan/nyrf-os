/* hello: a program, in ring 3, in an address space of its own. */
#include <nyrf.h>

int main(int argc, char **argv)
{
    char cwd[256];
    getcwd(cwd, sizeof(cwd));
    printf("\x1b[1mHello from user space!\x1b[0m\n");
    printf("  I am process %d, running in ring 3 at %p, in %s\n", getpid(), (void *)main, cwd);
    printf("  my stack is near %p; the kernel's half of memory is closed to me\n", (void *)&argc);
    for (int i = 0; i < argc; i++) {
        printf("  argv[%d] = \"%s\"\n", i, argv[i]);
    }
    return 0;
}
