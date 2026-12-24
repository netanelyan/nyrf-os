/* fortune: a saying, picked by the clock - the one sample package whose
 * program is not in /bin, so it is found in ~/.local/bin by the path.
 * fortune -a prints them all. */
#include <nyrf.h>

static const char *const sayings[] = {
    "A program that waits on the network is a program on a task of its own.",
    "Measure first. The tick you did not measure is the one that was late.",
    "Every byte a thinking block holds goes back as it came.",
    "Damage only what changed, and only draw what was damaged.",
    "There are two programs here, and they meet exactly once.",
    "Ten runs of ten: one green run proves nothing.",
    "A file kept on the home disk outlives the RAM it was made in.",
    "The cheapest frame is the one not drawn.",
    "Halve the picture until it fits; the mipmaps keep it from shimmering.",
    "Refuse \"..\" before you write a byte.",
};

int main(int argc, char **argv)
{
    const int n = (int)(sizeof(sayings) / sizeof(sayings[0]));
    if (argc > 1 && strcmp(argv[1], "-a") == 0) {
        for (int i = 0; i < n; i++) {
            printf("%2d  %s\n", i + 1, sayings[i]);
        }
        return 0;
    }
    srand((uint32_t)(time() ^ uptime_ns()));
    printf("\x1b[36m%s\x1b[0m\n", sayings[rand() % (uint32_t)n]);
    return 0;
}
