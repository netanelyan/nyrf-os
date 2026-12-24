/* The installed system, as the loader sees it: which volume holds it, what
 * its boot.cfg says, and whether a slot is fit to boot. See boot/loader.h,
 * include/kernel/sysvol.h for the layout, and INSTALL.md.
 *
 * The system is the first FAT volume the firmware can read that has
 * \system\boot.cfg - preferring one on the same disk as the loader, so a
 * USB stick plugged in does not take over the laptop's own. Which disk a
 * volume is on comes from its device path: everything before its hard
 * drive node names the disk, and that node carries the partition's unique
 * GUID, which goes to the kernel in boot_info_t so it finds the same
 * partition again.
 *
 * A slot is fit to boot when \system\<slot>\manifest.txt names its
 * kernel.elf and initrd.tar and both have the size and the SHA-256 it
 * gives. An update writes the manifest last, so a slot it left half-written
 * has none; a file damaged on the disk since fails its hash. Either way the
 * loader boots the other slot instead, and the kernel is told so.
 *
 * boot.cfg is the one file the loader writes, through the firmware's own
 * FAT driver - the way systemd-boot counts its tries by renaming files - on
 * the system partition, never on the ESP. It is written over in place, at
 * least as long as it was, so no cluster is freed or allocated. */

#include "loader.h"
#include <kernel/serial.h>

#ifndef NYRF_VERSION
#define NYRF_VERSION "unknown"
#endif

const char loader_version[] = NYRF_VERSION;

#define CFG_PATH   ((CHAR16 *)u"\\system\\boot.cfg")
#define CFG_MAX    8192
#define CHUNK      (64 * 1024)

static EFI_BOOT_SERVICES *BS;

/* -- device paths ------------------------------------------------------------------ */

EFI_DEVICE_PATH_PROTOCOL *dp_of(EFI_BOOT_SERVICES *bs, EFI_HANDLE h)
{
    EFI_GUID                  g  = EFI_DEVICE_PATH_PROTOCOL_GUID;
    EFI_DEVICE_PATH_PROTOCOL *dp = NULL;
    return EFI_ERROR(bs->HandleProtocol(h, &g, (VOID **)&dp)) ? NULL : dp;
}

UINTN dp_node_len(const EFI_DEVICE_PATH_PROTOCOL *n)
{
    return (UINTN)n->Length[0] | (UINTN)n->Length[1] << 8;
}

int dp_is_end(const EFI_DEVICE_PATH_PROTOCOL *n)
{
    return n->Type == DEVICE_PATH_END && n->SubType == DEVICE_PATH_END_ENTIRE;
}

/* How many bytes of dp come before its hard drive node - the path of the
 * disk - and that partition's GUID, if it is a GPT one. 0 when there is no
 * such node: a volume across a whole device. */
static UINTN disk_prefix(EFI_DEVICE_PATH_PROTOCOL *dp, UINT8 guid[16])
{
    for (int i = 0; i < 16; i++) {
        guid[i] = 0;
    }
    UINTN off = 0;
    for (EFI_DEVICE_PATH_PROTOCOL *n = dp; n != NULL && !dp_is_end(n) && dp_node_len(n) >= 4;
         n = (EFI_DEVICE_PATH_PROTOCOL *)((UINT8 *)n + dp_node_len(n))) {
        if (n->Type == DEVICE_PATH_MEDIA && n->SubType == MEDIA_HARDDRIVE_DP && dp_node_len(n) >= 42) {
            const UINT8 *b = (const UINT8 *)n;
            if (b[41] == 2) { /* SignatureType 2: a GUID, so a GPT partition */
                for (int i = 0; i < 16; i++) {
                    guid[i] = b[24 + i];
                }
            }
            return off;
        }
        off += dp_node_len(n);
    }
    return 0;
}

/* -- files ------------------------------------------------------------------------- */

/* A whole file into EfiLoaderData pages, which outlive the firmware: for
 * the initrd, which the kernel unpacks from there. */
