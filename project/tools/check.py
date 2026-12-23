#!/usr/bin/env python3
"""POC 2 test harness: boot nyrf OS in QEMU, drive the shell, judge the numbers.

Each run boots the kernel headless, with COM1 on a TCP socket and the QEMU
monitor on another. It then uses the shell exactly as a person would:

  1. waits for the prompt, which proves boot, calibration and the scheduler
  2. types a command on the PS/2 keyboard through the monitor's `sendkey`,
     and expects the shell's answer on the serial line - the keyboard path,
     end to end
  3. runs `bench`, which loads the CPU with three tasks that never yield and
     measures the tick, the scheduler and a periodic real-time task under
     that load
  4. checks the serial log for faults and stray interrupts

and judges each run against the success criteria in README.md. `make check`
runs ten; ten out of ten is the pass mark, as it was for POC 1.

Only the Python standard library is used.
"""

import argparse
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib
import codecs

# The shell marks its prompts and its commands' output with OSC 133, the
# "semantic prompt" sequences terminal emulators use for shell integration:
#   A  a prompt starts           C  a command's output starts
#   B  the prompt ends: input    D;n  the output ends, exit status n
# They are invisible on screen, and they are what the harness reads instead
# of guessing at what a prompt looks like - which, with prompt themes, it
# cannot.
MARK_INPUT = "\x1b]133;B\x07"
MARK_OUTPUT = "\x1b]133;C\x07"
MARK_DONE = "\x1b]133;D"

ANSI = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]")
OSC = re.compile(r"\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)")
ESC2 = re.compile(r"\x1b[78c]")


def clean(text):
    return ESC2.sub("", ANSI.sub("", OSC.sub("", text))).replace("\r", "")


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def connect(port, deadline):
    while True:
        try:
            return socket.create_connection(("127.0.0.1", port), timeout=1)
        except OSError:
            if time.monotonic() > deadline:
                raise
            time.sleep(0.05)


class Serial:
    """COM1, as a socket. Everything received is kept, so the full session
    is available for the log and for fault checks afterwards."""

    def __init__(self, sock):
        self.sock = sock
        self.raw = ""
        # UTF-8, decoded incrementally: a character can be split across two
        # reads. The OSC markers are ASCII, so they come through untouched.
        self.decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")
        self.pos = 0  # how far command() has consumed

    def _pump(self, timeout):
        self.sock.settimeout(timeout)
        try:
            data = self.sock.recv(65536)
        except socket.timeout:
            return False
        if not data:
            raise ConnectionError("serial connection closed")
        self.raw += self.decoder.decode(data)
        return True

    def text(self):
        return clean(self.raw)

    def wait_raw(self, needle, timeout, start):
        """Index just past the first `needle` at or after `start` in the raw
        stream, waiting for it to arrive."""
        deadline = time.monotonic() + timeout
        while True:
            idx = self.raw.find(needle, start)
            if idx >= 0:
                return idx + len(needle)
            left = deadline - time.monotonic()
            if left <= 0:
                raise TimeoutError("waiting for %r" % needle)
            self._pump(min(left, 0.5))

    def wait_prompt(self, timeout):
        self.pos = self.wait_raw(MARK_INPUT, timeout, self.pos)

    def collect(self, start, timeout):
        """The output of the next command to run after raw offset `start`,
        once its prompt has come back."""
        c = self.wait_raw(MARK_OUTPUT, timeout, start)
        d = self.wait_raw(MARK_DONE, timeout, c)
        self.pos = self.wait_raw(MARK_INPUT, timeout, d)
        return clean(self.raw[c:d - len(MARK_DONE)])

    def command(self, cmd, timeout=10):
        """Types cmd on COM1 and returns its output."""
        start = len(self.raw)
        self.sock.sendall(cmd.encode() + b"\r")
        return self.collect(start, timeout)


