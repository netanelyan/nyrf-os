#!/usr/bin/env python3
"""The Wi-Fi station, end to end: make check-wifi.

Boots nyrf in QEMU with the simulated radio and access points of
tools/wifi_ap_sim.py (through tools/drive.py's Session, --wifi-sim) and a
blank home disk, and drives the shell as a person would - while the
access points do what real ones do to a station: send it away, renew
their group key, go silent. Each check is judged from the shell's output,
the kernel's log and what the access points saw:

    the kernel's crypto self-test held (every test vector)
    a scan hears all four networks, with their security, channel and band,
        and one while joined leaves the network working
    WPA3 is listed but refused, saying why
    a wrong passphrase is refused as "the password was not accepted",
        after the access point saw a bad MIC and gave up (reason 15)
    the right one joins: four-way handshake, DHCP, an address
    ping, DNS, and a 19 KiB page over TCP, all in CCMP
    ~/.config/wifi keeps the PSK, never the passphrase
    a group rekey, and a broadcast ARP under the new group key answered
    sent away (deauthenticated): joined again by itself
    silent for 6 s (beacon loss): lost, then joined again when it is back
    leave, an open network, off and on (rejoining by itself)
    a reboot: the remembered network joined by itself at boot
    with a wired card too, the stack uses the cable, not the radio

    python tools/wifitest.py [--accel whpx|kvm] [--internet] [--keep] [-v]

Exits 0 when every check passed. Only the standard library is used.
"""

import argparse
import os
import re
import shutil
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import drive  # noqa: E402

PASS = "correct horse battery"
PSK = "e82cca57f891ab388b6c5cdb6d7f2220b8291b39bb91064a5581672d8d5fd4a7"  # PBKDF2(PASS, "nyrf-home")


