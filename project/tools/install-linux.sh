#!/usr/bin/env bash
# Installs nyrf OS beside Linux (and Windows) from a running Linux, into
# free space on the disk: tools/install-linux.sh --help says how.
#
# The same layout as install-windows.ps1 makes (INSTALL.md): two FAT32
# partitions of type Microsoft basic data, nyrf-system (GPT name and FAT
# label NYRF-SYSTEM, slot a, boot.cfg) and nyrf-home (NYRF-HOME); the loader
# at \EFI\nyrf\nyrfboot.efi on the EFI system partition; a firmware boot
# entry for it (efibootmgr), last in the boot order unless --first; and, if
# systemd-boot is what starts this machine, an entry for nyrf in its menu.
#
# It never shrinks anything: Linux cannot shrink a mounted ext4, nor safely
# any NTFS. Make the room first - in Windows' Disk Management, or with
# GParted from a live USB - and this uses only unallocated space, which it
# finds itself and shows before using.
#
# --dry-run prints every step and command and changes nothing. Everything
# is logged. A disk image file works as the target too (--disk disk.img):
# then partitions are made in the file, the volumes are written with mtools
# instead of being mounted, and no boot entry is made - which is how this
# script is tested, without root.

set -euo pipefail
export MTOOLS_SKIP_CHECK=1 # volumes inside an image have no drive geometry worth checking

BASIC_DATA=ebd0a0a2-b9e5-4433-87c0-68b6b72699c7
SIZE_GB=16
SYSTEM_GB=1
DISK=""
SOURCE="$(cd "$(dirname "$0")" && pwd)"
FIRST=0
DRY=0
YES=0
LOG="${TMPDIR:-/tmp}/nyrf-install-$(date +%Y%m%d-%H%M%S).log"

usage() {
    cat <<'EOF'
install-linux.sh [--disk DEV|IMAGE] [--size GB] [--source DIR] [--first] [--dry-run] [--log FILE]

  --disk     the disk to install on: /dev/nvme0n1, /dev/sda, or a disk image
             file to test with (default: the disk of the EFI system partition)
  --size     GB of unallocated space to use, 2 to 33 (default 16): 1 for the
             system, the rest for the home
  --source   the release: kernel.elf, initrd.tar, nyrfboot.efi, manifest.txt
             (default: the folder this script is in)
  --first    put nyrf first in the firmware's boot order
  --dry-run  print every step and command, change nothing
  --yes      do not ask (only with --dry-run, or with an image file)
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
    --disk) DISK="$2"; shift 2 ;;
    --size) SIZE_GB="$2"; shift 2 ;;
    --source) SOURCE="$2"; shift 2 ;;
    --first) FIRST=1; shift ;;
    --dry-run) DRY=1; shift ;;
    --yes) YES=1; shift ;;
    --log) LOG="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown argument: $1" >&2; usage >&2; exit 2 ;;
    esac
done

say() { printf '%s\n' "$*" | tee -a "$LOG"; }
stop() { say ""; say "STOPPED: $*"; say "Log: $LOG"; exit 1; }

# A step that changes something: run, or only shown with --dry-run.
step() {
    local what="$1"; shift
    if [ "$DRY" = 1 ]; then
        say "  [would] $what"
        say "          $*"
        return 0
    fi
    say "  $what"
    printf '          %s\n' "$*" >>"$LOG"
    if ! "$@" >>"$LOG" 2>&1; then
        stop "'$what' failed (the log has its output). What was done before it is listed above."
    fi
}

need() { command -v "$1" >/dev/null 2>&1 || stop "$1 is needed (package: $2)"; }

say "nyrf OS installer for Linux, $(date '+%Y-%m-%d %H:%M')"
say "Log: $LOG"
[ "$DRY" = 1 ] && say "This is a dry run (--dry-run): nothing will be changed."
say ""
say "Checking:"

case "$SIZE_GB" in ''|*[!0-9]*) stop "--size takes a whole number of GB" ;; esac
[ "$SIZE_GB" -ge 2 ] && [ "$SIZE_GB" -le 33 ] || stop "--size must be 2 to 33 GB (FAT32 is kept to 32 GB, as Windows keeps it)"
HOME_GB=$((SIZE_GB - SYSTEM_GB))

need sfdisk util-linux
need mkfs.fat dosfstools
need sha256sum coreutils

