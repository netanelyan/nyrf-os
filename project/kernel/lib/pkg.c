/* Packages. See include/kernel/pkg.h.
 *
 * Installing is: the index says where the .npk is and what its SHA-256
 * must be; it is downloaded whole into memory, hashed, gunzipped
 * (zlib.c), and its ustar entries walked. PKG among them says what the
 * package is; every other entry is a file under the prefix. A name that is
 * absolute, or climbs with "..", is refused before anything is written, so
 * a package can only ever put files under ~/.local. An older version is
 * removed first, by its record, then the new one's files are written and
 * its record - PKG's fields and a file= line for each file - last, so a
 * record only exists for a package wholly installed.
 *
 * Removing reads the record back: each file it lists goes, then any
 * directory of the package's left empty, then the record.
 *
 * The packages a build makes also come with nyrf, in the initrd at
 * /usr/share/packages: an index and its .npk files, read where they lie
 * (file: addresses) and offered after every source's, so the Store has
 * something to offer with no network and no catalogue online - and a
 * USB stick's home has them installed already (tools/nyrfimg.py). */

#include <kernel/crypto.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/http.h>
#include <kernel/pkg.h>
#include <kernel/string.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>
#include <kernel/zlib.h>

#define INDEXES      PKG_VAR "/indexes"
#define INSTALLED    PKG_VAR "/installed"
#define NPK_MAX      (96u * 1024 * 1024)
#define UNPACKED_MAX (256u * 1024 * 1024)

/* -- small pieces -------------------------------------------------------------------- */

static void copy(char *dst, size_t cap, const char *s, size_t n)
{
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == ' ')) {
        n--;
    }
    while (n > 0 && *s == ' ') {
        s++, n--;
    }
    n = n < cap - 1 ? n : cap - 1;
    memcpy(dst, s, n);
    dst[n] = '\0';
}

static uint64_t number(const char *s, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n && s[i] >= '0' && s[i] <= '9'; i++) {
        v = v * 10 + (uint64_t)(s[i] - '0');
    }
    return v;
}

/* One key=value line into a package's fields; 1 if the key was one. */
static int field(pkg_info_t *p, const char *line, size_t n)
{
    const char *eq = memchr(line, '=', n);
    if (eq == NULL) {
        return 0;
    }
    const size_t k = (size_t)(eq - line), vn = n - k - 1;
    const char  *v = eq + 1;
#define KEY(s) (k == sizeof(s) - 1 && memcmp(line, s, k) == 0)
    if (KEY("name")) {
        copy(p->name, sizeof(p->name), v, vn);
    } else if (KEY("title")) {
        copy(p->title, sizeof(p->title), v, vn);
    } else if (KEY("version")) {
        copy(p->version, sizeof(p->version), v, vn);
    } else if (KEY("summary")) {
        copy(p->summary, sizeof(p->summary), v, vn);
    } else if (KEY("description")) {
        /* Several lines of it are one description, a space between. */
        const size_t at = strlen(p->description);
        if (at > 0 && at + 2 < sizeof(p->description)) {
            p->description[at] = ' ';
            copy(p->description + at + 1, sizeof(p->description) - at - 1, v, vn);
        } else if (at == 0) {
            copy(p->description, sizeof(p->description), v, vn);
        }
    } else if (KEY("category")) {
        copy(p->category, sizeof(p->category), v, vn);
    } else if (KEY("depends")) {
        copy(p->depends, sizeof(p->depends), v, vn);
    } else if (KEY("exec")) {
        copy(p->exec, sizeof(p->exec), v, vn);
    } else if (KEY("sha256")) {
        copy(p->sha256, sizeof(p->sha256), v, vn);
    } else if (KEY("url")) {
        copy(p->url, sizeof(p->url), v, vn);
    } else if (KEY("icon")) {
        copy(p->icon, sizeof(p->icon), v, vn);
    } else if (KEY("source")) {
        copy(p->source, sizeof(p->source), v, vn);
    } else if (KEY("size")) {
        p->size = number(v, vn);
    } else if (KEY("download")) {
        p->download = number(v, vn);
    } else if (KEY("terminal")) {
        p->terminal = vn > 0 && (v[0] == '1' || v[0] == 'y' || v[0] == 't');
    } else {
        return 0;
    }
#undef KEY
    return 1;
}

static int valid_name(const char *s)
{
    if (s[0] == '\0' || s[0] == '.' || s[0] == '-') {
        return 0;
    }
    for (; *s != '\0'; s++) {
        const char c = *s;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
              c == '.' || c == '+')) {
            return 0;
        }
    }
    return 1;
}