class Monitor:
    """The QEMU human monitor: sendkey, screendump, quit."""

    def __init__(self, sock):
        self.sock = sock
        self.buf = b""
        self._read_prompt(10)

    def _read_prompt(self, timeout):
        deadline = time.monotonic() + timeout
        while b"(qemu) " not in self.buf:
            self.sock.settimeout(max(0.1, deadline - time.monotonic()))
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError("monitor closed")
            self.buf += chunk
        out, self.buf = self.buf.split(b"(qemu) ", 1)
        return out

    def cmd(self, line, timeout=10):
        self.sock.sendall(line.encode() + b"\n")
        return self._read_prompt(timeout)

    def type(self, text):
        names = {" ": "spc", "-": "minus", "\n": "ret", ".": "dot"}
        for ch in text:
            self.cmd("sendkey " + names.get(ch, ch))
            time.sleep(0.02)

    def quit(self):
        try:
            self.sock.sendall(b"quit\n")
        except OSError:
            pass


def ppm_to_png(ppm_path, png_path):
    """QEMU's screendump writes binary PPM; convert it to PNG with zlib so
    the proof screenshot opens anywhere."""
    with open(ppm_path, "rb") as f:
        data = f.read()
    # Header: P6 <whitespace> width height maxval <single whitespace> pixels
    m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", data)
    w, h = int(m.group(1)), int(m.group(2))
    pixels = data[m.end():]
    rows = b"".join(b"\x00" + pixels[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(tag, body):
        return (struct.pack(">I", len(body)) + tag + body +
                struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF))

    png = (b"\x89PNG\r\n\x1a\n" +
           chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))
    with open(png_path, "wb") as f:
        f.write(png)


def parse_kv(line):
    return {k: int(v) for k, v in re.findall(r"(\w+)=(-?\d+)", line)}


# Timing thresholds. Applied strictly only under -icount, where the guest's
# clock is its own instruction count and nothing the host does can reach the
# measurement; with tcg, whpx or kvm the host's own scheduling leaks into
# every number, so they are reported but not judged. See README.md.
RT_MAX_NS = 100000       # a tenth of a tick
KERNEL_BOUND_NS = 50000  # longest interrupts-off section / interrupt handler
CALIBRATION_PPM = 1000   # 0.1%
KERNEL_BOOT_MS = 1000    # kernel entry to shell prompt, judged in every mode


