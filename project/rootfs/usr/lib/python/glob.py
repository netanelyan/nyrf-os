"""Paths matching a wildcard pattern, after CPython's glob."""
import os
from fnmatch import fnmatchcase


def has_magic(s):
    return any(c in s for c in "*?[")


def glob(pathname, *, recursive=False):
    return list(iglob(pathname, recursive=recursive))


def iglob(pathname, *, recursive=False):
    if not has_magic(pathname):
        if os.path.exists(pathname):
            yield pathname
        return
    dirname, basename = os.path.split(pathname)
    if not dirname:
        dirs = [""]
    elif has_magic(dirname):
        dirs = [d for d in glob(dirname, recursive=recursive) if os.path.isdir(d)]
    else:
        dirs = [dirname]
    for d in dirs:
        try:
            names = sorted(os.listdir(d or "."))
        except OSError:
            continue
        if recursive and basename == "**":
            yield os.path.join(d, "") if d else ""
            for root, subdirs, files in os.walk(d or "."):
                for n in subdirs + files:
                    p = os.path.join(root, n)
                    yield p[2:] if not d and p.startswith("./") else p
            continue
        for n in names:
            if n.startswith(".") and not basename.startswith("."):
                continue
            if fnmatchcase(n, basename):
                yield os.path.join(d, n) if d else n
