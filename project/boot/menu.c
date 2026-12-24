/* The boot menu: a few seconds in which any key opens it, then the systems
 * this machine has, picked with the arrow keys. See boot/loader.h.
 *
 * Its entries: nyrf as boot.cfg says to boot it, nyrf's other slot - the
 * version before the last update - and every other system's loader found
 * on a FAT volume the firmware can read: Windows Boot Manager, systemd-boot,
 * and a distribution's shim or GRUB under \EFI\<name>\; and, when the
 * firmware offers it, its own settings. Another loader is started the way
 * the firmware would start it - LoadImage on its device path, then
 * StartImage - so Windows finds its BCD where it always does; if it returns,
 * the menu comes back.
 *
 * Text, through the firmware's console, rather than pixels: it is there on
 * every machine, in every mode, and the menu is up for seconds. D on an
 * entry makes it the one that boots when no key is pressed, which goes into
 * boot.cfg on the system partition - the only write the menu ever makes,
 * apart from OsIndications when the firmware settings are asked for.
 *
 * Nothing here can stop nyrf from booting: with no keyboard, or a console
 * that will not draw, the timeout runs out and the default boots. */

#include "loader.h"
#include <kernel/serial.h>

#define ENTRIES_MAX 12

enum { KIND_NYRF, KIND_OTHER, KIND_FIRMWARE };

typedef struct {
    int        kind;
    char       slot; /* KIND_NYRF */
    char       title[72];
    EFI_HANDLE volume; /* KIND_OTHER: where its loader is, and the path there */
    CHAR16     path[96];
    char       id[96]; /* what boot.cfg's entry= calls it: "nyrf", or the path */
    int        safe;   /* KIND_NYRF: safe mode */
} entry_t;

static EFI_SYSTEM_TABLE  *ST;
static EFI_BOOT_SERVICES *BS;
static EFI_HANDLE         self;
static entry_t            entries[ENTRIES_MAX];
static int                nentries;

/* -- text --------------------------------------------------------------------------- */

static void append(char *dst, UINTN cap, const char *s)
{
    UINTN n = b_strlen(dst);
    while (*s != '\0' && n + 1 < cap) {
        const char c = *s++;
        dst[n++]     = c >= 0x20 && c < 0x7F ? c : '?';
    }
    dst[n] = '\0';
}

static void narrow(char *dst, UINTN cap, const CHAR16 *s)
{
    UINTN n = 0;
    for (; s[n] != 0 && n + 1 < cap; n++) {
        dst[n] = s[n] >= 0x20 && s[n] < 0x7F ? (char)s[n] : '?';
    }
    dst[n] = '\0';
}

static UINTN wlen(const CHAR16 *s)
{
    UINTN n = 0;
    while (s[n] != 0) {
        n++;
    }
    return n;
}

static void wappend(CHAR16 *dst, UINTN cap, const CHAR16 *s)
{
    UINTN n = wlen(dst);
    while (*s != 0 && n + 1 < cap) {
        dst[n++] = *s++;
    }
    dst[n] = 0;
}

static int weq_ci(const CHAR16 *a, const char *b)
{
    for (; *a != 0 && *b != '\0'; a++, b++) {
        if ((*a < 0x80 ? (*a | 32) : *a) != (CHAR16)(*b | 32)) {
            return 0;
        }
    }
    return *a == 0 && *b == '\0';
}

/* -- entries ------------------------------------------------------------------------ */

static void add_nyrf(char slot, const boot_system_t *sys, const char *note)
{
    entry_t *e = &entries[nentries++];
    e->kind    = KIND_NYRF;
    e->slot    = slot;
    e->safe    = 0;
    e->title[0] = '\0';
    append(e->title, sizeof(e->title), "nyrf OS ");
    append(e->title, sizeof(e->title), sys->version[slot - 'a'][0] ? sys->version[slot - 'a'] : "(no version)");
    append(e->title, sizeof(e->title), note);
    e->id[0] = '\0';
    append(e->id, sizeof(e->id), "nyrf");
}

