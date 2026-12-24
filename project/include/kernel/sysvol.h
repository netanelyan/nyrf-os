/* The system partition of an installed nyrf, and the two copies of the
 * system on it (kernel/fs/sysvol.c). INSTALL.md has the whole layout.
 *
 * nyrf-system is a FAT32 partition of type Microsoft basic data, so Windows
 * can read it too, named nyrf-system in the GPT or labelled NYRF-SYSTEM -
 * Windows cannot set the first. It holds:
 *
 *   \system\boot.cfg                   which copy boots, and how
 *   \system\a\kernel.elf, initrd.tar   one copy of the system: a "slot"
 *   \system\a\manifest.txt             its version, and each file's SHA-256
 *   \system\b\...                      the other slot
 *
 * The loader on the ESP (\EFI\nyrf\nyrfboot.efi, boot/system.c) finds it,
 * checks the slot against its manifest, and boots it; the kernel finds the
 * same partition by the GUID the loader passes in boot_info_t and mounts its
 * \system directory on /system - /system/boot.cfg, /system/a/kernel.elf -
 * read-only to everything except an update and the boot's own confirmation.
 *
 * Updates (kernel/shell/cmd_update.c): the new files go into the slot that
 * is not running, and boot.cfg is told to try it once. The loader counts
 * the try down before it boots it; this kernel, once its desktop has been
 * up for a few seconds, makes the slot the default. A slot that does not
 * come up - a kernel that faults, hangs, or never draws - is never
 * confirmed, and the next boot finds its tries used up and boots the old
 * slot again. */
#ifndef NYRF_SYSVOL_H
#define NYRF_SYSVOL_H

#include <bootinfo.h>
#include <stddef.h>
#include <stdint.h>

#define SYSVOL_MOUNT "/system"
#define SYSVOL_CFG   "/system/boot.cfg"

/* The default place to look for a new version: the latest GitHub release. */
#define UPDATE_CHANNEL "https://github.com/netanelyan/nyrf-os/releases/latest/download/manifest.txt"

/* boot.cfg: lines of key=value; # starts a comment. Unknown lines are kept
 * as they are when nyrf writes it back. */
typedef struct {
    char default_slot; /* 'a' or 'b': the copy that boots */
    char try_slot;     /* 'a' or 'b' to try once, after an update; 0 for none */
    int  tries;        /* boots of try_slot left */
    char failed_slot;  /* a slot whose try never came up, 0 if none: for update status */
    int  timeout;      /* seconds the loader waits for a key */
    char entry[128];   /* what boots when nobody presses one: "nyrf", or another loader's path */
    char channel[256]; /* update's manifest URL, if not the default */
    char extra[512];   /* the lines nyrf does not know */
} bootcfg_t;

int  bootcfg_parse(const char *text, size_t len, bootcfg_t *c);
/* The text, padded with spaces to at least `pad` bytes so that it can be
 * written over the old one in place: same clusters, no allocation. */
int  bootcfg_format(const bootcfg_t *c, char *out, size_t cap, size_t pad);

/* A manifest: what make dist writes beside a release, and what each slot
 * keeps of the version in it.
 *
 *   nyrf-manifest 1
 *   version v0.1.0
 *   base https://github.com/.../releases/download/v0.1.0/    (optional)
 *   file kernel.elf 1172488 <sha256 in hex>
 */
#define MANIFEST_FILES 8

typedef struct {
    char name[32];
    uint64_t size;
    uint8_t  sha256[32];
} manifest_file_t;

typedef struct {
    char            version[32];
    char            base[256];
    int             nfiles;
    manifest_file_t file[MANIFEST_FILES];
} manifest_t;

int                    manifest_parse(const char *text, size_t len, manifest_t *m); /* 0, or -1 if it is not one */
const manifest_file_t *manifest_find(const manifest_t *m, const char *name);

/* At boot, before persist_init(). */
void sysvol_init(const boot_info_t *bi);
/* Installed, but the system partition is on no disk found yet - the boot
 * was from a USB stick, whose disk comes with the USB controller. Then:
 * once a new disk is there, look again. */
int  sysvol_missing(void);
void sysvol_retry(void);
int  sysvol_installed(void); /* the loader booted a slot of nyrf-system */
int  sysvol_mounted(void);   /* and that partition is mounted on /system */
int  sysvol_disk(void);      /* the disk it is on; -1 if none nyrf can reach */
int  sysvol_part(void);      /* its partition (part_get), or -1 */
char sysvol_slot(void);      /* the slot running: 'a', 'b', or 0 */
int  sysvol_flags(void);     /* NYRF_BOOT_* */
const char *sysvol_loader_version(void);

int sysvol_cfg_read(bootcfg_t *c);
int sysvol_cfg_write(const bootcfg_t *c);
/* /system writable (1) or read-only again (0), around an update. */
int sysvol_unlock(int on);
/* A slot's manifest, from /system/<slot>/manifest.txt: 0, or -1 if it has none. */
int sysvol_slot_manifest(char slot, manifest_t *m);

#endif /* NYRF_SYSVOL_H */
