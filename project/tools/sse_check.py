#!/usr/bin/env python3
"""The kernel's SSE code is reached from one place only: a check on the objects.

    python tools/sse_check.py [build]

kernel/js/*.c and kernel/web/dom.c are the only kernel sources built with
SSE (the Makefile's KERNEL_JS_CFLAGS), and they may only run on a page's
script task, which has x87/SSE registers of its own (sched_fpu_kernel).
That task enters them through one door: script.c's script_task calls
dom_main() once it has made sure of its registers. This looks at what
every other kernel object refers to, and fails if any of them calls into
the engine (a js_ symbol) or into dom.c, other than script.c's one call to
dom_main - so no path from the rest of the kernel can reach SSE code on a
task whose registers are not its own.

It needs nm (llvm-nm or binutils) on PATH. Only the standard library.
"""

import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)


def main():
    build = sys.argv[1] if len(sys.argv) > 1 else os.path.join(PROJECT, "build")
    nm = shutil.which("llvm-nm") or shutil.which("nm")
    if nm is None:
        print("sse_check: no nm on PATH")
        return 2
    root = os.path.join(build, "kernel")
    sse, plain = [], []
    for d, _, files in os.walk(root):
        for f in files:
            if f.endswith(".k.o"):
                p = os.path.join(d, f)
                rel = os.path.relpath(p, root).replace("\\", "/")
                (sse if rel.startswith("js/") or rel == "web/dom.k.o" else plain).append((rel, p))
    if not sse:
        print("sse_check: no engine objects under", root)
        return 2
    # What the SSE objects define: the doors into them.
    doors = set()
    for _, p in sse:
        out = subprocess.run([nm, "-g", "--defined-only", p], capture_output=True, text=True).stdout
        doors.update(line.split()[-1] for line in out.splitlines() if line.strip())
    bad = []
    for rel, p in plain:
        out = subprocess.run([nm, "-u", p], capture_output=True, text=True).stdout
        for line in out.splitlines():
            sym = line.split()[-1] if line.strip() else ""
            if sym in doors and not (rel == "web/script.k.o" and sym == "dom_main"):
                bad.append((rel, sym))
    if bad:
        for rel, sym in bad:
            print("sse_check: %s calls %s, which is SSE code" % (rel, sym))
        return 1
    print("sse_check: %d SSE objects, %d doors; of %d other objects only web/script.k.o enters, by dom_main"
          % (len(sse), len(doors), len(plain)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