# The release, checked against its manifest.
[ -f "$SOURCE/manifest.txt" ] || stop "no manifest.txt in $SOURCE"
VERSION=$(sed -n 's/^version \([^ ]*\).*/\1/p' "$SOURCE/manifest.txt" | head -1)
[ -n "$VERSION" ] || stop "$SOURCE/manifest.txt is not a nyrf manifest"
for f in kernel.elf initrd.tar nyrfboot.efi; do
    want=$(grep -F "file $f " "$SOURCE/manifest.txt" | head -1 | cut -d' ' -f3-4)
    [ -n "$want" ] || stop "the manifest does not name $f"
    [ -f "$SOURCE/$f" ] || stop "$f is missing from $SOURCE"
    got="$(stat -c %s "$SOURCE/$f") $(sha256sum "$SOURCE/$f" | cut -d' ' -f1)"
    [ "$got" = "$want" ] || stop "$f is not the file the manifest names: download the release again"
done
say "  release: nyrf $VERSION, every file matches its manifest"

IMAGE=0
if [ -z "$DISK" ]; then
    [ -d /sys/firmware/efi ] || stop "this Linux was not started in UEFI mode: nyrf boots only from UEFI"
    esp_src=$(findmnt -n -o SOURCE /boot/efi 2>/dev/null || findmnt -n -o SOURCE /efi 2>/dev/null ||
              findmnt -n -o SOURCE /boot 2>/dev/null || true)
    [ -n "$esp_src" ] || stop "the EFI system partition is not mounted on /boot/efi, /efi or /boot; give --disk"
    DISK="/dev/$(lsblk -n -o PKNAME "$esp_src" | head -1)"
fi
if [ -f "$DISK" ]; then
    IMAGE=1
    need mformat mtools
    say "  target: the image file $DISK (a test: no boot entry will be made)"
else
    [ -b "$DISK" ] || stop "$DISK is neither a disk nor an image file"
    [ -d /sys/firmware/efi ] || stop "this Linux was not started in UEFI mode: nyrf boots only from UEFI"
    if [ "$DRY" = 0 ] && [ "$(id -u)" != 0 ]; then stop "run this as root (sudo), or with --dry-run"; fi
    need efibootmgr efibootmgr
    need lsblk util-linux
    sector=$(blockdev --getss "$DISK" 2>/dev/null || cat "/sys/block/$(basename "$DISK")/queue/logical_block_size")
    [ "$sector" = 512 ] || stop "$DISK has $sector-byte sectors; nyrf's drivers read 512-byte ones"
    if [ -r /sys/firmware/efi/efivars/SecureBoot-8be4df61-93ca-11d2-aa0d-00e098032b8c ]; then
        sb=$(od -An -t u1 -j4 -N1 /sys/firmware/efi/efivars/SecureBoot-8be4df61-93ca-11d2-aa0d-00e098032b8c | tr -d ' ')
        [ "$sb" = 1 ] && stop "Secure Boot is on, and the firmware will not start nyrf's loader, which is not signed. Turn it off in the firmware settings first (with BitLocker on in Windows, suspend it before)."
        say "  Secure Boot: off"
    fi
    say "  disk: $DISK, $(lsblk -dn -o MODEL,SIZE "$DISK" | xargs), $sector-byte sectors"
fi

label=$(sfdisk --json "$DISK" 2>/dev/null | sed -n 's/.*"label": *"\([^"]*\)".*/\1/p' | head -1)
[ "$label" = gpt ] || stop "$DISK has no GPT (sfdisk says: ${label:-nothing})"
if sfdisk --dump "$DISK" 2>/dev/null | grep -qiE 'name="?nyrf-(system|home)'; then
    stop "nyrf is installed already on $DISK: update it from nyrf with update, or remove its partitions first"
fi

say ""
say "$DISK as it is now:"
sfdisk --list "$DISK" 2>/dev/null | sed -n '/^Device/,$p' | sed 's/^/  /' | tee -a "$LOG"

# The first unallocated region big enough, from sfdisk's own list of them.
need_sectors=$((SIZE_GB * 1024 * 1024 * 2))
region=""
while read -r s e n _; do
    case "$s$e$n" in ''|*[!0-9]*) continue ;; esac
    # A little more than asked for: the start is rounded up to 1 MiB.
    if [ "$n" -ge $((need_sectors + 2048)) ]; then region="$s $n"; break; fi
