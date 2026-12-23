/* memset, memcpy and friends for the kernel. Declared in <kernel/string.h>.
 *
 * memset and memcpy existed before anything called them by name, because the
 * compiler may: GCC documents that even with -ffreestanding it can turn a fill or copy
 * loop into a call to memset or memcpy, and the kernel has no libc to supply
 * them. kernel/mm/pmm.c's bitmap fill is exactly such a loop. Without these,
 * the GCC toolchain would fail to link - or, worse, link against nothing and
 * fault.
 *
 * The bootloader has its own copies in boot/main.c; the two halves are built
 * for different ABIs and cannot share an object.
 *
 * Deliberately simple loops. The volatile-free pointers mean the
 * compiler could, in principle, recognise these very loops as memset and
 * memcpy and emit a call to themselves; clang and GCC both suppress that
 * inside a function with the same name, which is what makes this safe. */

#include <kernel/string.h>

#include <stddef.h>
#include <stdint.h>

/* POC 2 gave memset and memcpy a word-at-a-time path, and the reason is
 * timing rather than throughput: the shell copies and clears 2 KiB latency
 * histograms with interrupts off, so that no tick can update one halfway
 * through, and a byte loop made that copy the longest interrupts-off section
 * in the kernel. Eight bytes per iteration when both pointers allow it, then
 * the byte loop for whatever is left. */

void *memset(void *dest, int value, size_t count)
{
    unsigned char *d = dest;

    if (((uintptr_t)d & 7) == 0) {
        const uint64_t pattern = 0x0101010101010101ULL * (unsigned char)value;
        for (; count >= 8; count -= 8, d += 8) {
            *(uint64_t *)(void *)d = pattern;
        }
    }
    while (count--) {
        *d++ = (unsigned char)value;
    }
    return dest;
}

void *memcpy(void *dest, const void *src, size_t count)
{
    unsigned char       *d = dest;
    const unsigned char *s = src;

    if ((((uintptr_t)d | (uintptr_t)s) & 7) == 0) {
        for (; count >= 8; count -= 8, d += 8, s += 8) {
            *(uint64_t *)(void *)d = *(const uint64_t *)(const void *)s;
        }
    }
    while (count--) {
        *d++ = *s++;
    }
    return dest;
}

/* POC 2 additions: the terminal scrolls its cell grid with memmove, and the
 * shell compares command names. Still byte loops. */

void *memmove(void *dest, const void *src, size_t count)
{
    unsigned char       *d = dest;
    const unsigned char *s = src;

    /* Overlap is the reason memmove exists. Copying forwards is safe when
     * the destination starts below the source; otherwise each write would
     * clobber a byte not yet read, so copy backwards. */
    if (d < s) {
        while (count--) {
            *d++ = *s++;
        }
    } else if (d > s) {
        d += count;
        s += count;
        while (count--) {
            *--d = *--s;
        }
    }
    return dest;
}

int memcmp(const void *a, const void *b, size_t count)
{
    const unsigned char *x = a;
    const unsigned char *y = b;

    for (size_t i = 0; i < count; i++) {
        if (x[i] != y[i]) {
            return x[i] - y[i];
        }
    }
    return 0;
}

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (a[i] != b[i] || a[i] == '\0') {
            return (unsigned char)a[i] - (unsigned char)b[i];
        }
    }
    return 0;
}

char *strchr(const char *s, int c)
{
    for (;; s++) {
        if (*s == (char)c) {
            return (char *)s;
        }
        if (*s == '\0') {
            return NULL;
        }
    }
}

char *strrchr(const char *s, int c)
{
    const char *last = NULL;
    for (;; s++) {
        if (*s == (char)c) {
            last = s;
        }
        if (*s == '\0') {
            return (char *)last;
        }
    }
}

char *strstr(const char *s, const char *needle)
{
    const size_t n = strlen(needle);
    for (; *s != '\0'; s++) {
        if (strncmp(s, needle, n) == 0) {
            return (char *)s;
        }
    }
    return n == 0 ? (char *)s : NULL;
}

void *memchr(const void *s, int c, size_t n)
{
    const unsigned char *p = s;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == (unsigned char)c) {
            return (void *)(p + i);
        }
    }
    return NULL;
}
