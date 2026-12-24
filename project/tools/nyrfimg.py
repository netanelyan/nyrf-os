#!/usr/bin/env python3
"""Disk images for nyrf, made and changed on the host: GPT, FAT32, files.

    nyrfimg.py manifest OUT --version V [--base URL] FILE...
                                    a release's manifest.txt: each file's size and SHA-256
    nyrfimg.py usb OUT --dist DIR [--system-mib N] [--home-mib N] [--packages DIR]
                                    the ready-to-flash image: GPT, an ESP with the loader as
                                    \\EFI\\BOOT\\BOOTX64.EFI, nyrf-system with slot a, nyrf-home -
                                    with the packages of DIR's packages.txt installed in it
    nyrfimg.py install PKGDIR HOME  the packages of PKGDIR/packages.txt installed into the folder
                                    HOME, a home as nyrf has it: for the initrd's own
    nyrfimg.py parts IMG            the partition table, as nyrf's disks command lists it
    nyrfimg.py sums IMG             SHA-256 of each partition, and of the sectors outside them
    nyrfimg.py ls IMG PART [PATH] [-R]
    nyrfimg.py cat IMG PART PATH
    nyrfimg.py put IMG PART SRC DEST    a file, or a folder and all in it, into the volume
    nyrfimg.py rm IMG PART PATH

PART is a partition's number or its GPT name (nyrf-system, nyrf-home).
Only the Python standard library is used - no parted, no mtools, no root -
so the same tool builds the release on GitHub's runners, on Linux and on
Windows. What it writes is checked against the kernel's own reader and
against fsck.fat (see README.md, "Installing").

Volumes are FAT32 as Windows makes them: 512-byte sectors, two FATs, the
cluster size Windows would choose (smaller, if a volume would otherwise
have too few clusters to count as FAT32), the label in the boot sector and
in the root directory, long names where 8.3 cannot hold a name.
"""

import argparse
import gzip
import hashlib
import io
import os
import struct
import sys
import tarfile
import time
import uuid
import zlib

SECTOR = 512
MIB = 1024 * 1024

TYPES = {
    "esp":      "c12a7328-f81f-11d2-ba4b-00a0c93ec93b",
    "msr":      "e3c9e316-0b5c-4db8-817d-f92df00215ae",
    "basic":    "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7",
    "recovery": "de94bba4-06d1-4d40-a16a-bfd50179d6ac",
    "linux":    "0fc63daf-8483-4772-8e79-3d69d8477de4",
    "xbootldr": "bc13c2ff-59e6-4262-a352-b275fd6f7172",
}
NAMES = {v: k for k, v in TYPES.items()}

# GPT attribute 63 on a basic data partition: Windows gives it no drive
# letter. nyrf-system has it, so Windows neither shows it nor caches it.
NO_DRIVE_LETTER = 1 << 63

BOOT_CFG = (
    "# nyrf OS: which copy of the system boots. Read and written by the loader\n"
    "# (\\EFI\\nyrf\\nyrfboot.efi) and by nyrf's update; see INSTALL.md.\n"
    "default=a\ntry=-\ntries=0\nfailed=-\ntimeout=3\nentry=nyrf\n"
)


def padded_cfg(text=BOOT_CFG):
    """boot.cfg as nyrf keeps it: at least 512 bytes, so that it is always
    rewritten in place."""
    if len(text) < 511:
        text += " " * (511 - len(text)) + "\n"
    return text.encode("ascii")


# -- GPT ---------------------------------------------------------------------------------------

class Part:
    def __init__(self, index, first, last, type_guid, guid, name, attrs=0):
        self.index, self.first, self.last = index, first, last
        self.type, self.guid, self.name, self.attrs = type_guid, guid, name, attrs

    @property
    def sectors(self):
        return self.last - self.first + 1