def judge(r, args):
    """The success criteria of README.md, as code. Returns (name, ok, detail)
    for each; ok is None for a timing check that is reported, not judged."""
    b = r.get("bench", {})
    strict = bool(args.icount)
    timed = (lambda ok: ok) if strict else (lambda ok: None)
    checks = []

    # Boot time by the machine's own clock, not the host's: kernel entry to
    # shell prompt, from the TSC readings the kernel logs. Wall-clock seconds
    # measure how fast the host emulates, which is not the kernel's to pass
    # or fail; they are printed alongside for reference. The boot self-tests
    # are timed by the kernel too, and set apart: they are a second of ticks
    # and a second of tasks on purpose, not the cost of booting.
    entry, ready = r.get("entry_ms"), r.get("ready_ms")
    if entry is not None and ready is not None:
        boot = ready - entry - r.get("tests_ms", 0)
        checks.append(("boots to the shell",
                       boot < KERNEL_BOOT_MS,
                       "kernel entry to prompt %d ms, plus %d ms of self-tests (power-on %d ms; host %.1f s)"
                       % (boot, r.get("tests_ms", 0), ready, r["boot_s"])))
    else:
        checks.append(("boots to the shell", False, "no prompt"))
    checks.append(("keyboard answers under load", r.get("keyboard", False),
                   "typed on PS/2 with 3 spinners running, answered on COM1"
                   if r.get("keyboard") else "no answer"))

    if not b:
        checks.append(("bench completed", False, "no bench-result line"))
    else:
        checks.append(("preemption is fair",
                       b["share_max"] - b["share_min"] <= 20,
                       "3 spinners got %.1f%%-%.1f%% of the CPU"
                       % (b["share_min"] / 10, b["share_max"] / 10)))
        want = args.bench * 1000 // 5
        checks.append(("periodic task runs every period",
                       b["rt_samples"] >= want * 0.95,
                       "%d of %d wake-ups" % (b["rt_samples"], want)))
        if b["ref_ns"]:
            checks.append(("calibration holds over the bench",
                           timed(abs(b["tsc_ppm"]) <= CALIBRATION_PPM and
                                 abs(b["tick_ppm"]) <= CALIBRATION_PPM),
                           "TSC %+d ppm, ticks %+d ppm against the HPET over %.1f s"
                           % (b["tsc_ppm"], b["tick_ppm"], b["ref_ns"] / 1e9)))
        else:
            # PIT fallback: there is no free-running reference to read back,
            # so the ticks can only be checked against the TSC.
            checks.append(("calibration holds over the bench",
                           timed(abs(b["tick_ppm"]) <= CALIBRATION_PPM),
                           "no HPET; ticks %+d ppm against the TSC" % b["tick_ppm"]))
        checks.append(("no tick is lost",
                       timed(b["missed"] == 0),
                       "%d delivered, %d missed; tick error p99 %.1f us, max %.1f us"
                       % (b["ticks"], b["missed"], b["tick_p99_ns"] / 1000, b["tick_max_ns"] / 1000)))
        checks.append(("periodic task is never late",
                       timed(b["rt_overruns"] == 0 and b["rt_max_ns"] < RT_MAX_NS),
                       "wake-up latency p99 %.1f us, max %.1f us, %d overruns"
                       % (b["rt_p99_ns"] / 1000, b["rt_max_ns"] / 1000, b["rt_overruns"])))
        checks.append(("kernel's own delay is bounded",
                       timed(b["irqoff_max_ns"] < KERNEL_BOUND_NS and b["irq_max_ns"] < KERNEL_BOUND_NS),
                       "interrupts off at most %.1f us, longest handler %.1f us"
                       % (b["irqoff_max_ns"] / 1000, b["irq_max_ns"] / 1000)))

    faults = r.get("faults", [])
    checks.append(("no faults or stray interrupts", not faults,
                   "; ".join(faults) if faults else "clean log"))
    return checks


