#!/usr/bin/env python3
"""Boot nyrf in QEMU and drive it: a person's session, scripted.

    python tools/drive.py [options] STEP...

Each STEP is one action, in order:

    cmd:TEXT        type TEXT on COM1 (the shell, whatever window has focus)
                    and wait for its output; the output is printed
    type:TEXT       send TEXT on COM1 without waiting (\\r for Enter)
    key:NAME        one key on the PS/2 keyboard, to the focused window
                    (QEMU's sendkey names: ret, esc, tab, ctrl-t, alt-tab,
                    shift-a, f5, up, down, spc, backspace ...; the media
                    keys audiomute, volumedown, volumeup, audioplay,
                    audiostop, audioprev, audionext send the 0xE0 codes a
                    laptop's do - the volume overlay and "[keys] ..." lines
                    show them, and no sound is made without --audio)
    keys:TEXT       TEXT typed on the PS/2 keyboard, a character at a time
    keydown:NAME    a key pressed and held, for games (QEMU's key codes:
    keyup:NAME      a, shift, spc, ret, esc, up, left ...), and let go
    hold:NAME,MS    a key held for MS milliseconds
    abs:X,Y         the pointer to X,Y on the screen, in pixels
    btn:B,down|up   a mouse button: left, right or middle
    click:X,Y       move there, press and release the left button
    dclick:X,Y      a double click
    rclick:X,Y      a right click
    wheel:N         the wheel, N notches (negative is up)
    sleep:MS        wait
    shot:NAME       a screenshot, NAME.png in --out
    wait:TEXT       wait until TEXT appears on the serial line (30 s)
    next:TEXT       wait until TEXT appears after everything seen so far
    prompt          wait for the shell's prompt: after --early steps, or a reboot
    reset           reset the machine, as the power button would
    hmp:COMMAND     a QEMU monitor command, its answer printed: device_del
                    and device_add unplug and plug a USB device
    sim:deauth      with --wifi-sim: nyrf-home sends the station away;
    sim:rekey       renews its group key; sim:quiet:S goes silent S seconds;
    sim:arp         asks for the station's address by broadcast

The serial log is written to --out/serial.log and its last lines are
printed at the end. Only the Python standard library is used.

Examples:

    python tools/drive.py "cmd:ls /bin" "shot:desktop"
    python tools/drive.py --net --home=home.img "cmd:open web" sleep:3000 shot:web
    python tools/drive.py --extra="-device usb-net" "cmd:net"
    python tools/drive.py --early --image=disk.img "wait:any key" key:spc shot:menu
    python tools/drive.py --wifi-sim "cmd:wifi scan" "cmd:wifi join nyrf-home 'correct horse battery'"
"""

import argparse
import base64
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from check import Serial, clean, connect, free_port, ppm_to_png  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)

OVMF_CODE = r"C:\msys64\clang64\share\qemu\edk2-x86_64-code.fd"
OVMF_VARS = r"C:\msys64\clang64\share\qemu\edk2-i386-vars.fd"


