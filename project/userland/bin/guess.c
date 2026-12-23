/* guess: a number from 1 to 100, in as few tries as you can. */
#include <nyrf.h>

int main(void)
{
    srand((uint32_t)uptime_ns());
    const int secret = (int)(rand() % 100) + 1;
    printf("I have a number from 1 to 100. Your guess? (Ctrl+D gives up)\n");
    char line[64];
    for (int tries = 1;; tries++) {
        printf("> ");
        if (readline(line, sizeof(line)) < 0) {
            printf("\nIt was %d.\n", secret);
            return 1;
        }
        const int g = atoi(line);
        if (g == secret) {
            printf("\x1b[32mYes!\x1b[0m %d, in %d %s.\n", secret, tries, tries == 1 ? "try" : "tries");
            return 0;
        }
        printf("%s\n", g < secret ? "Higher." : "Lower.");
    }
}
