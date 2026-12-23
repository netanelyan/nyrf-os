#ifndef NYRF_JSON_H
#define NYRF_JSON_H

#include <stddef.h>
#include <stdint.h>

/* JSON, read where it lies (kernel/lib/json.c): no tree is built. A value is
 * the span of text it takes; a path walks into it - "current.temperature_2m",
 * "daily.time.3" (a number is an index into an array). */

typedef struct {
    const char *p;
    size_t      n;
} json_t;

json_t json_doc(const char *text, size_t len);
int    json_get(json_t v, const char *path, json_t *out); /* 1 if the path leads somewhere */
int    json_count(json_t array);                          /* -1 if it is not an array */
/* A number in hundredths, as an integer: 21.47 is 2147. No floating point. */
int    json_num100(json_t v, int64_t *out);
int    json_str(json_t v, char *out, size_t cap); /* a string, unescaped; 0 if not one */

#endif /* NYRF_JSON_H */
