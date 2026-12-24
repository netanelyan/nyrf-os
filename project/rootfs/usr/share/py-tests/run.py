# The Python tests: each test_*.py here is run with its output captured and
# compared, line by line, with test_*.out - what CPython 3.14 printed for
# the same file. Every line is a check.
#
#   python /usr/share/py-tests/run.py [name...]
import os
import sys
import time

here = os.path.dirname(os.path.abspath(__file__))
wanted = sys.argv[1:]


class Capture:
    def __init__(self):
        self.parts = []

    def write(self, s):
        self.parts.append(s)
        return len(s)

    def flush(self):
        pass


names = sorted(n for n in os.listdir(here) if n.startswith("test_") and n.endswith(".py"))
if wanted:
    names = [n for n in names if any(w in n for w in wanted)]
total = passed = 0
failed_files = []
start = time.perf_counter()
for name in names:
    path = os.path.join(here, name)
    with open(path[:-3] + ".out") as f:
        expected = f.read().splitlines()
    cap = Capture()
    saved = sys.stdout
    sys.stdout = cap
    error = None
    t0 = time.perf_counter()
    try:
        with open(path) as f:
            src = f.read()
        old = os.getcwd()
        os.chdir(here)
        try:
            exec(compile(src, path, "exec"), {"__name__": "__main__", "__file__": path})
        finally:
            os.chdir(old)
    except BaseException as e:
        error = e
    sys.stdout = saved
    dt = time.perf_counter() - t0
    got = "".join(cap.parts).splitlines()
    ok = sum(1 for i, line in enumerate(expected) if i < len(got) and got[i] == line)
    total += len(expected)
    passed += ok
    mark = "ok" if ok == len(expected) and len(got) == len(expected) else "FAIL"
    print(f"{name:24} {ok:4}/{len(expected):<4} {dt:6.2f}s  {mark}")
    if mark != "ok":
        failed_files.append(name)
        shown = 0
        for i in range(max(len(expected), len(got))):
            e = expected[i] if i < len(expected) else "<nothing>"
            g = got[i] if i < len(got) else "<nothing>"
            if e != g and shown < 3:
                print(f"    line {i + 1}: expected {e[:120]!r}")
                print(f"    {'':{len(str(i + 1)) + 6}} got      {g[:120]!r}")
                shown += 1
    if error is not None:
        print(f"    stopped by {type(error).__name__}: {error}")
print(f"python tests: {passed}/{total} passed in {time.perf_counter() - start:.2f}s"
      + (f", failing: {' '.join(failed_files)}" if failed_files else ""))
