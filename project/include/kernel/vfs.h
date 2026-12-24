/* The filesystem: one tree of files and directories, whatever they are
 * stored in.
 *
 * Every file or directory is a vfs_node_t, and what a node can do is a table
 * of operations its filesystem provides (vfs_ops_t). The tree starts at "/",
 * a RAM filesystem (ramfs.c), and another filesystem can be mounted on any
 * directory: from then on a path through that directory continues in the
 * mounted one's root. At boot the bootloader's initrd.tar is unpacked into
 * "/" (tar.c), which is how the system starts with files at all.
 *
 * Paths are '/'-separated, absolute from "/" or relative to a directory, with
 * "." and ".." as usual. Names are at most VFS_NAME_MAX - 1 bytes and may not
 * contain '/'.
 *
 * Errors are negative numbers, VFS_E*; vfs_strerror() says them in words.
 *
 * One lock covers the whole tree: the shell and the desktop's apps both use
 * it, from different tasks. It is a sleeping lock, so holding it does not
 * hold back the tick.
 */
#ifndef NYRF_VFS_H
#define NYRF_VFS_H

#include <stddef.h>
#include <stdint.h>

#define VFS_NAME_MAX 64
#define VFS_PATH_MAX 256

#define VFS_FILE 1
#define VFS_DIR  2

#define VFS_OK         0
#define VFS_EIO       -5
#define VFS_ENOMEM    -12
#define VFS_EEXIST    -17
#define VFS_ENOTDIR   -20
#define VFS_EISDIR    -21
#define VFS_EINVAL    -22
#define VFS_EFBIG     -27
#define VFS_ENOSPC    -28
#define VFS_EROFS     -30
#define VFS_ENAMETOOLONG -36
#define VFS_ENOTEMPTY -39
#define VFS_ENOENT    -2
#define VFS_EBUSY     -16

typedef struct vfs_node vfs_node_t;

typedef struct {
    char     name[VFS_NAME_MAX];
    int      type; /* VFS_FILE or VFS_DIR */
    uint64_t size;
    uint64_t mtime;
} vfs_dirent_t;

/* What a filesystem implements. Called with the tree's lock held. */
typedef struct {
    int64_t (*read)(vfs_node_t *n, uint64_t off, void *buf, uint64_t len);
    int64_t (*write)(vfs_node_t *n, uint64_t off, const void *buf, uint64_t len);
    int (*truncate)(vfs_node_t *n, uint64_t size);
    vfs_node_t *(*lookup)(vfs_node_t *dir, const char *name);
    /* Entry index of dir: 1 and *out filled, 0 past the end. */
    int (*readdir)(vfs_node_t *dir, uint64_t index, vfs_dirent_t *out);
    int (*create)(vfs_node_t *dir, const char *name, int type, vfs_node_t **out);
    int (*remove)(vfs_node_t *dir, vfs_node_t *child); /* a directory must be empty */
    int (*rename)(vfs_node_t *n, vfs_node_t *new_dir, const char *new_name);
} vfs_ops_t;

struct vfs_node {
    char             name[VFS_NAME_MAX];
    int              type;
    uint64_t         size;
    uint64_t         mtime;   /* seconds since 1970, UTC */
    vfs_node_t      *parent;  /* NULL for a filesystem's root */
    vfs_node_t      *mounted; /* a filesystem's root mounted here, or NULL */
    vfs_node_t      *covers;  /* for a mounted root: the directory it is on */
    const vfs_ops_t *ops;
    const char      *fs_name; /* "ramfs", "fat32" */
    void            *priv;
};

/* Creates "/" and unpacks the initrd into it, if the bootloader found one. */
void vfs_init(uint64_t initrd_phys, uint64_t initrd_size);

vfs_node_t *vfs_root(void);

/* path to its node: relative paths from cwd (NULL: "/"). */
int vfs_lookup(const char *path, vfs_node_t *cwd, vfs_node_t **out);

/* The absolute path of a node, into buf. */
int vfs_path(vfs_node_t *n, char *buf, size_t cap);

/* Normalises path against cwd into an absolute path with no "." or "..". */
int vfs_absolute(const char *path, const char *cwd, char *out, size_t cap);

int64_t vfs_read(vfs_node_t *n, uint64_t off, void *buf, uint64_t len);
int64_t vfs_write(vfs_node_t *n, uint64_t off, const void *buf, uint64_t len);
/* Counts every change to any file or directory. */
uint64_t vfs_generation(void);
int     vfs_truncate(vfs_node_t *n, uint64_t size);
int     vfs_readdir(vfs_node_t *dir, uint64_t index, vfs_dirent_t *out);

/* Creating, removing and moving, by path. vfs_create() fails with
 * VFS_EEXIST if the name is taken; vfs_mkdir_p() makes every missing
 * directory on the way and is not an error if the last one exists. */
int vfs_create(const char *path, vfs_node_t *cwd, int type, vfs_node_t **out);
int vfs_mkdir_p(const char *path, vfs_node_t *cwd);
int vfs_remove(const char *path, vfs_node_t *cwd);
int vfs_rename(const char *from, const char *to, vfs_node_t *cwd);

/* A whole file at once. vfs_read_file() kmallocs the contents (plus a
 * terminating 0, not counted in *len); the caller kfrees them. vfs_write_file()
 * creates the file if needed, and replaces or appends to it. */
int vfs_read_file(const char *path, vfs_node_t *cwd, char **data, uint64_t *len);
int vfs_write_file(const char *path, vfs_node_t *cwd, const void *data, uint64_t len, int append);

/* Mounts a filesystem's root on the directory at path. */
int vfs_mount(const char *path, vfs_node_t *root);

const char *vfs_strerror(int err);

/* What the RAM filesystem holds, for df. */
void vfs_ram_usage(uint64_t *bytes, uint64_t *nodes);

/* The tree's lock, for a sequence of calls that must see the tree still -
 * the calls above take it themselves, and it nests within one task. */
void vfs_lock(void);
void vfs_unlock(void);

/* Implemented by the filesystems. */
vfs_node_t *ramfs_new_root(void);
void        ramfs_usage(uint64_t *bytes, uint64_t *nodes);
int         tar_unpack(const void *data, uint64_t len, vfs_node_t *dest);

/* FAT32 (fat32.c) on a partition or a whole disk (a blkdev_t, disk.h),
 * as many volumes as are mounted. fat32_label: 1 if dev holds FAT32, its
 * label (as Windows shows it) into out. A read-only volume refuses every
 * change with VFS_EROFS. */
struct blkdev;
int         fat32_probe(const struct blkdev *dev);
int         fat32_label(const struct blkdev *dev, char out[12]);
int         fat32_format(const struct blkdev *dev, const char *label);
vfs_node_t *fat32_mount(const struct blkdev *dev);
int         fat32_set_mtime(vfs_node_t *n, uint64_t t);
void        fat32_usage(vfs_node_t *root, uint64_t *total, uint64_t *free);
int         fat32_set_readonly(vfs_node_t *root, int on);

#endif /* NYRF_VFS_H */