static pkg_info_t *list_add(pkg_list_t *l)
{
    if (l->n == l->cap) {
        const int   cap = l->cap > 0 ? l->cap * 2 : 16;
        pkg_info_t *p   = kzalloc(sizeof(pkg_info_t) * (size_t)cap);
        if (p == NULL) {
            return NULL;
        }
        if (l->p != NULL) {
            memcpy(p, l->p, sizeof(pkg_info_t) * (size_t)l->n);
            kfree(l->p);
        }
        l->p   = p;
        l->cap = cap;
    }
    pkg_info_t *p = &l->p[l->n++];
    memset(p, 0, sizeof(*p));
    return p;
}

void pkg_list_free(pkg_list_t *l)
{
    kfree(l->p);
    l->p   = NULL;
    l->n   = 0;
    l->cap = 0;
}

const pkg_info_t *pkg_find(const pkg_list_t *l, const char *name)
{
    for (int i = 0; i < l->n; i++) {
        if (strcmp(l->p[i].name, name) == 0) {
            return &l->p[i];
        }
    }
    return NULL;
}

int pkg_version_cmp(const char *a, const char *b)
{
    while (*a != '\0' || *b != '\0') {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            uint64_t x = 0, y = 0;
            while (*a >= '0' && *a <= '9') {
                x = x * 10 + (uint64_t)(*a++ - '0');
            }
            while (*b >= '0' && *b <= '9') {
                y = y * 10 + (uint64_t)(*b++ - '0');
            }
            if (x != y) {
                return x < y ? -1 : 1;
            }
            continue;
        }
        if (*a != *b) {
            /* A part more is newer: 1.0.1 after 1.0; a letter after a stop. */
            return *a == '\0' ? -1 : *b == '\0' ? 1 : (unsigned char)*a < (unsigned char)*b ? -1 : 1;
        }
        a++, b++;
    }
    return 0;
}

/* -- sources -------------------------------------------------------------------------- */

int pkg_sources(char out[][PKG_URL_MAX], int max)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(PKG_SOURCES, NULL, &data, &len) != VFS_OK) {
        ksnprintf(out[0], PKG_URL_MAX, "%s", PKG_DEFAULT);
        return max > 0 ? 1 : 0;
    }
    int n = 0;
    for (const char *line = data; line < data + len && n < max;) {
        const char *end = line;
        while (end < data + len && *end != '\n') {
            end++;
        }
        copy(out[n], PKG_URL_MAX, line, (size_t)(end - line));
        if (out[n][0] != '\0' && out[n][0] != '#') {
            n++;
        }
        line = end + 1;
    }
    kfree(data);
    return n;
}

static int write_sources(char list[][PKG_URL_MAX], int n)
{
    char *text = kmalloc((size_t)PKG_SOURCES_MAX * (PKG_URL_MAX + 1) + 128);
    if (text == NULL) {
        return -1;
    }
    size_t o = (size_t)ksnprintf(text, 128, "# Where packages come from: an index a line, in order.\n");
    for (int i = 0; i < n; i++) {
        o += (size_t)ksnprintf(text + o, PKG_URL_MAX + 2, "%s\n", list[i]);
    }
    vfs_mkdir_p("/home/root/.config/pkg", NULL);
    const int e = vfs_write_file(PKG_SOURCES, NULL, text, o, 0);
    kfree(text);
    return e == VFS_OK ? 0 : -1;
}

int pkg_source_add(const char *url)
{
    static char list[PKG_SOURCES_MAX][PKG_URL_MAX];
    int         n = pkg_sources(list, PKG_SOURCES_MAX);
    for (int i = 0; i < n; i++) {
        if (strcmp(list[i], url) == 0) {
            return 0;
        }
    }
    if (n >= PKG_SOURCES_MAX) {
        return -1;
    }
    ksnprintf(list[n++], PKG_URL_MAX, "%s", url);
    return write_sources(list, n);
}

int pkg_source_remove(const char *url)
{
    static char list[PKG_SOURCES_MAX][PKG_URL_MAX];
    int         n = pkg_sources(list, PKG_SOURCES_MAX), found = 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(list[i], url) == 0) {
            memmove(list[i], list[i + 1], (size_t)(n - i - 1) * PKG_URL_MAX);
            n--, i--, found = 1;
        }
    }
    return found ? write_sources(list, n) : -1;
}

/* -- downloading ------------------------------------------------------------------------ */

typedef struct {
    uint8_t   *p;
    size_t     n, cap;
    pkg_op_t  *op;
    const char *name;
    uint64_t   expect;
    int        oom;
} fetch_t;

