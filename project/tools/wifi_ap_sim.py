#!/usr/bin/env python3
"""Access points for nyrf's Wi-Fi station, simulated - and a small LAN behind them.

QEMU has no Wi-Fi device. So the tests give the guest an RTL8139 whose
"network" is a TCP connection to this program (-netdev stream), and
kernel/net/wifi/hwsim.c drives that card as a radio: every message is one
Ethernet frame of type 0x88B5 whose payload starts 'W' and a type -

    1 FRAME   band, channel, signal (dBm), 0, length (2), an 802.11 frame
    2 TUNE    band, channel             3 BSSID   bssid, AID
    4 POWER   on                        5 HELLO / 6 WELCOME

The air is modelled as far as the station can tell: an access point is
heard only while the radio is tuned to its channel, and hears only what is
sent there. Four networks:

    nyrf-home   WPA2-Personal, CCMP, passphrase "correct horse battery",
                5 GHz channel 36 (beacons only: nyrf listens there)
    nyrf-open   open, 2.4 GHz channel 6
    nyrf-wpa3   WPA3-Personal (SAE only, management frames protected),
                2.4 GHz channel 1: to be listed, and not joined
    Cafe Lumen  WPA2, channel 11, weak, a passphrase nobody here knows

Each does what an access point does for a station: beacons every 102.4 ms,
probe responses, Open System authentication, association, and for WPA2
the four-way handshake as the authenticator (message 1 sent again each
second, three times, then a deauthentication, reason 15 - which is how a
wrong passphrase looks from the station), CCMP both ways with replay
checks, and the group key handshake when asked to rekey. Behind nyrf-home
and nyrf-open is a LAN: a gateway that answers ARP and pings, a DHCP
server, a DNS server (ap.nyrf is the gateway), and an HTTP server on port
80 over a small TCP of its own. With --internet, other addresses' TCP
connections and names are carried to the host's own network, as a NAT
would.

The cryptography is written here a second time, independently of the
kernel's: hashlib for PBKDF2 and HMAC-SHA1, and AES in pure Python (only
encryption is needed: CCM and the key wrap). It checks itself against the
FIPS 197 and 802.11 CCMP test vectors before it starts.

    python tools/wifi_ap_sim.py [--port N] [--internet]

listens for QEMU on 127.0.0.1:N and reads commands on stdin: deauth,
rekey, quiet SECONDS, arp, status. tools/drive.py --wifi-sim and
tools/wifitest.py run it in a thread instead. Only the standard library
is used.
"""

import argparse
import hashlib
import hmac
import os
import queue
import random
import select
import socket
import struct
import sys
import threading
import time

# -- AES-128, encryption only ------------------------------------------------------------------


def _make_tables():
    sbox = [0] * 256
    p = q = 1
    sbox[0] = 0x63
    while True:
        p = (p ^ (p << 1) ^ (0x1B if p & 0x80 else 0)) & 0xFF
        q ^= q << 1
        q ^= q << 2
        q ^= q << 4
        q &= 0xFF
        if q & 0x80:
            q ^= 0x09
        x = q ^ ((q << 1 | q >> 7) & 0xFF) ^ ((q << 2 | q >> 6) & 0xFF) ^ ((q << 3 | q >> 5) & 0xFF) ^ \
            ((q << 4 | q >> 4) & 0xFF)
        sbox[p] = x ^ 0x63
        if p == 1:
            break
    te = [[0] * 256 for _ in range(4)]
    for i in range(256):
        s = sbox[i]
        s2 = ((s << 1) ^ (0x1B if s & 0x80 else 0)) & 0xFF
        w = s2 << 24 | s << 16 | s << 8 | (s2 ^ s)
        for k in range(4):
            te[k][i] = w
            w = (w >> 8 | w << 24) & 0xFFFFFFFF
    return sbox, te


SBOX, TE = _make_tables()


class AES128:
    def __init__(self, key):
        rk = list(struct.unpack(">4I", key))
        rcon = 1
        for i in range(4, 44):
            t = rk[i - 1]
            if i % 4 == 0:
                t = (SBOX[t >> 16 & 255] << 24 | SBOX[t >> 8 & 255] << 16 | SBOX[t & 255] << 8 | SBOX[t >> 24]) ^ \
                    (rcon << 24)
                rcon = ((rcon << 1) ^ (0x1B if rcon & 0x80 else 0)) & 0xFF
            rk.append(rk[i - 4] ^ t)
        self.rk = rk

    def encrypt(self, block):
        rk, t0, t1, t2, t3 = self.rk, TE[0], TE[1], TE[2], TE[3]
        s0, s1, s2, s3 = struct.unpack(">4I", block)
        s0 ^= rk[0]
        s1 ^= rk[1]
        s2 ^= rk[2]
        s3 ^= rk[3]
        for r in range(1, 10):
            k = 4 * r
            s0, s1, s2, s3 = (
                t0[s0 >> 24] ^ t1[s1 >> 16 & 255] ^ t2[s2 >> 8 & 255] ^ t3[s3 & 255] ^ rk[k],
                t0[s1 >> 24] ^ t1[s2 >> 16 & 255] ^ t2[s3 >> 8 & 255] ^ t3[s0 & 255] ^ rk[k + 1],
                t0[s2 >> 24] ^ t1[s3 >> 16 & 255] ^ t2[s0 >> 8 & 255] ^ t3[s1 & 255] ^ rk[k + 2],
                t0[s3 >> 24] ^ t1[s0 >> 16 & 255] ^ t2[s1 >> 8 & 255] ^ t3[s2 & 255] ^ rk[k + 3])
        S = SBOX
        out = []
        for a, b, c, d, k in ((s0, s1, s2, s3, 40), (s1, s2, s3, s0, 41), (s2, s3, s0, s1, 42), (s3, s0, s1, s2, 43)):
            out.append((S[a >> 24] << 24 | S[b >> 16 & 255] << 16 | S[c >> 8 & 255] << 8 | S[d & 255]) ^ rk[k])
        return struct.pack(">4I", *out)


def xor(a, b):
    n = min(len(a), len(b))
    return (int.from_bytes(a[:n], "big") ^ int.from_bytes(b[:n], "big")).to_bytes(n, "big")


# -- WPA2's cryptography ------------------------------------------------------------------------


