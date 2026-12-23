/* Unpacking a ustar archive - the initrd - into the tree.
 *
 * ustar is the simplest archive there is that keeps directories and long
 * enough names: a 512-byte header per entry, then the contents padded to a
 * multiple of 512, then two zero blocks. Numbers are octal text. The Makefile
 * makes the archive with `tar --format=ustar` from rootfs/. */

#include <kernel/vfs.h>
#include <kernel/serial.h>
#include <kernel/string.h>

typedef struct {
    char name[100];
    char mode[8];
    char uid[8];
    char gid[8];
    char size[12];
    char mtime[12];
    char chksum[8];
    char typeflag;
    char linkname[100];
    char magic[6]; /* "ustar" and a NUL */
    char version[2];
    char uname[32];
    char gname[32];
    char devmajor[8];
    char devminor[8];
    char prefix[155]; /* the directories of a name longer than 100 */
    char pad[12];
} tar_header_t;

_Static_assert(sizeof(tar_header_t) == 512, "a ustar header is one block");

static uint64_t octal(const char *s, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n && s[i] >= '0' && s[i] <= '7'; i++) {
        v = v * 8 + (uint64_t)(s[i] - '0');
    }
    return v;
}

/* The path as the archive gives it, prefix and name joined, with the "./"
 * that `tar -C dir .` puts in front taken off. */
static void entry_path(const tar_header_t *h, char *out, size_t cap)
{
    size_t o = 0;
    for (int i = 0; i < 155 && h->prefix[i] != '\0' && o + 1 < cap; i++) {
        out[o++] = h->prefix[i];
    }
    if (o > 0 && o + 1 < cap) {
        out[o++] = '/';
    }
    for (int i = 0; i < 100 && h->name[i] != '\0' && o + 1 < cap; i++) {
        out[o++] = h->name[i];
    }
    out[o] = '\0';
    const char *s = out;
    while (s[0] == '.' && s[1] == '/') {
        s += 2;
    }
    memmove(out, s, strlen(s) + 1);
    size_t l = strlen(out);
    while (l > 0 && out[l - 1] == '/') {
        out[--l] = '\0'; /* "dir/" names a directory */
    }
}

int tar_unpack(const void *data, uint64_t len, vfs_node_t *dest)
{
    const uint8_t *p     = data;
    uint64_t       off   = 0;
    int            count = 0;

    while (off + 512 <= len) {
        const tar_header_t *h = (const tar_header_t *)(p + off);
        if (h->name[0] == '\0') {
            break; /* the zero blocks at the end */
        }
        if (memcmp(h->magic, "ustar", 5) != 0) {
            serial_puts("[tar]   not a ustar archive; stopped\n");
            return count ? count : VFS_EINVAL;
        }
        const uint64_t size = octal(h->size, 12);
        const uint64_t body = off + 512;
        if (body + size > len) {
            serial_puts("[tar]   archive cut short; stopped\n");
            return count;
        }

        char path[VFS_PATH_MAX];
        entry_path(h, path, sizeof(path));
        if (path[0] != '\0' && strcmp(path, ".") != 0) {
            vfs_node_t *n = NULL;
            if (h->typeflag == '5') {
                if (vfs_mkdir_p(path, dest) == VFS_OK) {
                    count++;
                }
            } else if (h->typeflag == '0' || h->typeflag == '\0') {
                /* Its directory first: an archive need not list it. */
                char dir[VFS_PATH_MAX];
                memcpy(dir, path, strlen(path) + 1);
                char *slash = NULL;
                for (char *c = dir; *c != '\0'; c++) {
                    if (*c == '/') {
                        slash = c;
                    }
                }
                if (slash != NULL) {
                    *slash = '\0';
                    vfs_mkdir_p(dir, dest);
                }
                int r = vfs_create(path, dest, VFS_FILE, &n);
                if (r == VFS_EEXIST) {
                    r = vfs_lookup(path, dest, &n);
                }
                if (r == VFS_OK && n != NULL) {
                    vfs_truncate(n, 0);
                    vfs_write(n, 0, p + body, size);
                    n->mtime = octal(h->mtime, 12);
                    count++;
                }
            }
            /* Links and devices mean nothing here, and are skipped. */
        }
        off = body + (size + 511) / 512 * 512;
    }
    return count;
}