static int on_data(void *ctx, const uint8_t *p, size_t n)
{
    fetch_t *f = ctx;
    if (f->n + n > NPK_MAX) {
        f->oom = 1;
        return 1;
    }
    if (f->n + n > f->cap) {
        size_t cap = f->cap > 0 ? f->cap * 2 : 64 * 1024;
        while (cap < f->n + n) {
            cap *= 2;
        }
        uint8_t *q = kmalloc(cap);
        if (q == NULL) {
            f->oom = 1;
            return 1;
        }
        if (f->p != NULL) {
            memcpy(q, f->p, f->n);
            kfree(f->p);
        }
        f->p   = q;
        f->cap = cap;
    }
    memcpy(f->p + f->n, p, n);
    f->n += n;
    if (f->op != NULL && f->op->progress != NULL) {
        f->op->progress(f->op->ctx, f->name, PKG_FETCHING, f->n, f->expect);
    }
    return f->op != NULL && f->op->cancel != NULL && *f->op->cancel;
}

/* url's body, whole, into *out: its length, or -1 and why into err. A
 * file: address is a file on this computer: the built-in packages. */
static int64_t fetch(const char *url, const char *name, uint64_t expect, pkg_op_t *op, uint8_t **out, char *err, size_t cap)
{
    if (strncmp(url, "file:", 5) == 0) {
        char    *data;
        uint64_t len;
        const int e = vfs_read_file(url + 5, NULL, &data, &len);
        if (e != VFS_OK) {
            ksnprintf(err, cap, "%s: %s", url + 5, vfs_strerror(e));
            return -1;
        }
        if (op != NULL && op->progress != NULL) {
            op->progress(op->ctx, name, PKG_FETCHING, len, len);
        }
        *out = (uint8_t *)data;
        return (int64_t)len;
    }
    fetch_t          f = { .op = op, .name = name, .expect = expect };
    const http_req_t q = { .method = "GET", .url = url, .max = 1u << 20, .timeout_ms = 30000, .on_data = on_data, .ctx = &f };
    http_response_t  r;
    const int        e = http_send(&q, &r);
    int64_t          result = -1;
    if (e != 0) {
        ksnprintf(err, cap, "%s", r.error[0] != '\0' ? r.error : "no answer");
    } else if (r.status != 200) {
        ksnprintf(err, cap, "the server answered %d", r.status);
    } else if (f.oom) {
        ksnprintf(err, cap, "out of memory, or too big");
    } else if (op != NULL && op->cancel != NULL && *op->cancel) {
        ksnprintf(err, cap, "stopped");
    } else {
        result = (int64_t)f.n;
        *out   = f.p;
        f.p    = NULL;
    }
    http_free(&r);
    kfree(f.p);
    return result;
}

/* -- indexes ------------------------------------------------------------------------------ */

/* ref made absolute against the index at base: a URL, or, for a file:
 * index, a file beside it. */
static int resolve(const char *base, const char *ref, char *out, size_t cap)
{
    if (strncmp(base, "file:", 5) != 0 || strchr(ref, ':') != NULL) {
        return url_resolve(base, ref, out, cap);
    }
    const char *slash = strrchr(base, '/');
    if (ref[0] == '/') {
        ksnprintf(out, cap, "file:%s", ref);
    } else {
        ksnprintf(out, cap, "%.*s/%s", slash != NULL ? (int)(slash - base) : (int)strlen(base), base, ref);
    }
    return 1;
}

/* A stanza at a time from text, each into a new entry of l, its links made
 * absolute against base. */
static int parse_index(const char *text, size_t len, const char *base, pkg_list_t *l)
{
    int         count = 0;
    pkg_info_t *cur   = NULL;
    for (const char *line = text; line < text + len;) {
        const char *end = line;
        while (end < text + len && *end != '\n') {
            end++;
        }
        size_t n = (size_t)(end - line);
        while (n > 0 && line[n - 1] == '\r') {
            n--;
        }
        if (n == 0 || line[0] == '#') {
            if (n == 0 && cur != NULL) {
                cur = NULL;
            }
        } else {
            if (cur == NULL) {
                cur = list_add(l);
                if (cur == NULL) {
                    return count;
                }
                ksnprintf(cur->source, sizeof(cur->source), "%s", base);
                count++;
            }
            field(cur, line, n);
        }
        line = end + 1;
    }
    /* Links relative to the index; a stanza with no valid name is dropped. */
    for (int i = l->n - count; i < l->n; i++) {
        pkg_info_t *p = &l->p[i];
        if (!valid_name(p->name) || p->version[0] == '\0') {
            memmove(p, p + 1, sizeof(pkg_info_t) * (size_t)(l->n - i - 1));
            l->n--, i--, count--;
            continue;
        }
        char abs[URL_MAX];
        if (p->url[0] != '\0' && resolve(base, p->url, abs, sizeof(abs))) {
            ksnprintf(p->url, sizeof(p->url), "%s", abs);
        }
        if (p->icon[0] != '\0' && resolve(base, p->icon, abs, sizeof(abs))) {
            ksnprintf(p->icon, sizeof(p->icon), "%s", abs);
        }
    }
    return count;
}