def psk(passphrase, ssid):
    return hashlib.pbkdf2_hmac("sha1", passphrase.encode(), ssid.encode(), 4096, 32)


def prf(key, label, data, n):
    out = b""
    i = 0
    while len(out) < n:
        out += hmac.new(key, label + b"\x00" + data + bytes([i]), hashlib.sha1).digest()
        i += 1
    return out[:n]


def ptk(pmk, aa, spa, anonce, snonce):
    return prf(pmk, b"Pairwise key expansion", min(aa, spa) + max(aa, spa) + min(anonce, snonce) +
               max(anonce, snonce), 48)


def mic(kck, frame):
    return hmac.new(kck, frame, hashlib.sha1).digest()[:16]


def aes_wrap(kek, data):
    aes = AES128(kek)
    n = len(data) // 8
    a = b"\xA6" * 8
    r = [data[8 * i:8 * i + 8] for i in range(n)]
    for j in range(6):
        for i in range(n):
            b = aes.encrypt(a + r[i])
            a = xor(b[:8], struct.pack(">Q", n * j + i + 1))
            r[i] = b[8:]
    return a + b"".join(r)


def ccm_seal(aes, nonce, aad, msg):
    """AES-CCM with an 8-byte tag, as CCMP: the ciphertext and the tag."""
    x = aes.encrypt(bytes([(0x40 if aad else 0) | 3 << 3 | 1]) + nonce + struct.pack(">H", len(msg)))
    if aad:
        a = struct.pack(">H", len(aad)) + aad
        a += bytes(-len(a) % 16)
        for i in range(0, len(a), 16):
            x = aes.encrypt(xor(x, a[i:i + 16]))
    m = msg + bytes(-len(msg) % 16)
    for i in range(0, len(m), 16):
        x = aes.encrypt(xor(x, m[i:i + 16]))
    tag = xor(x[:8], aes.encrypt(b"\x01" + nonce + b"\x00\x00")[:8])
    out = bytearray()
    for i in range(0, len(msg), 16):
        out += xor(msg[i:i + 16], aes.encrypt(b"\x01" + nonce + struct.pack(">H", i // 16 + 1)))
    return bytes(out), tag


def ccm_open(aes, nonce, aad, ct, tag):
    plain = bytearray()
    for i in range(0, len(ct), 16):
        plain += xor(ct[i:i + 16], aes.encrypt(b"\x01" + nonce + struct.pack(">H", i // 16 + 1)))
    _, want = ccm_seal(aes, nonce, aad, bytes(plain))
    return bytes(plain) if hmac.compare_digest(want, tag) else None


def header_len(f):
    n = 24
    if (f[0] >> 2) & 3 == 2:
        if f[1] & 3 == 3:
            n += 6
        if f[0] & 0x80:
            n += 2 + (4 if f[1] & 0x80 else 0)
    return n


def ccmp_aad(h):
    data = (h[0] >> 2) & 3 == 2
    qos = data and h[0] & 0x80
    a4 = data and h[1] & 3 == 3
    fc0 = h[0] & 0x8F if data else h[0]
    fc1 = (h[1] & ~0x38 & 0xFF) | 0x40
    if qos:
        fc1 &= 0x7F
    aad = bytes([fc0, fc1]) + h[4:22] + bytes([h[22] & 0x0F, 0])
    tid = 0
    if a4:
        aad += h[24:30]
    if qos:
        tid = h[30 if a4 else 24] & 0x0F
        aad += bytes([tid, 0])
    return aad, tid


def ccmp_seal(aes, pn, keyid, frame):
    hl = header_len(frame)
    h = bytearray(frame[:hl])
    h[1] |= 0x40
    aad, tid = ccmp_aad(h)
    nonce = bytes([tid]) + bytes(h[10:16]) + pn.to_bytes(6, "big")
    ccmp = bytes([pn & 255, pn >> 8 & 255, 0, 0x20 | keyid << 6]) + (pn >> 16).to_bytes(4, "little")
    ct, tag = ccm_seal(aes, nonce, aad, bytes(frame[hl:]))
    return bytes(h) + ccmp + ct + tag


def ccmp_open(aes, frame):
    """The frame decrypted (Protected bit clear), its PN and key index; or None."""
    hl = header_len(frame)
    if len(frame) < hl + 16 or not frame[hl + 3] & 0x20:
        return None
    c = frame[hl:hl + 8]
    pn = c[0] | c[1] << 8 | int.from_bytes(c[4:8], "little") << 16
    aad, tid = ccmp_aad(frame)
    nonce = bytes([tid]) + bytes(frame[10:16]) + pn.to_bytes(6, "big")
    plain = ccm_open(aes, nonce, aad, bytes(frame[hl + 8:-8]), bytes(frame[-8:]))
    if plain is None:
        return None
    h = bytearray(frame[:hl])
    h[1] &= 0xBF
    return bytes(h) + plain, pn, c[3] >> 6, tid


def self_test():
    """FIPS 197 C.1, RFC 3394 4.1 and 802.11's CCMP vector: or SystemExit."""
    k = bytes(range(16))
    assert AES128(k).encrypt(bytes.fromhex("00112233445566778899aabbccddeeff")).hex() == \
        "69c4e0d86a7b0430d8cdb78070b4c55a", "AES-128 (FIPS 197)"
    assert aes_wrap(k, bytes.fromhex("00112233445566778899aabbccddeeff")).hex() == \
        "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5", "key wrap (RFC 3394)"
    frame = bytes.fromhex("0848c32c0fd2e128a57c5030f1844408abaea5b8fcba8033"
                          "f8ba1a55d02f85ae967bb62fb6cda8eb7e78a050")
    sealed = ccmp_seal(AES128(bytes.fromhex("c97c1f67ce371185514a8a19f2bdd52f")), 0xB5039776E70C, 0, frame)
    assert sealed.hex() == ("0848c32c0fd2e128a57c5030f1844408abaea5b8fcba80330ce7002076970" +
                            "3b5f3d0a2fe9a3dbf2342a643e43246e80c3c04d0197845ce0b16f97623"), "CCMP (802.11)"
    assert psk("password", "IEEE").hex() == "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e"


# -- 802.11 frames ------------------------------------------------------------------------------

BROADCAST = b"\xff" * 6
RATES_2G = bytes([0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24])
EXT_2G = bytes([0x30, 0x48, 0x60, 0x6C])
RATES_5G = bytes([0x8C, 0x12, 0x98, 0x24, 0xB0, 0x48, 0x60, 0x6C])
RSN_WPA2 = bytes.fromhex("30140100000fac040100000fac040100000fac020c00")
RSN_WPA3 = bytes.fromhex("301a0100000fac040100000fac040100000fac08c0000000000fac06")
STA_RSN = bytes.fromhex("30140100000fac040100000fac040100000fac020000")


def mac_bytes(s):
    return bytes(int(x, 16) for x in s.split(":"))


def mac_str(b):
    return ":".join("%02x" % x for x in b)


def ie(i, data):
    return bytes([i, len(data)]) + data


def elements(body):
    out = {}
    i = 0
    while i + 2 <= len(body) and i + 2 + body[i + 1] <= len(body):
        out.setdefault(body[i], body[i + 2:i + 2 + body[i + 1]])
        i += 2 + body[i + 1]
    return out


def ip_str(b):
    return ".".join(str(x) for x in b)


def checksum(data):
    if len(data) % 2:
        data += b"\x00"
    s = sum(struct.unpack(">%dH" % (len(data) // 2), data))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return ~s & 0xFFFF


# -- a TCP of its own: the server end of a connection --------------------------------------------


class Tcp:
    MSS = 1400

    def __init__(self, lan, cmac, cip, cport, sip, sport, client_isn, app):
        self.lan, self.cmac, self.cip, self.cport, self.sip, self.sport = lan, cmac, cip, cport, sip, sport
        self.iss = random.getrandbits(32)
        self.una = self.nxt = (self.iss + 1) & 0xFFFFFFFF
        self.rcv = (client_isn + 1) & 0xFFFFFFFF
        self.window = 4096
        self.out = bytearray()      # from una on: sent but not acknowledged, then not yet sent
        self.sent = 0               # how much of out has been sent
        self.fin_wanted = self.fin_sent = self.closed = self.peer_fin = False
        self.rto, self.rto_at = 0.5, None
        self.app = app
        self.established = False
        self.segment(0x12, self.iss, b"", struct.pack(">BBH", 2, 4, self.MSS))  # SYN, ACK
        self.rto_at = time.monotonic() + self.rto

    def segment(self, flags, seq, data=b"", opts=b""):
        off = (20 + len(opts)) // 4
        hdr = struct.pack(">HHIIBBHHH", self.sport, self.cport, seq & 0xFFFFFFFF, self.rcv, off << 4, flags,
                          65535, 0, 0) + opts
        pseudo = self.sip + self.cip + struct.pack(">BBH", 0, 6, len(hdr) + len(data))
        cs = checksum(pseudo + hdr + data)
        hdr = hdr[:16] + struct.pack(">H", cs) + hdr[18:]
        self.lan.send_ip(self.cmac, self.sip, self.cip, 6, hdr + data)

    def send(self, data):
        self.out += data
        self.pump()

    def close(self):
        self.fin_wanted = True
        self.pump()

    def pump(self):
        while self.sent < len(self.out) and self.sent < self.window:
            n = min(self.MSS, len(self.out) - self.sent, self.window - self.sent)
            self.segment(0x18, self.una + self.sent, bytes(self.out[self.sent:self.sent + n]))  # PSH, ACK
            self.sent += n
            self.rto_at = self.rto_at or time.monotonic() + self.rto
        if self.fin_wanted and not self.fin_sent and self.sent == len(self.out):
            self.segment(0x11, self.una + len(self.out))  # FIN, ACK
            self.fin_sent = True
            self.rto_at = self.rto_at or time.monotonic() + self.rto

    def timer(self, now):
        if self.rto_at is not None and now >= self.rto_at:
            # Go back to the first unacknowledged byte, and send again.
            self.sent = 0
            self.fin_sent = False
            self.rto = min(self.rto * 2, 8)
            self.rto_at = None
            if not self.established:
                self.segment(0x12, self.iss, b"", struct.pack(">BBH", 2, 4, self.MSS))
                self.rto_at = now + self.rto
            self.pump()

    def input(self, seq, ack, flags, window, data):
        if flags & 0x04:  # RST
            self.closed = True
            self.app.closed(self)
            return
        self.window = window
        if flags & 0x10:
            acked = (ack - self.una) & 0xFFFFFFFF
            total = len(self.out) + (1 if self.fin_sent else 0)
            if 0 < acked <= total + 1 or (acked == 0 and not self.established):
                if not self.established:
                    self.established = True
                    acked = 0 if ack == self.una else acked
                n = min(acked, len(self.out))
                del self.out[:n]
                self.sent = max(0, self.sent - n)
                self.una = (self.una + n) & 0xFFFFFFFF
                if self.fin_sent and acked > n:
                    self.closed = True
                self.rto, self.rto_at = 0.5, (None if not self.out and not (self.fin_sent and not self.closed)
                                              else time.monotonic() + 0.5)
        if data:
            if seq == self.rcv:
                self.rcv = (self.rcv + len(data)) & 0xFFFFFFFF
                self.segment(0x10, self.una + self.sent)
                self.app.data(self, data)
            else:
                self.segment(0x10, self.una + self.sent)  # out of order: say where we are
        if flags & 0x01 and (seq + len(data)) & 0xFFFFFFFF == self.rcv and not self.peer_fin:  # FIN
            self.rcv = (self.rcv + 1) & 0xFFFFFFFF
            self.peer_fin = True
            self.segment(0x10, self.una + self.sent + (1 if self.fin_sent else 0))
            self.app.eof(self)
        elif flags & 0x01 and self.peer_fin:
            self.segment(0x10, self.una + self.sent + (1 if self.fin_sent else 0))  # its FIN again: our ACK was lost
        self.pump()


class HttpApp:
    """The gateway's web server: a page saying where it was served from."""

    def __init__(self, lan):
        self.lan = lan
        self.buf = b""

    def data(self, conn, data):
        self.buf += data
        if b"\r\n\r\n" in self.buf:
            line = self.buf.split(b"\r\n", 1)[0].decode(errors="replace")
            self.lan.ap.sim.event("%s: HTTP %s" % (self.lan.ap.ssid, line))
            body = ("hello from the access point %s, over WPA2 and CCMP: %s\n" %
                    (self.lan.ap.ssid, line)).encode()
            if " /big" in line:
                body += b"".join(b"line %05d of a long answer, to cross many frames\n" % i for i in range(400))
            conn.send(b"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %d\r\n"
                      b"Connection: close\r\n\r\n" % len(body) + body)
            conn.close()

    def eof(self, conn):
        conn.close()

    def closed(self, conn):
        pass


class ProxyApp:
    """A connection to the host's own network: as a NAT carries one."""

    def __init__(self, sim, dst, port):
        self.sim, self.sock, self.conn = sim, None, None
        self.pending = b""
        threading.Thread(target=self.run, args=(dst, port), daemon=True).start()

    def run(self, dst, port):
        try:
            s = socket.create_connection((dst, port), timeout=10)
        except OSError:
            self.sim.later(lambda: self.conn and self.conn.segment(0x14, self.conn.una))
            return
        self.sock = s
        if self.pending:
            s.sendall(self.pending)
        while True:
            try:
                d = s.recv(16384)
            except OSError:
                d = b""
            if not d:
                self.sim.later(lambda: self.conn and self.conn.close())
                return
            self.sim.later(lambda d=d: self.conn and self.conn.send(d))

    def data(self, conn, data):
        self.conn = conn
        if self.sock is None:
            self.pending += data
        else:
            try:
                self.sock.sendall(data)
            except OSError:
                pass

    def eof(self, conn):
        self.conn = conn
        if self.sock is not None:
            try:
                self.sock.shutdown(socket.SHUT_WR)
            except OSError:
                pass

    def closed(self, conn):
        if self.sock is not None:
            self.sock.close()


# -- the LAN behind an access point ----------------------------------------------------------------


class Lan:
    def __init__(self, ap, prefix):
        self.ap = ap
        self.prefix = prefix
        self.gw = bytes(int(x) for x in (prefix + ".1").split("."))
        self.gw_mac = bytes([0x02, 0x77, 0, 0, 0, 1 + ap.index])
        self.leases = {}
        self.tcp = {}
        self.arp_seen = []

    def lease(self, mac):
        if mac not in self.leases:
            self.leases[mac] = bytes(int(x) for x in ("%s.%d" % (self.prefix, 100 + len(self.leases))).split("."))
        return self.leases[mac]

    def send_eth(self, dst, ethertype, payload):
        self.ap.to_station(dst, self.gw_mac, ethertype, payload)

    def send_ip(self, dst_mac, src, dst, proto, payload):
        hdr = struct.pack(">BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), random.getrandbits(16), 0x4000, 64, proto, 0,
                          src, dst)
        hdr = hdr[:10] + struct.pack(">H", checksum(hdr)) + hdr[12:]
        self.send_eth(dst_mac, 0x0800, hdr + payload)

    def input(self, src_mac, dst_mac, ethertype, p):
        if ethertype == 0x0806 and len(p) >= 28:
            op = struct.unpack(">H", p[6:8])[0]
            sha, spa, tpa = p[8:14], p[14:18], p[24:28]
            if op == 1 and tpa == self.gw:
                self.send_eth(sha, 0x0806, struct.pack(">HHBBH", 1, 0x0800, 6, 4, 2) + self.gw_mac + self.gw +
                              sha + spa)
            elif op == 2:
                self.arp_seen.append((time.monotonic(), spa, sha))
                self.ap.sim.event("%s: ARP reply from %s (%s)" % (self.ap.ssid, ip_str(spa), mac_str(sha)))
            return
        if ethertype != 0x0800 or len(p) < 20:
            return
        ihl = (p[0] & 15) * 4
        total = struct.unpack(">H", p[2:4])[0]
        proto, src, dst = p[9], p[12:16], p[16:20]
        body = p[ihl:total]
        if proto == 17 and len(body) >= 8:
            sport, dport = struct.unpack(">HH", body[:4])
            if dport == 67:
                self.dhcp(src_mac, body[8:])
            elif dport == 53:
                self.dns(src_mac, src, sport, dst, body[8:])
        elif proto == 1 and len(body) >= 8 and body[0] == 8 and dst == self.gw:
            reply = b"\x00\x00\x00\x00" + body[4:]
            reply = reply[:2] + struct.pack(">H", checksum(reply)) + reply[4:]
            self.ap.sim.event("%s: ping from %s, seq %d" % (self.ap.ssid, ip_str(src), struct.unpack(">H", body[6:8])[0]))
            self.send_ip(src_mac, self.gw, src, 1, reply)
        elif proto == 6 and len(body) >= 20:
            self.tcp_input(src_mac, src, dst, body)

    def dhcp(self, mac, b):
        if len(b) < 240 or b[0] != 1 or b[236:240] != b"\x63\x82\x53\x63":
            return
        opts = {}
        i = 240
        while i < len(b) and b[i] != 255:
            if b[i] == 0:
                i += 1
                continue
            opts[b[i]] = b[i + 2:i + 2 + b[i + 1]]
            i += 2 + b[i + 1]
        kind = opts.get(53, b"\x00")[0]
        if kind not in (1, 3):
            return
        chaddr = b[28:34]
        yiaddr = self.lease(chaddr)
        reply = 2 if kind == 1 else 5
        out = bytearray(240)
        out[0:4] = b"\x02\x01\x06\x00"
        out[4:8] = b[4:8]
        out[10:12] = b[10:12]
        out[16:20] = yiaddr
        out[20:24] = self.gw
        out[28:34] = chaddr
        out[236:240] = b"\x63\x82\x53\x63"
        out += bytes([53, 1, reply, 54, 4]) + self.gw + bytes([51, 4]) + struct.pack(">I", 3600)
        out += bytes([1, 4, 255, 255, 255, 0, 3, 4]) + self.gw + bytes([6, 4]) + self.gw + bytes([255])
        out += bytes(max(0, 300 - len(out)))
        udp = struct.pack(">HHHH", 67, 68, 8 + len(out), 0) + bytes(out)
        self.ap.sim.event("%s: DHCP %s %s to %s" % (self.ap.ssid, "offer" if reply == 2 else "ack",
                                                    ip_str(yiaddr), mac_str(chaddr)))
        self.send_ip(BROADCAST, self.gw, b"\xff\xff\xff\xff", 17, udp)

    def dns(self, mac, src, sport, dst, q):
        if len(q) < 12:
            return
        i = 12
        labels = []
        while i < len(q) and q[i] != 0:
            labels.append(q[i + 1:i + 1 + q[i]].decode(errors="replace"))
            i += 1 + q[i]
        name = ".".join(labels).lower()
        question = q[12:i + 5]
        addr = None
        if name in ("ap.nyrf", "gateway.nyrf", "router"):
            addr = self.gw
        elif self.ap.sim.internet:
            def resolve(name=name):
                try:
                    a = socket.inet_aton(socket.gethostbyname(name))
                except OSError:
                    a = None
                self.ap.sim.later(lambda: self.dns_answer(mac, src, sport, dst, q, question, a))
            threading.Thread(target=resolve, daemon=True).start()
            return
        self.dns_answer(mac, src, sport, dst, q, question, addr)

    def dns_answer(self, mac, src, sport, dst, q, question, addr):
        flags = 0x8180 if addr else 0x8183
        ans = struct.pack(">HHHHHH", struct.unpack(">H", q[:2])[0], flags, 1, 1 if addr else 0, 0, 0) + question
        if addr:
            ans += b"\xc0\x0c" + struct.pack(">HHIH", 1, 1, 60, 4) + addr
        udp = struct.pack(">HHHH", 53, sport, 8 + len(ans), 0) + ans
        self.send_ip(mac, dst, src, 17, udp)

    def tcp_input(self, mac, src, dst, seg):
        sport, dport, seq, ack, off, flags, window = struct.unpack(">HHIIBBH", seg[:16])
        data = seg[(off >> 4) * 4:]
        key = (src, sport, dst, dport)
        conn = self.tcp.get(key)
        if conn is None or (conn.closed and conn.peer_fin and flags & 0x02):
            if not flags & 0x02 or flags & 0x10:
                return
            if dst == self.gw and dport == 80:
                app = HttpApp(self)
            elif dst != self.gw and self.ap.sim.internet:
                app = ProxyApp(self.ap.sim, socket.inet_ntoa(dst), dport)
            else:
                # Refused: a RST, ACK.
                hdr = struct.pack(">HHIIBBHHH", dport, sport, 0, (seq + 1) & 0xFFFFFFFF, 5 << 4, 0x14, 0, 0, 0)
                cs = checksum(dst + src + struct.pack(">BBH", 0, 6, 20) + hdr)
                self.send_ip(mac, dst, src, 6, hdr[:16] + struct.pack(">H", cs) + hdr[18:])
                return
            conn = Tcp(self, mac, src, sport, dst, dport, seq, app)
            if isinstance(app, ProxyApp):
                app.conn = conn
            self.tcp[key] = conn
            return
        conn.input(seq, ack, flags, window, data)

    def timer(self, now):
        for k, c in list(self.tcp.items()):
            c.age = getattr(c, "age", now)
            if (c.closed and c.peer_fin and now - c.age > 2) or now - c.age > 300:
                del self.tcp[k]
            else:
                c.timer(now)


# -- an access point ---------------------------------------------------------------------------------


class Client:
    def __init__(self, mac):
        self.mac = mac
        self.state = "auth"     # auth, assoc, keys, done
        self.aid = 0
        self.replay = 0
        self.anonce = b""
        self.ptk = None
        self.tk = None
        self.tx_pn = 0
        self.rx_pn = {}
        self.last = None        # the message sent last, to send again
        self.tries = 0
        self.retry_at = None
        self.rsn = b""
        self.group_pending = None


class AccessPoint:
    def __init__(self, sim, index, ssid, security, band, channel, rssi, passphrase=None, lan=None):
        self.sim, self.index = sim, index
        self.ssid, self.security, self.band, self.channel, self.rssi = ssid, security, band, channel, rssi
        self.bssid = bytes([0x02, 0x4E, 0x59, 0x52, 0x46, 0x10 + index])
        self.pmk = psk(passphrase, ssid) if security == "wpa2" else None
        self.gtk_id = 1
        self.gtk = os.urandom(16)
        self.gtk_aes = AES128(self.gtk)
        self.gtk_pn = 0
        self.clients = {}
        self.seq = 0
        self.t0 = time.monotonic()
        self.next_beacon = time.monotonic() + random.random() * 0.1
        self.quiet_until = 0
        self.lan = Lan(self, lan) if lan else None
        self.capab = 0x0001 | (0x0010 if security != "open" else 0) | (0x0421 if band == 0 else 0)

    def rsn(self):
        return RSN_WPA2 if self.security == "wpa2" else RSN_WPA3 if self.security == "wpa3" else b""

    def header(self, fc, a1, a2, a3, flags=0):
        self.seq = (self.seq + 1) & 0xFFF
        return bytes([fc, flags]) + b"\x00\x00" + a1 + a2 + a3 + struct.pack("<H", self.seq << 4)

    def ies(self, beacon):
        e = ie(0, self.ssid.encode())
        if self.band == 0:
            e += ie(1, RATES_2G) + ie(3, bytes([self.channel]))
        else:
            e += ie(1, RATES_5G)
        if beacon:
            e += ie(5, b"\x00\x01\x00\x00")
        if self.band == 0:
            e += ie(42, b"\x00") + ie(50, EXT_2G)
        e += self.rsn()
        if self.band == 1:
            e += ie(61, bytes([self.channel]) + bytes(21))  # HT operation: the primary channel, no 3 on 5 GHz
        return e

    def air(self, frame):
        if time.monotonic() < self.quiet_until:
            return
        self.sim.air(self, frame)

    def beacon(self):
        ts = int((time.monotonic() - self.t0) * 1e6)
        self.air(self.header(0x80, BROADCAST, self.bssid, self.bssid) + struct.pack("<QHH", ts, 100, self.capab) +
                 self.ies(True))

    def mgmt(self, sub, to, body):
        self.air(self.header(sub, to, self.bssid, self.bssid) + body)

    def deauth(self, mac, reason):
        self.mgmt(0xC0, mac, struct.pack("<H", reason))
        self.clients.pop(mac, None)
        self.sim.event("%s: deauthenticated %s, reason %d" % (self.ssid, mac_str(mac), reason))

    # -- from the station

    def rx(self, f):
        if time.monotonic() < self.quiet_until or len(f) < 24:
            return
        fc, a1, a2, a3 = f[0], f[4:10], f[10:16], f[16:22]
        if (fc >> 2) & 3 == 0:
            body = f[24:]
            if fc == 0x40:
                ssid = elements(body).get(0, b"")
                if a1 in (BROADCAST, self.bssid) and ssid in (b"", self.ssid.encode()):
                    ts = int((time.monotonic() - self.t0) * 1e6)
                    self.mgmt(0x50, a2, struct.pack("<QHH", ts, 100, self.capab) + self.ies(False))
                return
            if a1 != self.bssid:
                return
            if fc == 0xB0 and len(body) >= 6:
                alg, n = struct.unpack("<HH", body[:4])
                if n != 1:
                    return
                status = 13 if self.security == "wpa3" or alg != 0 else 0
                if status == 0:
                    self.clients[a2] = Client(a2)
                    self.sim.event("%s: %s authenticated" % (self.ssid, mac_str(a2)))
                self.mgmt(0xB0, a2, struct.pack("<HHH", alg, 2, status))
            elif fc == 0x00 and len(body) >= 4:
                self.associate(a2, body)
            elif fc in (0xC0, 0xA0):
                if self.clients.pop(a2, None):
                    self.sim.event("%s: %s left (%s, reason %d)" % (self.ssid, mac_str(a2),
                                                                     "deauth" if fc == 0xC0 else "disassoc",
                                                                     struct.unpack("<H", body[:2])[0]))
            return
        if (fc >> 2) & 3 == 2 and f[1] & 3 == 1 and a1 == self.bssid:
            self.data(f, a2, a3)

    def associate(self, mac, body):
        c = self.clients.get(mac)
        if c is None:
            self.mgmt(0xC0, mac, struct.pack("<H", 6))  # not authenticated
            return
        e = elements(body[4:])
        status = 0
        if e.get(0, b"") != self.ssid.encode():
            status = 1
        elif self.security == "wpa2":
            rsn = 48 in e and ie(48, e[48]) or b""
            if rsn[8:14] != b"\x01\x00\x00\x0f\xac\x04" or rsn[14:20] != b"\x01\x00\x00\x0f\xac\x02":
                status = 43
            c.rsn = rsn
        c.aid = 1 + list(self.clients).index(mac)
        rates = ie(1, RATES_2G) + ie(50, EXT_2G) if self.band == 0 else ie(1, RATES_5G)
        self.mgmt(0x10, mac, struct.pack("<HHH", self.capab, status, c.aid | 0xC000) + rates)
        if status != 0:
            self.sim.event("%s: refused to associate %s, status %d" % (self.ssid, mac_str(mac), status))
            self.clients.pop(mac, None)
            return
        self.sim.event("%s: %s associated, AID %d" % (self.ssid, mac_str(mac), c.aid))
        if self.security == "wpa2":
            c.state = "keys"
            c.anonce = os.urandom(32)
            c.tries = 0
            self.sim.later(lambda: self.send_m1(c), 0.01)
        else:
            c.state = "done"

    # -- the four-way handshake, as the authenticator

    def eapol_key(self, c, info, key_len, nonce, rsc, data, kck):
        c.replay += 1
        body = struct.pack(">BHHQ", 2, info, key_len, c.replay) + nonce + bytes(16) + rsc + bytes(8) + bytes(16) + \
            struct.pack(">H", len(data)) + data
        frame = struct.pack(">BBH", 2, 3, len(body)) + body
        if kck is not None:
            frame = frame[:81] + mic(kck, frame) + frame[97:]
        return frame

    def send_m1(self, c):
        if self.clients.get(c.mac) is not c or c.state != "keys":
            return
        c.last = ("m1", None)
        c.tries += 1
        c.retry_at = time.monotonic() + 1.0
        self.to_station_eapol(c, self.eapol_key(c, 0x008A, 16, c.anonce, bytes(8), b"", None))
        self.sim.event("%s: four-way handshake, message 1 (try %d)" % (self.ssid, c.tries))

    def key_data(self, kek, kd):
        if len(kd) % 8 or len(kd) < 16:
            kd += b"\xdd" + bytes((-len(kd) - 1) % 8)
        return aes_wrap(kek, kd)

    def gtk_kde(self):
        return b"\xdd\x16\x00\x0f\xac\x01" + bytes([self.gtk_id, 0]) + self.gtk

    def send_m3(self, c):
        kd = self.key_data(c.ptk[16:32], self.rsn() + self.gtk_kde())
        rsc = self.gtk_pn.to_bytes(8, "little")
        c.last = ("m3", None)
        c.tries += 1
        c.retry_at = time.monotonic() + 1.0
        self.to_station_eapol(c, self.eapol_key(c, 0x13CA, 16, c.anonce, rsc, kd, c.ptk[:16]))
        self.sim.event("%s: four-way handshake, message 3" % self.ssid)

    def eapol(self, c, f):
        if len(f) < 99 or f[1] != 3:
            return
        info = struct.unpack(">H", f[5:7])[0]
        replay = struct.unpack(">Q", f[9:17])[0]
        got_mic = f[81:97]
        zeroed = f[:81] + bytes(16) + f[97:]
        if replay != c.replay:
            self.sim.event("%s: EAPOL-Key with replay counter %d, %d expected: dropped" % (self.ssid, replay, c.replay))
            return
        if info & 0x0008 and not info & 0x0200 and c.state == "keys" and c.last and c.last[0] == "m1":
            snonce = f[17:49]
            p = ptk(self.pmk, self.bssid, c.mac, c.anonce, snonce)
            if not hmac.compare_digest(mic(p[:16], zeroed), got_mic):
                self.sim.event("%s: message 2's MIC is wrong - the station has another passphrase" % self.ssid)
                return
            kd = f[99:99 + struct.unpack(">H", f[97:99])[0]]
            if kd != c.rsn:
                self.sim.event("%s: message 2's RSN element is not the association request's" % self.ssid)
                self.deauth(c.mac, 17)
                return
            c.ptk = p
            c.tries = 0
            self.send_m3(c)
        elif info & 0x0008 and info & 0x0200 and c.state == "keys" and c.last and c.last[0] == "m3":
            if not hmac.compare_digest(mic(c.ptk[:16], zeroed), got_mic):
                self.sim.event("%s: message 4's MIC is wrong" % self.ssid)
                return
            c.state = "done"
            c.tk = AES128(c.ptk[32:48])
            c.tx_pn = 0
            c.rx_pn = {}
            c.retry_at = None
            self.sim.event("%s: four-way handshake done: %s has its keys" % (self.ssid, mac_str(c.mac)))
        elif not info & 0x0008 and c.state == "done" and c.group_pending is not None:
            if not hmac.compare_digest(mic(c.ptk[:16], zeroed), got_mic):
                self.sim.event("%s: group message 2's MIC is wrong" % self.ssid)
                return
            gid, gtk = c.group_pending
            c.group_pending = None
            c.retry_at = None
            self.gtk_id, self.gtk, self.gtk_aes, self.gtk_pn = gid, gtk, AES128(gtk), 0
            self.sim.event("%s: group key handshake done: group key %d in use" % (self.ssid, gid))

    def rekey(self):
        gid = 3 - self.gtk_id
        gtk = os.urandom(16)
        for c in self.clients.values():
            if c.state == "done" and c.ptk:
                c.group_pending = (gid, gtk)
                kd = self.key_data(c.ptk[16:32], b"\xdd\x16\x00\x0f\xac\x01" + bytes([gid, 0]) + gtk)
                c.retry_at = time.monotonic() + 1.0
                c.last = ("g1", None)
                self.to_station_eapol(c, self.eapol_key(c, 0x1382, 0, bytes(32), bytes(8), kd, c.ptk[:16]))
                self.sim.event("%s: group key handshake, message 1 (key %d)" % (self.ssid, gid))

    def tick(self, now):
        if now >= self.next_beacon:
            self.beacon()
            self.next_beacon += 0.1024
            if self.next_beacon < now:
                self.next_beacon = now + 0.1024
        for c in list(self.clients.values()):
            if c.retry_at is not None and now >= c.retry_at:
                if c.last and c.last[0] in ("m1", "m3") and c.tries < 3:
                    if c.last[0] == "m1":
                        self.send_m1(c)
                    else:
                        self.send_m3(c)
                elif c.last and c.last[0] in ("m1", "m3"):
                    self.deauth(c.mac, 15)
                else:
                    c.retry_at = None
        if self.lan:
            self.lan.timer(now)

    # -- data

    def data(self, f, sa, da):
        c = self.clients.get(sa)
        if c is None:
            self.mgmt(0xC0, sa, struct.pack("<H", 7))
            return
        if f[1] & 0x40:
            if c.tk is None:
                return
            opened = ccmp_open(c.tk, f)
            if opened is None:
                self.sim.event("%s: a frame from %s failed its MIC" % (self.ssid, mac_str(sa)))
                return
            f, pn, _, tid = opened
            if pn <= c.rx_pn.get(tid, 0):
                self.sim.event("%s: a replayed frame (PN %d): dropped" % (self.ssid, pn))
                return
            c.rx_pn[tid] = pn
        elif self.security == "wpa2" and c.state == "done":
            return
        body = f[header_len(f):]
        if len(body) < 8 or body[:6] != b"\xaa\xaa\x03\x00\x00\x00":
            return
        ethertype = struct.unpack(">H", body[6:8])[0]
        payload = body[8:]
        if ethertype == 0x888E:
            self.eapol(c, payload)
            return
        if self.security == "wpa2" and c.state != "done":
            return
        if da[0] & 1:
            # A broadcast: back out to the whole BSS, as an access point
            # relays one - the station must not take its own for another's.
            self.to_station(da, sa, ethertype, payload)
        if self.lan:
            self.lan.input(sa, da, ethertype, payload)

    def to_station_eapol(self, c, frame):
        self.to_station(c.mac, self.bssid, 0x888E, frame)

    def to_station(self, da, sa, ethertype, payload):
        group = da[0] & 1
        f = self.header(0x08, da, self.bssid, sa, 0x02) + b"\xaa\xaa\x03\x00\x00\x00" + struct.pack(">H", ethertype) + \
            payload
        if self.security == "wpa2":
            if group:
                if not any(c.state == "done" for c in self.clients.values()):
                    return
                self.gtk_pn += 1
                f = ccmp_seal(self.gtk_aes, self.gtk_pn, self.gtk_id, f)
            else:
                c = self.clients.get(da)
                if c is None:
                    return
                if c.tk is not None:
                    c.tx_pn += 1
                    f = ccmp_seal(c.tk, c.tx_pn, 0, f)
                elif ethertype != 0x888E:
                    return
        elif not group and da not in self.clients:
            return
        self.air(f)


NETWORKS = [
    dict(ssid="nyrf-home", security="wpa2", passphrase="correct horse battery", band=1, channel=36, rssi=-44,
         lan="192.168.77"),
    dict(ssid="nyrf-open", security="open", band=0, channel=6, rssi=-52, lan="10.77.0"),
    dict(ssid="nyrf-wpa3", security="wpa3", band=0, channel=1, rssi=-61),
    dict(ssid="Cafe Lumen", security="wpa2", passphrase="flat white 2026", band=0, channel=11, rssi=-74),
]

SIM_MAC = bytes([0x02, 0x57, 0x53, 0x49, 0x4D, 0x00])
ETHERTYPE = 0x88B5


class Sim:
    def __init__(self, port=0, internet=False, log=None, quiet=False):
        self_test()
        self.internet = internet
        self.log = log or (lambda s: print(s, flush=True))
        self.quiet = quiet
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", port))
        self.listener.listen(1)
        self.port = self.listener.getsockname()[1]
        self.aps = [AccessPoint(self, i, **n) for i, n in enumerate(NETWORKS)]
        self.conn = None
        self.guest = None              # the RTL8139's address, from its HELLO
        self.band, self.channel, self.power = 0, 1, True
        self.events = []
        self.events_lock = threading.Lock()
        self.jobs = queue.Queue()
        self.timers = []
        self.stopped = False
        self.thread = None
        self.frames_in = self.frames_out = 0

    def ap(self, ssid):
        return next(a for a in self.aps if a.ssid == ssid)

    def event(self, text):
        with self.events_lock:
            self.events.append((time.monotonic(), text))
        if not self.quiet:
            self.log("[ap] " + text)

    def wait_event(self, text, timeout, since=0):
        """The first event containing text after index since, waiting: its index, or -1."""
        until = time.monotonic() + timeout
        while time.monotonic() < until:
            with self.events_lock:
                for i in range(since, len(self.events)):
                    if text in self.events[i][1]:
                        return i
            time.sleep(0.05)
        return -1

    def mark(self):
        with self.events_lock:
            return len(self.events)

    # -- commands, from any thread: run on the simulator's

    def later(self, fn, delay=0.0):
        self.jobs.put((time.monotonic() + delay, fn))

    def deauth(self, ssid="nyrf-home", reason=1):
        ap = self.ap(ssid)
        self.later(lambda: [ap.deauth(m, reason) for m in list(ap.clients)])

    def rekey(self, ssid="nyrf-home"):
        self.later(self.ap(ssid).rekey)

    def silence(self, ssid, seconds):
        ap = self.ap(ssid)

        def go():
            ap.quiet_until = time.monotonic() + seconds
            self.event("%s: silent for %g s" % (ssid, seconds))
        self.later(go)

    def arp_probe(self, ssid="nyrf-home"):
        """A broadcast ARP request for every station's address: under the group key."""
        ap = self.ap(ssid)

        def go():
            for mac, ip in ap.lan.leases.items():
                ap.lan.send_eth(BROADCAST, 0x0806, struct.pack(">HHBBH", 1, 0x0800, 6, 4, 1) + ap.lan.gw_mac +
                                ap.lan.gw + bytes(6) + ip)
                self.event("%s: ARP request for %s, broadcast under group key %d" % (ssid, ip_str(ip), ap.gtk_id))
        self.later(go)

    # -- the air

    def air(self, ap, frame):
        if self.conn is None or self.guest is None or not self.power:
            return
        if (ap.band, ap.channel) != (self.band, self.channel):
            return
        rssi = ap.rssi + random.randint(-2, 2)
        self.send(1, bytes([ap.band, ap.channel, rssi & 0xFF, 0]) + struct.pack(">H", len(frame)) + frame)
        self.frames_out += 1

    def send(self, kind, body):
        eth = (self.guest or BROADCAST) + SIM_MAC + struct.pack(">H", ETHERTYPE) + b"W" + bytes([kind]) + body
        eth += bytes(max(0, 60 - len(eth)))
        try:
            self.conn.sendall(struct.pack(">I", len(eth)) + eth)
        except OSError:
            self.conn = None

    def message(self, eth):
        if len(eth) < 16 or struct.unpack(">H", eth[12:14])[0] != ETHERTYPE or eth[14:15] != b"W":
            return
        kind, m = eth[15], eth[16:]
        if kind == 5:
            self.guest = eth[6:12]
            self.send(6, b"")
            self.event("radio %s said hello" % mac_str(self.guest))
        elif kind == 2 and len(m) >= 2:
            self.band, self.channel = m[0], m[1]
        elif kind == 3 and len(m) >= 8:
            pass
        elif kind == 4 and len(m) >= 1:
            self.power = bool(m[0])
            self.event("radio %s" % ("on" if self.power else "off"))
        elif kind == 1 and len(m) >= 6:
            n = struct.unpack(">H", m[4:6])[0]
            frame = m[6:6 + n]
            self.frames_in += 1
            for ap in self.aps:
                if (ap.band, ap.channel) == (m[0], m[1]):
                    ap.rx(frame)

    # -- running

    def start(self):
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()
        return self

    def stop(self):
        self.stopped = True

    def run(self):
        self.listener.settimeout(0.2)
        buf = b""
        while not self.stopped:
            if self.conn is None:
                try:
                    self.conn, _ = self.listener.accept()
                    self.conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                    buf = b""
                    self.event("QEMU connected")
                except socket.timeout:
                    continue
            try:
                r, _, _ = select.select([self.conn], [], [], 0.005)
            except (OSError, ValueError):
                self.conn = None
                continue
            if r:
                try:
                    d = self.conn.recv(65536)
                except OSError:
                    d = b""
                if not d:
                    self.event("QEMU went away")
                    self.conn = None
                    self.guest = None
                    continue
                buf += d
                while len(buf) >= 4:
                    n = struct.unpack(">I", buf[:4])[0]
                    if len(buf) < 4 + n:
                        break
                    self.message(buf[4:4 + n])
                    buf = buf[4 + n:]
            now = time.monotonic()
            while not self.jobs.empty():
                self.timers.append(self.jobs.get())
            due = [t for t in self.timers if t[0] <= now]
            self.timers = [t for t in self.timers if t[0] > now]
            for _, fn in due:
                fn()
            for ap in self.aps:
                ap.tick(now)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", type=int, default=5600)
    ap.add_argument("--internet", action="store_true", help="carry TCP and DNS to the host's network")
    args = ap.parse_args()
    sim = Sim(args.port, args.internet).start()
    print("listening on 127.0.0.1:%d for QEMU:" % sim.port)
    print("  -netdev stream,id=wifisim,server=off,addr.type=inet,addr.host=127.0.0.1,addr.port=%d "
          "-device rtl8139,netdev=wifisim,mac=52:54:00:57:49:46" % sim.port)
    print("commands: deauth, rekey, quiet SECONDS, arp, status")
    for line in sys.stdin:
        w = line.split()
        if not w:
            continue
        if w[0] == "deauth":
            sim.deauth()
        elif w[0] == "rekey":
            sim.rekey()
        elif w[0] == "quiet":
            sim.silence("nyrf-home", float(w[1]) if len(w) > 1 else 5)
        elif w[0] == "arp":
            sim.arp_probe()
        elif w[0] == "status":
            print("radio: band %d channel %d %s; %d frames in, %d out" % (sim.band, sim.channel,
                                                                         "on" if sim.power else "off",
                                                                         sim.frames_in, sim.frames_out))
            for a in sim.aps:
                print("  %-12s %s" % (a.ssid, ", ".join("%s %s" % (mac_str(m), c.state) for m, c in a.clients.items())))


if __name__ == "__main__":
    main()