def write_gpt(f, total, parts, disk_guid=None):
    """Protective MBR, primary and backup GPT, for `parts` (Part, first..last inclusive)."""
    disk_guid = disk_guid or str(uuid.uuid4())
    entries = bytearray(128 * 128)
    for i, p in enumerate(parts):
        name = p.name.encode("utf-16-le")[:72]
        struct.pack_into("<16s16sQQQ72s", entries, i * 128, uuid.UUID(p.type).bytes_le,
                         uuid.UUID(p.guid).bytes_le, p.first, p.last, p.attrs, name)
    ecrc = zlib.crc32(entries) & 0xFFFFFFFF

    def header(my, alt, entries_lba):
        h = bytearray(struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, my, alt, 34, total - 34,
                                  uuid.UUID(disk_guid).bytes_le, entries_lba, 128, 128, ecrc))
        struct.pack_into("<I", h, 16, zlib.crc32(h) & 0xFFFFFFFF)
        return bytes(h).ljust(SECTOR, b"\0")

    mbr = bytearray(SECTOR)
    struct.pack_into("<B3sB3sII", mbr, 446, 0, b"\x00\x02\x00", 0xEE, b"\xff\xff\xff", 1,
                     min(total - 1, 0xFFFFFFFF))
    mbr[510:512] = b"\x55\xaa"
    f.seek(0)
    f.write(mbr)
    f.write(header(1, total - 1, 2))
    f.write(entries)
    f.seek((total - 33) * SECTOR)
    f.write(entries)
    f.write(header(total - 1, 1, total - 33))


def read_gpt(f):
    f.seek(SECTOR)
    h = f.read(92)
    if h[:8] != b"EFI PART":
        raise SystemExit("no GPT on this image")
    entries_lba, n, size = struct.unpack_from("<QII", h, 72)
    f.seek(entries_lba * SECTOR)
    raw = f.read(n * size)
    parts = []
    for i in range(n):
        t, g, first, last, attrs, name = struct.unpack_from("<16s16sQQQ72s", raw, i * size)
        if t == b"\0" * 16:
            continue
        parts.append(Part(i + 1, first, last, str(uuid.UUID(bytes_le=t)), str(uuid.UUID(bytes_le=g)),
                          name.decode("utf-16-le").split("\0")[0], attrs))
    return parts


def find_part(f, which):
    for p in read_gpt(f):
        if str(p.index) == str(which) or p.name == which:
            return p
    raise SystemExit("no partition %s" % which)


# -- FAT32 -------------------------------------------------------------------------------------

ATTR_DIR, ATTR_VOLUME, ATTR_ARCH, ATTR_LFN = 0x10, 0x08, 0x20, 0x0F
EOC = 0x0FFFFFFF
SFN_OK = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789$%'-_@~`!(){}^#&")