int pkg_update(void (*progress)(void *ctx, const char *source, int index, int total, int packages, const char *error),
               void *ctx)
{
    static char src[PKG_SOURCES_MAX][PKG_URL_MAX];
    const int   n = pkg_sources(src, PKG_SOURCES_MAX);
    vfs_mkdir_p(INDEXES, NULL);
    /* A source taken away takes its packages with it: the indexes kept
     * past the last source go. A source that cannot be reached keeps the
     * one it had, so a computer offline still knows what there is. */
    for (int i = n; i < PKG_SOURCES_MAX; i++) {
        char path[VFS_PATH_MAX];
        ksnprintf(path, sizeof(path), "%s/%d.txt", INDEXES, i);
        vfs_remove(path, NULL);
    }
    int ok = 0;
    for (int i = 0; i < n; i++) {
        uint8_t  *body = NULL;
        char      err[160];
        const int64_t len = fetch(src[i], "index", 0, NULL, &body, err, sizeof(err));
        if (len < 0) {
            /* The old index stays, if it was this source's. */
            char     path[VFS_PATH_MAX], want[PKG_URL_MAX + 16];
            char    *old;
            uint64_t ol;
            ksnprintf(path, sizeof(path), "%s/%d.txt", INDEXES, i);
            const int wn = ksnprintf(want, sizeof(want), "#source=%s\n", src[i]);
            if (vfs_read_file(path, NULL, &old, &ol) == VFS_OK) {
                if (ol < (uint64_t)wn || memcmp(old, want, (size_t)wn) != 0) {
                    vfs_remove(path, NULL);
                }
                kfree(old);
            }
            if (progress != NULL) {
                progress(ctx, src[i], i, n, 0, err);
            }
            continue;
        }
        pkg_list_t probe = { 0 };
        const int  count = parse_index((const char *)body, (size_t)len, src[i], &probe);
        pkg_list_free(&probe);
        /* Kept with the address it came from, for the links in it. */
        char path[VFS_PATH_MAX], head[PKG_URL_MAX + 16];
        ksnprintf(path, sizeof(path), "%s/%d.txt", INDEXES, i);
        const int hn = ksnprintf(head, sizeof(head), "#source=%s\n", src[i]);
        vfs_write_file(path, NULL, head, (uint64_t)hn, 0);
        vfs_write_file(path, NULL, body, (uint64_t)len, 1);
        kfree(body);
        ok++;
        if (progress != NULL) {
            progress(ctx, src[i], i, n, count, count == 0 ? "no packages in it" : NULL);
        }
    }
    return ok;
}

int pkg_available(pkg_list_t *out)
{
    memset(out, 0, sizeof(*out));
    pkg_list_t   all = { 0 };
    vfs_node_t  *dir;
    vfs_dirent_t e;
    /* In the sources' order: 0.txt, 1.txt ... */
    for (int k = 0; k < PKG_SOURCES_MAX && vfs_lookup(INDEXES, NULL, &dir) == VFS_OK; k++) {
        int found = 0;
        for (uint64_t i = 0; vfs_readdir(dir, i, &e) > 0; i++) {
            char want[16];
            ksnprintf(want, sizeof(want), "%d.txt", k);
            found |= strcmp(e.name, want) == 0;
        }
        if (!found) {
            continue;
        }
        char     path[VFS_PATH_MAX];
        char    *data;
        uint64_t len;
        ksnprintf(path, sizeof(path), "%s/%d.txt", INDEXES, k);
        if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
            continue;
        }
        char        base[PKG_URL_MAX] = "";
        const char *body              = data;
        if (len > 8 && memcmp(data, "#source=", 8) == 0) {
            const char *nl = memchr(data, '\n', len);
            if (nl != NULL) {
                copy(base, sizeof(base), data + 8, (size_t)(nl - data - 8));
                body = nl + 1;
            }
        }
        parse_index(body, len - (uint64_t)(body - data), base, &all);
        kfree(data);
    }
    /* What came with nyrf, last: a source's own copy is the one taken. */
    {
        char    *data;
        uint64_t len;
        if (vfs_read_file(PKG_BUILTIN, NULL, &data, &len) == VFS_OK) {
            parse_index(data, (size_t)len, "file:" PKG_BUILTIN, &all);
            kfree(data);
        }
    }
    /* One of each name: the newest, the first source's when equal. */
    for (int i = 0; i < all.n; i++) {
        pkg_info_t *have = (pkg_info_t *)pkg_find(out, all.p[i].name);
        if (have == NULL) {
            pkg_info_t *p = list_add(out);
            if (p != NULL) {
                *p = all.p[i];
            }
        } else if (pkg_version_cmp(all.p[i].version, have->version) > 0) {
            *have = all.p[i];
        }
    }
    pkg_list_free(&all);
    return out->n;
}

