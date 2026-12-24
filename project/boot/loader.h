/* The loader's parts, between boot/main.c and the files it calls on.
 *
 *   system.c  finds the installed system - the volume with \system\boot.cfg -
 *             reads and writes boot.cfg, and checks a slot before it boots
 *   menu.c    the boot menu, and starting another system's loader
 *   sha256.c  the hash the slots are checked with
 *
 * main.c stays the straight line it was: these decide what to load, and it
 * loads it. Everything here runs before ExitBootServices. */
#ifndef NYRF_BOOT_LOADER_H
#define NYRF_BOOT_LOADER_H

#include <uefi.h>

/* -- small helpers, for code with no libc ------------------------------------------ */

/* Defined in main.c, for the compiler's sake as much as ours. */
void *memset(void *dest, int value, size_t count);
void *memcpy(void *dest, const void *src, size_t count);

static inline UINTN b_strlen(const char *s)
{
    UINTN n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static inline int b_streq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++, b++;
    }
    return *a == *b;
}

static inline int b_memeq(const void *a, const void *b, UINTN n)
{
    const UINT8 *x = a, *y = b;
    for (UINTN i = 0; i < n; i++) {
        if (x[i] != y[i]) {
            return 0;
        }
    }
    return 1;
}

/* ASCII into UTF-16, at most cap - 1 characters. */
static inline void b_widen(CHAR16 *out, UINTN cap, const char *s)
{
    UINTN i = 0;
    while (s[i] != '\0' && i + 1 < cap) {
        out[i] = (CHAR16)(unsigned char)s[i];
        i++;
    }
    out[i] = 0;
}

/* -- sha256.c ---------------------------------------------------------------------- */

typedef struct {
    UINT32 h[8];
    UINT64 len;
    UINT8  buf[64];
    UINTN  used;
} boot_sha256_t;

void sha256_begin(boot_sha256_t *s);
void sha256_add(boot_sha256_t *s, const void *p, UINTN n);
void sha256_end(boot_sha256_t *s, UINT8 out[32]);

/* -- system.c ---------------------------------------------------------------------- */

/* boot.cfg, as kernel/fs/sysvol.c reads it too: the same keys, the same
 * meaning. Lines neither knows are kept in `rest`. */
typedef struct {
    char  default_slot; /* 'a' or 'b' */
    char  try_slot;     /* 'a', 'b', or 0 */
    char  failed_slot;
    int   tries;
    int   timeout;      /* seconds */
    char  entry[128];   /* "nyrf", or the path of another loader */
    char  rest[1024];
    UINTN size;         /* of the file as it was read; never written shorter */
} boot_cfg_t;

typedef struct {
    EFI_HANDLE         volume;    /* the system partition's */
    EFI_FILE_PROTOCOL *root;      /* its root directory, open */
    UINT8              guid[16];  /* its unique partition GUID, from its device path */
    boot_cfg_t         cfg;
    char               version[2][32]; /* each slot's, from its manifest; "" for none */
} boot_system_t;

/* make VERSION=, compiled into system.c. */
extern const char loader_version[];

/* A handle's device path, or NULL; one node's length; the end node. */
EFI_DEVICE_PATH_PROTOCOL *dp_of(EFI_BOOT_SERVICES *bs, EFI_HANDLE h);
UINTN                     dp_node_len(const EFI_DEVICE_PATH_PROTOCOL *n);
int                       dp_is_end(const EFI_DEVICE_PATH_PROTOCOL *n);

/* A whole file into EfiLoaderData pages, which survive ExitBootServices. */
EFI_STATUS load_pages(EFI_BOOT_SERVICES *bs, EFI_FILE_PROTOCOL *file, UINT64 *ptr, UINT64 *size);

/* The volume with \system\boot.cfg, preferring one on the disk the loader
 * itself came from. 1 when there is one. */
int system_find(EFI_SYSTEM_TABLE *st, EFI_HANDLE image, boot_system_t *sys);
/* boot.cfg written back, in place. 0, or -1 if the firmware would not. */
int system_cfg_write(boot_system_t *sys);
/* Slot `slot`'s kernel, open and checked, and its initrd, loaded and
 * checked, both against \system\<slot>\manifest.txt. On failure nothing is
 * left allocated or open, and why is in the log. */
EFI_STATUS system_prepare_slot(boot_system_t *sys, char slot, EFI_FILE_PROTOCOL **kernel, UINT64 *initrd_ptr,
                               UINT64 *initrd_size);

/* -- menu.c ------------------------------------------------------------------------ */

/* Which slot to boot: the one boot.cfg says, unless a key during the
 * timeout opens the menu and another is picked. Another system's loader
 * picked there is started, and if it returns, the menu comes back; the
 * firmware settings entry resets the machine into them. *chosen is set
 * when the slot was picked by hand. */
/* *chosen: MENU_CHOSEN if another slot than want was picked by hand,
 * MENU_SAFE for safe mode. */
#define MENU_CHOSEN 1
#define MENU_SAFE   2
char menu_run(EFI_SYSTEM_TABLE *st, EFI_HANDLE image, boot_system_t *sys, char want, int *chosen);

#endif /* NYRF_BOOT_LOADER_H */
