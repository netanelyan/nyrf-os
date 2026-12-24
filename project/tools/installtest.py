#!/usr/bin/env python3
"""An installed nyrf, end to end, in QEMU with OVMF: make check-install.

    python tools/installtest.py --dist-a DIR --dist-b DIR --dist-c DIR --fake EFI [--out DIR]

dist-a, -b and -c are three builds (make dist-files) with versions of their
own; c's kernel is built to fault at boot (NYRF_TEST_FAULT=1). fake is a
stand-in for another system's loader (tools/fakeboot.c).

The disk is laid out as the laptop's is, with nyrf installed the way
tools/install-windows.ps1 installs it - in the space taken from Windows,
between it and its recovery partition, as entries 7 and 8:

    1  ESP           Windows Boot Manager (the stand-in), systemd-boot and
                     Fedora's shim and GRUB (stand-ins too), nyrf's loader
    2  MSR
    3  Windows       NTFS's signature, then noise
    7  nyrf-system   slot a: dist-a
    8  nyrf-home     empty, as the installer leaves it
    4  recovery
    5  XBOOTLDR
    6  Linux         ext4's signature, then noise

Then, one QEMU session after another, as a person would:

    1. the menu, opened with a key (a screenshot); Windows started from it,
       then nyrf in safe mode from it,
       which returns; nyrf started; the home is the partition, and a file
       is written to it
    2. the file is there after a reboot; update fetches dist-b over HTTP from
       the host; a reboot tries it, the desktop comes up, it is confirmed
    3. dist-a again (--force), its kernel then damaged on the disk: the
       loader's check fails and it boots the slot before
    4. dist-c, whose kernel faults: its one try is spent, nothing confirms
       it, and after a reset the loader goes back
    5. the same disk as an NVMe drive

After every session, every partition that is not nyrf's - the ESP among
them - and every sector outside the partitions must be byte for byte what
it was before the first.
"""

import argparse
import functools
import http.server
import os
import random
import re
import sys
import threading
import time
import uuid

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import nyrfimg as ni  # noqa: E402
from drive import OVMF_CODE, OVMF_VARS, Session  # noqa: E402

SECTOR = ni.SECTOR
MIB = ni.MIB
NYRF = ("7 nyrf-system", "8 nyrf-home")

failures = []
live = []  # the session running, stopped even if a step fails


def check(what, ok, detail=""):
    print("  %s %s%s" % ("PASS" if ok else "FAIL", what, (": " + detail) if detail and not ok else ""))
    if not ok:
        failures.append(what)
    return ok


# -- the disk --------------------------------------------------------------------------------------

def randbytes(rng, n):
    """n bytes from rng (Random.randbytes is Python 3.9's)."""
    return rng.getrandbits(8 * n).to_bytes(n, "little")


def noise(signature_at=None, signature=b""):
    def fill(f, p):
        rng = random.Random(p.index)
        f.seek(p.first * SECTOR)
        left = p.sectors * SECTOR
        while left > 0:
            n = min(left, 4 * MIB)
            f.write(randbytes(rng, n))
            left -= n
        if signature_at is not None:
            f.seek(p.first * SECTOR + signature_at)
            f.write(signature)
    return fill


def laptop(path, dist_a, fake):
    loader = open(os.path.join(dist_a, "nyrfboot.efi"), "rb").read()
    stand_in = open(fake, "rb").read()

    def esp(f, p):
        v = ni.Fat.format(f, p.first * SECTOR, p.sectors, "SYSTEM")
        v.put("EFI/Microsoft/Boot/bootmgfw.efi", stand_in)
        v.put("EFI/Microsoft/Boot/BCD", randbytes(random.Random(1), 32768))
        # OVMF has no boot entry for nyrf, as the laptop will after the
        # installer: it starts the removable-media path, so nyrf's loader
        # is there too. On the laptop that file is Windows' and is left alone.
        v.put("EFI/BOOT/BOOTX64.EFI", loader)
        v.put("EFI/nyrf/nyrfboot.efi", loader)
        v.put("EFI/systemd/systemd-bootx64.efi", stand_in)
        v.put("EFI/fedora/shimx64.efi", stand_in)
        v.put("EFI/fedora/grubx64.efi", stand_in)

    def system(f, p):
        v = ni.Fat.format(f, p.first * SECTOR, p.sectors, "NYRF-SYSTEM")
        v.put("system/boot.cfg", ni.padded_cfg(ni.BOOT_CFG.replace("timeout=3", "timeout=2")))
        ni.install_slot(v, "a", dist_a)
        v.mkdir("system/b")

    def home(f, p):
        ni.Fat.format(f, p.first * SECTOR, p.sectors, "NYRF-HOME")

    # (entry, kind, name, MiB, fill, attributes), in the order they lie on the disk
    layout = [(1, "esp", "EFI system partition", 100, esp, 0),
              (2, "msr", "Microsoft reserved partition", 16, noise(), 0),
              (3, "basic", "Basic data partition", 128, noise(3, b"NTFS    "), 0),
              (7, "basic", "nyrf-system", 256, system, ni.NO_DRIVE_LETTER),
              (8, "basic", "nyrf-home", 256, home, 0),
              (4, "recovery", "", 32, noise(3, b"NTFS    "), 0x8000000000000001),
              (5, "xbootldr", "Linux extended boot", 32, noise(), 0),
              (6, "linux", "", 64, noise(1080, b"\x53\xef"), 0)]
    total = (sum(x[3] for x in layout) + 2) * MIB // SECTOR
    with open(path, "wb") as f:
        f.truncate(total * SECTOR)
    at, parts = 2048, {}
    for index, kind, name, mib, fill, attrs in layout:
        n = mib * MIB // SECTOR
        parts[index] = (ni.Part(index, at, at + n - 1, ni.TYPES[kind], str(uuid.uuid4()), name, attrs), fill)
        at += n
    with open(path, "r+b") as f:
        # Entries in table order, as Windows leaves them: nyrf's two after the six there were.
        ni.write_gpt(f, total, [parts[i][0] for i in sorted(parts)])
        for p, fill in parts.values():
            fill(f, p)


