/* Archives: gzip and gunzip, tar, zip and unzip - so that files travel to
 * and from other computers in the shapes they already use.
 *
 *   gzip [-k] file...        file.gz in place of file (kept with -k)
 *   gunzip [-k] file.gz...   the other way
 *   tar -c[z]f out files...  a ustar archive, gzipped with z
 *   tar -t[z]f in            what is in one
 *   tar -x[z]f in [-C dir]   unpacked; gzip is seen by its magic either way
 *   zip out.zip files...     deflated where that is smaller, stored if not
 *   unzip [-l] in.zip [-d dir]
 *
 * All on zlib.c's inflate and deflate. Folders are walked whole. Unpacking
 * refuses absolute names and any ".." in them - no archive writes outside
 * where it is unpacked - and checks every CRC. */

#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/vfs.h>
#include <kernel/zlib.h>

#define ARCHIVE_MAX (128u * 1024 * 1024) /* what any one file may unpack to */

/* -- buffers ------------------------------------------------------------------------------ */

typedef struct {
    uint8_t *p;
    size_t   n, cap;
    int      bad;
} out_t;

static void o_put(out_t *o, const void *d, size_t n)
{
    if (o->bad) {
        return;
    }
    if (o->n + n > o->cap) {
        size_t cap = o->cap ? o->cap : 64 * 1024;
        while (cap < o->n + n) {
            cap *= 2;
        }
        uint8_t *np = kmalloc(cap);
        if (np == NULL) {
            o->bad = 1;
            return;
        }
        memcpy(np, o->p, o->n);
        kfree(o->p);
        o->p = np, o->cap = cap;
    }
    memcpy(o->p + o->n, d, n);
    o->n += n;
}

static void o_le16(out_t *o, uint32_t v)
{
    const uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    o_put(o, b, 2);
}

static void o_le32(out_t *o, uint32_t v)
{
    const uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    o_put(o, b, 4);
}

static uint32_t le16(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void human(char *out, size_t cap, uint64_t n)
{
    if (n < 1024) {
        ksnprintf(out, cap, "%lu B", (unsigned long)n);
    } else if (n < 1024 * 1024) {
        ksnprintf(out, cap, "%lu.%lu KB", (unsigned long)(n / 1024), (unsigned long)(n % 1024 * 10 / 1024));
    } else {
        ksnprintf(out, cap, "%lu.%lu MB", (unsigned long)(n >> 20), (unsigned long)((n & 0xFFFFF) * 10 >> 20));
    }
}

static int resolve(const char *p, char *out, size_t cap)
{
    return vfs_absolute(p, nysh_cwd(), out, cap) == VFS_OK;
}

/* A raw deflate stream of in: zlib's, without its header and checksum. */
static int64_t raw_deflate(const uint8_t *in, size_t n, uint8_t **out)
{
    uint8_t      *z;
    const int64_t zn = zlib_deflate(in, n, &z);
    if (zn < 6) {
        return -1;
    }
    memmove(z, z + 2, (size_t)zn - 6);
    *out = z;
    return zn - 6;
}

/* A name from inside an archive, made safe to unpack under dest: 0 if it
 * cannot be - absolute, or climbing with "..". */
static int safe_join(const char *dest, const char *name, char *out, size_t cap)
{
    if (name[0] == '/' || name[0] == '\\' || name[0] == '\0') {
        return 0;
    }
    for (const char *p = name; *p != '\0';) {
        const char *e = p;
        while (*e != '\0' && *e != '/' && *e != '\\') {
            e++;
        }
        if (e - p == 2 && p[0] == '.' && p[1] == '.') {
            return 0;
        }
        p = *e != '\0' ? e + 1 : e;
    }
    return ksnprintf(out, cap, "%s%s%s", dest, strcmp(dest, "/") == 0 ? "" : "/", name) < (int)cap;
}

/* The folders above path, made. */
static void parents(const char *path)
{
    char dir[VFS_PATH_MAX];
    ksnprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash != NULL && slash != dir) {
        *slash = '\0';
        vfs_mkdir_p(dir, NULL);
    }
}

/* -- gzip ---------------------------------------------------------------------------------- */

