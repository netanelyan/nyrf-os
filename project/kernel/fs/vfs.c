/* The tree, paths and the lock. See include/kernel/vfs.h. */

#include <kernel/vfs.h>
#include <kernel/cpu.h>
#include <kernel/heap.h>
#include <kernel/sched.h>
#include <kernel/serial.h>
#include <kernel/string.h>
#include <kernel/vmm.h>

static vfs_node_t *root;

/* -- the lock ------------------------------------------------------------------
 *
 * Recursive, and sleeping: a task that holds it can take it again (vfs_mkdir_p
 * calls vfs_create), and a task that finds it held waits on a queue instead of
 * spinning. Owners are task ids; before the scheduler runs there is one task
 * of execution and the lock is free by definition. */
static waitq_t  lock_waiters;
static uint32_t lock_owner;
static int      lock_depth;

void vfs_lock(void)
{
    if (!sched_running()) {
        return;
    }
    const uint32_t me    = sched_current_id();
    const uint64_t flags = irq_save();
    while (lock_depth > 0 && lock_owner != me) {
        sched_wait(&lock_waiters, 0);
    }
    lock_owner = me;
    lock_depth++;
    irq_restore(flags);
}

void vfs_unlock(void)
{
    if (!sched_running()) {
        return;
    }
    const uint64_t flags = irq_save();
    const int      free  = --lock_depth == 0;
    irq_restore(flags);
    if (free) {
        sched_wake_all(&lock_waiters);
    }
}

/* -- names and paths ------------------------------------------------------------ */

const char *vfs_strerror(int err)
{
    switch (err) {
    case VFS_OK:           return "success";
    case VFS_ENOENT:       return "no such file or directory";
    case VFS_EIO:          return "input/output error";
    case VFS_ENOMEM:       return "out of memory";
    case VFS_EEXIST:       return "already exists";
    case VFS_ENOTDIR:      return "not a directory";
    case VFS_EISDIR:       return "is a directory";
    case VFS_EINVAL:       return "invalid argument";
    case VFS_EFBIG:        return "file too large";
    case VFS_ENOSPC:       return "no space left";
    case VFS_EROFS:        return "read-only filesystem";
    case VFS_ENAMETOOLONG: return "name too long";
    case VFS_ENOTEMPTY:    return "directory not empty";
    case VFS_EBUSY:        return "busy";
    default:               return "error";
    }
}

vfs_node_t *vfs_root(void)
{
    return root;
}

/* What a directory really is: if a filesystem is mounted on it, that one's
 * root. */
static vfs_node_t *through_mounts(vfs_node_t *n)
{
    while (n != NULL && n->mounted != NULL) {
        n = n->mounted;
    }
    return n;
}

/* The parent across mounts: a mounted root's parent is the parent of the
 * directory it covers. A mounted root is any node that covers one - a
 * filesystem's root, or a directory within one mounted by itself, as the
 * system partition's \system is on /system (sysvol.c). */
static vfs_node_t *parent_of(vfs_node_t *n)
{
    while (n->covers != NULL) {
        n = n->covers;
    }
    return n->parent != NULL ? through_mounts(n->parent) : n;
}

/* The next component of *p into name; 0 at the end. */
static int next_component(const char **p, char *name)
{
    const char *s = *p;
    while (*s == '/') {
        s++;
    }
    if (*s == '\0') {
        *p = s;
        return 0;
    }
    int n = 0;
    while (*s != '\0' && *s != '/') {
        if (n >= VFS_NAME_MAX - 1) {
            return VFS_ENAMETOOLONG;
        }
        name[n++] = *s++;
    }
    name[n] = '\0';
    *p      = s;
    return 1;
}

static int walk(const char *path, vfs_node_t *cwd, vfs_node_t **out)
{
    vfs_node_t *n = (path[0] == '/' || cwd == NULL) ? root : through_mounts(cwd);
    char        name[VFS_NAME_MAX];
    int         r;

    while ((r = next_component(&path, name)) > 0) {
        if (n->type != VFS_DIR) {
            return VFS_ENOTDIR;
        }
        if (strcmp(name, ".") == 0) {
            continue;
        }
        if (strcmp(name, "..") == 0) {
            n = parent_of(n);
            continue;
        }
        vfs_node_t *next = n->ops->lookup(n, name);
        if (next == NULL) {
            return VFS_ENOENT;
        }
        n = through_mounts(next);
    }
    if (r < 0) {
        return r;
    }
    *out = n;
    return VFS_OK;
}

