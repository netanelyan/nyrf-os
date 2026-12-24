#!/usr/bin/env python3
"""Compare the RTL8852BE driver's functions with Linux's of the same name.

    python tools/rtw89diff.py LINUX_RTW89_DIR [FILE...] [--brief]

LINUX_RTW89_DIR is drivers/net/wireless/realtek/rtw89 of Linux v6.12;
FILEs are the driver's .c files (all but the generated tables by
default). Both sides are normalised - comments dropped, whitespace
collapsed, one statement per line - so that only real differences show.
For each file: the functions identical to Linux's, those that differ
(with a compact diff, unless --brief), and those that are nyrf's own (no
Linux function of that name). This is how the port is checked against
Linux: a change to a ported function shows here until it is explained.
"""
import difflib
import os
import re
import sys

args = [a for a in sys.argv[1:] if not a.startswith("--")]
brief = "--brief" in sys.argv
if not args:
    raise SystemExit(__doc__)
SRC = args[0]
D = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "kernel", "dev", "rtw89")

FUNC = re.compile(r"^(?:static\s+)?(?:inline\s+)?(?:const\s+)?(?:struct\s+|enum\s+|unsigned\s+)?[\w\*]+[\s\*]+\**(\w+)\s*\(([^;{]*?)\)\s*\{", re.M | re.S)


def strip_comments(t):
    t = re.sub(r"/\*.*?\*/", " ", t, flags=re.S)
    t = re.sub(r"//[^\n]*", " ", t)
    return t


def functions(text):
    out = {}
    text = strip_comments(text)
    for m in FUNC.finditer(text):
        name = m.group(1)
        if name in ("if", "while", "for", "switch", "return", "sizeof"):
            continue
        # the body: from the brace to its match
        i = m.end() - 1
        depth = 0
        j = i
        while j < len(text):
            c = text[j]
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
                if depth == 0:
                    break
            j += 1
        out[name] = text[m.start():j + 1]
    return out


def norm(t):
    t = re.sub(r"\s+", " ", t)
    t = re.sub(r"\s*([;{}])\s*", r"\1\n", t)
    t = re.sub(r" ?([(),\[\]]) ?", r"\1", t)
    return [l.strip() for l in t.split("\n") if l.strip()]


linux = {}
for f in sorted(os.listdir(SRC)):
    if f.endswith(".c") or f.endswith(".h"):
        for k, v in functions(open(os.path.join(SRC, f), encoding="utf-8", errors="replace").read()).items():
            linux.setdefault(k, (f, v))

files = args[1:] or sorted(f for f in os.listdir(D) if f.endswith(".c") and f not in ("table.c", "rfk_table.c"))
grand_same = grand_diff = grand_own = 0
for f in files:
    mine = functions(open(os.path.join(D, f), encoding="utf-8").read())
    same, diff, own = [], [], []
    for name, body in mine.items():
        if name not in linux:
            own.append(name)
            continue
        a, b = norm(linux[name][1]), norm(body)
        if a == b:
            same.append(name)
        else:
            d = [l for l in difflib.unified_diff(a, b, lineterm="", n=0) if not l.startswith(("---", "+++"))]
            diff.append((name, linux[name][0], d))
    grand_same += len(same)
    grand_diff += len(diff)
    grand_own += len(own)
    print("== %s: %d as in Linux, %d changed, %d nyrf's own" % (f, len(same), len(diff), len(own)))
    for name, lf, d in diff:
        print("-- %s (Linux %s): %d lines differ" % (name, lf, sum(1 for l in d if l[:1] in "+-")))
        for l in ([] if brief else d[:60]):
            print("   " + l[:150])
    if own:
        print("   own: " + ", ".join(own))
print("total: %d as in Linux, %d changed, %d own" % (grand_same, grand_diff, grand_own))