static int gzip_one(const char *arg, int keep)
{
    char path[VFS_PATH_MAX], gz[VFS_PATH_MAX + 4];
    if (!resolve(arg, path, sizeof(path))) {
        term_printf(C_RED "gzip: %s: no such file" C_RESET "\n", arg);
        return 1;
    }
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        term_printf(C_RED "gzip: %s: cannot be read (a folder? tar it first)" C_RESET "\n", arg);
        return 1;
    }
    uint8_t      *d = NULL;
    const int64_t dn = raw_deflate((const uint8_t *)data, len, &d);
    if (dn < 0) {
        kfree(data);
        term_printf(C_RED "gzip: %s: out of memory" C_RESET "\n", arg);
        return 1;
    }
    out_t o = { 0 };
    const uint8_t head[10] = { 0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3 }; /* deflate, no name, Unix */
    o_put(&o, head, 10);
    o_put(&o, d, (size_t)dn);
    o_le32(&o, crc32_update(0, data, len));
    o_le32(&o, (uint32_t)len);
    kfree(d);
    kfree(data);
    ksnprintf(gz, sizeof(gz), "%s.gz", path);
    const int r = o.bad ? VFS_ENOSPC : vfs_write_file(gz, NULL, o.p, o.n, 0);
    char a[24], b[24];
    human(a, sizeof(a), len);
    human(b, sizeof(b), o.n);
    kfree(o.p);
    if (r != VFS_OK) {
        term_printf(C_RED "gzip: %s.gz: %s" C_RESET "\n", arg, vfs_strerror(r));
        return 1;
    }
    if (!keep) {
        vfs_remove(path, NULL);
    }
    term_printf("  %s.gz " C_GREY "%s \xE2\x86\x92 %s" C_RESET "\n", arg, a, b);
    return 0;
}

static int gunzip_one(const char *arg, int keep)
{
    char path[VFS_PATH_MAX], plain[VFS_PATH_MAX];
    if (!resolve(arg, path, sizeof(path))) {
        term_printf(C_RED "gunzip: %s: no such file" C_RESET "\n", arg);
        return 1;
    }
    const size_t pl = strlen(path);
    ksnprintf(plain, sizeof(plain), "%s", path);
    if (pl > 3 && strcmp(path + pl - 3, ".gz") == 0) {
        plain[pl - 3] = '\0';
    } else if (pl > 4 && strcmp(path + pl - 4, ".tgz") == 0) {
        ksnprintf(plain + pl - 4, sizeof(plain) - (pl - 4), ".tar");
    } else {
        term_printf(C_RED "gunzip: %s: not a .gz name" C_RESET "\n", arg);
        return 1;
    }
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        term_printf(C_RED "gunzip: %s: cannot be read" C_RESET "\n", arg);
        return 1;
    }
    uint8_t      *out = NULL;
    const int64_t n   = zlib_inflate(ZLIB_GZIP, (const uint8_t *)data, len, &out, ARCHIVE_MAX);
    kfree(data);
    if (n < 0) {
        term_printf(C_RED "gunzip: %s: not gzip, or damaged" C_RESET "\n", arg);
        return 1;
    }
    const int r = vfs_write_file(plain, NULL, out, (uint64_t)n, 0);
    kfree(out);
    if (r != VFS_OK) {
        term_printf(C_RED "gunzip: %s" C_RESET "\n", vfs_strerror(r));
        return 1;
    }
    if (!keep) {
        vfs_remove(path, NULL);
    }
    char a[24];
    human(a, sizeof(a), (uint64_t)n);
    term_printf("  %s " C_GREY "%s" C_RESET "\n", plain, a);
    return 0;
}

static int cmd_gzip(int argc, char **argv)
{
    int keep = 0, status = 0, files = 0;
    const int un = strcmp(argv[0], "gunzip") == 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-k") == 0) {
            keep = 1;
        } else {
            status |= un ? gunzip_one(argv[i], keep) : gzip_one(argv[i], keep);
            files++;
        }
    }
    if (files == 0) {
        term_printf("usage: %s [-k] file...\n", argv[0]);
        return 2;
    }
    return status;
}

/* -- tar ------------------------------------------------------------------------------------- */

static void octal(char *f, size_t n, uint64_t v)
{
    f[n - 1] = '\0';
    for (size_t i = n - 1; i-- > 0;) {
        f[i] = (char)('0' + (v & 7));
        v >>= 3;
    }
}