int vfs_lookup(const char *path, vfs_node_t *cwd, vfs_node_t **out)
{
    vfs_lock();
    const int r = walk(path, cwd, out);
    vfs_unlock();
    return r;
}

/* Splits path into its directory, which must exist, and its last name. */
static int walk_parent(const char *path, vfs_node_t *cwd, vfs_node_t **dir, char *name)
{
    char        copy[VFS_PATH_MAX];
    const size_t len = strlen(path);
    if (len == 0 || len >= sizeof(copy)) {
        return len == 0 ? VFS_EINVAL : VFS_ENAMETOOLONG;
    }
    memcpy(copy, path, len + 1);
    size_t end = len;
    while (end > 1 && copy[end - 1] == '/') {
        copy[--end] = '\0'; /* "dir/" is "dir" */
    }
    char *slash = NULL;
    for (char *c = copy; *c != '\0'; c++) {
        if (*c == '/') {
            slash = c;
        }
    }
    const char *base = slash != NULL ? slash + 1 : copy;
    if (strlen(base) == 0 || strlen(base) >= VFS_NAME_MAX) {
        return strlen(base) == 0 ? VFS_EINVAL : VFS_ENAMETOOLONG;
    }
    if (strcmp(base, ".") == 0 || strcmp(base, "..") == 0) {
        return VFS_EINVAL;
    }
    memcpy(name, base, strlen(base) + 1);

    int r;
    if (slash == NULL) {
        r = walk(".", cwd, dir);
    } else if (slash == copy) {
        r = walk("/", cwd, dir);
    } else {
        *slash = '\0';
        r      = walk(copy, cwd, dir);
    }
    if (r == VFS_OK && (*dir)->type != VFS_DIR) {
        r = VFS_ENOTDIR;
    }
    return r;
}

int vfs_path(vfs_node_t *n, char *buf, size_t cap)
{
    /* Names from the node up, then reversed into place. */
    const char *names[64];
    int         depth = 0;
    vfs_lock();
    for (vfs_node_t *c = n; depth < 64;) {
        while (c->covers != NULL) {
            c = c->covers;
        }
        if (c->parent == NULL) {
            break;
        }
        names[depth++] = c->name;
        c              = c->parent;
    }
    size_t o = 0;
    if (depth == 0 && cap > 1) {
        buf[o++] = '/';
    }
    for (int i = depth - 1; i >= 0; i--) {
        const size_t l = strlen(names[i]);
        if (o + l + 2 > cap) {
            vfs_unlock();
            buf[0] = '\0';
            return VFS_ENAMETOOLONG;
        }
        buf[o++] = '/';
        memcpy(buf + o, names[i], l);
        o += l;
    }
    buf[o] = '\0';
    vfs_unlock();
    return VFS_OK;
}

int vfs_absolute(const char *path, const char *cwd, char *out, size_t cap)
{
    /* A stack of the components' starts in out, so ".." just pops. */
    size_t starts[64];
    int    depth = 0;
    size_t o     = 0;
    char   name[VFS_NAME_MAX];

    if (cap < 2) {
        return VFS_ENAMETOOLONG;
    }
    out[0] = '\0';
    for (int pass = path[0] == '/' ? 1 : 0; pass < 2; pass++) {
        const char *p = pass == 0 ? cwd : path;
        int         r;
        while ((r = next_component(&p, name)) > 0) {
            if (strcmp(name, ".") == 0) {
                continue;
            }
            if (strcmp(name, "..") == 0) {
                if (depth > 0) {
                    o = starts[--depth];
                }
                continue;
            }
            const size_t l = strlen(name);
            if (depth == 64 || o + l + 2 > cap) {
                return VFS_ENAMETOOLONG;
            }
            starts[depth++] = o;
            out[o++]        = '/';
            memcpy(out + o, name, l);
            o += l;
        }
        if (r < 0) {
            return r;
        }
    }
    if (o == 0) {
        out[o++] = '/';
    }
    out[o] = '\0';
    return VFS_OK;
}

/* -- operations on nodes ----------------------------------------------------- */

int64_t vfs_read(vfs_node_t *n, uint64_t off, void *buf, uint64_t len)
{
    if (n->type != VFS_FILE) {
        return VFS_EISDIR;
    }
    vfs_lock();
    const int64_t r = n->ops->read(n, off, buf, len);
    vfs_unlock();
    return r;
}