def run_once(args, index, workdir):
    vars_copy = os.path.join(workdir, "vars-%d.fd" % index)
    shutil.copyfile(args.ovmf_vars, vars_copy)
    serial_port, monitor_port = free_port(), free_port()

    cmd = [args.qemu, "-accel", args.accel] + (["-icount", args.icount] if args.icount else []) + ["-machine", args.machine, "-m", "512M", "-cpu", "qemu64", "-net", "none",
           "-drive", "if=pflash,format=raw,readonly=on,file=" + args.ovmf_code,
           "-drive", "if=pflash,format=raw,file=" + vars_copy,
           "-drive", "format=raw,file=fat:rw:" + args.esp,
           "-display", "none",
           "-serial", "tcp:127.0.0.1:%d,server=on,wait=on" % serial_port,
           "-monitor", "tcp:127.0.0.1:%d,server=on,wait=off" % monitor_port]

    r = {"index": index}
    t0 = time.monotonic()
    # A writable virtual FAT needs a temporary overlay file, and QEMU puts it
    # in TEMP. Point that at our own directory: on Windows, a TEMP inherited
    # through the MSYS2 runtime can arrive empty, and QEMU then tries C:\.
    env = dict(os.environ, TEMP=workdir, TMP=workdir, TMPDIR=workdir)
    qemu = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, env=env)
    serial = monitor = None
    try:
        serial = Serial(connect(serial_port, t0 + 15))
        monitor = Monitor(connect(monitor_port, t0 + 15))

        # The kernel runs its self-tests before the shell starts: about two
        # seconds of ticks and tasks, which under -icount take longer than that.
        serial.wait_prompt(120)
        r["boot_s"] = time.monotonic() - t0

        boot = serial.text()
        # "[time]  median of 5 runs against the HPET, spread A and B ppm":
        # A is the LAPIC timer's, B the TSC's.
        m = re.search(r"median of \d+ runs against the \w+, spread (\d+) and (\d+) ppm", boot)
        r["lapic_ppm"] = int(m.group(1)) if m else None
        r["tsc_ppm"] = int(m.group(2)) if m else None
        m = re.search(r"Local APIC timer \d+ Hz, TSC (\d+) Hz", boot)
        r["tsc_khz"] = int(m.group(1)) // 1000 if m else None
        m = re.search(r"self-tests took (\d+) ms", boot)
        r["tests_ms"] = int(m.group(1)) if m else 0
        m = re.search(r"kernel entered (\d+) ms after power-on", boot)
        r["entry_ms"] = int(m.group(1)) if m else None
        m = re.search(r"\[shell\] ready (\d+) ms after power-on", boot)
        r["ready_ms"] = int(m.group(1)) if m else None

        r["clock"] = serial.command("clock")

        # The keyboard path, under load: three tasks that never yield are
        # started, then a command is typed on the emulated PS/2 keyboard and
        # its answer read back from COM1. If preemption did not work, the
        # shell would never get the CPU to answer.
        serial.command("spin 3")
        start = len(serial.raw)
        monitor.type("echo kbd-ok-%d\n" % index)
        try:
            r["keyboard"] = ("kbd-ok-%d" % index) in serial.collect(start, 15)
        except TimeoutError:
            r["keyboard"] = False
        serial.command("kill spin")

        out = serial.command("bench %d" % args.bench, timeout=args.bench + 60)
        r["bench_out"] = out
        m = re.search(r"bench-result (.*)", out)
        r["bench"] = parse_kv(m.group(1)) if m else {}

        r["ps"] = serial.command("ps")

        if args.screenshot and index == args.runs:
            ppm = os.path.join(workdir, "screen.ppm")
            monitor.cmd("screendump " + ppm.replace("\\", "/"))
            time.sleep(0.5)
            ppm_to_png(ppm, args.screenshot)
            r["screenshot"] = args.screenshot
    except (TimeoutError, ConnectionError, OSError) as e:
        r["error"] = "%s: %s" % (type(e).__name__, e)
    finally:
        log = serial.text() if serial else ""
        r["log"] = log
        faults = []
        for pattern in ("CPU EXCEPTION", "FATAL", "UNEXPECTED INTERRUPT", "unexpected interrupt"):
            if pattern in log:
                faults.append(pattern)
        if "error" in r:
            faults.append(r["error"])
        r["faults"] = faults
        if monitor:
            monitor.quit()
        try:
            qemu.wait(timeout=10)
        except subprocess.TimeoutExpired:
            qemu.kill()
            qemu.wait()
        err = qemu.stderr.read().decode(errors="replace").strip()
        if err and "error" in r:
            r["faults"].append("qemu: " + err.splitlines()[-1])
    return r