/* One header: name (split into prefix and name where it is long), size,
 * when, and what it is. */
static int tar_header(out_t *o, const char *name, uint64_t size, uint64_t mtime, int dir)
{
    uint8_t h[512];
    memset(h, 0, sizeof(h));
    const size_t nl = strlen(name);
    if (nl < 100) {
        memcpy(h, name, nl);
    } else {
        const char *cut = NULL;
        for (const char *p = name; *p != '\0'; p++) {
            if (*p == '/' && (size_t)(p - name) < 155 && strlen(p + 1) < 100) {
                cut = p;
            }
        }
        if (cut == NULL) {
            return 0;
        }
        memcpy(h + 345, name, (size_t)(cut - name));
        memcpy(h, cut + 1, strlen(cut + 1));
    }
    octal((char *)h + 100, 8, dir ? 0755 : 0644);
    octal((char *)h + 108, 8, 0);
    octal((char *)h + 116, 8, 0);
    octal((char *)h + 124, 12, dir ? 0 : size);
    octal((char *)h + 136, 12, mtime);
    memset(h + 148, ' ', 8);
    h[156] = dir ? '5' : '0';
    memcpy(h + 257, "ustar", 6);
    h[263] = '0', h[264] = '0';
    uint32_t sum = 0;
    for (int i = 0; i < 512; i++) {
        sum += h[i];
    }
    octal((char *)h + 148, 7, sum);
    h[155] = ' ';
    o_put(o, h, 512);
    return 1;
}

static int tar_add(out_t *o, const char *path, const char *name, int *count)
{
    vfs_node_t *n;
    if (vfs_lookup(path, NULL, &n) != VFS_OK) {
        term_printf(C_RED "tar: %s: no such file" C_RESET "\n", name);
        return 1;
    }
    if (n->type == VFS_DIR) {
        char dname[VFS_PATH_MAX + 2];
        ksnprintf(dname, sizeof(dname), "%s/", name);
        tar_header(o, dname, 0, 0, 1);
        (*count)++;
        int status = 0;
        for (uint64_t i = 0;; i++) {
            vfs_dirent_t e;
            vfs_lock();
            const int more = vfs_readdir(n, i, &e);
            vfs_unlock();
            if (more <= 0) {
                break;
            }
            char cp[VFS_PATH_MAX], cn[VFS_PATH_MAX];
            ksnprintf(cp, sizeof(cp), "%s/%s", path, e.name);
            ksnprintf(cn, sizeof(cn), "%s/%s", name, e.name);
            status |= tar_add(o, cp, cn, count);
        }
        return status;
    }
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        term_printf(C_RED "tar: %s: cannot be read" C_RESET "\n", name);
        return 1;
    }
    if (!tar_header(o, name, len, 0, 0)) {
        kfree(data);
        term_printf(C_RED "tar: %s: the name is too long for a tar" C_RESET "\n", name);
        return 1;
    }
    o_put(o, data, len);
    static const uint8_t zeros[512];
    o_put(o, zeros, (512 - len % 512) % 512);
    kfree(data);
    (*count)++;
    return 0;
}

/* An archive's bytes, gunzipped if they are gzip. */
static uint8_t *load_archive(const char *arg, uint64_t *len, int *gz)
{
    char path[VFS_PATH_MAX];
    if (!resolve(arg, path, sizeof(path))) {
        return NULL;
    }
    char *data;
    if (vfs_read_file(path, NULL, &data, len) != VFS_OK) {
        return NULL;
    }
    *gz = *len >= 2 && (uint8_t)data[0] == 0x1f && (uint8_t)data[1] == 0x8b;
    if (!*gz) {
        return (uint8_t *)data;
    }
    uint8_t      *out = NULL;
    const int64_t n   = zlib_inflate(ZLIB_GZIP, (const uint8_t *)data, *len, &out, ARCHIVE_MAX);
    kfree(data);
    if (n < 0) {
        return NULL;
    }
    *len = (uint64_t)n;
    return out;
}

static uint64_t from_octal(const char *f, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n && f[i] >= '0' && f[i] <= '7'; i++) {
        v = v * 8 + (uint64_t)(f[i] - '0');
    }
    return v;
}