class Qmp:
    """QEMU's machine protocol, for the absolute pointer."""

    def __init__(self, sock):
        self.sock = sock
        self.f = sock.makefile("rwb")
        self._read()  # greeting
        self.call("qmp_capabilities")

    def _read(self):
        while True:
            line = self.f.readline()
            if not line:
                raise ConnectionError("qmp closed")
            msg = json.loads(line)
            if "event" not in msg:
                return msg

    def call(self, name, **args):
        self.f.write(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
        self.f.flush()
        return self._read()


class Hmp:
    def __init__(self, sock):
        self.sock = sock
        self.buf = b""
        self.prompt(10)

    def prompt(self, timeout):
        deadline = time.monotonic() + timeout
        while b"(qemu) " not in self.buf:
            self.sock.settimeout(max(0.1, deadline - time.monotonic()))
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError("monitor closed")
            self.buf += chunk
        out, self.buf = self.buf.split(b"(qemu) ", 1)
        return out.decode(errors="replace")

    def cmd(self, line, timeout=10):
        self.sock.sendall(line.encode() + b"\n")
        return self.prompt(timeout)


KEYNAMES = {" ": "spc", "-": "minus", "=": "equal", ".": "dot", ",": "comma", "/": "slash",
            ";": "semicolon", "'": "apostrophe", "[": "bracket_left", "]": "bracket_right",
            "\\": "backslash", "`": "grave_accent", "\n": "ret", "\t": "tab",
            "!": "shift-1", "@": "shift-2", "#": "shift-3", "$": "shift-4", "%": "shift-5",
            "^": "shift-6", "&": "shift-7", "*": "shift-8", "(": "shift-9", ")": "shift-0",
            "_": "shift-minus", "+": "shift-equal", ":": "shift-semicolon", '"': "shift-apostrophe",
            "<": "shift-comma", ">": "shift-dot", "?": "shift-slash", "{": "shift-bracket_left",
            "}": "shift-bracket_right", "|": "shift-backslash", "~": "shift-grave_accent"}


def keyname(ch):
    if ch in KEYNAMES:
        return KEYNAMES[ch]
    if ch.isupper():
        return "shift-" + ch.lower()
    return ch


class Session:
    def __init__(self, args):
        self.args = args
        self.out = os.path.abspath(args.out)
        os.makedirs(self.out, exist_ok=True)
        self.work = tempfile.mkdtemp(prefix="nyrf-drive-", dir=args.tmp or None)
        self.screen = None  # (w, h), from the first screenshot
        self.pointer = (0, 0)

    def start(self):
        a = self.args
        vars_copy = os.path.join(self.work, "vars.fd")
        shutil.copyfile(a.ovmf_vars, vars_copy)
        sp, mp, qp = free_port(), free_port(), free_port()
        esp = os.path.abspath(a.esp)
        cmd = [a.qemu, "-accel", a.accel, "-machine", "q35", "-m", a.mem, "-cpu", a.cpu,
               "-smp", str(a.smp),
               "-drive", "if=pflash,format=raw,readonly=on,file=" + a.ovmf_code,
               "-drive", "if=pflash,format=raw,file=" + vars_copy]
        if a.image:
            cmd += ["-drive", "format=raw,file=" + os.path.abspath(a.image)]
        elif a.nvme:
            cmd += ["-drive", "file=%s,if=none,id=nv0,format=raw" % os.path.abspath(a.nvme),
                    "-device", "nvme,serial=nyrf0,drive=nv0"]
        elif getattr(a, "usb", None):
            # A USB stick, booted from: on its own xHCI controller.
            cmd += ["-device", "qemu-xhci,id=usbhc",
                    "-drive", "file=%s,if=none,id=stick,format=raw" % os.path.abspath(a.usb),
                    "-device", "usb-storage,bus=usbhc.0,drive=stick,bootindex=0"]
        else:
            cmd += ["-drive", "format=raw,file=fat:rw:" + esp]
        if a.home:
            cmd += ["-drive", "file=%s,format=raw,if=none,id=home" % os.path.abspath(a.home),
                    "-device", "ide-hd,drive=home,bus=ide.1"]
        if getattr(a, "wifi_sim", False):
            # A radio for kernel/net/wifi/hwsim.c: an RTL8139 whose wire is
            # the access points of tools/wifi_ap_sim.py, run here in a thread.
            import wifi_ap_sim
            self.sim = wifi_ap_sim.Sim(0, internet=getattr(a, "wifi_internet", False),
                                       quiet=getattr(a, "sim_quiet", False)).start()
            cmd += ["-netdev", "stream,id=wifisim,server=off,addr.type=inet,addr.host=127.0.0.1,addr.port=%d"
                    % self.sim.port, "-device", "rtl8139,netdev=wifisim,mac=52:54:00:57:49:46"]
        if a.net:
            port = a.net_port or free_port()
            print("net: the guest's port 8080 is the host's %d" % port)
            cmd += ["-nic", "user,model=%s,hostfwd=tcp::%d-:8080" % (a.nic, port)]
        else:
            cmd += ["-net", "none"]
        if getattr(a, "audio", False) or getattr(a, "speakers", False):
            # A sound card - recorded to a file, so a test never plays out of
            # the host's speakers unless it is asked to.
            wav = os.path.join(self.out, "audio.wav").replace("\\", "/")
            backend = "dsound,id=snd0" if getattr(a, "speakers", False) else "wav,id=snd0,path=" + wav
            cmd += ["-audiodev", backend, "-device", "ich9-intel-hda",
                    "-device", "hda-output,audiodev=snd0"]
        cmd += ["-display", "none",
                "-serial", "tcp:127.0.0.1:%d,server=on,wait=on" % sp,
                "-monitor", "tcp:127.0.0.1:%d,server=on,wait=off" % mp,
                "-qmp", "tcp:127.0.0.1:%d,server=on,wait=off" % qp]
        cmd += a.extra.split() if a.extra else []
        env = dict(os.environ, TEMP=self.work, TMP=self.work, TMPDIR=self.work)
        if a.verbose:
            print(" ".join(cmd))
        self.qemu = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, env=env)
        t0 = time.monotonic()
        self.serial = Serial(connect(sp, t0 + 20))
        self.hmp = Hmp(connect(mp, t0 + 20))
        self.qmp = Qmp(connect(qp, t0 + 20))
        if not a.early:
            self.serial.wait_prompt(a.boot_timeout)
            print("booted in %.1f s" % (time.monotonic() - t0))

    # -- the pointer ----------------------------------------------------------------------

    def size(self):
        if self.screen is None:
            ppm = os.path.join(self.work, "probe.ppm")
            self.hmp.cmd("screendump " + ppm.replace("\\", "/"))
            for _ in range(50):
                if os.path.exists(ppm) and os.path.getsize(ppm) > 20:
                    break
                time.sleep(0.05)
            with open(ppm, "rb") as f:
                head = f.read(64).split()
            self.screen = (int(head[1]), int(head[2]))
        return self.screen

    def move(self, x, y):
        w, h = self.size()
        self.pointer = (x, y)
        self.qmp.call("input-send-event", events=[
            {"type": "abs", "data": {"axis": "x", "value": int(x * 0x7FFF / max(1, w - 1))}},
            {"type": "abs", "data": {"axis": "y", "value": int(y * 0x7FFF / max(1, h - 1))}}])

    def button(self, b, down):
        self.qmp.call("input-send-event", events=[
            {"type": "btn", "data": {"down": down, "button": b}}])

    def wheel(self, n):
        b = "wheel-down" if n > 0 else "wheel-up"
        for _ in range(abs(n)):
            self.button(b, True)
            self.button(b, False)

    def hold_key(self, name, down):
        """A key pressed or let go on its own - sendkey does both at once,
        and a game wants a key held while it walks."""
        self.qmp.call("input-send-event", events=[
            {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": name}}}])

    # -- steps ----------------------------------------------------------------------------

    def shot(self, name):
        ppm = os.path.join(self.work, name + ".ppm")
        self.hmp.cmd("screendump " + ppm.replace("\\", "/"))
        for _ in range(100):
            if os.path.exists(ppm) and os.path.getsize(ppm) > 20:
                break
            time.sleep(0.05)
        time.sleep(0.2)
        png = os.path.join(self.out, name + ".png")
        ppm_to_png(ppm, png)
        print("shot: " + png)

    def step(self, s):
        kind, _, arg = s.partition(":")
        if kind == "cmd":
            out = self.serial.command(arg, timeout=self.args.cmd_timeout)
            print("$ " + arg)
            print(out.rstrip())
        elif kind == "type":
            self.serial.sock.sendall(arg.replace("\\r", "\r").replace("\\n", "\n").encode())
        elif kind == "key":
            self.hmp.cmd("sendkey " + arg)
            time.sleep(0.03)
        elif kind == "keys":
            for ch in arg:
                self.hmp.cmd("sendkey " + keyname(ch))
                time.sleep(0.02)
        elif kind in ("keydown", "keyup"):
            self.hold_key(arg, kind == "keydown")
        elif kind == "hold":
            name, ms = arg.split(",")
            self.hold_key(name, True)
            time.sleep(int(ms) / 1000.0)
            self.hold_key(name, False)
        elif kind == "abs":
            x, y = (int(v) for v in arg.split(","))
            self.move(x, y)
        elif kind == "btn":
            b, state = arg.split(",")
            self.button(b, state == "down")
        elif kind in ("click", "dclick", "rclick"):
            x, y = (int(v) for v in arg.split(","))
            self.move(x, y)
            b = "right" if kind == "rclick" else "left"
            for _ in range(2 if kind == "dclick" else 1):
                self.button(b, True)
                self.button(b, False)
        elif kind == "wheel":
            self.wheel(int(arg))
        elif kind == "sleep":
            time.sleep(int(arg) / 1000.0)
        elif kind == "shot":
            self.shot(arg)
        elif kind == "wait":
            self.serial.wait_raw(arg, 30, 0)
        elif kind == "next":
            self.serial.pos = self.serial.wait_raw(arg, self.args.boot_timeout, self.serial.pos)
        elif kind == "prompt":
            self.serial.wait_prompt(self.args.boot_timeout)
        elif kind == "reset":
            self.hmp.cmd("system_reset")
        elif kind == "sim":
            what, _, n = arg.partition(":")
            sim = getattr(self, "sim", None)
            if sim is None:
                raise ValueError("sim: steps need --wifi-sim")
            if what == "deauth":
                sim.deauth()
            elif what == "rekey":
                sim.rekey()
            elif what == "quiet":
                sim.silence("nyrf-home", float(n or 5))
            elif what == "arp":
                sim.arp_probe()
            else:
                raise ValueError("unknown sim step: " + arg)
        elif kind == "hmp":
            print("(qemu) " + arg)
            answer = self.hmp.cmd(arg).strip()
            if answer:
                print(answer)
        else:
            raise ValueError("unknown step: " + s)

    def stop(self):
        try:
            self.hmp.cmd("quit", timeout=3)
        except Exception:
            pass
        try:
            self.qemu.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.qemu.kill()
        if getattr(self, "sim", None) is not None:
            self.sim.stop()
        log = self.serial.text() if hasattr(self, "serial") else ""
        with open(os.path.join(self.out, "serial.log"), "w", encoding="utf-8", newline="\n") as f:
            f.write(log)
        shutil.rmtree(self.work, ignore_errors=True)
        return log


def parser():
    """The options: for main(), and for the tests built on Session (tools/wifitest.py)."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument("steps", nargs="*")
    ap.add_argument("--qemu", default="qemu-system-x86_64")
    ap.add_argument("--ovmf-code", default=OVMF_CODE)
    ap.add_argument("--ovmf-vars", default=OVMF_VARS)
    ap.add_argument("--esp", default=os.path.join(PROJECT, "build", "esp"),
                    help="directory presented as the boot FAT volume")
    ap.add_argument("--image", help="boot this raw disk image instead of --esp")
    ap.add_argument("--usb", help="boot this raw disk image as a USB stick")
    ap.add_argument("--nvme", help="boot this raw disk image as an NVMe drive instead of --esp")
    ap.add_argument("--early", action="store_true", help="run the steps from power-on, not from the shell's prompt")
    ap.add_argument("--home", help="a raw disk image attached as the second disk")
    ap.add_argument("--accel", default="whpx", help="whpx (default), or tcg")
    ap.add_argument("--cpu", default="qemu64")
    ap.add_argument("--mem", default="1G")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--net", action="store_true", help="user-mode network on an e1000")
    ap.add_argument("--net-port", type=int, default=0, help="host port for the guest's 8080 (default: a free one)")
    ap.add_argument("--nic", default="e1000", help="QEMU's network card model for --net")
    ap.add_argument("--wifi-sim", action="store_true",
                    help="a simulated radio and access points (tools/wifi_ap_sim.py) for the Wi-Fi station")
    ap.add_argument("--wifi-internet", action="store_true",
                    help="with --wifi-sim: the access points carry TCP and DNS on to the host's network")
    ap.add_argument("--audio", action="store_true",
                    help="a sound card, recorded to OUT/audio.wav - silent on the host")
    ap.add_argument("--speakers", action="store_true", help="a sound card played out loud on the host")
    ap.add_argument("--extra", default="", help="more QEMU arguments, space separated")
    ap.add_argument("--out", default=os.path.join(PROJECT, "build", "drive"))
    ap.add_argument("--tmp", help="directory for QEMU's temporary files")
    ap.add_argument("--boot-timeout", type=float, default=90)
    ap.add_argument("--cmd-timeout", type=float, default=60)
    ap.add_argument("--tail", type=int, default=25, help="serial lines printed at the end")
    ap.add_argument("-v", "--verbose", action="store_true")
    return ap


def main():
    sys.stdout.reconfigure(errors="replace")
    args = parser().parse_args()

    s = Session(args)
    code = 0
    try:
        s.start()
        for st in args.steps:
            s.step(st)
    except Exception as e:  # report, then still write the log
        print("error: %s: %s" % (type(e).__name__, e))
        code = 1
    finally:
        log = s.stop()
    lines = clean(log).splitlines()
    faults = [p for p in ("CPU EXCEPTION", "FATAL", "UNEXPECTED INTERRUPT", "panic") if p in log]
    print("--- serial (last %d lines of %d) ---" % (min(args.tail, len(lines)), len(lines)))
    print("\n".join(lines[-args.tail:]))
    if faults:
        print("FAULTS: " + ", ".join(faults))
        code = 1
    return code


if __name__ == "__main__":
    sys.exit(main())
