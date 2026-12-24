/* hello.c - a C program, compiled here on nyrf:
 *
 *   cc hello.c && ./hello world
 */

#include <stdio.h>
#include <stdint.h>

static const char *greeting = "hello from nyrf OS";

int main(int argc, char **argv)
{
    for (int i = 0; i < 3; i++) {
        printf("%s (%d)\n", greeting, i + 1);
    }
    for (int i = 1; i < argc; i++) {
        printf("  and to you, %s\n", argv[i]);
    }
    return 0;
}