static int cmd_tar(int argc, char **argv)
{
    if (argc < 3 || argv[1][0] == '\0') {
        term_puts("usage: tar -c[z]f out.tar files... | tar -t[z]f in.tar | tar -x[z]f in.tar [-C dir]\n");
        return 2;
    }
    const char *flags = argv[1][0] == '-' ? argv[1] + 1 : argv[1];
    const int   create = strchr(flags, 'c') != NULL, list = strchr(flags, 't') != NULL, extract = strchr(flags, 'x') != NULL;
    const int   z = strchr(flags, 'z') != NULL;
    const char *file = argv[2];
    if (create + list + extract != 1 || strchr(flags, 'f') == NULL) {
        term_puts("tar: one of c, t or x, and f with the archive's name\n");
        return 2;
    }
    if (create) {
        out_t o = { 0 };
        int   status = 0, count = 0;
        for (int i = 3; i < argc; i++) {
            char path[VFS_PATH_MAX];
            if (!resolve(argv[i], path, sizeof(path))) {
                continue;
            }
            /* The name as given, without a leading / or ./ */
            const char *name = argv[i];
            while (*name == '/' || (name[0] == '.' && name[1] == '/')) {
                name += *name == '/' ? 1 : 2;
            }
            status |= tar_add(&o, path, name[0] != '\0' ? name : "root", &count);
        }
        static const uint8_t zeros[1024];
        o_put(&o, zeros, 1024);
        uint8_t *bytes = o.p;
        size_t   n     = o.n;
        out_t    g     = { 0 };
        if (z && !o.bad) {
            uint8_t      *d = NULL;
            const int64_t dn = raw_deflate(o.p, o.n, &d);
            const uint8_t head[10] = { 0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3 };
            o_put(&g, head, 10);
            o_put(&g, d, dn > 0 ? (size_t)dn : 0);
            o_le32(&g, crc32_update(0, o.p, o.n));
            o_le32(&g, (uint32_t)o.n);
            kfree(d);
            bytes = g.p, n = g.n;
        }
        char out[VFS_PATH_MAX];
        const int r = !resolve(file, out, sizeof(out)) ? VFS_ENOENT
                      : o.bad || g.bad                  ? VFS_ENOSPC
                                                        : vfs_write_file(out, NULL, bytes, n, 0);
        char sz[24];
        human(sz, sizeof(sz), n);
        kfree(o.p);
        kfree(g.p);
        if (r != VFS_OK) {
            term_printf(C_RED "tar: %s: %s" C_RESET "\n", file, vfs_strerror(r));
            return 1;
        }
        term_printf(C_GREEN "\xE2\x9C\x94" C_RESET " %s: %d entr%s, %s\n", file, count, count == 1 ? "y" : "ies", sz);
        return status;
    }
    uint64_t len;
    int      gz;
    uint8_t *data = load_archive(file, &len, &gz);
    if (data == NULL) {
        term_printf(C_RED "tar: %s: cannot be read%s" C_RESET "\n", file, z ? ", or not gzip" : "");
        return 1;
    }
    if (list) {
        int count = 0;
        for (uint64_t off = 0; off + 512 <= len && data[off] != 0; count++) {
            const char    *h    = (const char *)data + off;
            const uint64_t size = from_octal(h + 124, 12);
            char           name[260];
            if (h[345] != '\0') {
                ksnprintf(name, sizeof(name), "%.155s/%.100s", h + 345, h);
            } else {
                ksnprintf(name, sizeof(name), "%.100s", h);
            }
            char sz[24];
            human(sz, sizeof(sz), size);
            term_printf("  %-50s " C_GREY "%s" C_RESET "\n", name, h[156] == '5' ? "folder" : sz);
            off += 512 + (size + 511) / 512 * 512;
        }
        kfree(data);
        term_printf(C_GREY "%d entr%s%s" C_RESET "\n", count, count == 1 ? "y" : "ies", gz ? ", gzipped" : "");
        return 0;
    }
    /* Into the folder given, or here; every name checked first. */
    char dest[VFS_PATH_MAX];
    ksnprintf(dest, sizeof(dest), "%s", nysh_cwd());
    if (argc > 4 && strcmp(argv[3], "-C") == 0 && !resolve(argv[4], dest, sizeof(dest))) {
        kfree(data);
        return 1;
    }
    vfs_mkdir_p(dest, NULL);
    for (uint64_t off = 0; off + 512 <= len && data[off] != 0;) {
        const char *h = (const char *)data + off;
        char        name[260], check[VFS_PATH_MAX];
        if (h[345] != '\0') {
            ksnprintf(name, sizeof(name), "%.155s/%.100s", h + 345, h);
        } else {
            ksnprintf(name, sizeof(name), "%.100s", h);
        }
        if (!safe_join(dest, name, check, sizeof(check))) {
            kfree(data);
            term_printf(C_RED "tar: %s: a name that would land outside %s - not unpacking any of it" C_RESET "\n", name,
                        dest);
            return 1;
        }
        off += 512 + (from_octal(h + 124, 12) + 511) / 512 * 512;
    }
    vfs_node_t *d;
    int         n = -1;
    if (vfs_lookup(dest, NULL, &d) == VFS_OK) {
        n = tar_unpack(data, len, d);
    }
    kfree(data);
    if (n < 0) {
        term_printf(C_RED "tar: %s: not a tar this understands" C_RESET "\n", file);
        return 1;
    }
    term_printf(C_GREEN "\xE2\x9C\x94" C_RESET " %d entr%s into %s\n", n, n == 1 ? "y" : "ies", dest);
    return 0;
}