static int exists(EFI_FILE_PROTOCOL *root, CHAR16 *path)
{
    EFI_FILE_PROTOCOL *f = NULL;
    if (EFI_ERROR(root->Open(root, &f, path, EFI_FILE_MODE_READ, 0))) {
        return 0;
    }
    f->Close(f);
    return 1;
}

static void add_other(EFI_HANDLE volume, const CHAR16 *path, const char *title, const CHAR16 *name)
{
    if (nentries >= ENTRIES_MAX - 1) {
        return; /* one place kept for the firmware's settings */
    }
    char id[96];
    narrow(id, sizeof(id), path);
    for (int i = 0; i < nentries; i++) {
        if (b_streq(entries[i].id, id)) {
            return; /* the same loader on a second volume: a USB stick's copy, say */
        }
    }
    entry_t *e = &entries[nentries++];
    e->kind    = KIND_OTHER;
    e->volume  = volume;
    e->path[0] = 0;
    wappend(e->path, sizeof(e->path) / sizeof(CHAR16), path);
    e->id[0] = '\0';
    append(e->id, sizeof(e->id), id);
    e->title[0] = '\0';
    append(e->title, sizeof(e->title), title);
    if (name != NULL) {
        char n[32];
        narrow(n, sizeof(n), name);
        append(e->title, sizeof(e->title), " (");
        append(e->title, sizeof(e->title), n);
        append(e->title, sizeof(e->title), ")");
    }
}

/* The loaders on one volume: the two whose places are fixed, then a shim
 * or a GRUB in each directory of \EFI that is not someone else's. */
static void scan_volume(EFI_HANDLE volume, EFI_FILE_PROTOCOL *root)
{
    if (exists(root, (CHAR16 *)u"\\EFI\\Microsoft\\Boot\\bootmgfw.efi")) {
        add_other(volume, u"\\EFI\\Microsoft\\Boot\\bootmgfw.efi", "Windows Boot Manager", NULL);
    }
    if (exists(root, (CHAR16 *)u"\\EFI\\systemd\\systemd-bootx64.efi")) {
        add_other(volume, u"\\EFI\\systemd\\systemd-bootx64.efi", "Linux, systemd-boot", NULL);
    }
    EFI_FILE_PROTOCOL *dir = NULL;
    if (EFI_ERROR(root->Open(root, &dir, (CHAR16 *)u"\\EFI", EFI_FILE_MODE_READ, 0))) {
        return;
    }
    static UINT8 buf[1024];
    for (int guard = 0; guard < 256; guard++) {
        UINTN n = sizeof(buf);
        if (EFI_ERROR(dir->Read(dir, &n, buf)) || n == 0) {
            break;
        }
        const EFI_FILE_INFO *fi   = (const EFI_FILE_INFO *)buf;
        const CHAR16        *name = fi->FileName;
        if (!(fi->Attribute & EFI_FILE_DIRECTORY) || name[0] == '.' || weq_ci(name, "boot") ||
            weq_ci(name, "microsoft") || weq_ci(name, "systemd") || weq_ci(name, "nyrf") || wlen(name) > 40) {
            continue;
        }
        static const struct {
            const CHAR16 *file;
            const char   *title;
        } linux_loaders[] = { { u"\\shimx64.efi", "Linux" }, { u"\\grubx64.efi", "Linux, GRUB" } };
        for (int l = 0; l < 2; l++) {
            CHAR16 path[96] = u"\\EFI\\";
            wappend(path, 96, name);
            wappend(path, 96, linux_loaders[l].file);
            if (exists(root, path)) {
                add_other(volume, path, linux_loaders[l].title, name);
                break;
            }
        }
    }
    dir->Close(dir);
}

