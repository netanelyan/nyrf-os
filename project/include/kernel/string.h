/* Declarations for kernel/lib/string.c.
 *
 * Until the paging step nothing called these by name - they existed only for
 * the calls the compiler emits on its own. The page table code and the heap
 * now zero and copy memory deliberately, so they need a prototype.
 */
#ifndef NYRF_STRING_H
#define NYRF_STRING_H

#include <stddef.h>

void *memset(void *dest, int value, size_t count);
void *memcpy(void *dest, const void *src, size_t count);

#endif /* NYRF_STRING_H */