int pkg_builtin(void)
{
    char    *data;
    uint64_t len;
    if (vfs_read_file(PKG_BUILTIN, NULL, &data, &len) != VFS_OK) {
        return 0;
    }
    pkg_list_t l = { 0 };
    const int  n = parse_index(data, (size_t)len, "file:" PKG_BUILTIN, &l);
    pkg_list_free(&l);
    kfree(data);
    return n;
}

void pkg_icon_path(const char *name, char *out, size_t cap)
{
    ksnprintf(out, cap, "%s/icons/%s.png", PKG_VAR, name);
}

int pkg_fetch_icons(void)
{
    pkg_list_t l;
    pkg_available(&l);
    vfs_mkdir_p(PKG_VAR "/icons", NULL);
    int have = 0;
    for (int i = 0; i < l.n; i++) {
        char        path[VFS_PATH_MAX];
        vfs_node_t *n;
        pkg_icon_path(l.p[i].name, path, sizeof(path));
        if (vfs_lookup(path, NULL, &n) == VFS_OK) {
            have++;
            continue;
        }
        if (l.p[i].icon[0] == '\0') {
            continue;
        }
        uint8_t      *png = NULL;
        char          err[96];
        const int64_t len = fetch(l.p[i].icon, l.p[i].name, 0, NULL, &png, err, sizeof(err));
        /* A PNG, and small: an icon, not whatever a server says instead. */
        if (len > 8 && len < 512 * 1024 && png[0] == 0x89 && png[1] == 'P') {
            vfs_write_file(path, NULL, png, (uint64_t)len, 0);
            have++;
        }
        kfree(png);
    }
    pkg_list_free(&l);
    return have;
}

/* -- records of what is installed -------------------------------------------------------- */

static void record_path(char *out, size_t cap, const char *name)
{
    ksnprintf(out, cap, "%s/%s", INSTALLED, name);
}

int pkg_installed(pkg_list_t *out)
{
    memset(out, 0, sizeof(*out));
    vfs_node_t  *dir;
    vfs_dirent_t e;
    if (vfs_lookup(INSTALLED, NULL, &dir) != VFS_OK || dir->type != VFS_DIR) {
        return 0;
    }
    for (uint64_t i = 0; vfs_readdir(dir, i, &e) > 0; i++) {
        if (e.type != VFS_FILE) {
            continue;
        }
        char     path[VFS_PATH_MAX];
        char    *data;
        uint64_t len;
        record_path(path, sizeof(path), e.name);
        if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
            continue;
        }
        pkg_info_t *p = list_add(out);
        if (p != NULL) {
            for (const char *line = data; line < data + len;) {
                const char *end = line;
                while (end < data + len && *end != '\n') {
                    end++;
                }
                field(p, line, (size_t)(end - line));
                line = end + 1;
            }
            if (p->name[0] == '\0') {
                out->n--;
            }
        }
        kfree(data);
    }
    return out->n;
}

int pkg_is_installed(const char *name, char *version, size_t cap)
{
    char     path[VFS_PATH_MAX];
    char    *data;
    uint64_t len;
    if (!valid_name(name)) {
        return 0;
    }
    record_path(path, sizeof(path), name);
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        return 0;
    }
    if (version != NULL) {
        pkg_info_t *p = kzalloc(sizeof(pkg_info_t));
        version[0]    = '\0';
        if (p != NULL) {
            for (const char *line = data; line < data + len;) {
                const char *end = line;
                while (end < data + len && *end != '\n') {
                    end++;
                }
                field(p, line, (size_t)(end - line));
                line = end + 1;
            }
            ksnprintf(version, cap, "%s", p->version);
            kfree(p);
        }
    }
    kfree(data);
    return 1;
}

/* The directories a file's path makes, deepest first, if they are empty. */
static void prune(const char *rel)
{
    char path[VFS_PATH_MAX];
    ksnprintf(path, sizeof(path), "%s/%s", PKG_PREFIX, rel);
    for (char *slash = strrchr(path, '/'); slash != NULL && slash > path + strlen(PKG_PREFIX); slash = strrchr(path, '/')) {
        *slash = '\0';
        /* bin/ and share/applications are everyone's: they stay. */
        if (strcmp(path, PKG_PREFIX "/bin") == 0 || strcmp(path, PKG_PREFIX "/share") == 0 ||
            strcmp(path, PKG_PREFIX "/share/applications") == 0 || vfs_remove(path, NULL) != VFS_OK) {
            break;
        }
    }
}

