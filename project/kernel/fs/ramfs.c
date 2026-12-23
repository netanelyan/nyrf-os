/* The RAM filesystem: what "/" is. Every node is a ramfs_node_t from the
 * heap, with the vfs_node_t it presents to the tree as its first member;
 * directories keep their children as a list, files their bytes in one
 * buffer that grows by doubling. Nothing survives a reboot - see vfs.h. */

#include <kernel/vfs.h>
#include <kernel/heap.h>
#include <kernel/string.h>
#include <kernel/timer.h>

/* One file at most this large: a pipe holds 64 KiB, the editor a few MiB,
 * and RAM is the whole of the disk. */
#define RAMFS_FILE_MAX (32ULL * 1024 * 1024)

typedef struct ramfs_node {
    vfs_node_t         node;  /* first, so a vfs_node_t * is a ramfs_node_t * */
    struct ramfs_node *first; /* children, if a directory */
    struct ramfs_node *next;  /* siblings */
    uint8_t           *data;  /* contents, if a file */
    uint64_t           cap;
} ramfs_node_t;

static const vfs_ops_t ramfs_ops;

static uint64_t used_bytes;
static uint64_t used_nodes;

static ramfs_node_t *new_node(const char *name, int type, vfs_node_t *parent)
{
    ramfs_node_t *r = kzalloc(sizeof(*r));
    if (r == NULL) {
        return NULL;
    }
    size_t l = strlen(name);
    l        = l < VFS_NAME_MAX - 1 ? l : VFS_NAME_MAX - 1;
    memcpy(r->node.name, name, l);
    r->node.name[l] = '\0';
    r->node.type    = type;
    r->node.parent  = parent;
    r->node.ops     = &ramfs_ops;
    r->node.fs_name = "ramfs";
    r->node.mtime   = timer_unix_time();
    used_nodes++;
    return r;
}

vfs_node_t *ramfs_new_root(void)
{
    ramfs_node_t *r = new_node("", VFS_DIR, NULL);
    return r != NULL ? &r->node : NULL;
}

void ramfs_usage(uint64_t *bytes, uint64_t *nodes)
{
    *bytes = used_bytes;
    *nodes = used_nodes;
}

static int64_t ramfs_read(vfs_node_t *n, uint64_t off, void *buf, uint64_t len)
{
    ramfs_node_t *r = (ramfs_node_t *)n;
    if (off >= n->size) {
        return 0;
    }
    if (len > n->size - off) {
        len = n->size - off;
    }
    memcpy(buf, r->data + off, (size_t)len);
    return (int64_t)len;
}

/* Room for at least `need` bytes, growing by doubling so appending a line at
 * a time stays linear. */
static int reserve(ramfs_node_t *r, uint64_t need)
{
    if (need <= r->cap) {
        return VFS_OK;
    }
    if (need > RAMFS_FILE_MAX) {
        return VFS_EFBIG;
    }
    uint64_t cap = r->cap ? r->cap : 256;
    while (cap < need) {
        cap *= 2;
    }
    cap           = cap < RAMFS_FILE_MAX ? cap : RAMFS_FILE_MAX;
    uint8_t *data = kmalloc((size_t)cap);
    if (data == NULL) {
        return VFS_ENOMEM;
    }
    if (r->data != NULL) {
        memcpy(data, r->data, (size_t)r->node.size);
        kfree(r->data);
    }
    used_bytes += cap - r->cap;
    r->data = data;
    r->cap  = cap;
    return VFS_OK;
}

static int64_t ramfs_write(vfs_node_t *n, uint64_t off, const void *buf, uint64_t len)
{
    ramfs_node_t *r = (ramfs_node_t *)n;
    if (len == 0) {
        return 0;
    }
    const int e = reserve(r, off + len);
    if (e != VFS_OK) {
        return e;
    }
    if (off > n->size) {
        memset(r->data + n->size, 0, (size_t)(off - n->size)); /* a hole reads as zeros */
    }
    memcpy(r->data + off, buf, (size_t)len);
    if (off + len > n->size) {
        n->size = off + len;
    }
    n->mtime = timer_unix_time();
    return (int64_t)len;
}