static int firmware_offers_settings(void)
{
    EFI_GUID g    = EFI_GLOBAL_VARIABLE;
    UINT64   v    = 0;
    UINTN    n    = sizeof(v);
    UINT32   attr = 0;
    return ST->RuntimeServices != NULL &&
           !EFI_ERROR(ST->RuntimeServices->GetVariable((CHAR16 *)u"OsIndicationsSupported", &g, &attr, &n, &v)) &&
           (v & EFI_OS_INDICATIONS_BOOT_TO_FW_UI);
}

static void build(const boot_system_t *sys, char want)
{
    nentries = 0;
    const char other = want == 'a' ? 'b' : 'a';
    add_nyrf(want, sys, want == sys->cfg.try_slot ? ", the update, tried once" : "");
    /* The same, in safe mode: for a machine on which something nyrf has
     * not met before stops the boot - one CPU, and none of the drivers that
     * have not yet run on real hardware. */
    add_nyrf(want, sys, ", safe mode");
    entries[nentries - 1].safe = 1;
    if (sys->version[other - 'a'][0] != '\0') {
        add_nyrf(other, sys, want == sys->cfg.try_slot ? ", without the update" : ", the one before");
    }
    EFI_GUID    fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    UINTN       count   = 0;
    EFI_HANDLE *handles = NULL;
    if (!EFI_ERROR(BS->LocateHandleBuffer(2, &fs_guid, NULL, &count, &handles)) && handles != NULL) {
        for (UINTN i = 0; i < count; i++) {
            EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs   = NULL;
            EFI_FILE_PROTOCOL               *root = NULL;
            if (!EFI_ERROR(BS->HandleProtocol(handles[i], &fs_guid, (VOID **)&fs)) &&
                !EFI_ERROR(fs->OpenVolume(fs, &root))) {
                scan_volume(handles[i], root);
                root->Close(root);
            }
        }
        BS->FreePool(handles);
    }
    if (firmware_offers_settings()) {
        entry_t *e = &entries[nentries++];
        e->kind    = KIND_FIRMWARE;
        e->title[0] = e->id[0] = '\0';
        append(e->title, sizeof(e->title), "Firmware settings");
    }
    for (int i = 0; i < nentries; i++) {
        serial_printf("[boot]  menu %u: %s\n", (UINT64)i + 1, entries[i].title);
    }
}

static int default_index(const boot_system_t *sys)
{
    if (!b_streq(sys->cfg.entry, "nyrf")) {
        for (int i = 0; i < nentries; i++) {
            if (entries[i].kind == KIND_OTHER && b_streq(entries[i].id, sys->cfg.entry)) {
                return i;
            }
        }
    }
    return 0;
}

/* -- the screen ---------------------------------------------------------------------- */

static void text_at(UINTN col, UINTN row, UINTN attr, const char *s, UINTN width)
{
    CHAR16 line[128];
    UINTN  n = 0;
    for (; s[n] != '\0' && n < width && n < 127; n++) {
        line[n] = (CHAR16)(unsigned char)s[n];
    }
    for (; n < width && n < 127; n++) {
        line[n] = ' ';
    }
    line[n] = 0;
    ST->ConOut->SetAttribute(ST->ConOut, attr);
    ST->ConOut->SetCursorPosition(ST->ConOut, col, row);
    ST->ConOut->OutputString(ST->ConOut, line);
}

static void console_plain(void)
{
    ST->ConOut->SetAttribute(ST->ConOut, EFI_TEXT_ATTR(EFI_LIGHTGRAY, EFI_BLACK));
    ST->ConOut->ClearScreen(ST->ConOut);
}