def sums(img):
    return {k: v for k, v in ni.partition_sums(img).items() if k not in NYRF}


def cfg(img):
    return ni.open_volume(img, "nyrf-system").get("system/boot.cfg").decode("ascii", "replace")


# -- sessions ---------------------------------------------------------------------------------------

def session(a, name, **kw):
    ns = argparse.Namespace(qemu=a.qemu, ovmf_code=a.ovmf_code, ovmf_vars=a.ovmf_vars, esp=a.out, image=None,
                            nvme=None, home=None, accel=a.accel, cpu="qemu64", mem="1G", smp=2, net=False,
                            net_port=0, nic="e1000", audio=False, extra="", out=os.path.join(a.out, name), tmp=None,
                            boot_timeout=180, cmd_timeout=180, tail=0, verbose=False, early=False)
    for k, v in kw.items():
        setattr(ns, k, v)
    s = Session(ns)
    live.append(s)
    s.start()
    return s


def cmd(s, line):
    out = s.serial.command(line, timeout=180)
    print("    $ " + line)
    for l in out.rstrip().splitlines():
        print("      " + l)
    return out


def finish(s, a, name, before):
    live.remove(s)
    log = s.stop()
    with open(os.path.join(a.out, name + ".log"), "w", encoding="utf-8", newline="\n") as f:
        f.write(log)
    after = sums(a.image)
    changed = [k for k in before if before[k] != after.get(k)]
    check("%s: nothing outside nyrf-system and nyrf-home changed" % name, not changed, ", ".join(changed))
    return log


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def serve(folder):
    h = functools.partial(Quiet, directory=folder)
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), h)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv, srv.server_address[1]


