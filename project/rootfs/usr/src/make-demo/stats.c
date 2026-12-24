/* stats.c: mean, standard deviation, the range and the median. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "stats.h"

static int by_value(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

summary summarise(const double *values, int n)
{
    summary s;
    memset(&s, 0, sizeof s);
    s.n = n;
    if (n == 0) {
        return s;
    }
    double *sorted = malloc(sizeof(double) * (size_t)n);
    memcpy(sorted, values, sizeof(double) * (size_t)n);
    qsort(sorted, (size_t)n, sizeof(double), by_value);
    double sum = 0;
    for (int i = 0; i < n; i++) {
        sum += sorted[i];
    }
    s.mean = sum / n;
    double sq = 0;
    for (int i = 0; i < n; i++) {
        sq += (sorted[i] - s.mean) * (sorted[i] - s.mean);
    }
    s.stddev = sqrt(sq / n);
    s.min    = sorted[0];
    s.max    = sorted[n - 1];
    s.median = n % 2 ? sorted[n / 2] : (sorted[n / 2 - 1] + sorted[n / 2]) / 2;
    free(sorted);
    return s;
}