def main():
    sys.stdout.reconfigure(errors="replace")
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--qemu", default="qemu-system-x86_64")
    ap.add_argument("--ovmf-code", required=True)
    ap.add_argument("--ovmf-vars", required=True)
    ap.add_argument("--esp", required=True, help="directory to present as the FAT ESP")
    ap.add_argument("--machine", default="q35")
    ap.add_argument("--accel", default="tcg", help="tcg, or whpx/kvm/hvf for hardware timing")
    ap.add_argument("--icount", help="QEMU -icount option string, for deterministic virtual time")
    ap.add_argument("--runs", type=int, default=10)
    ap.add_argument("--bench", type=int, default=10, help="seconds of bench per run")
    ap.add_argument("--logdir", default="build")
    ap.add_argument("--screenshot", help="save a PNG of the last run's screen here")
    args = ap.parse_args()

    os.makedirs(args.logdir, exist_ok=True)
    workdir = tempfile.mkdtemp(prefix="nyrf-check-")
    passed = 0
    rows = []
    try:
        for i in range(1, args.runs + 1):
            r = run_once(args, i, workdir)
            with open(os.path.join(args.logdir, "check-%d.log" % i), "w", encoding="utf-8", newline="\n") as f:
                f.write(r["log"])
            checks = judge(r, args)
            ok = all(c[1] is not False for c in checks)
            passed += ok
            print("run %d: %s" % (i, "PASS" if ok else "FAIL"))
            for name, good, detail in checks:
                mark = {True: "ok", False: "FAIL", None: "info"}[good]
                print("    %-4s %-34s %s" % (mark, name, detail))
            rows.append(r)
            sys.stdout.flush()
    finally:
        shutil.rmtree(workdir, ignore_errors=True)

    # Across all runs: the ranges that go into the README's results table.
    benches = [r["bench"] for r in rows if r.get("bench")]
    if benches:
        def rng(key, scale=1.0, fmt="%.1f"):
            vals = [b[key] / scale for b in benches]
            lo, hi = fmt % min(vals), fmt % max(vals)
            return lo if lo == hi else "%s to %s" % (lo, hi)
        print("\nacross %d runs:" % len(benches))
        boots = [r["ready_ms"] - r["entry_ms"] - r.get("tests_ms", 0) for r in rows
                 if r.get("ready_ms") is not None and r.get("entry_ms") is not None]
        if boots:
            print("    kernel boot (TSC)     %d-%d ms, entry to prompt" % (min(boots), max(boots)))
        print("    host wall clock       %s s, QEMU start to prompt" % ("%.2f-%.2f" % (
            min(r["boot_s"] for r in rows if r.get("boot_s")),
            max(r["boot_s"] for r in rows if r.get("boot_s")))))
        print("    TSC                   %s MHz" % ("%.1f-%.1f" % (
            min(r["tsc_khz"] for r in rows if r.get("tsc_khz")) / 1000,
            max(r["tsc_khz"] for r in rows if r.get("tsc_khz")) / 1000)))
        print("    calibration spread    TSC %s ppm, LAPIC %s ppm" % (
            "%d-%d" % (min(r["tsc_ppm"] for r in rows), max(r["tsc_ppm"] for r in rows)),
            "%d-%d" % (min(r["lapic_ppm"] for r in rows), max(r["lapic_ppm"] for r in rows))))
        print("    tick error p99 / max  %s / %s us" % (rng("tick_p99_ns", 1000), rng("tick_max_ns", 1000)))
        print("    timer isr p99 / max   %s / %s us" % (rng("isr_p99_ns", 1000), rng("isr_max_ns", 1000)))
        print("    rt latency p99 / max  %s / %s us" % (rng("rt_p99_ns", 1000), rng("rt_max_ns", 1000)))
        print("    rt period p99 / max   %s / %s us" % (rng("period_p99_ns", 1000), rng("period_max_ns", 1000)))
        print("    missed ticks          %s" % rng("missed", 1, "%d"))
        print("    TSC vs HPET           %s ppm" % rng("tsc_ppm", 1, "%+d"))
        print("    ticks vs HPET         %s ppm" % rng("tick_ppm", 1, "%+d"))
        print("    interrupts off max    %s us" % rng("irqoff_max_ns", 1000))
        print("    longest handler       %s us" % rng("irq_max_ns", 1000))
        print("    spinner share         %s %%" % ("%.1f-%.1f" % (
            min(b["share_min"] for b in benches) / 10, max(b["share_max"] for b in benches) / 10)))
    if not args.icount:
        print("\ntiming checks reported as info: without -icount the host's own scheduling\n"
              "is part of every measurement (see README.md)")
    print("\n%d/%d passed" % (passed, args.runs))
    return 0 if passed == args.runs else 1


if __name__ == "__main__":
    sys.exit(main())