/* Every change - a write, a new name, a name gone - counts one: how the
 * home directory's saver (persist.c) knows there is something to save. */
static volatile uint64_t generation;

uint64_t vfs_generation(void)
{
    return generation;
}

int64_t vfs_write(vfs_node_t *n, uint64_t off, const void *buf, uint64_t len)
{
    generation++;
    if (n->type != VFS_FILE) {
        return VFS_EISDIR;
    }
    if (n->ops->write == NULL) {
        return VFS_EROFS;
    }
    vfs_lock();
    const int64_t r = n->ops->write(n, off, buf, len);
    vfs_unlock();
    return r;
}

int vfs_truncate(vfs_node_t *n, uint64_t size)
{
    generation++;
    if (n->type != VFS_FILE) {
        return VFS_EISDIR;
    }
    if (n->ops->truncate == NULL) {
        return VFS_EROFS;
    }
    vfs_lock();
    const int r = n->ops->truncate(n, size);
    vfs_unlock();
    return r;
}

int vfs_readdir(vfs_node_t *dir, uint64_t index, vfs_dirent_t *out)
{
    dir = through_mounts(dir);
    if (dir->type != VFS_DIR) {
        return VFS_ENOTDIR;
    }
    vfs_lock();
    const int r = dir->ops->readdir(dir, index, out);
    vfs_unlock();
    return r;
}

/* -- operations on paths ------------------------------------------------------ */

int vfs_create(const char *path, vfs_node_t *cwd, int type, vfs_node_t **out)
{
    generation++;
    vfs_node_t *dir, *made = NULL;
    char        name[VFS_NAME_MAX];
    vfs_lock();
    int r = walk_parent(path, cwd, &dir, name);
    if (r == VFS_OK && dir->ops->lookup(dir, name) != NULL) {
        r = VFS_EEXIST;
    }
    if (r == VFS_OK) {
        r = dir->ops->create != NULL ? dir->ops->create(dir, name, type, &made) : VFS_EROFS;
    }
    vfs_unlock();
    if (out != NULL) {
        *out = made;
    }
    return r;
}

int vfs_mkdir_p(const char *path, vfs_node_t *cwd)
{
    char abs[VFS_PATH_MAX], cwd_path[VFS_PATH_MAX];
    vfs_path(cwd != NULL ? cwd : root, cwd_path, sizeof(cwd_path));
    int r = vfs_absolute(path, cwd_path, abs, sizeof(abs));
    if (r != VFS_OK) {
        return r;
    }
    vfs_lock();
    /* Each prefix in turn: "/a", "/a/b", ... */
    for (size_t i = 1; abs[i - 1] != '\0'; i++) {
        if (abs[i] == '/' || abs[i] == '\0') {
            const char saved = abs[i];
            abs[i]           = '\0';
            vfs_node_t *n;
            if (walk(abs, NULL, &n) == VFS_ENOENT) {
                r = vfs_create(abs, NULL, VFS_DIR, NULL);
            } else if (n->type != VFS_DIR) {
                r = VFS_ENOTDIR;
            }
            abs[i] = saved;
            if (r != VFS_OK || saved == '\0') {
                break;
            }
        }
    }
    vfs_unlock();
    return r;
}

int vfs_remove(const char *path, vfs_node_t *cwd)
{
    generation++;
    vfs_node_t *dir;
    char        name[VFS_NAME_MAX];
    vfs_lock();
    int r = walk_parent(path, cwd, &dir, name);
    if (r == VFS_OK) {
        vfs_node_t *n = dir->ops->lookup(dir, name);
        if (n == NULL) {
            r = VFS_ENOENT;
        } else if (n->mounted != NULL) {
            r = VFS_EBUSY;
        } else {
            r = dir->ops->remove != NULL ? dir->ops->remove(dir, n) : VFS_EROFS;
        }
    }
    vfs_unlock();
    return r;
}