EFI_STATUS load_pages(EFI_BOOT_SERVICES *bs, EFI_FILE_PROTOCOL *file, UINT64 *ptr, UINT64 *size)
{
    UINT64 length = 0;
    *ptr = *size = 0;
    if (EFI_ERROR(file->SetPosition(file, 0xFFFFFFFFFFFFFFFFULL)) || EFI_ERROR(file->GetPosition(file, &length)) ||
        EFI_ERROR(file->SetPosition(file, 0)) || length == 0) {
        return EFI_LOAD_ERROR;
    }
    EFI_PHYSICAL_ADDRESS base  = 0;
    const UINTN          pages = (UINTN)((length + 4095) / 4096);
    if (EFI_ERROR(bs->AllocatePages(AllocateAnyPages, EfiLoaderData, pages, &base))) {
        return EFI_BUFFER_TOO_SMALL;
    }
    /* Read may return less than asked for, so it loops - as read_at() in elf.c does. */
    UINT64 done = 0;
    while (done < length) {
        UINTN chunk = (UINTN)(length - done);
        if (EFI_ERROR(file->Read(file, &chunk, (VOID *)(UINTN)(base + done))) || chunk == 0) {
            break;
        }
        done += chunk;
    }
    if (done != length) {
        bs->FreePages(base, pages);
        return EFI_LOAD_ERROR;
    }
    *ptr  = (UINT64)base;
    *size = length;
    return EFI_SUCCESS;
}

/* A small file whole, NUL-terminated, into buf. Its length, or -1. */
static INTN read_small(EFI_FILE_PROTOCOL *root, CHAR16 *path, char *buf, UINTN cap)
{
    EFI_FILE_PROTOCOL *f = NULL;
    if (EFI_ERROR(root->Open(root, &f, path, EFI_FILE_MODE_READ, 0))) {
        return -1;
    }
    UINTN done = 0;
    while (done + 1 < cap) {
        UINTN n = cap - 1 - done;
        if (EFI_ERROR(f->Read(f, &n, buf + done)) || n == 0) {
            break;
        }
        done += n;
    }
    f->Close(f);
    buf[done] = '\0';
    return (INTN)done;
}

/* \system\<slot>\<name> */
static void slot_path(CHAR16 *out, char slot, const char *name)
{
    static const char head[] = "\\system\\";
    UINTN             n      = 0;
    for (UINTN i = 0; head[i] != '\0'; i++) {
        out[n++] = (CHAR16)head[i];
    }
    out[n++] = (CHAR16)slot;
    out[n++] = '\\';
    for (UINTN i = 0; name[i] != '\0'; i++) {
        out[n++] = (CHAR16)name[i];
    }
    out[n] = 0;
}

/* -- text: lines, keys and values --------------------------------------------------- */

typedef struct {
    const char *at;
    UINTN       len;
} span_t;

/* The next line of t, without its CR and the spaces around it. */
static int next_line(const char *t, UINTN len, UINTN *pos, span_t *line)
{
    if (*pos >= len) {
        return 0;
    }
    UINTN s = *pos, e = s;
    while (e < len && t[e] != '\n') {
        e++;
    }
    *pos = e + 1;
    while (s < e && (t[s] == ' ' || t[s] == '\t')) {
        s++;
    }
    while (e > s && (t[e - 1] == ' ' || t[e - 1] == '\t' || t[e - 1] == '\r')) {
        e--;
    }
    line->at  = t + s;
    line->len = e - s;
    return 1;
}

static int starts(span_t l, const char *key)
{
    const UINTN k = b_strlen(key);
    return l.len >= k && b_memeq(l.at, key, k);
}

static void copy_span(char *dst, UINTN cap, const char *s, UINTN n)
{
    UINTN i = 0;
    for (; i < n && i + 1 < cap; i++) {
        dst[i] = s[i];
    }
    dst[i] = '\0';
}

static int to_int(const char *s, UINTN n)
{
    int v = 0;
    for (UINTN i = 0; i < n && s[i] >= '0' && s[i] <= '9' && v < 100000; i++) {
        v = v * 10 + (s[i] - '0');
    }
    return v;
}

static char to_slot(const char *s, UINTN n)
{
    return n == 1 && (s[0] == 'a' || s[0] == 'b') ? s[0] : 0;
}

/* -- boot.cfg ------------------------------------------------------------------------- */

static void parse_cfg(const char *t, UINTN len, boot_cfg_t *c)
{
    c->default_slot = 'a';
    c->try_slot = c->failed_slot = 0;
    c->tries                     = 0;
    c->timeout                   = 3;
    copy_span(c->entry, sizeof(c->entry), "nyrf", 4);
    c->rest[0] = '\0';
    UINTN  rest = 0, pos = 0;
    span_t l;
    while (next_line(t, len, &pos, &l)) {
        if (l.len == 0 || l.at[0] == '#') {
            continue;
        }
        UINTN eq = 0;
        while (eq < l.len && l.at[eq] != '=') {
            eq++;
        }
        if (eq == l.len) {
            continue;
        }
        const char *v  = l.at + eq + 1;
        const UINTN vn = l.len - eq - 1;
        if (starts(l, "default=") && to_slot(v, vn)) {
            c->default_slot = to_slot(v, vn);
        } else if (starts(l, "try=")) {
            c->try_slot = to_slot(v, vn);
        } else if (starts(l, "tries=")) {
            c->tries = to_int(v, vn);
        } else if (starts(l, "failed=")) {
            c->failed_slot = to_slot(v, vn);
        } else if (starts(l, "timeout=")) {
            c->timeout = to_int(v, vn);
        } else if (starts(l, "entry=")) {
            copy_span(c->entry, sizeof(c->entry), v, vn);
        } else if (rest + l.len + 2 < sizeof(c->rest)) {
            for (UINTN i = 0; i < l.len; i++) {
                c->rest[rest++] = l.at[i];
            }
            c->rest[rest++] = '\n';
            c->rest[rest]   = '\0';
        }
    }
}

