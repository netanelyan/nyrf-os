# Files: open in every mode, read and write, lines, seek, and the os calls.
import os

d = "_pytest_tmp"
if os.path.isdir(d):
    for name in os.listdir(d):
        os.remove(os.path.join(d, name))
    os.rmdir(d)
os.mkdir(d)
path = os.path.join(d, "notes.txt")
with open(path, "w") as f:
    n = f.write("first line\n")
    f.write("second line\n")
    f.writelines(["third\n", "fourth\n"])
    print(n, f.closed, f.name == path, f.mode)
print(f.closed, os.path.exists(path), os.path.isfile(path), os.path.getsize(path))
with open(path) as f:
    print(repr(f.read()))
with open(path) as f:
    print(repr(f.readline()), repr(f.readline()), f.readlines())
with open(path) as f:
    print([line.rstrip("\n") for line in f])
with open(path, "a") as f:
    f.write("appended\n")
with open(path) as f:
    lines = f.read().splitlines()
print(len(lines), lines[-1])
with open(path) as f:
    print(repr(f.read(5)), f.tell(), repr(f.read(6)))
    f.seek(0)
    print(repr(f.read(3)))
uni = os.path.join(d, "uni.txt")
with open(uni, "w", encoding="utf-8") as f:
    f.write("héllo ☃\n")
with open(uni, encoding="utf-8") as f:
    s = f.read()
print(s, len(s), os.path.getsize(uni))
binpath = os.path.join(d, "data.bin")
with open(binpath, "wb") as f:
    f.write(bytes(range(10)))
    f.write(b"\xff\x00")
with open(binpath, "rb") as f:
    data = f.read()
print(data, len(data), data[3], type(data).__name__)
with open(binpath, "rb") as f:
    print(f.read(4), f.read(2))
words = {}
with open(path) as f:
    for line in f:
        for w in line.split():
            words[w] = words.get(w, 0) + 1
print(sorted(words.items()))
try:
    open(os.path.join(d, "missing.txt"))
except FileNotFoundError as e:
    print("FileNotFoundError", e.errno, os.path.basename(e.filename))
try:
    open(d)
except IsADirectoryError as e:
    print("IsADirectoryError", e.errno)
except OSError as e:
    print("OSError", type(e).__name__)
os.rename(path, os.path.join(d, "renamed.txt"))
print(sorted(os.listdir(d)))
sub = os.path.join(d, "sub", "deeper")
os.makedirs(sub)
os.makedirs(sub, exist_ok=True)
with open(os.path.join(sub, "x.txt"), "w") as f:
    f.write("x")
walked = [(os.path.relpath(p, d) if hasattr(os.path, "relpath") else p[len(d) + 1:] or ".", sorted(ds), sorted(fs)) for p, ds, fs in os.walk(d)]
print(sorted(walked))
st = os.stat(os.path.join(d, "renamed.txt"))
print(st.st_size, st.st_size == os.path.getsize(os.path.join(d, "renamed.txt")))
try:
    os.mkdir(d)
except FileExistsError as e:
    print("FileExistsError", e.errno)
try:
    os.remove(os.path.join(d, "nothing"))
except FileNotFoundError:
    print("remove: FileNotFoundError")
cwd = os.getcwd()
os.chdir(d)
print(sorted(os.listdir(".")), os.path.exists("renamed.txt"))
os.chdir(cwd)
print(os.getcwd() == cwd)
x = open(os.path.join(sub, "x.txt"))
print(x.read(), x.readable(), x.writable())
x.close()
try:
    x.read()
except ValueError as e:
    print("ValueError", e)
for root, dirs, files in sorted(os.walk(d), key=lambda t: len(t[0]), reverse=True):
    for name in files:
        os.remove(os.path.join(root, name))
    os.rmdir(root)
print(os.path.exists(d))