static void draw(int sel, int def, const char *msg)
{
    UINTN cols = 80, rows = 25;
    if (ST->ConOut->Mode == NULL ||
        EFI_ERROR(ST->ConOut->QueryMode(ST->ConOut, (UINTN)ST->ConOut->Mode->Mode, &cols, &rows))) {
        cols = 80, rows = 25;
    }
    const UINTN w    = cols > 76 ? 72 : cols - 4;
    const UINTN left = (cols - w) / 2;
    const UINTN need = (UINTN)nentries + 9;
    const UINTN top  = rows > need + 2 ? (rows - need) / 3 : 0;
    console_plain();
    ST->ConOut->EnableCursor(ST->ConOut, 0);

    char right[48] = "loader ";
    append(right, sizeof(right), loader_version);
    text_at(left, top, EFI_TEXT_ATTR(EFI_WHITE, EFI_BLACK), "nyrf OS", w);
    text_at(left + w - b_strlen(right), top, EFI_TEXT_ATTR(EFI_DARKGRAY, EFI_BLACK), right, b_strlen(right));
    CHAR16 rule[128];
    UINTN  r = 0;
    for (; r < w && r < 127; r++) {
        rule[r] = 0x2500; /* the box-drawing line every UEFI font has */
    }
    rule[r] = 0;
    ST->ConOut->SetAttribute(ST->ConOut, EFI_TEXT_ATTR(EFI_DARKGRAY, EFI_BLACK));
    ST->ConOut->SetCursorPosition(ST->ConOut, left, top + 1);
    ST->ConOut->OutputString(ST->ConOut, rule);

    for (int i = 0; i < nentries; i++) {
        char line[96] = "  ";
        char num[4]   = { (char)('1' + i), ' ', ' ', '\0' };
        append(line, sizeof(line), i < 9 ? num : "   ");
        append(line, sizeof(line), entries[i].title);
        const UINTN attr = i == sel ? EFI_TEXT_ATTR(EFI_BLACK, EFI_LIGHTGRAY) : EFI_TEXT_ATTR(EFI_LIGHTGRAY, EFI_BLACK);
        text_at(left, top + 3 + (UINTN)i, attr, line, w);
        if (i == def) {
            text_at(left + w - 9, top + 3 + (UINTN)i,
                    i == sel ? EFI_TEXT_ATTR(EFI_BLACK, EFI_LIGHTGRAY) : EFI_TEXT_ATTR(EFI_DARKGRAY, EFI_BLACK),
                    "default", 9);
        }
    }
    const UINTN below = top + 4 + (UINTN)nentries;
    text_at(left, below, EFI_TEXT_ATTR(EFI_DARKGRAY, EFI_BLACK),
            "Up and Down to choose, Enter to start it, D to make it the default.", w);
    text_at(left, below + 2, EFI_TEXT_ATTR(EFI_YELLOW, EFI_BLACK), msg, w);
    ST->ConOut->SetAttribute(ST->ConOut, EFI_TEXT_ATTR(EFI_LIGHTGRAY, EFI_BLACK));
}

/* -- doing what was picked -------------------------------------------------------------- */

/* Another system's loader, as the firmware would start it: its volume's
 * device path with a file path node after it, LoadImage, StartImage. */
