#!/usr/bin/env python3
"""Builds nyrf packages and the index the Store and `pkg` read.

    python tools/mkpkg.py --bin build/userroot/bin --own build/pkgbin --out dist/packages packages/snake ...

Each directory is a package's declaration: a PKG file of key=value lines
(name, title, version, summary, description, category, exec, terminal,
depends, and for the build only: bin=, the programs from --bin to include,
and icon=, a drawing of tools/pkgicons.py) and optionally:

    icon.png        its icon, instead of a drawing
    files/...       installed as share/<name>/...
    src/<prog>.c    programs of its own, not in /bin: the Makefile builds
                    them into --own/<name>/<prog>

Out of it come <name>-<version>.npk - a gzipped ustar archive of PKG,
bin/<prog>, share/<name>/icon.png and share/applications/<name>.app - an
icon <name>.png beside it for the Store to show before installing, and
packages.txt: a stanza a package with its size, the .npk's size and
SHA-256, and their addresses relative to the index. A release uploads the
whole directory; https://.../releases/latest/download/packages.txt is then
the default source, and the .npk files sit beside it.

--set name:key=value changes a field for this build only (a newer
version to test an upgrade with). The archives are the same bytes every
time for the same input: times are fixed and owners left out.
"""

import argparse
import gzip
import hashlib
import io
import os
import sys
import tarfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import pkgicons  # noqa: E402

MTIME = 1767225600  # 2026-01-01: fixed, so a package is the same bytes every build
STANDARD = ("name", "title", "version", "summary", "description", "category", "exec", "terminal", "depends")


def read_pkg(path):
    fields = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\r\n")
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            fields[k.strip()] = v.strip()
    return fields


def add(tar, name, data, mode=0o644):
    info = tarfile.TarInfo(name)
    info.size = len(data)
    info.mtime = MTIME
    info.mode = mode
    info.uid = info.gid = 0
    info.uname = info.gname = ""
    tar.addfile(info, io.BytesIO(data))


def build(pdir, bindir, owndir, out, overrides, tmp):
    f = read_pkg(os.path.join(pdir, "PKG"))
    name = f.get("name") or os.path.basename(os.path.normpath(pdir))
    f["name"] = name
    for k, v in overrides.get(name, {}).items():
        f[k] = v
    for need in ("version", "summary"):
        if not f.get(need):
            sys.exit("mkpkg: %s: PKG has no %s" % (pdir, need))

    files = []  # (path in the archive, bytes, mode)
    progs = [p for p in f.get("bin", "").replace(",", " ").split() if p]
    own = os.path.join(owndir, name) if owndir else ""
    if own and os.path.isdir(own):
        progs += [p for p in sorted(os.listdir(own)) if p not in progs]
    for p in progs:
        src = os.path.join(own, p) if os.path.exists(os.path.join(own, p)) else os.path.join(bindir, p)
        if not os.path.exists(src):
            sys.exit("mkpkg: %s: no program %s (in %s)" % (name, p, src))
        with open(src, "rb") as fh:
            files.append(("bin/" + p, fh.read(), 0o755))

    icon_png = os.path.join(pdir, "icon.png")
    if not os.path.exists(icon_png):
        drawing = f.get("icon", name)
        if drawing not in pkgicons.DRAWINGS:
            sys.exit("mkpkg: %s: no icon.png and no drawing called %s" % (name, drawing))
        icon_png = os.path.join(tmp, name + ".png")
        pkgicons.draw(drawing, icon_png)
    with open(icon_png, "rb") as fh:
        icon = fh.read()
    files.append(("share/%s/icon.png" % name, icon, 0o644))

    extra = os.path.join(pdir, "files")
    for root, _, names in os.walk(extra):
        for n in sorted(names):
            full = os.path.join(root, n)
            rel = os.path.relpath(full, extra).replace(os.sep, "/")
            with open(full, "rb") as fh:
                files.append(("share/%s/%s" % (name, rel), fh.read(), 0o644))

    title = f.get("title") or name.capitalize()
    entry = "name=%s\nsummary=%s\nexec=%s\nicon=/home/root/.local/share/%s/icon.png\ncategory=%s\n" % (
        title, f["summary"], f.get("exec", name), name, f.get("category", "Utilities"))
    if f.get("terminal") in ("1", "yes", "true"):
        entry += "terminal=1\n"
    files.append(("share/applications/%s.app" % name, entry.encode(), 0o644))

    pkg = "".join("%s=%s\n" % (k, f[k]) for k in STANDARD if f.get(k))
    pkg += "icon=share/%s/icon.png\n" % name
    size = sum(len(d) for _, d, _ in files)

    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        add(tar, "PKG", pkg.encode())
        for path, data, mode in files:
            add(tar, path, data, mode)
    gz = io.BytesIO()
    with gzip.GzipFile(filename="", fileobj=gz, mode="wb", mtime=0, compresslevel=9) as g:
        g.write(raw.getvalue())
    npk = gz.getvalue()

    npk_name = "%s-%s.npk" % (name, f["version"])
    with open(os.path.join(out, npk_name), "wb") as fh:
        fh.write(npk)
    with open(os.path.join(out, name + ".png"), "wb") as fh:
        fh.write(icon)
    stanza = ["name=" + name, "title=" + title]
    stanza += ["%s=%s" % (k, f[k]) for k in STANDARD[2:] if f.get(k)]
    stanza += ["size=%d" % size, "download=%d" % len(npk), "sha256=" + hashlib.sha256(npk).hexdigest(),
               "url=" + npk_name, "icon=" + name + ".png"]
    print("  %-10s %-8s %7d bytes, %d files" % (name, f["version"], len(npk), len(files) + 1))
    return "\n".join(stanza) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument("packages", nargs="+", help="package directories, each with a PKG")
    ap.add_argument("--bin", required=True, help="where the built programs are (build/userroot/bin)")
    ap.add_argument("--own", default="", help="where packages' own programs are built (build/pkgbin)")
    ap.add_argument("--out", required=True, help="where the .npk files and packages.txt go")
    ap.add_argument("--set", action="append", default=[], metavar="NAME:KEY=VALUE")
    a = ap.parse_args()
    overrides = {}
    for s in a.set:
        name, _, kv = s.partition(":")
        k, _, v = kv.partition("=")
        overrides.setdefault(name, {})[k] = v
    os.makedirs(a.out, exist_ok=True)
    tmp = os.path.join(a.out, ".icons")
    os.makedirs(tmp, exist_ok=True)
    stanzas = [build(p, a.bin, a.own, a.out, overrides, tmp) for p in sorted(a.packages)
               if os.path.exists(os.path.join(p, "PKG"))]
    with open(os.path.join(a.out, "packages.txt"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write("# nyrf packages: a stanza a package, blank lines between (include/kernel/pkg.h)\n\n")
        fh.write("\n".join(stanzas))
    for n in os.listdir(tmp):
        os.remove(os.path.join(tmp, n))
    os.rmdir(tmp)
    print("%d packages, index %s" % (len(stanzas), os.path.join(a.out, "packages.txt")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
