/* disks: every disk, and the partitions on it, as part.c read them - what
 * each one is by its type, its name, what it holds, how big it is, and
 * whether nyrf uses it. Nothing here writes. */

#include <kernel/nysh.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/string.h>
#include <kernel/sysvol.h>
#include <kernel/terminal.h>
#include <kernel/vfs.h>

/* A size in sectors as a person reads it: 260 MiB, 1.1 GiB, 405 GiB. */
static void size_text(uint64_t sectors, char *out, size_t cap)
{
    static const char *const units[] = { "KiB", "MiB", "GiB", "TiB" };
    uint64_t                 tenths  = sectors * 10 / 2; /* KiB, in tenths */
    int                      u       = 0;
    while (tenths >= 10240 && u < 3) {
        tenths /= 1024;
        u++;
    }
    if (tenths < 100) {
        ksnprintf(out, cap, "%lu.%lu %s", tenths / 10, tenths % 10, units[u]);
    } else {
        ksnprintf(out, cap, "%lu %s", (tenths + 5) / 10, units[u]);
    }
}

static const char *table_name(int t)
{
    switch (t) {
    case DISK_TABLE_NONE:  return "no partition table";
    case DISK_TABLE_GPT:   return "GPT";
    case DISK_TABLE_MBR:   return "MBR";
    default:               return "not understood: never written";
    }
}

/* What nyrf does with a partition, for the last column. */
static const char *role(int i, const part_t *p)
{
    if (i == sysvol_part()) {
        return p->writable ? C_GREEN "/system" C_RESET : C_YELLOW "/system, read-only" C_RESET;
    }
    if (p->writable) {
        return C_GREEN "~ (home)" C_RESET;
    }
    return "";
}

static int cmd_disks(int argc, char **argv)
{
    const int verbose = argc > 1 && (strcmp(argv[1], "-v") == 0 || strcmp(argv[1], "--verbose") == 0);
    if (argc > 1 && !verbose) {
        term_puts("usage: disks [-v]\n");
        return 2;
    }
    part_init();
    if (disk_count() == 0) {
        term_puts(C_GREY "no disks: no SATA (AHCI) or NVMe controller with a disk on it" C_RESET "\n");
        return 0;
    }
    for (int d = 0; d < disk_count(); d++) {
        const disk_t *k = disk_get(d);
        char          size[24];
        size_text(k->sectors, size, sizeof(size));
        term_printf(C_BOLD "disk %d" C_RESET "  %s " C_GREY G_MIDDOT " %s " G_MIDDOT " %s %d " G_MIDDOT C_RESET " %s\n", d,
                    k->model, size, k->kind == DISK_NVME ? "NVMe namespace" : k->kind == DISK_USB ? "USB storage" : "AHCI port", k->port,
                    table_name(k->table));
        if (k->table == DISK_TABLE_NONE) {
            const blkdev_t whole = blk_whole(d);
            char           label[12];
            if (fat32_label(&whole, label)) {
                term_printf("      FAT32 across the whole disk%s%s%s%s\n", label[0] ? ", \"" : "", label,
                            label[0] ? "\"" : "", persist_available() ? C_GREY "  (the development layout's home)" C_RESET : "");
            }
            continue;
        }
        for (int i = 0; i < part_count(); i++) {
            const part_t *p = part_get(i);
            if (p->disk != d) {
                continue;
            }
            size_text(p->sectors, size, sizeof(size));
            char what[48];
            ksnprintf(what, sizeof(what), "%s%s%s%s", p->fs, p->label[0] ? " \"" : "", p->label, p->label[0] ? "\"" : "");
            term_printf("  %3d  %9s  %-22s %-16s %-24s %s\n", p->index, size, part_type_name(p), p->name, what,
                        role(i, p));
            if (verbose && !p->mbr) {
                char type[37], guid[37];
                part_guid_text(p->type, type);
                part_guid_text(p->guid, guid);
                term_printf(C_GREY "       sectors %lu-%lu  type %s\n       guid %s  attributes %lx" C_RESET "\n",
                            p->first, p->first + p->sectors - 1, type, guid, p->attrs);
            }
        }
    }
    term_puts(C_GREY "nyrf writes only where the last column says so; every other write to a disk with a partition "
                     "table is refused." C_RESET "\n");
    return 0;
}

const command_t cmds_disk[] = {
    { "disks", "[-v]", "the disks and their partitions, and which ones nyrf uses", "system", cmd_disks, NULL, 0 },
    { "lsblk", "[-v]", "the same as disks",                                        "system", cmd_disks, NULL, 0 },
};
const int cmds_disk_count = (int)(sizeof(cmds_disk) / sizeof(cmds_disk[0]));