static EFI_STATUS chainload(const entry_t *e)
{
    EFI_DEVICE_PATH_PROTOCOL *vol = dp_of(BS, e->volume);
    if (vol == NULL) {
        return EFI_NOT_FOUND;
    }
    UINTN vlen = 0;
    for (EFI_DEVICE_PATH_PROTOCOL *n = vol; !dp_is_end(n) && dp_node_len(n) >= 4;
         n = (EFI_DEVICE_PATH_PROTOCOL *)((UINT8 *)n + dp_node_len(n))) {
        vlen += dp_node_len(n);
    }
    const UINTN plen  = (wlen(e->path) + 1) * sizeof(CHAR16);
    const UINTN total = vlen + 4 + plen + 4;
    UINT8      *dp    = NULL;
    if (EFI_ERROR(BS->AllocatePool(EfiLoaderData, total, (VOID **)&dp))) {
        return EFI_BUFFER_TOO_SMALL;
    }
    memcpy(dp, vol, vlen);
    UINT8 *node = dp + vlen;
    node[0]     = DEVICE_PATH_MEDIA;
    node[1]     = MEDIA_FILEPATH_DP;
    node[2]     = (UINT8)((4 + plen) & 0xFF);
    node[3]     = (UINT8)((4 + plen) >> 8);
    memcpy(node + 4, e->path, plen);
    UINT8 *end = node + 4 + plen;
    end[0]     = DEVICE_PATH_END;
    end[1]     = DEVICE_PATH_END_ENTIRE;
    end[2]     = 4;
    end[3]     = 0;

    EFI_HANDLE h  = NULL;
    EFI_STATUS st = BS->LoadImage(0, self, (EFI_DEVICE_PATH_PROTOCOL *)dp, NULL, 0, &h);
    if (EFI_ERROR(st)) {
        serial_printf("[boot]  %s would not load (%x)\n", e->title, (UINT64)st);
        if (h != NULL) {
            BS->UnloadImage(h);
        }
        BS->FreePool(dp);
        return st;
    }
    serial_printf("[boot]  starting %s\n", e->title);
    console_plain();
    /* As the firmware does before any boot option: five minutes, which
     * the system started disarms when it is ready to. */
    BS->SetWatchdogTimer(300, 0, 0, NULL);
    st = BS->StartImage(h, NULL, NULL);
    BS->SetWatchdogTimer(0, 0, 0, NULL);
    BS->FreePool(dp);
    serial_printf("[boot]  %s returned (%x)\n", e->title, (UINT64)st);
    return st;
}

static void firmware_settings(char *msg, UINTN cap)
{
    EFI_GUID g    = EFI_GLOBAL_VARIABLE;
    UINT64   v    = 0;
    UINTN    n    = sizeof(v);
    UINT32   attr = 0;
    if (EFI_ERROR(ST->RuntimeServices->GetVariable((CHAR16 *)u"OsIndications", &g, &attr, &n, &v))) {
        v = 0;
    }
    v |= EFI_OS_INDICATIONS_BOOT_TO_FW_UI;
    const EFI_STATUS st = ST->RuntimeServices->SetVariable(
        (CHAR16 *)u"OsIndications", &g,
        EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS, sizeof(v), &v);
    if (EFI_ERROR(st)) {
        msg[0] = '\0';
        append(msg, cap, "The firmware would not take the request for its settings.");
        return;
    }
    serial_puts("[boot]  restarting into the firmware's settings\n");
    ST->RuntimeServices->ResetSystem(EFI_RESET_COLD, EFI_SUCCESS, 0, NULL);
}

/* Any key within `seconds`, showing what boots if none comes. */
static int key_within(int seconds, const char *what)
{
    EFI_INPUT_KEY k;
    if (ST->ConIn == NULL) {
        return 0;
    }
    if (seconds <= 0) {
        return !EFI_ERROR(ST->ConIn->ReadKeyStroke(ST->ConIn, &k));
    }
    serial_printf("[boot]  %s in %u s; any key opens the menu\n", what, (UINT64)seconds);
    for (int s = seconds; s > 0; s--) {
        char line[120] = "\rStarting ";
        char n[4]      = { (char)('0' + (s > 9 ? 9 : s)), ' ', 's', '\0' };
        append(line, sizeof(line), what);
        append(line, sizeof(line), " in ");
        append(line, sizeof(line), n);
        append(line, sizeof(line), ". Press any key for the menu.   ");
        CHAR16 wide[120];
        b_widen(wide, 120, line);
        ST->ConOut->OutputString(ST->ConOut, wide);
        for (int t = 0; t < 20; t++) {
            if (!EFI_ERROR(ST->ConIn->ReadKeyStroke(ST->ConIn, &k))) {
                return 1;
            }
            BS->Stall(50000);
        }
    }
    ST->ConOut->OutputString(ST->ConOut, (CHAR16 *)u"\r\n");
    return 0;
}