/* The files a record lists, removed; the record too unless keep. */
static int remove_by_record(const char *name, pkg_op_t *op, int keep)
{
    char     path[VFS_PATH_MAX];
    char    *data;
    uint64_t len;
    record_path(path, sizeof(path), name);
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        ksnprintf(op->error, sizeof(op->error), "%s is not installed", name);
        return -1;
    }
    uint64_t files = 0, done = 0;
    for (uint64_t i = 0; i + 5 < len; i++) {
        files += (i == 0 || data[i - 1] == '\n') && memcmp(data + i, "file=", 5) == 0;
    }
    for (char *line = data; line < data + len;) {
        char *end = line;
        while (end < data + len && *end != '\n') {
            end++;
        }
        if (end - line > 5 && memcmp(line, "file=", 5) == 0) {
            char rel[VFS_PATH_MAX], full[VFS_PATH_MAX];
            copy(rel, sizeof(rel), line + 5, (size_t)(end - line - 5));
            if (rel[0] != '\0' && rel[0] != '/' && strstr(rel, "..") == NULL) {
                ksnprintf(full, sizeof(full), "%s/%s", PKG_PREFIX, rel);
                vfs_remove(full, NULL);
                prune(rel);
            }
            if (op->progress != NULL) {
                op->progress(op->ctx, name, PKG_REMOVING, ++done, files);
            }
        }
        line = end + 1;
    }
    kfree(data);
    if (!keep) {
        vfs_remove(path, NULL);
    }
    return 0;
}

int pkg_remove(const char *name, pkg_op_t *op)
{
    op->error[0] = '\0';
    if (!valid_name(name)) {
        ksnprintf(op->error, sizeof(op->error), "%s is not a package name", name);
        return -1;
    }
    const int e = remove_by_record(name, op, 0);
    if (e == 0) {
        ksnprintf(op->done, sizeof(op->done), "%s", name);
    }
    return e;
}

/* -- unpacking ------------------------------------------------------------------------------ */

static uint64_t octal(const uint8_t *f, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n && f[i] >= '0' && f[i] <= '7'; i++) {
        v = v * 8 + (uint64_t)(f[i] - '0');
    }
    return v;
}

typedef struct {
    char           name[VFS_PATH_MAX];
    const uint8_t *data;
    uint64_t       size;
    int            dir;
} entry_t;

/* The ustar entries of tar, at most max: how many, or -1 if it is not one. */
static int entries(const uint8_t *tar, size_t len, entry_t *out, int max)
{
    int    n = 0;
    size_t at = 0;
    while (at + 512 <= len && n < max) {
        const uint8_t *h = tar + at;
        if (h[0] == '\0') {
            break; /* the two empty blocks at the end */
        }
        if (memcmp(h + 257, "ustar", 5) != 0) {
            return -1;
        }
        uint64_t sum = 0;
        for (int i = 0; i < 512; i++) {
            sum += (i >= 148 && i < 156) ? ' ' : h[i];
        }
        if (sum != octal(h + 148, 8)) {
            return -1;
        }
        const uint64_t size = octal(h + 124, 12);
        const char     type = (char)h[156];
        entry_t       *e    = &out[n];
        char           name[101], prefix[156];
        memcpy(name, h, 100);
        name[100] = '\0';
        memcpy(prefix, h + 345, 155);
        prefix[155] = '\0';
        ksnprintf(e->name, sizeof(e->name), "%s%s%s", prefix, prefix[0] != '\0' ? "/" : "", name);
        e->data = tar + at + 512;
        e->size = size;
        e->dir  = type == '5';
        if (at + 512 + size > len) {
            return -1;
        }
        if (type == '0' || type == '\0' || type == '5') {
            n++;
        }
        at += 512 + (size + 511) / 512 * 512;
    }
    return n;
}

/* A path from an archive as one under the prefix: "./" and a last "/"
 * gone; 0 if it would leave the prefix. */
static int clean_path(char *p)
{
    while (p[0] == '.' && p[1] == '/') {
        memmove(p, p + 2, strlen(p + 2) + 1);
    }
    size_t n = strlen(p);
    while (n > 0 && p[n - 1] == '/') {
        p[--n] = '\0';
    }
    if (n == 0 || p[0] == '/') {
        return 0;
    }
    for (const char *s = p; *s != '\0'; s++) {
        if ((s == p || s[-1] == '/') && s[0] == '.' && s[1] == '.' && (s[2] == '/' || s[2] == '\0')) {
            return 0;
        }
    }
    return 1;
}

#define ENTRIES_MAX 512

