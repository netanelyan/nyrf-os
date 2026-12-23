/* fault [null|kernel|div|code]: does what a broken program does, to show that
 * only the program ends - the system, and everything else on it, go on. */
#include <nyrf.h>

int main(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "null";
    printf("fault: about to %s...\n",
           strcmp(what, "kernel") == 0 ? "read the kernel's memory"
           : strcmp(what, "div") == 0  ? "divide by zero"
           : strcmp(what, "code") == 0 ? "write over its own code"
                                       : "write through a null pointer");
    if (strcmp(what, "kernel") == 0) {
        volatile uint64_t *k = (volatile uint64_t *)0xFFFFFFFF80100000ULL;
        printf("%lu\n", (unsigned long)*k);
    } else if (strcmp(what, "div") == 0) {
        volatile int seven = 7, zero = 0; /* not 1 / x: compilers turn that into a comparison */
        printf("%d\n", seven / zero);
    } else if (strcmp(what, "code") == 0) {
        volatile uint8_t *code = (volatile uint8_t *)(void *)main;
        *code = 0xC3;
    } else {
        volatile int *p = NULL;
        *p = 42;
    }
    puts("fault: still here? that should not happen");
    return 0;
}
