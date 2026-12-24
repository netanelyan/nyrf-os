/* main.c: the numbers from the command line, summarised. */
#include <stdio.h>
#include <stdlib.h>
#include "stats.h"

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: stats number...\n");
        return 1;
    }
    double *v = malloc(sizeof(double) * (size_t)(argc - 1));
    for (int i = 1; i < argc; i++) {
        v[i - 1] = strtod(argv[i], NULL);
    }
    summary s = summarise(v, argc - 1);
    char    line[128];
    puts(format_summary(&s, line, sizeof line));
    free(v);
    return 0;
}
