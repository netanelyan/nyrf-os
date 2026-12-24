/* Which nyrf this is: the version compiled in (kernel/version.c), from
 * make VERSION=..., which by default is what `git describe` says - a tag
 * such as v0.1.0 for a release, the tag and the commits since for a build
 * between two. update compares it with a release's manifest; About and
 * update status show it. */
#ifndef NYRF_VERSION_H
#define NYRF_VERSION_H

extern const char nyrf_version[];

#endif /* NYRF_VERSION_H */