/* -- zip --------------------------------------------------------------------------------------- */

typedef struct {
    out_t files, central;
    int   count;
} zip_t;

static void zip_entry(zip_t *z, const char *name, const uint8_t *data, size_t len, int dir)
{
    const uint32_t crc = dir ? 0 : crc32_update(0, data, len);
    uint8_t       *d   = NULL;
    int64_t        dn  = dir || len == 0 ? -1 : raw_deflate(data, len, &d);
    const int      deflated = dn >= 0 && (size_t)dn < len;
    const uint8_t *body     = deflated ? d : data;
    const size_t   bn       = dir ? 0 : deflated ? (size_t)dn : len;
    const uint32_t at       = (uint32_t)z->files.n;
    const size_t   nl       = strlen(name);
    /* The local header, then the bytes. */
    o_le32(&z->files, 0x04034b50);
    o_le16(&z->files, 20);
    o_le16(&z->files, 0x0800); /* names in UTF-8 */
    o_le16(&z->files, deflated ? 8 : 0);
    o_le16(&z->files, 0), o_le16(&z->files, 0x21); /* 1980-01-01 00:00 */
    o_le32(&z->files, crc);
    o_le32(&z->files, (uint32_t)bn);
    o_le32(&z->files, (uint32_t)len);
    o_le16(&z->files, (uint32_t)nl);
    o_le16(&z->files, 0);
    o_put(&z->files, name, nl);
    o_put(&z->files, body, bn);
    /* And its line in the central directory. */
    o_le32(&z->central, 0x02014b50);
    o_le16(&z->central, 0x0314); /* made on Unix, version 2.0 */
    o_le16(&z->central, 20);
    o_le16(&z->central, 0x0800);
    o_le16(&z->central, deflated ? 8 : 0);
    o_le16(&z->central, 0), o_le16(&z->central, 0x21);
    o_le32(&z->central, crc);
    o_le32(&z->central, (uint32_t)bn);
    o_le32(&z->central, (uint32_t)len);
    o_le16(&z->central, (uint32_t)nl);
    o_le16(&z->central, 0), o_le16(&z->central, 0), o_le16(&z->central, 0), o_le16(&z->central, 0);
    o_le32(&z->central, dir ? 0x41ED0010u : 0x81A40000u); /* drwxr-xr-x / -rw-r--r-- */
    o_le32(&z->central, at);
    o_put(&z->central, name, nl);
    kfree(d);
    z->count++;
}