static int unpack(const uint8_t *npk, size_t n, const char *source, pkg_op_t *op)
{
    uint8_t      *tar = NULL;
    const int64_t tl  = zlib_inflate(ZLIB_GZIP, npk, n, &tar, UNPACKED_MAX);
    if (tl < 0) {
        ksnprintf(op->error, sizeof(op->error), "the package is damaged: it does not gunzip");
        return -1;
    }
    entry_t    *ent  = kmalloc(sizeof(entry_t) * ENTRIES_MAX);
    pkg_info_t *info = kzalloc(sizeof(pkg_info_t));
    int         result = -1;
    if (ent == NULL || info == NULL) {
        ksnprintf(op->error, sizeof(op->error), "out of memory");
        goto out;
    }
    const int count = entries(tar, (size_t)tl, ent, ENTRIES_MAX);
    if (count < 0) {
        ksnprintf(op->error, sizeof(op->error), "the package is damaged: it is not a ustar archive");
        goto out;
    }
    /* PKG first: what it is. */
    int have_pkg = 0;
    for (int i = 0; i < count; i++) {
        if (!clean_path(ent[i].name)) {
            ksnprintf(op->error, sizeof(op->error), "the package would write outside ~/.local: refused");
            goto out;
        }
        if (strcmp(ent[i].name, "PKG") == 0) {
            const char *t = (const char *)ent[i].data;
            for (const char *line = t; line < t + ent[i].size;) {
                const char *end = line;
                while (end < t + ent[i].size && *end != '\n') {
                    end++;
                }
                field(info, line, (size_t)(end - line));
                line = end + 1;
            }
            have_pkg = 1;
        }
    }
    if (!have_pkg || !valid_name(info->name) || info->version[0] == '\0') {
        ksnprintf(op->error, sizeof(op->error), "the package has no PKG with a name and version");
        goto out;
    }
    /* An older version's files go first, by its record. */
    char old[24];
    if (pkg_is_installed(info->name, old, sizeof(old))) {
        remove_by_record(info->name, op, 0);
    }
    /* The record, built as the files go down; written last. */
    char  *record = kmalloc(64 * 1024);
    size_t rn     = 0;
    if (record == NULL) {
        ksnprintf(op->error, sizeof(op->error), "out of memory");
        goto out;
    }
    uint64_t installed = 0;
    for (int i = 0; i < count; i++) {
        if (strcmp(ent[i].name, "PKG") == 0) {
            continue;
        }
        char full[VFS_PATH_MAX];
        ksnprintf(full, sizeof(full), "%s/%s", PKG_PREFIX, ent[i].name);
        if (ent[i].dir) {
            vfs_mkdir_p(full, NULL);
            continue;
        }
        char parent[VFS_PATH_MAX];
        ksnprintf(parent, sizeof(parent), "%s", full);
        char *slash = strrchr(parent, '/');
        if (slash != NULL) {
            *slash = '\0';
            vfs_mkdir_p(parent, NULL);
        }
        const int e = vfs_write_file(full, NULL, ent[i].data, ent[i].size, 0);
        if (e != VFS_OK) {
            ksnprintf(op->error, sizeof(op->error), "%s could not be written: %s", ent[i].name, vfs_strerror(e));
            /* What went down so far is taken up again. */
            for (int k = 0; k < i; k++) {
                if (!ent[k].dir && strcmp(ent[k].name, "PKG") != 0) {
                    ksnprintf(full, sizeof(full), "%s/%s", PKG_PREFIX, ent[k].name);
                    vfs_remove(full, NULL);
                }
            }
            kfree(record);
            goto out;
        }
        installed += ent[i].size;
        if (rn + strlen(ent[i].name) + 8 < 64 * 1024) {
            rn += (size_t)ksnprintf(record + rn, 64 * 1024 - rn, "file=%s\n", ent[i].name);
        }
        if (op->progress != NULL) {
            op->progress(op->ctx, info->name, PKG_UNPACKING, (uint64_t)i + 1, (uint64_t)count);
        }
    }
    /* The record: what the package is, where from, then its files. */
    {
        char  *head = kmalloc(4096);
        if (head == NULL) {
            kfree(record);
            ksnprintf(op->error, sizeof(op->error), "out of memory");
            goto out;
        }
        char icon[VFS_PATH_MAX] = "";
        if (info->icon[0] != '\0' && strchr(info->icon, ':') == NULL) {
            ksnprintf(icon, sizeof(icon), "%s/%s", PKG_PREFIX, info->icon);
        }
        const int hn = ksnprintf(head, 4096,
                                 "name=%s\ntitle=%s\nversion=%s\nsummary=%s\ncategory=%s\nexec=%s\nterminal=%d\nicon=%s\n"
                                 "size=%lu\nsource=%s\ndepends=%s\ndescription=%s\n",
                                 info->name, info->title, info->version, info->summary, info->category, info->exec,
                                 info->terminal, icon, (unsigned long)installed, source != NULL ? source : "",
                                 info->depends, info->description);
        char path[VFS_PATH_MAX];
        vfs_mkdir_p(INSTALLED, NULL);
        record_path(path, sizeof(path), info->name);
        vfs_write_file(path, NULL, head, (uint64_t)hn, 0);
        vfs_write_file(path, NULL, record, rn, 1);
        kfree(head);
    }
    kfree(record);
    {
        const size_t at = strlen(op->done);
        ksnprintf(op->done + at, sizeof(op->done) - at, "%s%s %s", at > 0 ? ", " : "", info->name, info->version);
    }
    result = 0;
out:
    kfree(tar);
    kfree(ent);
    kfree(info);
    return result;
}

