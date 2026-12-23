/* DEFLATE, both ways (kernel/lib/zlib.c): what PNG images are compressed
 * with, and what a web server's gzip is.
 *
 * Inflating handles every block type - stored, fixed and dynamic Huffman -
 * inside the three wrappers: raw, zlib (RFC 1950, as PNG has it) and gzip
 * (RFC 1952, as HTTP has it), with their checksums checked. Deflating is the
 * small kind: LZ77 over a 32 KiB window through hash chains, in one block of
 * the fixed Huffman codes - a screenshot shrinks well with it, and the
 * code fits on a page. Integers only, as everything in the kernel. */
#ifndef NYRF_ZLIB_H
#define NYRF_ZLIB_H

#include <stddef.h>
#include <stdint.h>

#define ZLIB_RAW  0
#define ZLIB_ZLIB 1
#define ZLIB_GZIP 2

/* Decompresses in. With *out given, into it, at most cap bytes; with *out
 * NULL, into a buffer it kmallocs and grows, at most cap bytes, which the
 * caller kfrees. The length, or -1 if the data is damaged, does not fit, or
 * fails its checksum. */
int64_t zlib_inflate(int format, const uint8_t *in, size_t len, uint8_t **out, size_t cap);

/* Compresses in as a zlib stream into a kmalloc'd *out; its length, or -1. */
int64_t zlib_deflate(const uint8_t *in, size_t len, uint8_t **out);

uint32_t crc32_update(uint32_t crc, const void *p, size_t n); /* start from 0 */
uint32_t adler32_update(uint32_t adler, const void *p, size_t n); /* start from 1 */

#endif /* NYRF_ZLIB_H */
