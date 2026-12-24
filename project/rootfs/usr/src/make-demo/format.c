/* format.c: a summary as a line of text. */
#include <stdio.h>
#include "stats.h"

const char *format_summary(const summary *s, char *buf, int cap)
{
    snprintf(buf, (size_t)cap, "n=%d mean=%.3f stddev=%.3f min=%g max=%g median=%g", s->n, s->mean, s->stddev, s->min,
             s->max, s->median);
    return buf;
}