static int ramfs_truncate(vfs_node_t *n, uint64_t size)
{
    ramfs_node_t *r = (ramfs_node_t *)n;
    if (size > n->size) {
        const int e = reserve(r, size);
        if (e != VFS_OK) {
            return e;
        }
        memset(r->data + n->size, 0, (size_t)(size - n->size));
    }
    n->size  = size;
    n->mtime = timer_unix_time();
    if (size == 0 && r->data != NULL) {
        used_bytes -= r->cap;
        kfree(r->data);
        r->data = NULL;
        r->cap  = 0;
    }
    return VFS_OK;
}

static vfs_node_t *ramfs_lookup(vfs_node_t *dir, const char *name)
{
    for (ramfs_node_t *c = ((ramfs_node_t *)dir)->first; c != NULL; c = c->next) {
        if (strcmp(c->node.name, name) == 0) {
            return &c->node;
        }
    }
    return NULL;
}

/* Directories first, then files, each in name order: what ls and the file
 * manager show, so every reader gets it without sorting. */
static int before(const ramfs_node_t *a, const ramfs_node_t *b)
{
    if (a->node.type != b->node.type) {
        return a->node.type == VFS_DIR;
    }
    return strcmp(a->node.name, b->node.name) < 0;
}

static void insert_child(ramfs_node_t *dir, ramfs_node_t *c)
{
    ramfs_node_t **link = &dir->first;
    while (*link != NULL && before(*link, c)) {
        link = &(*link)->next;
    }
    c->next = *link;
    *link   = c;
}

static void unlink_child(ramfs_node_t *dir, ramfs_node_t *c)
{
    for (ramfs_node_t **link = &dir->first; *link != NULL; link = &(*link)->next) {
        if (*link == c) {
            *link = c->next;
            return;
        }
    }
}

static int ramfs_readdir(vfs_node_t *dir, uint64_t index, vfs_dirent_t *out)
{
    ramfs_node_t *c = ((ramfs_node_t *)dir)->first;
    for (uint64_t i = 0; c != NULL && i < index; i++) {
        c = c->next;
    }
    if (c == NULL) {
        return 0;
    }
    memcpy(out->name, c->node.name, sizeof(out->name));
    out->type  = c->node.type;
    out->size  = c->node.size;
    out->mtime = c->node.mtime;
    return 1;
}

static int ramfs_create(vfs_node_t *dir, const char *name, int type, vfs_node_t **out)
{
    ramfs_node_t *c = new_node(name, type, dir);
    if (c == NULL) {
        return VFS_ENOMEM;
    }
    insert_child((ramfs_node_t *)dir, c);
    dir->mtime = c->node.mtime;
    if (out != NULL) {
        *out = &c->node;
    }
    return VFS_OK;
}

static int ramfs_remove(vfs_node_t *dir, vfs_node_t *child)
{
    ramfs_node_t *c = (ramfs_node_t *)child;
    if (child->type == VFS_DIR && c->first != NULL) {
        return VFS_ENOTEMPTY;
    }
    unlink_child((ramfs_node_t *)dir, c);
    if (c->data != NULL) {
        used_bytes -= c->cap;
        kfree(c->data);
    }
    kfree(c);
    used_nodes--;
    dir->mtime = timer_unix_time();
    return VFS_OK;
}

static int ramfs_rename(vfs_node_t *n, vfs_node_t *new_dir, const char *new_name)
{
    ramfs_node_t *c = (ramfs_node_t *)n;
    unlink_child((ramfs_node_t *)n->parent, c);
    size_t l = strlen(new_name);
    l        = l < VFS_NAME_MAX - 1 ? l : VFS_NAME_MAX - 1;
    memcpy(n->name, new_name, l);
    n->name[l] = '\0';
    n->parent  = new_dir;
    insert_child((ramfs_node_t *)new_dir, c);
    return VFS_OK;
}

static const vfs_ops_t ramfs_ops = {
    .read     = ramfs_read,
    .write    = ramfs_write,
    .truncate = ramfs_truncate,
    .lookup   = ramfs_lookup,
    .readdir  = ramfs_readdir,
    .create   = ramfs_create,
    .remove   = ramfs_remove,
    .rename   = ramfs_rename,
};