static void put(char *out, UINTN cap, UINTN *n, const char *s)
{
    while (*s != '\0' && *n + 1 < cap) {
        out[(*n)++] = *s++;
    }
}

static void put_key(char *out, UINTN cap, UINTN *n, const char *key, char slot)
{
    const char v[2] = { slot ? slot : '-', '\0' };
    put(out, cap, n, key);
    put(out, cap, n, v);
    put(out, cap, n, "\n");
}

static void put_int(char *out, UINTN cap, UINTN *n, const char *key, int v)
{
    char  d[12];
    int   k = 0;
    char  s[16];
    UINTN j = 0;
    do {
        d[k++] = (char)('0' + v % 10);
        v /= 10;
    } while (v > 0 && k < 11);
    while (k > 0) {
        s[j++] = d[--k];
    }
    s[j] = '\0';
    put(out, cap, n, key);
    put(out, cap, n, s);
    put(out, cap, n, "\n");
}

int system_cfg_write(boot_system_t *sys)
{
    static char text[CFG_MAX];
    UINTN       n   = 0;
    const UINTN pad = sys->cfg.size > 512 ? sys->cfg.size : 512;
    if (pad >= sizeof(text)) {
        serial_puts("[boot]  boot.cfg is too long to write back\n");
        return -1;
    }
    const boot_cfg_t *c = &sys->cfg;
    put(text, sizeof(text), &n,
        "# nyrf OS: which copy of the system boots. Read and written by the loader\n"
        "# (\\EFI\\nyrf\\nyrfboot.efi) and by nyrf's update; see INSTALL.md.\n");
    put_key(text, sizeof(text), &n, "default=", c->default_slot);
    put_key(text, sizeof(text), &n, "try=", c->try_slot);
    put_int(text, sizeof(text), &n, "tries=", c->tries);
    put_key(text, sizeof(text), &n, "failed=", c->failed_slot);
    put_int(text, sizeof(text), &n, "timeout=", c->timeout);
    put(text, sizeof(text), &n, "entry=");
    put(text, sizeof(text), &n, c->entry);
    put(text, sizeof(text), &n, "\n");
    put(text, sizeof(text), &n, c->rest);
    if (n + 1 > pad) {
        serial_puts("[boot]  boot.cfg would grow past what it was; not written\n");
        return -1;
    }
    while (n + 1 < pad) {
        text[n++] = ' ';
    }
    text[n++] = '\n';

    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS st = sys->root->Open(sys->root, &f, CFG_PATH, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
    if (EFI_ERROR(st)) {
        serial_printf("[boot]  boot.cfg cannot be opened for writing (%x)\n", (UINT64)st);
        return -1;
    }
    UINTN len = n;
    st        = f->SetPosition(f, 0);
    if (!EFI_ERROR(st)) {
        st = f->Write(f, &len, text);
    }
    if (!EFI_ERROR(st)) {
        st = f->Flush(f);
    }
    f->Close(f);
    if (EFI_ERROR(st) || len != n) {
        serial_printf("[boot]  boot.cfg could not be written (%x)\n", (UINT64)st);
        return -1;
    }
    sys->cfg.size = n;
    return 0;
}

/* -- manifests ------------------------------------------------------------------------- */

typedef struct {
    char   version[32];
    int    have_kernel, have_initrd;
    UINT64 kernel_size, initrd_size;
    UINT8  kernel_sha[32], initrd_sha[32];
} manifest_t;

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

/* "NAME SIZE HEX" after "file ": 1 if it is well formed. */
static int file_line(span_t l, const char *name, UINT64 *size, UINT8 sha[32])
{
    const UINTN k = b_strlen(name);
    if (l.len < 5 + k + 1 || !b_memeq(l.at + 5, name, k) || l.at[5 + k] != ' ') {
        return 0;
    }
    UINTN i = 5 + k + 1;
    *size   = 0;
    while (i < l.len && l.at[i] >= '0' && l.at[i] <= '9') {
        *size = *size * 10 + (UINT64)(l.at[i++] - '0');
    }
    while (i < l.len && l.at[i] == ' ') {
        i++;
    }
    if (l.len - i < 64) {
        return 0;
    }
    for (int b = 0; b < 32; b++) {
        const int hi = hexval(l.at[i + 2 * b]), lo = hexval(l.at[i + 2 * b + 1]);
        if (hi < 0 || lo < 0) {
            return 0;
        }
        sha[b] = (UINT8)(hi << 4 | lo);
    }
    return 1;
}

static int read_manifest(boot_system_t *sys, char slot, manifest_t *m)
{
    static char text[16384];
    CHAR16      path[48];
    slot_path(path, slot, "manifest.txt");
    const INTN n = read_small(sys->root, path, text, sizeof(text));
    for (UINTN i = 0; i < sizeof(*m); i++) {
        ((UINT8 *)m)[i] = 0;
    }
    if (n <= 0) {
        return 0;
    }
    UINTN  pos   = 0;
    int    magic = 0;
    span_t l;
    while (next_line(text, (UINTN)n, &pos, &l)) {
        if (starts(l, "nyrf-manifest ")) {
            magic = 1;
        } else if (starts(l, "version ")) {
            UINTN e = 8;
            while (e < l.len && l.at[e] != ' ') {
                e++;
            }
            copy_span(m->version, sizeof(m->version), l.at + 8, e - 8);
        } else if (starts(l, "file ")) {
            m->have_kernel |= file_line(l, "kernel.elf", &m->kernel_size, m->kernel_sha);
            m->have_initrd |= file_line(l, "initrd.tar", &m->initrd_size, m->initrd_sha);
        }
    }
    return magic && m->version[0] != '\0' && m->have_kernel && m->have_initrd;
}

/* -- finding the system ---------------------------------------------------------------- */

int system_find(EFI_SYSTEM_TABLE *st, EFI_HANDLE image, boot_system_t *sys)
{
    BS = st->BootServices;
    EFI_GUID                   li_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_GUID                   fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_LOADED_IMAGE_PROTOCOL *li      = NULL;
    UINT8                      unused[16];
    EFI_DEVICE_PATH_PROTOCOL  *own     = NULL;
    UINTN                      own_len = 0;
    if (!EFI_ERROR(BS->HandleProtocol(image, &li_guid, (VOID **)&li)) && li != NULL) {
        own     = dp_of(BS, li->DeviceHandle);
        own_len = own != NULL ? disk_prefix(own, unused) : 0;
    }

    UINTN       count   = 0;
    EFI_HANDLE *handles = NULL;
    if (EFI_ERROR(BS->LocateHandleBuffer(2, &fs_guid, NULL, &count, &handles)) || handles == NULL) {
        return 0;
    }
    int found = 0, found_same = 0;
    for (UINTN i = 0; i < count; i++) {
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs   = NULL;
        EFI_FILE_PROTOCOL               *root = NULL, *cfg = NULL;
        if (EFI_ERROR(BS->HandleProtocol(handles[i], &fs_guid, (VOID **)&fs)) || EFI_ERROR(fs->OpenVolume(fs, &root))) {
            continue;
        }
        if (EFI_ERROR(root->Open(root, &cfg, CFG_PATH, EFI_FILE_MODE_READ, 0))) {
            root->Close(root);
            continue;
        }
        cfg->Close(cfg);
        UINT8                     guid[16];
        EFI_DEVICE_PATH_PROTOCOL *dp   = dp_of(BS, handles[i]);
        const UINTN               len  = dp != NULL ? disk_prefix(dp, guid) : 0;
        const int                 same = own_len > 0 && len == own_len && b_memeq(dp, own, len);
        if (found && (found_same || !same)) {
            root->Close(root);
            continue;
        }
        if (found) {
            sys->root->Close(sys->root);
        }
        sys->volume = handles[i];
        sys->root   = root;
        for (int k = 0; k < 16; k++) {
            sys->guid[k] = dp != NULL && len > 0 ? guid[k] : 0;
        }
        found      = 1;
        found_same = same;
    }
    BS->FreePool(handles);
    if (!found) {
        return 0;
    }

    static char text[CFG_MAX];
    const INTN  n = read_small(sys->root, CFG_PATH, text, sizeof(text));
    parse_cfg(text, n > 0 ? (UINTN)n : 0, &sys->cfg);
    sys->cfg.size = n > 0 ? (UINTN)n : 0;
    for (int s = 0; s < 2; s++) {
        manifest_t m;
        sys->version[s][0] = '\0';
        if (read_manifest(sys, (char)('a' + s), &m)) {
            copy_span(sys->version[s], sizeof(sys->version[s]), m.version, b_strlen(m.version));
        }
    }
    serial_printf("[boot]  the system: \\system\\boot.cfg on %s; default %c, try %c (%u left), timeout %u s\n",
                  found_same ? "the loader's own disk" : "another disk", (UINT64)sys->cfg.default_slot,
                  (UINT64)(sys->cfg.try_slot ? sys->cfg.try_slot : '-'), (UINT64)sys->cfg.tries,
                  (UINT64)sys->cfg.timeout);
    serial_printf("[boot]  slot a: %s, slot b: %s\n", sys->version[0][0] ? sys->version[0] : "empty",
                  sys->version[1][0] ? sys->version[1] : "empty");
    return 1;
}

/* -- checking a slot -------------------------------------------------------------------- */

static int hash_file(EFI_FILE_PROTOCOL *f, UINT64 *size, UINT8 out[32])
{
    VOID *buf = NULL;
    if (EFI_ERROR(BS->AllocatePool(EfiLoaderData, CHUNK, &buf))) {
        return 0;
    }
    boot_sha256_t h;
    sha256_begin(&h);
    *size  = 0;
    int ok = !EFI_ERROR(f->SetPosition(f, 0));
    while (ok) {
        UINTN n = CHUNK;
        if (EFI_ERROR(f->Read(f, &n, buf))) {
            ok = 0;
            break;
        }
        if (n == 0) {
            break;
        }
        sha256_add(&h, buf, n);
        *size += n;
    }
    BS->FreePool(buf);
    sha256_end(&h, out);
    return ok && !EFI_ERROR(f->SetPosition(f, 0));
}

EFI_STATUS system_prepare_slot(boot_system_t *sys, char slot, EFI_FILE_PROTOCOL **kernel, UINT64 *initrd_ptr,
                               UINT64 *initrd_size)
{
    manifest_t m;
    CHAR16     path[48];
    *kernel = NULL;
    if (!read_manifest(sys, slot, &m)) {
        serial_printf("[boot]  slot %c has no manifest naming its files: not bootable\n", (UINT64)slot);
        return EFI_NOT_FOUND;
    }
    EFI_FILE_PROTOCOL *k = NULL, *i = NULL;
    slot_path(path, slot, "kernel.elf");
    if (EFI_ERROR(sys->root->Open(sys->root, &k, path, EFI_FILE_MODE_READ, 0))) {
        serial_printf("[boot]  slot %c has no kernel.elf\n", (UINT64)slot);
        return EFI_NOT_FOUND;
    }
    UINT64 size;
    UINT8  sha[32];
    if (!hash_file(k, &size, sha) || size != m.kernel_size || !b_memeq(sha, m.kernel_sha, 32)) {
        serial_printf("[boot]  slot %c: kernel.elf is not the file its manifest names (%u bytes, %u expected)\n",
                      (UINT64)slot, size, m.kernel_size);
        k->Close(k);
        return EFI_CRC_ERROR;
    }
    slot_path(path, slot, "initrd.tar");
    UINT64 ptr = 0, len = 0;
    if (EFI_ERROR(sys->root->Open(sys->root, &i, path, EFI_FILE_MODE_READ, 0)) ||
        EFI_ERROR(load_pages(BS, i, &ptr, &len))) {
        serial_printf("[boot]  slot %c: initrd.tar cannot be read\n", (UINT64)slot);
        if (i != NULL) {
            i->Close(i);
        }
        k->Close(k);
        return EFI_NOT_FOUND;
    }
    i->Close(i);
    boot_sha256_t h;
    sha256_begin(&h);
    sha256_add(&h, (const VOID *)(UINTN)ptr, (UINTN)len);
    sha256_end(&h, sha);
    if (len != m.initrd_size || !b_memeq(sha, m.initrd_sha, 32)) {
        serial_printf("[boot]  slot %c: initrd.tar is not the file its manifest names\n", (UINT64)slot);
        BS->FreePages(ptr, (UINTN)((len + 4095) / 4096));
        k->Close(k);
        return EFI_CRC_ERROR;
    }
    serial_printf("[boot]  slot %c: %s, kernel.elf and initrd.tar match its manifest\n", (UINT64)slot, m.version);
    *kernel      = k;
    *initrd_ptr  = ptr;
    *initrd_size = len;
    return EFI_SUCCESS;
}