static int zip_add(zip_t *z, const char *path, const char *name)
{
    vfs_node_t *n;
    if (vfs_lookup(path, NULL, &n) != VFS_OK) {
        term_printf(C_RED "zip: %s: no such file" C_RESET "\n", name);
        return 1;
    }
    if (n->type == VFS_DIR) {
        char dname[VFS_PATH_MAX + 2];
        ksnprintf(dname, sizeof(dname), "%s/", name);
        zip_entry(z, dname, NULL, 0, 1);
        int status = 0;
        for (uint64_t i = 0;; i++) {
            vfs_dirent_t e;
            vfs_lock();
            const int more = vfs_readdir(n, i, &e);
            vfs_unlock();
            if (more <= 0) {
                break;
            }
            char cp[VFS_PATH_MAX], cn[VFS_PATH_MAX];
            ksnprintf(cp, sizeof(cp), "%s/%s", path, e.name);
            ksnprintf(cn, sizeof(cn), "%s/%s", name, e.name);
            status |= zip_add(z, cp, cn);
        }
        return status;
    }
    char    *data;
    uint64_t len;
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        term_printf(C_RED "zip: %s: cannot be read" C_RESET "\n", name);
        return 1;
    }
    zip_entry(z, name, (const uint8_t *)data, len, 0);
    kfree(data);
    return 0;
}

static int cmd_zip(int argc, char **argv)
{
    if (argc < 3) {
        term_puts("usage: zip out.zip files...\n");
        return 2;
    }
    zip_t z;
    memset(&z, 0, sizeof(z));
    int status = 0;
    for (int i = 2; i < argc; i++) {
        char path[VFS_PATH_MAX];
        if (!resolve(argv[i], path, sizeof(path))) {
            continue;
        }
        const char *name = argv[i];
        while (*name == '/' || (name[0] == '.' && name[1] == '/')) {
            name += *name == '/' ? 1 : 2;
        }
        status |= zip_add(&z, path, name[0] != '\0' ? name : "root");
    }
    const uint32_t cd_at = (uint32_t)z.files.n, cd_len = (uint32_t)z.central.n;
    o_put(&z.files, z.central.p, z.central.n);
    o_le32(&z.files, 0x06054b50);
    o_le16(&z.files, 0), o_le16(&z.files, 0);
    o_le16(&z.files, (uint32_t)z.count), o_le16(&z.files, (uint32_t)z.count);
    o_le32(&z.files, cd_len);
    o_le32(&z.files, cd_at);
    o_le16(&z.files, 0);
    char out[VFS_PATH_MAX];
    const int r = !resolve(argv[1], out, sizeof(out)) ? VFS_ENOENT
                  : z.files.bad || z.central.bad      ? VFS_ENOSPC
                                                      : vfs_write_file(out, NULL, z.files.p, z.files.n, 0);
    char sz[24];
    human(sz, sizeof(sz), z.files.n);
    kfree(z.files.p);
    kfree(z.central.p);
    if (r != VFS_OK) {
        term_printf(C_RED "zip: %s: %s" C_RESET "\n", argv[1], vfs_strerror(r));
        return 1;
    }
    term_printf(C_GREEN "\xE2\x9C\x94" C_RESET " %s: %d entr%s, %s\n", argv[1], z.count, z.count == 1 ? "y" : "ies", sz);
    return status;
}

