/* stats.h: what the three files of the demo share. */
#ifndef STATS_H
#define STATS_H

typedef struct {
    int    n;
    double mean, stddev, min, max, median;
} summary;

summary     summarise(const double *values, int n);
const char *format_summary(const summary *s, char *buf, int cap);

#endif