def fat_time(t=None):
    tm = time.gmtime(t if t is not None else time.time())
    date = ((tm.tm_year - 1980) << 9) | (tm.tm_mon << 5) | tm.tm_mday
    return date, (tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec // 2)


def cluster_size(sectors):
    """Sectors per cluster as Windows chooses them for FAT32, halved while
    there would be too few clusters for a FAT32 at all."""
    size = sectors * SECTOR
    for limit, spc in ((64 * MIB, 1), (128 * MIB, 2), (256 * MIB, 4), (8192 * MIB, 8), (16384 * MIB, 16)):
        if size <= limit:
            break
    else:
        spc = 32
    while spc > 1 and (sectors - 32) // spc < 65525 + 16:
        spc //= 2
    return spc


class Entry:
    def __init__(self, name, short, attr, cluster, size, offset, nslots):
        self.name, self.short, self.attr = name, short, attr
        self.cluster, self.size, self.offset, self.nslots = cluster, size, offset, nslots

    @property
    def is_dir(self):
        return bool(self.attr & ATTR_DIR)


class Fat:
    """A FAT32 volume at byte `base` of file f, `sectors` long."""

    def __init__(self, f, base, sectors):
        self.f, self.base, self.sectors = f, base, sectors
        b = self.read(0, 1)
        if b[510:512] != b"\x55\xaa" or struct.unpack_from("<H", b, 11)[0] != SECTOR:
            raise SystemExit("not a FAT32 volume")
        self.spc = b[13]
        self.reserved, = struct.unpack_from("<H", b, 14)
        self.fats = b[16]
        self.fat_sectors, = struct.unpack_from("<I", b, 36)
        self.root, = struct.unpack_from("<I", b, 44)
        self.fsinfo, = struct.unpack_from("<H", b, 48)
        total, = struct.unpack_from("<I", b, 32)
        self.data = self.reserved + self.fats * self.fat_sectors
        self.clusters = min((total - self.data) // self.spc, self.fat_sectors * 128 - 2)
        self.cb = self.spc * SECTOR
        raw = self.read(self.reserved, self.fat_sectors)
        self.fat = list(struct.unpack("<%dI" % (len(raw) // 4), raw))
        self.hint = 2

    # sectors and clusters
    def read(self, lba, n):
        self.f.seek(self.base + lba * SECTOR)
        return self.f.read(n * SECTOR)

    def write(self, lba, data):
        assert len(data) % SECTOR == 0 and lba + len(data) // SECTOR <= self.sectors
        self.f.seek(self.base + lba * SECTOR)
        self.f.write(data)

    def lba(self, c):
        return self.data + (c - 2) * self.spc

    def chain(self, c):
        out, seen = [], set()
        while 2 <= c < self.clusters + 2 and c not in seen:
            out.append(c)
            seen.add(c)
            c = self.fat[c] & 0x0FFFFFFF
        return out

    def read_chain(self, c, size=None):
        data = b"".join(self.read(self.lba(x), self.spc) for x in self.chain(c))
        return data if size is None else data[:size]

    def alloc(self, n):
        got = []
        c = self.hint
        for _ in range(self.clusters):
            if len(got) == n:
                break
            if self.fat[c] & 0x0FFFFFFF == 0:
                got.append(c)
            c = c + 1 if c + 1 < self.clusters + 2 else 2
        if len(got) < n:
            raise SystemExit("the volume is full")
        for a, b in zip(got, got[1:]):
            self.fat[a] = (self.fat[a] & 0xF0000000) | b
        self.fat[got[-1]] = (self.fat[got[-1]] & 0xF0000000) | EOC
        self.hint = got[-1] + 1 if got[-1] + 1 < self.clusters + 2 else 2
        return got

    def free_chain(self, c):
        for x in self.chain(c):
            self.fat[x] &= 0xF0000000

    def write_chain(self, clusters, data):
        data = data.ljust(len(clusters) * self.cb, b"\0")
        i = 0
        while i < len(clusters):
            j = i
            while j + 1 < len(clusters) and clusters[j + 1] == clusters[j] + 1:
                j += 1
            self.write(self.lba(clusters[i]), data[i * self.cb:(j + 1) * self.cb])
            i = j + 1

    def flush(self):
        raw = struct.pack("<%dI" % len(self.fat), *self.fat)
        for k in range(self.fats):
            self.write(self.reserved + k * self.fat_sectors, raw)
        if self.fsinfo:
            info = bytearray(self.read(self.fsinfo, 1))
            free = sum(1 for c in range(2, self.clusters + 2) if self.fat[c] & 0x0FFFFFFF == 0)
            struct.pack_into("<II", info, 488, free, self.hint)
            self.write(self.fsinfo, bytes(info))

    @staticmethod
    def format(f, base, sectors, label):
        spc = cluster_size(sectors)
        reserved, fats = 32, 2
        fat_sectors = (((sectors - reserved) // spc + 2) * 4 + SECTOR - 1) // SECTOR
        data = reserved + fats * fat_sectors
        clusters = (sectors - data) // spc
        f.seek(base)
        zero = b"\0" * MIB
        left = (data + spc) * SECTOR
        while left > 0:
            f.write(zero[:min(left, MIB)])
            left -= MIB
        lab = label.upper().encode("ascii")[:11].ljust(11)
        bpb = bytearray(SECTOR)
        struct.pack_into("<3s8sHBHBHHBHHHIIIHHIHH12sBBBI11s8s", bpb, 0, b"\xeb\x58\x90", b"NYRF    ", SECTOR, spc,
                         reserved, fats, 0, 0, 0xF8, 0, 32, 64, base // SECTOR, sectors, fat_sectors, 0, 0, 2, 1, 6,
                         b"\0" * 12, 0x80, 0, 0x29, int(time.time()) & 0xFFFFFFFF, lab, b"FAT32   ")
        bpb[0x5A:0x5E] = b"\xfa\xf4\xeb\xfd"  # not a boot disk: booted anyway, it halts
        bpb[510:512] = b"\x55\xaa"
        info = bytearray(SECTOR)
        struct.pack_into("<I", info, 0, 0x41615252)
        struct.pack_into("<III", info, 484, 0x61417272, clusters - 1, 3)
        struct.pack_into("<I", info, 508, 0xAA550000)
        for at, sec in ((0, bpb), (1, info), (6, bpb), (7, info)):
            f.seek(base + at * SECTOR)
            f.write(sec)
        fat0 = struct.pack("<III", 0x0FFFFFF8, 0x0FFFFFFF, EOC)
        for k in range(fats):
            f.seek(base + (reserved + k * fat_sectors) * SECTOR)
            f.write(fat0)
        date, tm = fat_time()
        vol = struct.pack("<11sBBBHHHHHHHI", lab, ATTR_VOLUME, 0, 0, 0, 0, 0, 0, tm, date, 0, 0)
        f.seek(base + data * SECTOR)
        f.write(vol)
        return Fat(f, base, sectors)

    # directories
    def entries(self, c):
        raw = self.read_chain(c)
        out, lfn, start = [], {}, None
        for off in range(0, len(raw), 32):
            e = raw[off:off + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5:
                lfn, start = {}, None
                continue
            attr = e[11]
            if attr & 0x3F == ATTR_LFN:
                if e[0] & 0x40:
                    lfn, start = {}, off
                part = e[1:11] + e[14:26] + e[28:32]
                lfn[e[0] & 0x1F] = part
                continue
            if attr & ATTR_VOLUME or e[0:1] == b".":
                lfn, start = {}, None
                continue
            short = e[0:11]
            base_, ext = short[:8].decode("ascii", "replace").rstrip(), short[8:].decode("ascii", "replace").rstrip()
            if e[12] & 0x08:
                base_ = base_.lower()
            if e[12] & 0x10:
                ext = ext.lower()
            name = base_ + ("." + ext if ext else "")
            nslots = 1
            if lfn:
                u = b"".join(lfn[k] for k in sorted(lfn))
                name = u.decode("utf-16-le", "replace").split("\0")[0].rstrip("￿")
                nslots += len(lfn)
            cl = struct.unpack_from("<H", e, 20)[0] << 16 | struct.unpack_from("<H", e, 26)[0]
            size, = struct.unpack_from("<I", e, 28)
            out.append(Entry(name, short, attr, cl, size, start if lfn else off, nslots))
            lfn, start = {}, None
        return out

    def lookup(self, path):
        """The entry at path, or None; the root is (None, root cluster)."""
        c, e = self.root, None
        for part in [p for p in path.replace("\\", "/").split("/") if p]:
            hit = [x for x in self.entries(c) if x.name.lower() == part.lower()]
            if not hit:
                return None
            e = hit[0]
            c = e.cluster
        return e

    def dir_cluster(self, path):
        if path.strip("/\\") == "":
            return self.root
        e = self.lookup(path)
        if e is None or not e.is_dir:
            raise SystemExit("%s: no such directory" % path)
        return e.cluster

    @staticmethod
    def fits_83(name):
        if name.count(".") > 1 or name.startswith("."):
            return None
        base_, _, ext = name.partition(".")
        if not 1 <= len(base_) <= 8 or len(ext) > 3 or (name.endswith(".")):
            return None
        flags = 0
        for part, bit in ((base_, 0x08), (ext, 0x10)):
            if part.upper() != part and part.lower() != part:
                return None
            if part and part.lower() == part and part.upper() != part:
                flags |= bit
            if any(ch.upper() not in SFN_OK for ch in part):
                return None
        return (base_.upper().ljust(8) + ext.upper().ljust(3)).encode("ascii"), flags

    def short_for(self, c, name):
        taken = {e.short for e in self.entries(c)}
        stem, _, ext = name.rpartition(".") if "." in name[1:] else (name, "", "")
        clean = lambda s: "".join(ch if ch.upper() in SFN_OK else "_" for ch in s.upper() if ch not in " .")
        b, x = clean(stem) or "_", clean(ext)[:3]
        for n in range(1, 1000000):
            tail = "~%d" % n
            s = (b[:8 - len(tail)] + tail).ljust(8) + x.ljust(3)
            if s.encode("ascii") not in taken:
                return s.encode("ascii")

    def add_entry(self, c, name, attr, cluster, size):
        fit = self.fits_83(name)
        taken = {e.short for e in self.entries(c)}
        if fit and fit[0] not in taken:
            short, flags, lfn = fit[0], fit[1], []
        else:
            short, flags = self.short_for(c, name), 0
            u = name.encode("utf-16-le")
            units = [u[i:i + 2] for i in range(0, len(u), 2)] + [b"\0\0"]
            while len(units) % 13:
                units.append(b"\xff\xff")
            chunks = [b"".join(units[i:i + 13]) for i in range(0, len(units), 13)]
            s = 0
            for ch in short:
                s = (((s & 1) << 7) + (s >> 1) + ch) & 0xFF
            lfn = []
            for i in range(len(chunks), 0, -1):
                p = chunks[i - 1]
                lfn.append(bytes([i | (0x40 if i == len(chunks) else 0)]) + p[0:10] + bytes([ATTR_LFN, 0, s]) +
                           p[10:22] + b"\0\0" + p[22:26])
        date, tm = fat_time()
        sfn = struct.pack("<11sBBBHHHHHHHI", short, attr, flags, 0, tm, date, date, cluster >> 16, tm, date,
                          cluster & 0xFFFF, size)
        slots = b"".join(lfn) + sfn
        chain = self.chain(c)
        raw = bytearray(self.read_chain(c))
        need = len(slots) // 32
        run, at = 0, None
        for off in range(0, len(raw), 32):
            if raw[off] in (0x00, 0xE5):
                run += 1
                if run == need:
                    at = off - (need - 1) * 32
                    break
                if raw[off] == 0x00 and off + need * 32 > len(raw):
                    break
            else:
                run = 0
        if at is None:
            extra = self.alloc((need * 32 + self.cb - 1) // self.cb)
            self.fat[chain[-1]] = (self.fat[chain[-1]] & 0xF0000000) | extra[0]
            chain += extra
            used = len(raw)
            while used >= 32 and raw[used - 32] == 0:
                used -= 32
            raw += b"\0" * (len(extra) * self.cb)
            at = used
        raw[at:at + len(slots)] = slots
        self.write_chain(chain, bytes(raw))

    def remove_entry(self, c, e):
        raw = bytearray(self.read_chain(c))
        for k in range(e.nslots):
            raw[e.offset + 32 * k] = 0xE5
        self.write_chain(self.chain(c), bytes(raw))

    def mkdir(self, path):
        c = self.root
        for part in [p for p in path.replace("\\", "/").split("/") if p]:
            hit = [x for x in self.entries(c) if x.name.lower() == part.lower()]
            if hit:
                if not hit[0].is_dir:
                    raise SystemExit("%s is a file" % part)
                c = hit[0].cluster
                continue
            new = self.alloc(1)[0]
            date, tm = fat_time()
            parent = 0 if c == self.root else c
            dots = (struct.pack("<11sBBBHHHHHHHI", b".          ", ATTR_DIR, 0, 0, tm, date, date, new >> 16, tm, date,
                                new & 0xFFFF, 0) +
                    struct.pack("<11sBBBHHHHHHHI", b"..         ", ATTR_DIR, 0, 0, tm, date, date, parent >> 16, tm,
                                date, parent & 0xFFFF, 0))
            self.write_chain([new], dots)
            self.add_entry(c, part, ATTR_DIR, new, 0)
            c = new
        self.flush()
        return c

    def put(self, path, data):
        parent, _, name = path.replace("\\", "/").strip("/").rpartition("/")
        c = self.mkdir(parent) if parent else self.root
        old = [x for x in self.entries(c) if x.name.lower() == name.lower()]
        if old:
            if old[0].is_dir:
                raise SystemExit("%s is a directory" % path)
            self.remove_entry(c, old[0])
            self.free_chain(old[0].cluster)
        first = 0
        if data:
            clusters = self.alloc((len(data) + self.cb - 1) // self.cb)
            self.write_chain(clusters, data)
            first = clusters[0]
        self.add_entry(c, name, ATTR_ARCH, first, len(data))
        self.flush()

    def get(self, path):
        e = self.lookup(path)
        if e is None or e.is_dir:
            raise SystemExit("%s: no such file" % path)
        return self.read_chain(e.cluster, e.size) if e.cluster else b""

    def remove(self, path):
        parent, _, name = path.replace("\\", "/").strip("/").rpartition("/")
        c = self.dir_cluster(parent)
        hit = [x for x in self.entries(c) if x.name.lower() == name.lower()]
        if not hit:
            raise SystemExit("%s: no such file" % path)
        if hit[0].is_dir and self.entries(hit[0].cluster):
            raise SystemExit("%s: directory not empty" % path)
        self.remove_entry(c, hit[0])
        self.free_chain(hit[0].cluster)
        self.flush()

    def put_tree(self, src, dest):
        if os.path.isdir(src):
            self.mkdir(dest)
            for n in sorted(os.listdir(src)):
                self.put_tree(os.path.join(src, n), dest.rstrip("/") + "/" + n)
        else:
            with open(src, "rb") as s:
                self.put(dest, s.read())


def open_volume(img, which):
    f = open(img, "r+b")
    p = find_part(f, which)
    return Fat(f, p.first * SECTOR, p.sectors)


# -- what nyrf needs ----------------------------------------------------------------------------

def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(MIB), b""):
            h.update(chunk)
    return h.hexdigest()


def make_manifest(version, files, base=None):
    lines = ["# nyrf OS release manifest: what update and the loader check each file against.",
             "nyrf-manifest 1", "version " + version]
    if base:
        lines.append("base " + base)
    for p in files:
        lines.append("file %s %d %s" % (os.path.basename(p), os.path.getsize(p), sha256_file(p)))
    return "\n".join(lines) + "\n"


def install_slot(vol, slot, dist):
    """kernel.elf, initrd.tar and manifest.txt from dist into \\system\\<slot>."""
    for name in ("kernel.elf", "initrd.tar", "manifest.txt"):
        with open(os.path.join(dist, name), "rb") as s:
            vol.put("system/%s/%s" % (slot, name), s.read())


# -- packages, installed as nyrf installs them (kernel/lib/pkg.c) ----------------------------

PKG_PREFIX = "/home/root/.local"
PKG_BUILTIN = "/usr/share/packages/packages.txt"
RECORD_KEYS = ("name", "title", "version", "summary", "category", "exec", "terminal", "icon", "size", "source",
               "depends", "description")


def stanzas(text):
    out, cur = [], None
    for line in text.splitlines():
        line = line.rstrip("\r")
        if not line or line.startswith("#"):
            cur = None if not line else cur
            continue
        if cur is None:
            cur = {}
            out.append(cur)
        k, _, v = line.partition("=")
        cur[k] = v
    return out


def install_packages(vol, pkgdir):
    """Every package of pkgdir/packages.txt unpacked under .local of the
    home volume, with the record pkg.c's unpack() would write - its PKG's
    fields, then a file= line a file - so the Store and pkg see them as
    installed, from the built-in source, and can remove or upgrade them."""
    names = []
    with open(os.path.join(pkgdir, "packages.txt"), encoding="utf-8") as f:
        index = stanzas(f.read())
    for st in index:
        with open(os.path.join(pkgdir, st["url"]), "rb") as f:
            npk = f.read()
        if hashlib.sha256(npk).hexdigest() != st.get("sha256"):
            raise SystemExit("%s: does not match its SHA-256 in packages.txt" % st["url"])
        info, files = {}, []
        with tarfile.open(fileobj=io.BytesIO(gzip.decompress(npk)), mode="r:") as tar:
            for m in tar.getmembers():
                if not m.isfile():
                    continue
                data = tar.extractfile(m).read()
                if m.name == "PKG":
                    for line in data.decode("utf-8").splitlines():
                        k, _, v = line.partition("=")
                        if k:
                            info[k] = v
                else:
                    files.append((m.name, data))
        for path, data in files:
            vol.put(".local/" + path, data)
        icon = info.get("icon", "")
        info["icon"] = PKG_PREFIX + "/" + icon if icon and ":" not in icon else ""
        info["terminal"] = "1" if info.get("terminal") in ("1", "yes", "true") else "0"
        info["size"] = str(sum(len(d) for _, d in files))
        info["source"] = "file:" + PKG_BUILTIN
        record = "".join("%s=%s\n" % (k, info.get(k, "")) for k in RECORD_KEYS)
        record += "".join("file=%s\n" % path for path, _ in files)
        vol.put(".local/var/pkg/installed/" + info["name"], record.encode("utf-8"))
        names.append("%s %s" % (info["name"], info.get("version", "")))
    return names


class Folder:
    """A folder on the host taking files as a volume does: put(path, data)."""

    def __init__(self, root):
        self.root = root

    def put(self, path, data):
        full = os.path.join(self.root, *path.split("/"))
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "wb") as f:
            f.write(data)


def build_layout(out, total_mib, layout, dist, size_hint=None):
    """A GPT image of `layout`: (kind, name, MiB, fill) tuples, partitions
    1 MiB aligned. fill(vol or file, part) populates a partition."""
    total = total_mib * MIB // SECTOR
    with open(out, "wb") as f:
        f.truncate(total * SECTOR)
    parts, at = [], 2048
    for i, (kind, name, mib, _fill, attrs) in enumerate(layout):
        n = mib * MIB // SECTOR
        parts.append(Part(i + 1, at, at + n - 1, TYPES[kind], str(uuid.uuid4()), name, attrs))
        at += n
    if at > total - 34:
        raise SystemExit("the partitions do not fit in %d MiB" % total_mib)
    with open(out, "r+b") as f:
        write_gpt(f, total, parts)
        for p, (_kind, _name, _mib, fill, _attrs) in zip(parts, layout):
            if fill is not None:
                fill(f, p)
    return parts


def usb_image(out, dist, system_mib=256, home_mib=128, packages=None):
    """The image make dist leaves: what an installed laptop has, on a USB stick."""
    loader = os.path.join(dist, "nyrfboot.efi")

    def esp(f, p):
        v = Fat.format(f, p.first * SECTOR, p.sectors, "NYRF-EFI")
        data = open(loader, "rb").read()
        v.put("EFI/BOOT/BOOTX64.EFI", data)
        v.put("EFI/nyrf/nyrfboot.efi", data)

    def system(f, p):
        v = Fat.format(f, p.first * SECTOR, p.sectors, "NYRF-SYSTEM")
        v.put("system/boot.cfg", padded_cfg())
        install_slot(v, "a", dist)
        v.mkdir("system/b")

    def home(f, p):
        v = Fat.format(f, p.first * SECTOR, p.sectors, "NYRF-HOME")
        if packages:
            print("  installed in nyrf-home: " + ", ".join(install_packages(v, packages)))
            v.flush()

    layout = [("esp", "EFI system partition", 64, esp, 0),
              ("basic", "nyrf-system", system_mib, system, NO_DRIVE_LETTER),
              ("basic", "nyrf-home", home_mib, home, 0)]
    return build_layout(out, 64 + system_mib + home_mib + 2, layout, dist)


def partition_sums(img):
    """SHA-256 of every partition, and of all sectors no partition holds."""
    out = {}
    with open(img, "rb") as f:
        parts = read_gpt(f)
        size = os.fstat(f.fileno()).st_size
        inside = []
        for p in parts:
            h = hashlib.sha256()
            f.seek(p.first * SECTOR)
            left = p.sectors * SECTOR
            while left > 0:
                chunk = f.read(min(left, MIB))
                h.update(chunk)
                left -= len(chunk)
            out["%d %s" % (p.index, p.name)] = h.hexdigest()
            inside.append((p.first * SECTOR, (p.last + 1) * SECTOR))
        h = hashlib.sha256()
        pos = 0
        for a, b in sorted(inside) + [(size, size)]:
            f.seek(pos)
            left = a - pos
            while left > 0:
                chunk = f.read(min(left, MIB))
                h.update(chunk)
                left -= len(chunk)
            pos = b
        out["outside the partitions"] = h.hexdigest()
    return out


# -- the command line ----------------------------------------------------------------------------

def ls(vol, path, recurse, prefix=""):
    c = vol.dir_cluster(path)
    for e in vol.entries(c):
        print("%s%s%s%s" % (prefix, e.name, "/" if e.is_dir else "", "" if e.is_dir else "  %d" % e.size))
        if recurse and e.is_dir:
            ls(vol, path.rstrip("/") + "/" + e.name, True, prefix + "  ")


def main():
    sys.stdout.reconfigure(errors="replace")
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0], epilog=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("manifest")
    m.add_argument("out")
    m.add_argument("files", nargs="+")
    m.add_argument("--version", required=True)
    m.add_argument("--base")
    u = sub.add_parser("usb")
    u.add_argument("out")
    u.add_argument("--dist", required=True)
    u.add_argument("--system-mib", type=int, default=256)
    u.add_argument("--home-mib", type=int, default=128)
    u.add_argument("--packages", help="a directory with packages.txt: its packages installed in the home")
    for name in ("parts", "sums"):
        sub.add_parser(name).add_argument("img")
    for name in ("ls", "cat", "rm"):
        s = sub.add_parser(name)
        s.add_argument("img")
        s.add_argument("part")
        s.add_argument("path", nargs="?" if name == "ls" else None, default="/")
        if name == "ls":
            s.add_argument("-R", action="store_true")
    p = sub.add_parser("put")
    for a in ("img", "part", "src", "dest"):
        p.add_argument(a)
    i = sub.add_parser("install")
    i.add_argument("pkgdir")
    i.add_argument("home")
    a = ap.parse_args()

    if a.cmd == "manifest":
        with open(a.out, "w", encoding="ascii", newline="\n") as f:
            f.write(make_manifest(a.version, a.files, a.base))
    elif a.cmd == "usb":
        for p in usb_image(a.out, a.dist, a.system_mib, a.home_mib, a.packages):
            print("  %d  %-22s %6d MiB  %s" % (p.index, p.name, p.sectors * SECTOR // MIB, NAMES.get(p.type, p.type)))
        print("built " + a.out)
    elif a.cmd == "install":
        print("installed in %s: %s" % (a.home, ", ".join(install_packages(Folder(a.home), a.pkgdir))))
    elif a.cmd == "parts":
        with open(a.img, "rb") as f:
            for p in read_gpt(f):
                print("%2d  %10d-%-10d %8.1f MiB  %-20s %-14s %s" % (p.index, p.first, p.last,
                      p.sectors * SECTOR / MIB, p.name, NAMES.get(p.type, "other"), p.guid))
    elif a.cmd == "sums":
        for k, v in partition_sums(a.img).items():
            print("%s  %s" % (v, k))
    elif a.cmd == "ls":
        ls(open_volume(a.img, a.part), a.path, a.R)
    elif a.cmd == "cat":
        sys.stdout.buffer.write(open_volume(a.img, a.part).get(a.path))
    elif a.cmd == "rm":
        open_volume(a.img, a.part).remove(a.path)
    elif a.cmd == "put":
        open_volume(a.img, a.part).put_tree(a.src, a.dest)


if __name__ == "__main__":
    main()
