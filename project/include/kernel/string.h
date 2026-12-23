/* The handful of C string and memory routines the kernel uses, implemented in
 * kernel/lib/string.c. There is no libc; these are written here so the
 * terminal and the shell can be ordinary C.
 *
 * Named <kernel/string.h> rather than <string.h> so that it can never be
 * mistaken for, or shadowed by, a hosted libc header.
 */
#ifndef NYRF_KSTRING_H
#define NYRF_KSTRING_H

#include <stddef.h>

void  *memset(void *dest, int value, size_t count);
void  *memcpy(void *dest, const void *src, size_t count);
void  *memmove(void *dest, const void *src, size_t count);
int    memcmp(const void *a, const void *b, size_t count);
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t count);
char  *strchr(const char *s, int c);
char  *strrchr(const char *s, int c);
void  *memchr(const void *s, int c, size_t n);
char  *strstr(const char *s, const char *needle);

#endif /* NYRF_KSTRING_H */