static int cmd_unzip(int argc, char **argv)
{
    int         list = 0;
    const char *file = NULL, *to = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-l") == 0) {
            list = 1;
        } else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            to = argv[++i];
        } else {
            file = argv[i];
        }
    }
    if (file == NULL) {
        term_puts("usage: unzip [-l] in.zip [-d dir]\n");
        return 2;
    }
    char path[VFS_PATH_MAX];
    char    *raw;
    uint64_t len;
    if (!resolve(file, path, sizeof(path)) || vfs_read_file(path, NULL, &raw, &len) != VFS_OK) {
        term_printf(C_RED "unzip: %s: cannot be read" C_RESET "\n", file);
        return 1;
    }
    const uint8_t *data = (const uint8_t *)raw;
    /* The end record, from the back - past a comment of up to 64 KiB. */
    int64_t eocd = -1;
    for (int64_t i = (int64_t)len - 22; i >= 0 && i >= (int64_t)len - 22 - 65535; i--) {
        if (le32(data + i) == 0x06054b50) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) {
        kfree(raw);
        term_printf(C_RED "unzip: %s: not a zip" C_RESET "\n", file);
        return 1;
    }
    const uint32_t entries = le16(data + eocd + 10), cd_at = le32(data + eocd + 16);
    char           dest[VFS_PATH_MAX];
    ksnprintf(dest, sizeof(dest), "%s", nysh_cwd());
    if (to != NULL && !resolve(to, dest, sizeof(dest))) {
        kfree(raw);
        return 1;
    }
    int      done = 0, status = 0;
    uint64_t total = 0;
    for (uint32_t e = 0, at = cd_at; e < entries && at + 46 <= len; e++) {
        const uint8_t *c = data + at;
        if (le32(c) != 0x02014b50) {
            status = 1;
            break;
        }
        const uint32_t method = le16(c + 10), crc = le32(c + 16), csize = le32(c + 20), usize = le32(c + 24);
        const uint32_t nl = le16(c + 28), xl = le16(c + 30), cl = le16(c + 32), local = le32(c + 42);
        char           name[VFS_PATH_MAX];
        ksnprintf(name, sizeof(name), "%.*s", (int)(nl < VFS_PATH_MAX - 1 ? nl : VFS_PATH_MAX - 1), (const char *)c + 46);
        at += 46 + nl + xl + cl;
        const int dir = nl > 0 && name[nl - 1] == '/';
        char      sz[24];
        human(sz, sizeof(sz), usize);
        if (list) {
            term_printf("  %-50s " C_GREY "%s" C_RESET "\n", name, dir ? "folder" : sz);
            total += usize;
            done++;
            continue;
        }
        char out[VFS_PATH_MAX];
        if (!safe_join(dest, name, out, sizeof(out))) {
            term_printf(C_RED "unzip: %s: a name that would land outside %s - skipped" C_RESET "\n", name, dest);
            status = 1;
            continue;
        }
        if (dir) {
            vfs_mkdir_p(out, NULL);
            continue;
        }
        if (local + 30 > len || le32(data + local) != 0x04034b50) {
            status = 1;
            continue;
        }
        const uint64_t body = local + 30 + le16(data + local + 26) + le16(data + local + 28);
        if (body + csize > len || usize > ARCHIVE_MAX) {
            status = 1;
            continue;
        }
        uint8_t *bytes = NULL;
        int64_t  n     = -1;
        if (method == 0) {
            bytes = kmalloc(csize + 1);
            if (bytes != NULL) {
                memcpy(bytes, data + body, csize);
                n = csize;
            }
        } else if (method == 8) {
            n = zlib_inflate(ZLIB_RAW, data + body, csize, &bytes, usize + 1);
        } else {
            term_printf(C_RED "unzip: %s: compressed a way this does not know (method %u)" C_RESET "\n", name, method);
            status = 1;
            continue;
        }
        if (n != (int64_t)usize || crc32_update(0, bytes, (size_t)n) != crc) {
            kfree(bytes);
            term_printf(C_RED "unzip: %s: damaged (its CRC does not match)" C_RESET "\n", name);
            status = 1;
            continue;
        }
        parents(out);
        const int r = vfs_write_file(out, NULL, bytes, (uint64_t)n, 0);
        kfree(bytes);
        if (r != VFS_OK) {
            term_printf(C_RED "unzip: %s: %s" C_RESET "\n", name, vfs_strerror(r));
            status = 1;
            continue;
        }
        term_printf("  %s " C_GREY "%s" C_RESET "\n", name, sz);
        done++;
    }
    kfree(raw);
    if (list) {
        char sz[24];
        human(sz, sizeof(sz), total);
        term_printf(C_GREY "%d entr%s, %s unpacked" C_RESET "\n", done, done == 1 ? "y" : "ies", sz);
    } else {
        term_printf(C_GREEN "\xE2\x9C\x94" C_RESET " %d file%s into %s\n", done, done == 1 ? "" : "s", dest);
    }
    return status;
}

const command_t cmds_archive[] = {
    { "gzip",   "[-k] file...",            "compress: file.gz in place of file",        "files", cmd_gzip, NULL, 0 },
    { "gunzip", "[-k] file.gz...",         "decompress a .gz",                          "files", cmd_gzip, NULL, 0 },
    { "tar",    "-c|t|x[z]f archive ...",  "make, list or unpack a tar (z: gzipped)",   "files", cmd_tar, NULL, 0 },
    { "zip",    "out.zip files...",        "make a zip, folders and all",               "files", cmd_zip, NULL, 0 },
    { "unzip",  "[-l] in.zip [-d dir]",    "unpack or list a zip",                      "files", cmd_unzip, NULL, 0 },
};
const int cmds_archive_count = (int)(sizeof(cmds_archive) / sizeof(cmds_archive[0]));