int vfs_rename(const char *from, const char *to, vfs_node_t *cwd)
{
    generation++;
    vfs_node_t *from_dir, *to_dir, *n, *target;
    char        from_name[VFS_NAME_MAX], to_name[VFS_NAME_MAX];
    vfs_lock();
    int r = walk_parent(from, cwd, &from_dir, from_name);
    if (r == VFS_OK && (n = from_dir->ops->lookup(from_dir, from_name)) == NULL) {
        r = VFS_ENOENT;
    }
    if (r == VFS_OK) {
        /* mv a dir/ puts a inside dir, as mv does. */
        if (walk(to, cwd, &target) == VFS_OK && target->type == VFS_DIR) {
            to_dir = target;
            memcpy(to_name, from_name, sizeof(to_name));
        } else {
            r = walk_parent(to, cwd, &to_dir, to_name);
        }
    }
    if (r == VFS_OK) {
        /* Not into itself: walk up from the destination. */
        for (vfs_node_t *c = to_dir; c != NULL; c = c->parent) {
            if (c == n) {
                r = VFS_EINVAL;
                break;
            }
        }
    }
    if (r == VFS_OK && to_dir->ops != n->ops) {
        r = VFS_EINVAL; /* across filesystems is a copy, not a rename */
    }
    if (r == VFS_OK && to_dir->ops->lookup(to_dir, to_name) != NULL) {
        r = VFS_EEXIST;
    }
    if (r == VFS_OK) {
        r = n->ops->rename != NULL ? n->ops->rename(n, to_dir, to_name) : VFS_EROFS;
    }
    vfs_unlock();
    return r;
}

int vfs_read_file(const char *path, vfs_node_t *cwd, char **data, uint64_t *len)
{
    vfs_node_t *n;
    vfs_lock();
    int r = walk(path, cwd, &n);
    if (r == VFS_OK && n->type != VFS_FILE) {
        r = VFS_EISDIR;
    }
    if (r == VFS_OK) {
        char *buf = kmalloc((size_t)n->size + 1);
        if (buf == NULL) {
            r = VFS_ENOMEM;
        } else {
            const int64_t got = n->ops->read(n, 0, buf, n->size);
            if (got < 0) {
                kfree(buf);
                r = (int)got;
            } else {
                buf[got] = '\0';
                *data    = buf;
                *len     = (uint64_t)got;
            }
        }
    }
    vfs_unlock();
    return r;
}

int vfs_write_file(const char *path, vfs_node_t *cwd, const void *data, uint64_t len, int append)
{
    vfs_node_t *n;
    vfs_lock();
    int r = walk(path, cwd, &n);
    if (r == VFS_ENOENT) {
        r = vfs_create(path, cwd, VFS_FILE, &n);
    }
    if (r == VFS_OK && n->type != VFS_FILE) {
        r = VFS_EISDIR;
    }
    if (r == VFS_OK && n->ops->write == NULL) {
        r = VFS_EROFS;
    }
    if (r == VFS_OK && !append) {
        r = n->ops->truncate(n, 0);
    }
    if (r == VFS_OK) {
        const int64_t w = n->ops->write(n, append ? n->size : 0, data, len);
        r               = w < 0 ? (int)w : VFS_OK;
    }
    vfs_unlock();
    return r;
}

int vfs_mount(const char *path, vfs_node_t *fs_root)
{
    vfs_node_t *n;
    vfs_lock();
    int r = walk(path, NULL, &n);
    if (r == VFS_OK && n->type != VFS_DIR) {
        r = VFS_ENOTDIR;
    }
    if (r == VFS_OK) {
        n->mounted      = fs_root;
        fs_root->covers = n;
    }
    vfs_unlock();
    return r;
}

void vfs_ram_usage(uint64_t *bytes, uint64_t *nodes)
{
    vfs_lock();
    ramfs_usage(bytes, nodes);
    vfs_unlock();
}

void vfs_init(uint64_t initrd_phys, uint64_t initrd_size)
{
    root = ramfs_new_root();
    if (root == NULL) {
        serial_puts("[vfs]   FATAL: no memory for the root directory\n");
        cpu_halt_forever();
    }
    if (initrd_phys != 0 && initrd_size != 0) {
        const int files = tar_unpack(phys_to_virt(initrd_phys), initrd_size, root);
        serial_printf("[vfs]   initrd: %u bytes, %u files and directories unpacked into /\n", initrd_size,
                      (uint64_t)(files < 0 ? 0 : files));
    } else {
        serial_puts("[vfs]   no initrd: / starts empty\n");
    }
    /* What a shell expects to find, whatever the initrd had. */
    vfs_mkdir_p("/home/root", NULL);
    vfs_mkdir_p("/tmp", NULL);
    uint64_t bytes, nodes;
    ramfs_usage(&bytes, &nodes);
    serial_printf("[vfs]   / is ramfs: %u nodes, %u bytes\n", nodes, bytes);
}