class Test:
    def __init__(self, args):
        self.args = args
        self.results = []
        self.s = None

    def check(self, ok, what, detail=""):
        self.results.append((bool(ok), what))
        print("  %s  %s%s" % ("ok  " if ok else "FAIL", what, "" if ok or not detail else "\n        " + detail))
        sys.stdout.flush()
        return ok

    def boot(self, home, net=False):
        argv = ["--wifi-sim", "--home", home, "--accel", self.args.accel, "--out", self.args.out,
                "--boot-timeout", "120", "--cmd-timeout", "60"]
        if net:
            argv.append("--net")
        if self.args.internet:
            argv.append("--wifi-internet")
        for opt in ("qemu", "esp", "ovmf_code", "ovmf_vars"):
            if getattr(self.args, opt):
                argv += ["--" + opt.replace("_", "-"), getattr(self.args, opt)]
        a = drive.parser().parse_args(argv)
        a.sim_quiet = True
        self.s = drive.Session(a)
        t0 = time.monotonic()
        self.s.start()
        return time.monotonic() - t0

    def sh(self, line, timeout=60):
        out = self.s.serial.command(line, timeout=timeout)
        if self.args.verbose:
            print("    $ " + line + "\n      " + out.strip().replace("\n", "\n      "))
        return out

    def log(self):
        return self.s.serial.text()

    def wait_log(self, needle, timeout, since=0):
        """The log's index of needle after since, waiting: or -1."""
        until = time.monotonic() + timeout
        while time.monotonic() < until:
            i = self.log().find(needle, since)
            if i >= 0:
                return i
            try:
                self.s.serial._pump(0.3)
            except Exception:
                time.sleep(0.3)
        return -1

    def until_joined(self, timeout):
        until = time.monotonic() + timeout
        out = ""
        while time.monotonic() < until:
            out = self.sh("wifi")
            if "joined to" in out and "address" in out:
                return out
            time.sleep(1)
        return out

    def stop(self):
        if self.s is not None:
            self.s.stop()
            self.s = None

    # -- the session ---------------------------------------------------------------------

    def run(self):
        work = tempfile.mkdtemp(prefix="nyrf-wifitest-")
        home = os.path.join(work, "home.img")
        with open(home, "wb") as f:
            f.truncate(128 << 20)  # blank: the kernel formats it
        try:
            self.first_boot(home)
            self.second_boot(home)
            self.wired(home)
        finally:
            self.stop()
            if not self.args.keep:
                shutil.rmtree(work, ignore_errors=True)
        failed = [w for ok, w in self.results if not ok]
        print("wifi: %d of %d checks passed%s" % (len(self.results) - len(failed), len(self.results),
                                                  "" if not failed else "; FAILED: " + "; ".join(failed)))
        return 0 if not failed else 1

    def first_boot(self, home):
        print("boot 1: a blank home, the radio and four access points")
        self.boot(home)
        sim = self.s.sim
        self.check(self.wait_log("crypto self-test: SHA-1, HMAC, AES, the PSK, the PRF, key wrap, CCM and CCMP: "
                                 "every test vector held", 20) >= 0,
                   "the kernel's crypto self-test: every test vector held")
        out = self.sh("wifi")
        self.check("Simulated radio (hwsim)" in out and " on" in out, "wifi: the simulated radio, on", out)

        out = self.sh("wifi scan")
        rows = {n: re.search(r"%s\s+(\S+)\s+channel (\d+), ([\d.]+) GHz" % re.escape(n), out)
                for n in ("nyrf-home", "nyrf-open", "nyrf-wpa3", "Cafe Lumen")}
        want = {"nyrf-home": ("WPA2", "36", "5"), "nyrf-open": ("open", "6", "2.4"),
                "nyrf-wpa3": ("WPA3", "1", "2.4"), "Cafe Lumen": ("WPA2", "11", "2.4")}
        self.check(all(rows[n] and rows[n].groups() == want[n] for n in want),
                   "scan: four networks, their security, channel and band (5 GHz by beacon, 2.4 by probe)", out)
        self.check(out.find("nyrf-home") < out.find("nyrf-open") < out.find("nyrf-wpa3") < out.find("Cafe Lumen"),
                   "scan: strongest first", out)
        self.check("WPA3 (SAE) is not supported yet" in out, "scan: WPA3 listed, and said to be unsupported", out)

        out = self.sh("wifi join nyrf-wpa3 'some passphrase'")
        self.check("could not join nyrf-wpa3" in out and "WPA3 (SAE) is not supported yet" in out,
                   "join WPA3: refused, saying why", out)

        mark = sim.mark()
        out = self.sh("wifi join nyrf-home 'not the passphrase'")
        self.check("could not join nyrf-home: the password was not accepted" in out,
                   "a wrong passphrase: \"the password was not accepted\"", out)
        self.check(sim.wait_event("message 2's MIC is wrong", 1, mark) >= 0 and
                   sim.wait_event("reason 15", 1, mark) >= 0,
                   "  ...the access point saw message 2's MIC wrong, and gave up with reason 15")

        mark = sim.mark()
        out = self.sh("wifi join nyrf-home '%s'" % PASS)
        self.check("joined nyrf-home" in out and "WPA2, channel 36, 5 GHz" in out,
                   "the right passphrase: joined nyrf-home (WPA2, 5 GHz)", out)
        self.check("address  192.168.77.100" in out, "DHCP: 192.168.77.100 from the access point's LAN", out)
        self.check(sim.wait_event("four-way handshake done", 1, mark) >= 0 and
                   sim.wait_event("DHCP ack", 1, mark) >= 0,
                   "  ...the access point: four-way handshake done, DHCP acknowledged")
        out = self.sh("netinfo")
        self.check(re.search(r"wifi\s+Simulated radio \(hwsim\).*link up\s+in use", out) is not None,
                   "netinfo: the wifi card, link up, in use", out)

        out = self.sh("ping -c 3 192.168.77.1")
        self.check("3 sent, 3 received" in out, "ping the gateway: 3 of 3, in CCMP both ways", out)
        out = self.sh("host ap.nyrf")
        self.check("192.168.77.1" in out, "DNS through the access point: ap.nyrf is 192.168.77.1", out)
        out = self.sh("curl -o /tmp/big http://192.168.77.1/big")
        out += self.sh("wc /tmp/big")
        self.check("401 lines" in out and "19676 characters" in out,
                   "HTTP over TCP: a 19 KiB page, every byte, across a dozen frames", out)

        out = self.sh("wifi scan") + self.sh("ping -c 2 192.168.77.1")
        self.check("Cafe Lumen" in out and "2 sent, 2 received" in out,
                   "a scan while joined: every channel, and the network still there after", out)

        if self.args.internet:
            out = self.sh("curl -i https://example.com/")
            self.check("200 https://example.com/" in out and "TLS, verified" in out,
                       "the internet through the access point: TLS 1.3 to example.com, verified", out)

        out = self.sh("cat ~/.config/wifi")
        self.check(("wpa2 %s nyrf-home" % PSK) in out and PASS not in out,
                   "~/.config/wifi keeps the PSK (PBKDF2 of the passphrase), not the passphrase", out)

        # A group rekey, then a broadcast ARP under the new key, answered.
        mark = sim.mark()
        at = len(self.log())
        sim.rekey()
        ok = sim.wait_event("group key handshake done: group key 2 in use", 10, mark) >= 0
        self.check(ok and self.wait_log("group key 2 renewed", 5, at) >= 0,
                   "group rekey: the new key in, both sides")
        mark = sim.mark()
        sim.arp_probe()
        self.check(sim.wait_event("ARP reply from 192.168.77.100", 5, mark) >= 0,
                   "  ...a broadcast under the new group key decrypted, and answered")

        # Sent away: back by itself.
        mark = sim.mark()
        at = len(self.log())
        sim.deauth(reason=1)
        self.check(self.wait_log("sent away (reason 1", 5, at) >= 0, "deauthenticated by the access point: seen")
        self.check(sim.wait_event("four-way handshake done", 20, mark) >= 0 and
                   self.wait_log("[net]   DHCP: 192.168.77.100", 20, at) >= 0,
                   "  ...and joined again by itself: handshake, DHCP")
        out = self.sh("ping -c 2 192.168.77.1")
        self.check("2 sent, 2 received" in out, "  ...and the network works again: ping", out)

        # Silent for 6 s: beacon loss, then back when it is.
        mark = sim.mark()
        at = len(self.log())
        sim.silence("nyrf-home", 6)
        self.check(self.wait_log("not heard for 3.5 s", 10, at) >= 0, "beacon loss: lost after 3.5 s unheard")
        self.check(sim.wait_event("four-way handshake done", 40, mark) >= 0 and
                   self.wait_log("[net]   DHCP: 192.168.77.100", 30, at) >= 0,
                   "  ...joined again once it is back")
        out = self.sh("ping -c 2 192.168.77.1")
        self.check("2 sent, 2 received" in out, "  ...ping again", out)

        mark = sim.mark()
        out = self.sh("wifi leave") + self.sh("wifi")
        self.check("not joined" in out and sim.wait_event("left (deauth, reason 3)", 3, mark) >= 0,
                   "wifi leave: not joined; the access point told", out)

        out = self.sh("wifi join nyrf-open")
        self.check("joined nyrf-open" in out and "address  10.77.0.100" in out, "an open network: joined, DHCP", out)
        out = self.sh("ping -c 2 10.77.0.1")
        self.check("2 sent, 2 received" in out, "  ...ping, in the clear", out)

        mark = sim.mark()
        out = self.sh("wifi off") + self.sh("wifi")
        self.check("off" in out and sim.wait_event("radio off", 3, mark) >= 0, "wifi off: the radio off", out)
        mark = sim.mark()
        self.sh("wifi on")
        out = self.until_joined(30)
        self.check("joined to nyrf-home" in out, "wifi on: the strongest remembered network joined by itself", out)

        out = self.sh("wifi forget nyrf-open") + self.sh("wifi known")
        self.check("nyrf-open" not in out.split("forgot")[-1].split("\n", 1)[-1] and "nyrf-home" in out,
                   "wifi forget: nyrf-open no longer remembered", out)
        self.sh("sync")
        self.stop()

    def second_boot(self, home):
        print("boot 2: the same home disk")
        self.boot(home)
        idx = self.wait_log("is remembered and in range: joining", 30)
        self.check(idx >= 0, "at boot, the remembered network is joined by itself")
        out = self.until_joined(30)
        self.check("joined to nyrf-home" in out and "192.168.77.100" in out, "  ...joined, with its address", out)
        out = self.sh("ping -c 2 192.168.77.1")
        self.check("2 sent, 2 received" in out, "  ...ping", out)
        self.stop()

    def wired(self, home):
        print("boot 3: an e1000 on QEMU's network as well")
        self.boot(home, net=True)
        out = self.until_joined(40)
        out += self.sh("netinfo")
        self.check(re.search(r"e1000.*link up.*in use", out) is not None and
                   re.search(r"wifi\s.*link up(?!.*in use)", out) is not None,
                   "with a cable and Wi-Fi both up, the stack uses the cable", out)
        self.stop()


def main():
    sys.stdout.reconfigure(errors="replace")
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--accel", default="whpx", help="whpx (default) or kvm: the guest keeps the host's time")
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--esp", default=None, help="the boot volume's directory (build/esp)")
    ap.add_argument("--ovmf-code", default=None)
    ap.add_argument("--ovmf-vars", default=None)
    ap.add_argument("--out", default=os.path.join(drive.PROJECT, "build", "wifitest"))
    ap.add_argument("--keep", action="store_true", help="keep the home disk")
    ap.add_argument("--internet", action="store_true",
                    help="the access points carry TCP and DNS to the host's network; one more check: HTTPS")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()
    return Test(args).run()


if __name__ == "__main__":
    sys.exit(main())