char menu_run(EFI_SYSTEM_TABLE *st, EFI_HANDLE image, boot_system_t *sys, char want, int *chosen)
{
    ST      = st;
    BS      = st->BootServices;
    self    = image;
    *chosen = 0;
    build(sys, want);
    int  def = default_index(sys), sel;
    char msg[96] = "";
    if (ST->ConIn != NULL) {
        ST->ConIn->Reset(ST->ConIn, 0); /* a key left over from the firmware's own menu is not an answer */
    }
    console_plain();
    if (!key_within(sys->cfg.timeout, entries[def].title)) {
        if (entries[def].kind == KIND_NYRF || ST->ConOut == NULL) {
            return want;
        }
        const EFI_STATUS r = chainload(&entries[def]);
        append(msg, sizeof(msg), entries[def].title);
        append(msg, sizeof(msg), EFI_ERROR(r) ? " could not be started." : " came back.");
    }
    if (ST->ConIn == NULL || ST->ConOut == NULL) {
        return want;
    }
    sel = def;
    for (;;) {
        draw(sel, def, msg);
        EFI_INPUT_KEY k;
        while (EFI_ERROR(ST->ConIn->ReadKeyStroke(ST->ConIn, &k))) {
            BS->Stall(20000);
        }
        msg[0]  = '\0';
        int run = -1;
        if (k.ScanCode == SCAN_UP) {
            sel = sel > 0 ? sel - 1 : nentries - 1;
        } else if (k.ScanCode == SCAN_DOWN) {
            sel = sel + 1 < nentries ? sel + 1 : 0;
        } else if (k.ScanCode == SCAN_HOME) {
            sel = 0;
        } else if (k.ScanCode == SCAN_END) {
            sel = nentries - 1;
        } else if (k.ScanCode == SCAN_ESC) {
            run = def;
        } else if (k.UnicodeChar == '\r' || k.UnicodeChar == '\n') {
            run = sel;
        } else if (k.UnicodeChar >= '1' && k.UnicodeChar <= '9' && k.UnicodeChar - '1' < nentries) {
            run = sel = k.UnicodeChar - '1';
        } else if (k.UnicodeChar == 'd' || k.UnicodeChar == 'D') {
            entry_t *e = &entries[sel];
            if (e->kind == KIND_FIRMWARE) {
                append(msg, sizeof(msg), "The firmware's settings cannot be the default.");
                continue;
            }
            const boot_cfg_t was = sys->cfg;
            sys->cfg.entry[0]    = '\0';
            append(sys->cfg.entry, sizeof(sys->cfg.entry), e->id);
            if (e->kind == KIND_NYRF && e->slot != sys->cfg.default_slot && e->slot != sys->cfg.try_slot) {
                sys->cfg.default_slot = e->slot; /* the one before, from now on: a rollback */
                sys->cfg.failed_slot  = 0;
            }
            if (system_cfg_write(sys) == 0) {
                def = sel;
                append(msg, sizeof(msg), e->title);
                append(msg, sizeof(msg), " is the default now.");
            } else {
                sys->cfg = was;
                append(msg, sizeof(msg), "boot.cfg could not be written; nothing changed.");
            }
        }
        if (run < 0) {
            continue;
        }
        entry_t *e = &entries[run];
        if (e->kind == KIND_NYRF) {
            console_plain();
            *chosen = (e->slot != want ? MENU_CHOSEN : 0) | (e->safe ? MENU_SAFE : 0);
            return e->slot;
        }
        if (e->kind == KIND_FIRMWARE) {
            firmware_settings(msg, sizeof(msg));
            continue;
        }
        const EFI_STATUS r = chainload(e);
        append(msg, sizeof(msg), e->title);
        append(msg, sizeof(msg), EFI_ERROR(r) ? " could not be started." : " came back.");
    }
}