done < <(sfdisk --list-free "$DISK" 2>/dev/null)
[ -n "$region" ] || stop "no unallocated space of $SIZE_GB GB on $DISK. Make room first - shrink a partition in Windows' Disk Management, or with GParted from a live USB - and run this again."
start=${region% *}
start=$(( (start + 2047) / 2048 * 2048 ))
sys_sectors=$((SYSTEM_GB * 1024 * 1024 * 2))
home_sectors=$((HOME_GB * 1024 * 1024 * 2))
home_start=$((start + sys_sectors))

say ""
say "The plan:"
say "  nyrf-system: $SYSTEM_GB GB FAT32 at sector $start, GPT name nyrf-system, label NYRF-SYSTEM"
say "  nyrf-home:   $HOME_GB GB FAT32 at sector $home_start, GPT name nyrf-home, label NYRF-HOME"
say "  nyrf $VERSION into nyrf-system as slot a"
say "  the loader to \\EFI\\nyrf\\nyrfboot.efi on the EFI system partition"
if [ "$IMAGE" = 0 ]; then
    say "  a firmware boot entry 'nyrf OS', $( [ "$FIRST" = 1 ] && echo first || echo last ) in the boot order"
fi
say ""
if [ "$DRY" = 0 ] && [ "$YES" = 0 ]; then
    read -r -p "Type YES to install nyrf on $DISK: " answer
    [ "$answer" = YES ] || stop "you did not type YES"
elif [ "$DRY" = 0 ] && [ "$IMAGE" = 0 ]; then
    stop "--yes only works with --dry-run or an image file"
fi

# -- the install ---------------------------------------------------------------------------

cfg=$(mktemp)
trap 'rm -f "$cfg"' EXIT
{
    printf '%s\n' "# nyrf OS: which copy of the system boots. Read and written by the loader" \
        "# (\\EFI\\nyrf\\nyrfboot.efi) and by nyrf's update; see INSTALL.md." \
        "default=a" "try=-" "tries=0" "failed=-" "timeout=3" "entry=nyrf"
} >"$cfg"
pad=$((511 - $(stat -c %s "$cfg")))
printf '%*s\n' "$pad" '' >>"$cfg"

step "a copy of the partition table, to $LOG.sfdisk" sh -c "sfdisk --dump '$DISK' > '$LOG.sfdisk'"
step "make nyrf-system and nyrf-home" sh -c "printf '%s\n' \
    'start=$start, size=$sys_sectors, type=$BASIC_DATA, name=\"nyrf-system\", attrs=\"GUID:63\"' \
    'start=$home_start, size=$home_sectors, type=$BASIC_DATA, name=\"nyrf-home\"' \
    | sfdisk --append --no-reread --no-tell-kernel '$DISK'"

if [ "$IMAGE" = 1 ]; then
    # Volumes in the file, at their offsets: mkfs.fat and mtools both take one.
    sysdev="$DISK"; homedev="$DISK"
    step "format nyrf-system FAT32" mkfs.fat -F 32 -n NYRF-SYSTEM -S 512 --offset "$start" "$DISK" $((sys_sectors / 2))
    step "format nyrf-home FAT32" mkfs.fat -F 32 -n NYRF-HOME -S 512 --offset "$home_start" "$DISK" $((home_sectors / 2))
    img="$DISK@@$((start * 512))"
    step "copy nyrf into slot a, and boot.cfg" sh -c "mmd -i '$img' ::/system ::/system/a ::/system/b &&
        mcopy -i '$img' '$SOURCE/kernel.elf' '$SOURCE/initrd.tar' '$SOURCE/manifest.txt' ::/system/a/ &&
        mcopy -i '$img' '$cfg' ::/system/boot.cfg"
    esp_start=$(sfdisk --dump "$DISK" | grep -i 'type= *C12A7328' | head -1 | sed -n 's/.*start= *\([0-9]*\).*/\1/p')
    [ -n "$esp_start" ] || stop "the image has no EFI system partition"
    esp="$DISK@@$((esp_start * 512))"
    step "the loader onto the EFI system partition" sh -c "mmd -D s -i '$esp' ::/EFI/nyrf 2>/dev/null || true;
        mcopy -o -i '$esp' '$SOURCE/nyrfboot.efi' ::/EFI/nyrf/nyrfboot.efi"
    step "check what was copied" sh -c "mcopy -n -i '$img' ::/system/a/kernel.elf - | cmp - '$SOURCE/kernel.elf' &&
        mcopy -n -i '$esp' ::/EFI/nyrf/nyrfboot.efi - | cmp - '$SOURCE/nyrfboot.efi'"
