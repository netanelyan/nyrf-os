#!/usr/bin/env python3
"""Reads the home disk on the host: the FAT32 volume the kernel keeps
/home/root on (kernel/fs/fat32.c), the whole of home.img.

    python tools/homefs.py home.img ls [path]      list a directory (-R: all below)
    python tools/homefs.py home.img cat path       print a file
    python tools/homefs.py home.img get dest       copy everything out into dest/

Any FAT32 image whose volume is the whole file works; it is read only. mtools
(mdir -i home.img ::) and a loop mount read it too.
"""
import os
import struct
import sys
import time


class Volume:
    def __init__(self, path):
        self.f = open(path, "rb")
        b = self.f.read(512)
        if b[510:512] != b"\x55\xaa" or struct.unpack_from("<H", b, 11)[0] != 512:
            raise SystemExit("%s: not a FAT32 volume" % path)
        self.spc = b[13]
        reserved, = struct.unpack_from("<H", b, 14)
        fats = b[16]
        fat_size, = struct.unpack_from("<I", b, 36)
        self.root, = struct.unpack_from("<I", b, 44)
        if struct.unpack_from("<H", b, 22)[0] != 0 or fat_size == 0:
            raise SystemExit("%s: FAT12 or FAT16, not FAT32" % path)
        self.cb = self.spc * 512
        self.data = (reserved + fats * fat_size) * 512
        self.f.seek(reserved * 512)
        raw = self.f.read(fat_size * 512)
        self.fat = struct.unpack("<%dI" % (len(raw) // 4), raw)
        self.label = b[71:82].decode("ascii", "replace").strip()

    def chain(self, c):
        seen = set()
        while 2 <= c < 0x0FFFFFF8 and c not in seen:
            seen.add(c)
            yield c
            c = self.fat[c] & 0x0FFFFFFF

    def read(self, cluster, size=None):
        out = bytearray()
        for c in self.chain(cluster):
            self.f.seek(self.data + (c - 2) * self.cb)
            out += self.f.read(self.cb)
            if size is not None and len(out) >= size:
                break
        return bytes(out if size is None else out[:size])

    def entries(self, cluster):
        raw, lfn = self.read(cluster), {}
        for off in range(0, len(raw), 32):
            e = raw[off:off + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5:
                lfn = {}
                continue
            attr = e[11]
            if attr & 0x3F == 0x0F:
                part = e[1:11] + e[14:26] + e[28:32]
                lfn[e[0] & 0x1F] = part
                continue
            if attr & 0x08 or e[0:2] in (b". ", b".."):
                lfn = {}
                continue
            if lfn:
                units = b"".join(lfn[k] for k in sorted(lfn))
                name = units.decode("utf-16-le", "replace").split("\x00")[0].rstrip("￿")
            else:
                base, ext = e[0:8].decode("latin-1").rstrip(), e[8:11].decode("latin-1").rstrip()
                if e[12] & 0x08:
                    base = base.lower()
                if e[12] & 0x10:
                    ext = ext.lower()
                name = base + ("." + ext if ext else "")
            lfn = {}
            hi, mt, md, lo, size = struct.unpack_from("<HHHHI", e, 20)
            when = 0
            if (md >> 5) & 15:
                when = time.mktime(((md >> 9) + 1980, (md >> 5) & 15, md & 31,
                                    mt >> 11, (mt >> 5) & 63, (mt & 31) * 2, 0, 0, 0)) - time.timezone
            yield name, bool(attr & 0x10), (hi << 16) | lo, size, when

    def find(self, path):
        cluster, is_dir, size = self.root, True, 0
        for part in [p for p in path.split("/") if p]:
            for name, d, c, s, _ in self.entries(cluster):
                if name.lower() == part.lower():
                    cluster, is_dir, size = c, d, s
                    break
            else:
                raise SystemExit("%s: no such file or directory" % path)
        return cluster, is_dir, size


def ls(v, path, recurse, prefix=""):
    cluster, is_dir, _ = v.find(path)
    if not is_dir:
        raise SystemExit("%s: not a directory" % path)
    for name, d, c, size, when in v.entries(cluster):
        stamp = time.strftime("%Y-%m-%d %H:%M", time.gmtime(when)) if when else " " * 16
        print("%s  %10s  %s%s%s" % (stamp, "" if d else size, prefix, name, "/" if d else ""))
        if d and recurse:
            ls(v, path.rstrip("/") + "/" + name, True, prefix + name + "/")


def get(v, cluster, dest):
    os.makedirs(dest, exist_ok=True)
    for name, d, c, size, when in v.entries(cluster):
        out = os.path.join(dest, name)
        if d:
            get(v, c, out)
        else:
            with open(out, "wb") as f:
                f.write(v.read(c, size) if size else b"")
        if when:
            os.utime(out, (when, when))


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    v, cmd, rest = Volume(sys.argv[1]), sys.argv[2], sys.argv[3:]
    if cmd == "ls":
        recurse = "-R" in rest
        paths = [r for r in rest if r != "-R"]
        if not paths:
            print("volume %s" % (v.label or "(no label)"))
        ls(v, paths[0] if paths else "/", recurse)
    elif cmd == "cat" and rest:
        cluster, is_dir, size = v.find(rest[0])
        if is_dir:
            raise SystemExit("%s: a directory" % rest[0])
        sys.stdout.buffer.write(v.read(cluster, size) if size else b"")
    elif cmd == "get" and rest:
        get(v, v.root, rest[0])
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