int pkg_install_file(const char *path, pkg_op_t *op)
{
    char    *data;
    uint64_t len;
    op->error[0] = '\0';
    if (vfs_read_file(path, NULL, &data, &len) != VFS_OK) {
        ksnprintf(op->error, sizeof(op->error), "%s could not be read", path);
        return -1;
    }
    char from[VFS_PATH_MAX + 8];
    ksnprintf(from, sizeof(from), "file:%s", path);
    const int e = unpack((const uint8_t *)data, len, from, op);
    kfree(data);
    return e;
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10 : -1;
}

static int install_one(const pkg_list_t *avail, const char *name, pkg_op_t *op, int depth)
{
    const pkg_info_t *p = pkg_find(avail, name);
    if (p == NULL) {
        ksnprintf(op->error, sizeof(op->error), "no package called %s - try pkg update", name);
        return -1;
    }
    if (depth > 8) {
        ksnprintf(op->error, sizeof(op->error), "%s depends on itself, round a loop", name);
        return -1;
    }
    /* What it needs, first. */
    char deps[sizeof(p->depends)];
    ksnprintf(deps, sizeof(deps), "%s", p->depends);
    for (char *d = deps; *d != '\0';) {
        while (*d == ' ' || *d == ',') {
            d++;
        }
        char *e = d;
        while (*e != '\0' && *e != ' ' && *e != ',') {
            e++;
        }
        const char end = *e;
        *e             = '\0';
        if (*d != '\0' && !pkg_is_installed(d, NULL, 0) && install_one(avail, d, op, depth + 1) != 0) {
            return -1;
        }
        if (end == '\0') {
            break;
        }
        d = e + 1;
    }
    char have[24];
    if (pkg_is_installed(name, have, sizeof(have)) && pkg_version_cmp(have, p->version) >= 0) {
        return 0;
    }
    if (p->url[0] == '\0') {
        ksnprintf(op->error, sizeof(op->error), "the index gives %s no address", name);
        return -1;
    }
    uint8_t      *npk = NULL;
    char          err[160];
    const int64_t n   = fetch(p->url, p->name, p->download, op, &npk, err, sizeof(err));
    if (n < 0) {
        ksnprintf(op->error, sizeof(op->error), "%s: %s", p->url, err);
        return -1;
    }
    if (op->progress != NULL) {
        op->progress(op->ctx, p->name, PKG_VERIFYING, 0, (uint64_t)n);
    }
    /* The hash the index promised, before anything is unpacked. */
    if (strlen(p->sha256) != 64) {
        kfree(npk);
        ksnprintf(op->error, sizeof(op->error), "the index gives %s no SHA-256: not installed", name);
        return -1;
    }
    uint8_t sum[32];
    sha256(npk, (size_t)n, sum);
    for (int i = 0; i < 32; i++) {
        if (hexval(p->sha256[2 * i]) != sum[i] >> 4 || hexval(p->sha256[2 * i + 1]) != (sum[i] & 15)) {
            kfree(npk);
            ksnprintf(op->error, sizeof(op->error), "%s did not match its SHA-256: not installed", name);
            return -1;
        }
    }
    const int e = unpack(npk, (size_t)n, p->source, op);
    kfree(npk);
    return e;
}

int pkg_install(const char *name, pkg_op_t *op)
{
    pkg_list_t avail;
    op->error[0] = '\0';
    pkg_available(&avail);
    const int e = install_one(&avail, name, op, 0);
    pkg_list_free(&avail);
    return e;
}

int pkg_upgrade_all(pkg_op_t *op)
{
    pkg_list_t avail, inst;
    op->error[0] = '\0';
    pkg_available(&avail);
    pkg_installed(&inst);
    int count = 0;
    for (int i = 0; i < inst.n; i++) {
        const pkg_info_t *a = pkg_find(&avail, inst.p[i].name);
        if (a != NULL && pkg_version_cmp(a->version, inst.p[i].version) > 0) {
            if (install_one(&avail, a->name, op, 0) != 0) {
                count = -1;
                break;
            }
            count++;
        }
    }
    pkg_list_free(&avail);
    pkg_list_free(&inst);
    return count;
}
