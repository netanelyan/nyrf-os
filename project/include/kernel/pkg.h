/* Packages: programs to download and install, and to remove again
 * (kernel/lib/pkg.c) - for the shell's `pkg` and the Store.
 *
 * A package is name-version.npk: a gzipped ustar archive holding PKG, a
 * file of key=value lines that says what it is, and the files it installs,
 * by their paths under the prefix - bin/name, share/name/..., and
 * share/applications/name.app, the entry the launcher reads. The prefix
 * is ~/.local, on the home disk: / is a RAM filesystem made again from
 * the initrd at every boot, and a package has to outlast that.
 *
 * A repository is an index, packages.txt: a stanza of key=value lines a
 * package, blank lines between - name, title, version, summary, description,
 * category, size (installed), download (the .npk's), sha256, url and icon
 * (both relative to the index, or absolute), depends, exec, terminal. The
 * sources are the lines of ~/.config/pkg/sources, or, with no such file,
 * the project's own releases on GitHub. Their indexes are kept under
 * ~/.local/var/pkg/indexes; what is installed, with every file it put
 * down, under ~/.local/var/pkg/installed, so removing and upgrading are
 * exact. A download is checked against the index's SHA-256 before a byte
 * of it is unpacked.
 *
 * Everything here may wait on the network or the disk: call it from a
 * task that can block, never the desktop's. */
#ifndef NYRF_PKG_H
#define NYRF_PKG_H

#include <stddef.h>
#include <stdint.h>

#define PKG_PREFIX    "/home/root/.local"
#define PKG_VAR       PKG_PREFIX "/var/pkg"
#define PKG_SOURCES   "/home/root/.config/pkg/sources"
#define PKG_DEFAULT   "https://github.com/netanelyan/nyrf-os/releases/latest/download/packages.txt"
/* The packages that come with nyrf, in the initrd: offered after every
 * source's, so there is always something; their addresses are file:. */
#define PKG_BUILTIN   "/usr/share/packages/packages.txt"
#define PKG_SOURCES_MAX 8
#define PKG_URL_MAX     320

typedef struct {
    char     name[48];     /* what it is installed as, and run by */
    char     title[48];    /* what it is called, for people: "Snake"; the name if none */
    char     version[24];
    char     summary[120];
    char     description[640];
    char     category[32]; /* Games, Developer tools, Utilities, Internet */
    char     depends[128]; /* names, commas or spaces between */
    char     exec[96];     /* what starts it: a name in bin/, or a path */
    char     sha256[65];
    char     url[PKG_URL_MAX];  /* the .npk, absolute once read */
    char     icon[PKG_URL_MAX]; /* a PNG: absolute URL in an index; a path once installed */
    char     source[PKG_URL_MAX];
    uint64_t size;     /* installed */
    uint64_t download; /* the .npk */
    int      terminal; /* a program for the terminal, not a window of its own */
} pkg_info_t;

typedef struct {
    pkg_info_t *p;
    int         n, cap;
} pkg_list_t;

/* -- sources and indexes ---------------------------------------------------------- */

int  pkg_sources(char out[][PKG_URL_MAX], int max); /* how many */
int  pkg_source_add(const char *url);               /* 0, or -1 if there is no room */
int  pkg_source_remove(const char *url);            /* 0, or -1 if it was not there */

/* Every source's index fetched again. progress is told of each source as
 * it is done (error NULL if it worked). The number that worked. */
int pkg_update(void (*progress)(void *ctx, const char *source, int index, int total, int packages, const char *error),
               void *ctx);

/* What the kept indexes offer, and the built-in packages, each package at
 * its highest version. */
int  pkg_available(pkg_list_t *out);
int  pkg_builtin(void); /* how many packages came with nyrf */
/* What is installed, from its records. */
int  pkg_installed(pkg_list_t *out);
const pkg_info_t *pkg_find(const pkg_list_t *l, const char *name);
void pkg_list_free(pkg_list_t *l);
/* 1 if installed, and its version into version. */
int  pkg_is_installed(const char *name, char *version, size_t cap);
/* The icons of what the indexes offer, kept as ~/.local/var/pkg/icons/
 * name.png: the ones not there yet fetched now. How many there are. */
int  pkg_fetch_icons(void);
void pkg_icon_path(const char *name, char *out, size_t cap);
/* <0, 0, >0 as a is older, the same, newer: numbers compared as numbers. */
int  pkg_version_cmp(const char *a, const char *b);

/* -- installing ------------------------------------------------------------------- */

#define PKG_FETCHING   1
#define PKG_VERIFYING  2
#define PKG_UNPACKING  3
#define PKG_REMOVING   4

typedef struct {
    /* Told how far along: phase PKG_*, done of total (bytes or files). */
    void (*progress)(void *ctx, const char *name, int phase, uint64_t done, uint64_t total);
    void         *ctx;
    volatile int *cancel; /* may be NULL */
    char          error[192];
    char          done[160]; /* what was installed, names and versions */
} pkg_op_t;

/* name from the indexes, with what it depends on first: 0, or -1 and
 * op->error. Installed already at that version is not an error. */
int pkg_install(const char *name, pkg_op_t *op);
int pkg_install_file(const char *path, pkg_op_t *op); /* a .npk on this computer */
int pkg_remove(const char *name, pkg_op_t *op);
/* Every installed package the indexes have newer: how many were upgraded,
 * or -1 if one failed. */
int pkg_upgrade_all(pkg_op_t *op);

#endif /* NYRF_PKG_H */