else
    step "tell the kernel about the new partitions" sh -c "partx --add '$DISK' || partprobe '$DISK'; udevadm settle"
    find_part() {
        lsblk -ln -o PATH,PARTLABEL "$DISK" | while read -r path name; do
            if [ "$name" = "$1" ]; then echo "$path"; break; fi
        done
    }
    sysdev=$(find_part nyrf-system || true); homedev=$(find_part nyrf-home || true)
    if [ "$DRY" = 1 ]; then sysdev="${sysdev:-<nyrf-system>}"; homedev="${homedev:-<nyrf-home>}"; fi
    [ -n "$sysdev" ] && [ -n "$homedev" ] || stop "the new partitions did not appear"
    step "format nyrf-system FAT32" mkfs.fat -F 32 -n NYRF-SYSTEM -s 8 "$sysdev"
    cluster=8; [ "$HOME_GB" -gt 8 ] && cluster=16; [ "$HOME_GB" -gt 16 ] && cluster=32
    step "format nyrf-home FAT32" mkfs.fat -F 32 -n NYRF-HOME -s "$cluster" "$homedev"
    mnt=$(mktemp -d)
    step "copy nyrf into slot a, and boot.cfg" sh -c "mount -t vfat '$sysdev' '$mnt' &&
        mkdir -p '$mnt/system/a' '$mnt/system/b' &&
        cp '$SOURCE/kernel.elf' '$SOURCE/initrd.tar' '$SOURCE/manifest.txt' '$mnt/system/a/' &&
        cp '$cfg' '$mnt/system/boot.cfg' && sync &&
        cmp '$mnt/system/a/kernel.elf' '$SOURCE/kernel.elf' && cmp '$mnt/system/a/initrd.tar' '$SOURCE/initrd.tar';
        r=\$?; umount '$mnt'; exit \$r"
    rmdir "$mnt" 2>/dev/null || true
    espdir=$(findmnt -n -o TARGET "$esp_src")
    step "the loader to $espdir/EFI/nyrf/nyrfboot.efi" sh -c "mkdir -p '$espdir/EFI/nyrf' &&
        cp '$SOURCE/nyrfboot.efi' '$espdir/EFI/nyrf/nyrfboot.efi' && sync &&
        cmp '$espdir/EFI/nyrf/nyrfboot.efi' '$SOURCE/nyrfboot.efi'"
    esp_part=$(lsblk -n -o PARTN "$esp_src" | head -1 | xargs)
    order=$(efibootmgr | sed -n 's/^BootOrder: *//p')
    step "a firmware boot entry 'nyrf OS'" efibootmgr --create --disk "$DISK" --part "$esp_part" \
        --label "nyrf OS" --loader '\EFI\nyrf\nyrfboot.efi'
    if [ "$FIRST" = 0 ] && [ -n "$order" ]; then
        # efibootmgr --create puts the new entry first; the order is put back,
        # with nyrf's at the end.
        if [ "$DRY" = 0 ]; then
            new=$(efibootmgr | sed -n 's/^Boot\([0-9A-Fa-f]\{4\}\)\*\{0,1\} nyrf OS.*/\1/p' | head -1)
        else
            new=XXXX
        fi
        step "nyrf last in the boot order" efibootmgr --bootorder "$order,$new"
    fi
    if command -v bootctl >/dev/null 2>&1 && bootctl is-installed >/dev/null 2>&1; then
        entries="$(bootctl --print-esp-path)/loader/entries"
        step "an entry for nyrf in systemd-boot's menu" sh -c "mkdir -p '$entries' &&
            printf 'title   nyrf OS\nefi     /EFI/nyrf/nyrfboot.efi\n' > '$entries/nyrf.conf'"
    fi
fi

say ""
if [ "$DRY" = 1 ]; then
    say "Dry run finished: nothing was changed."
else
    say "nyrf $VERSION is installed on $DISK."
    [ "$IMAGE" = 0 ] && say "Restart, and pick nyrf OS in the firmware's boot menu (F9 on an HP), or in systemd-boot's."
fi
say "Log: $LOG"
