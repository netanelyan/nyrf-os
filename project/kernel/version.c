/* The version compiled in. See include/kernel/version.h.
 *
 * The Makefile passes it to this one file only, so that a new version
 * recompiles one object and relinks, rather than rebuilding everything. */

#include <kernel/version.h>

#ifndef NYRF_VERSION
#define NYRF_VERSION "unknown"
#endif

const char nyrf_version[] = NYRF_VERSION;