def main():
    sys.stdout.reconfigure(errors="replace")
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0], epilog=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dist-a", required=True)
    ap.add_argument("--dist-b", required=True)
    ap.add_argument("--dist-c", required=True)
    ap.add_argument("--fake", required=True)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(HERE), "build", "itest"))
    ap.add_argument("--qemu", default="qemu-system-x86_64")
    ap.add_argument("--ovmf-code", default=OVMF_CODE)
    ap.add_argument("--ovmf-vars", default=OVMF_VARS)
    ap.add_argument("--accel", default="whpx")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    a.image = os.path.join(a.out, "laptop.img")
    version = {}
    for k in ("a", "b", "c"):
        m = open(os.path.join(getattr(a, "dist_" + k), "manifest.txt"), encoding="ascii").read()
        version[k] = re.search(r"^version (\S+)", m, re.M).group(1)

    print("the disk: %s" % a.image)
    laptop(a.image, a.dist_a, a.fake)
    with open(a.image, "rb") as f:
        for p in ni.read_gpt(f):
            print("  %d  %-30s %5d MiB" % (p.index, p.name or ni.NAMES.get(p.type), p.sectors * SECTOR // MIB))
    before = sums(a.image)

    # 1. The menu; Windows from it; nyrf; a file in the home.
    print("1. the menu, Windows' loader from it, then nyrf (%s)" % version["a"])
    s = session(a, "1-menu", image=a.image, early=True)
    s.step("next:any key opens the menu")
    s.step("key:spc")
    time.sleep(1.5)
    s.step("shot:menu")
    s.step("key:3")  # 1 nyrf, 2 nyrf in safe mode, 3 Windows Boot Manager
    s.step("next:[fake]")
    s.step("next:returned")
    time.sleep(1.0)
    s.step("shot:menu-after-windows")
    s.step("key:2")  # nyrf, in safe mode: the rest of this section runs on it
    s.step("prompt")
    disks = cmd(s, "disks")
    status = cmd(s, "update status")
    df = cmd(s, "df")
    cmd(s, "echo kept across a reboot > ~/kept.txt")
    log = finish(s, a, "1-menu", before)
    check("the menu lists Windows, systemd-boot and Fedora",
          all(x in log for x in ("Windows Boot Manager", "systemd-boot", "Linux (fedora)")))
    check("Windows' loader was started from the menu, and came back", "[fake]" in log and "returned" in log)
    check("safe mode is in the menu, and booted from it, says so",
          "safe mode" in log and "safe mode: one CPU" in log)
    check("the home is the nyrf-home partition", "nyrf-home (disk 0, partition 8)" in df)
    check("/system is nyrf-system, writable", "/system" in disks and "read-only" not in disks)
    check("slot a runs %s" % version["a"], "slot a" in status and version["a"] in status)

    # 2. A reboot; an update over HTTP; its try; its confirmation.
    print("2. a reboot, then update from http://10.0.2.2 (%s), and a reboot into it" % version["b"])
    srv, port = serve(a.dist_b)
    s = session(a, "2-update", image=a.image, net=True)
    kept = cmd(s, "cat ~/kept.txt")
    out = cmd(s, "update --from http://10.0.2.2:%d/" % port)
    cmd(s, "update status")
    s.step("type:reboot\\r")
    s.step("next:trying slot b")
    s.step("prompt")
    tried = cmd(s, "update status")
    s.step("next:came up: it boots from now on")
    s.step("shot:after-update")
    done = cmd(s, "update status")
    log = finish(s, a, "2-update", before)
    srv.shutdown()
    check("the file written before the reboot is there after it", "kept across a reboot" in kept)
    check("update checked and wrote slot b", "SHA-256 matches" in out and "is in slot b" in out)
    check("the next boot was slot b's one try", "its one try after an update" in log and version["b"] in tried)
    check("once the desktop was up, slot b became the default", "default=b" in cfg(a.image) and "try=-" in cfg(a.image))

    # 3. A good update damaged on the disk: the loader's check catches it.
    print("3. %s again into slot a, its kernel then damaged on the disk" % version["a"])
    ni.open_volume(a.image, "nyrf-home").put_tree(a.dist_a, "dist-a")
    s = session(a, "3-damaged", image=a.image)
    out = cmd(s, "update --force --from /home/root/dist-a")
    finish(s, a, "3-damaged-write", before)
    check("update wrote slot a", "is in slot a" in out)
    vol = ni.open_volume(a.image, "nyrf-system")
    k = bytearray(vol.get("system/a/kernel.elf"))
    k[len(k) // 2] ^= 0xFF
    vol.put("system/a/kernel.elf", bytes(k))
    s = session(a, "3-damaged", image=a.image)
    status = cmd(s, "update status")
    log = finish(s, a, "3-damaged", before)
    check("the loader refused the damaged kernel", "kernel.elf is not the file its manifest names" in log)
    check("and booted slot b (%s) instead, saying so" % version["b"],
          "fell back" in status and version["b"] in status and "failed=a" in cfg(a.image))

    # 4. An update whose kernel faults: no confirmation, so back it goes.
    print("4. %s, whose kernel faults at boot" % version["c"])
    ni.open_volume(a.image, "nyrf-home").put_tree(a.dist_c, "dist-c")
    s = session(a, "4-broken", image=a.image)
    out = cmd(s, "update --from /home/root/dist-c")
    s.step("type:reboot\\r")
    s.step("next:trying slot a")
    s.step("next:CPU EXCEPTION")
    time.sleep(1.0)
    s.step("shot:broken-kernel")
    s.step("reset")
    s.step("next:was tried and never came up")
    s.step("prompt")
    status = cmd(s, "update status")
    log = finish(s, a, "4-broken", before)
    check("update wrote slot a", "is in slot a" in out)
    check("the broken kernel faulted on its one try", "CPU EXCEPTION" in log)
    check("the next boot went back to slot b (%s) by itself" % version["b"],
          version["b"] in status and "its try did not come up" in status and "failed=a" in cfg(a.image))

    # 5. The same disk, as an NVMe drive.
    print("5. the same disk as an NVMe drive")
    s = session(a, "5-nvme", nvme=a.image)
    disks = cmd(s, "disks")
    kept = cmd(s, "cat ~/kept.txt")
    status = cmd(s, "update status")
    finish(s, a, "5-nvme", before)
    check("the disk is an NVMe namespace with its GPT", "NVMe namespace" in disks and "GPT" in disks)
    check("the home is there, on the NVMe drive", "kept across a reboot" in kept)
    check("slot b runs", version["b"] in status)

    print("\n%d failed" % len(failures) if failures else "\nall passed")
    for k, v in sums(a.image).items():
        print("  %s  %s" % (v[:16], k))
    return 1 if failures else 0


if __name__ == "__main__":
    try:
        code = main()
    except Exception as e:  # a step that timed out: say so, and leave no QEMU behind
        print("FAIL: %s: %s" % (type(e).__name__, e))
        code = 1
    finally:
        for s in live:
            s.stop()
    sys.exit(code)
