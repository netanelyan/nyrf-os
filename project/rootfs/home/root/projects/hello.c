/* hello.c - a C file, to see edit's highlighting. */

#include <stdint.h>

static const char *greeting = "hello from nyrf OS";

int main(void)
{
    for (int i = 0; i < 3; i++) {
        print(greeting);   /* there is no compiler here - yet */
    }
    return 0;
}
