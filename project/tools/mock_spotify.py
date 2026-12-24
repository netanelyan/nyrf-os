#!/usr/bin/env python3
"""A stand-in for Spotify's Web API and its accounts service, for testing
nyrf's Spotify app without an account, a phone or a Premium plan.

    python tools/mock_spotify.py [--port 8790] [--token-life 3600] [--free]
                                 [--no-device] [--rate N] [--log FILE]

In nyrf, ~/.config/spotify then says where it is (the guest reaches the
host at 10.0.2.2):

    client_id=mock-client
    refresh_token=mock-refresh-0
    base=http://10.0.2.2:8790
    accounts=http://10.0.2.2:8790

It answers as the real services do, in their shapes:

    POST /api/token                   refresh_token and authorization_code
                                      (PKCE) grants; refresh tokens rotate
    GET  /authorize                   redirects straight back with a code, as
                                      if the person had agreed (for
                                      tools/spotify-login.py)
    GET  /v1/me                       the profile: product premium or free
    GET  /v1/me/player                the state, or 204 with no device active
    GET  /v1/me/player/devices
    PUT  /v1/me/player                transfer: {"device_ids": [...], "play"}
    PUT  /v1/me/player/play           context_uri, uris, offset, position_ms
    PUT  /v1/me/player/pause
    POST /v1/me/player/next, previous
    PUT  /v1/me/player/seek?position_ms=
    PUT  /v1/me/player/volume?volume_percent=
    PUT  /v1/me/player/shuffle?state=, repeat?state=off|context|track
    GET  /v1/me/player/queue, POST /v1/me/player/queue?uri=
    GET  /v1/me/player/recently-played
    GET  /v1/search?q=&type=track,album,artist,playlist
    GET  /v1/me/playlists, /v1/playlists/{id}, /v1/playlists/{id}/tracks
    GET  /v1/albums/{id}, /v1/albums/{id}/tracks
    GET  /v1/me/tracks, PUT and DELETE /v1/me/tracks?ids=, /contains
    GET  /img/<id>-<size>.jpg         album covers, baseline JPEGs drawn here

Playback is simulated: progress runs on while playing, and a track that
ends goes on to the next of its album or playlist. Access tokens expire
after --token-life seconds (401, as the real API says it), --free answers
player commands 403 PREMIUM_REQUIRED, --no-device starts with nothing
active (204), and --rate N answers every Nth request 429 with Retry-After.
The artists, albums and songs are made up. Only the standard library.
"""

import argparse
import base64
import hashlib
import json
import math
import random
import sys
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

LOCK = threading.Lock()

# -- a small catalogue -------------------------------------------------------------------

ARTISTS = {"ar1": "The Lanterns", "ar2": "Mira Vale", "ar3": "Northbound", "ar4": "Kite & Copper", "ar5": "Ada Lux"}
ALBUMS = [
    ("al1", "Paper Harbours", "ar1", (0xe0, 0x7a, 0x5f), ["Low Tide", "Paper Harbours", "Gulls at Noon", "The Lighthouse Keeper", "Salt"]),
    ("al2", "Glass Weather", "ar2", (0x3d, 0x8b, 0xd8), ["Glass Weather", "Rainmaker", "Cold Front", "Halo", "After the Storm", "Clearing"]),
    ("al3", "Northern Lines", "ar3", (0x4f, 0xd1, 0x8b), ["Northern Lines", "Night Train", "Frost on the Rails", "Terminus"]),
    ("al4", "Copperplate", "ar4", (0xff, 0xb4, 0x54), ["Copperplate", "Kites", "Wire and String", "Updraft", "Tin Roof"]),
    ("al5", "Lux", "ar5", (0xb5, 0x8c, 0xff), ["Lux", "Neon Hours", "Afterimage", "Slow Burn", "Prism", "Daybreak"]),
]
TRACKS = {}
for alb, title, artist, colour, songs in ALBUMS:
    for n, song in enumerate(songs):
        tid = "%s-t%d" % (alb, n + 1)
        TRACKS[tid] = {"id": tid, "name": song, "album": alb, "artist": artist, "track_number": n + 1,
                       "duration_ms": 150000 + (hash(song) % 90) * 1000}
PLAYLISTS = [
    ("pl1", "Focus", ["al2-t1", "al3-t2", "al5-t3", "al1-t4", "al2-t6", "al3-t4"]),
    ("pl2", "Evening Drive", ["al3-t1", "al4-t2", "al5-t2", "al1-t1", "al4-t4"]),
    ("pl3", "Sunday Morning", ["al1-t2", "al2-t5", "al4-t5", "al5-t6"]),
]
DEVICES = [
    {"id": "dev-phone", "name": "Pixel phone", "type": "Smartphone", "volume_percent": 70, "supports_volume": True},
    {"id": "dev-speaker", "name": "Living Room", "type": "Speaker", "volume_percent": 45, "supports_volume": True},
    {"id": "dev-laptop", "name": "Work laptop", "type": "Computer", "volume_percent": 60, "supports_volume": True},
]

STATE = {
    "device": "dev-phone", "playing": True, "context": "spotify:playlist:pl1", "list": [t for t in PLAYLISTS[0][2]],
    "index": 0, "progress": 42000, "since": time.time(), "shuffle": False, "repeat": "off", "queue": [],
    "liked": {"al2-t1", "al5-t3", "al1-t1"}, "recent": ["al2-t1", "al5-t2", "al3-t1", "al1-t2"],
    "tokens": {}, "refresh": {"mock-refresh-0"}, "codes": {}, "count": 0, "n": 0,
}

# -- JPEG, baseline, written here -------------------------------------------------------------

ZIG = [0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21,
       28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61,
       54, 47, 55, 62, 63]
QL = [16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51,
      87, 80, 62, 18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120,
      101, 72, 92, 95, 98, 112, 100, 103, 99]
QC = [17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99,
      99, 99, 99] + [99] * 32
# The standard Huffman tables (T.81 annex K): counts per length, then the values.
DC_L = ([0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0], list(range(12)))
DC_C = ([0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0], list(range(12)))
AC_L = ([0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d], bytes.fromhex(
    "01020300041105122131410613516107227114328191a1082342b1c11552d1f02433627282090a161718191a25262728292a3435363738"
    "393a434445464748494a535455565758595a636465666768696a737475767778797a838485868788898a92939495969798999aa2a3a4a5"
    "a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae1e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9fa"))
AC_C = ([0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77], bytes.fromhex(
    "000102031104052131061241510761711322328108144291a1b1c109233352f0156272d10a162434e125f11718191a262728292a35"
    "363738393a434445464748494a535455565758595a636465666768696a737475767778797a82838485868788898a9293949596979899"
    "9aa2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae2e3e4e5e6e7e8e9eaf2f3f4f5f6f7f8f9fa"))


def huff_codes(table):
    counts, values = table
    assert sum(counts) == len(values), "a Huffman table's counts and values disagree"
    codes, code, k = {}, 0, 0
    for length in range(1, 17):
        for _ in range(counts[length - 1]):
            codes[values[k]] = (code, length)
            code += 1
            k += 1
        code <<= 1
    return codes


HUFF = {name: huff_codes(t) for name, t in (("dcl", DC_L), ("dcc", DC_C), ("acl", AC_L), ("acc", AC_C))}
COS = [[math.cos((2 * x + 1) * u * math.pi / 16) * (math.sqrt(0.5) if u == 0 else 1) for x in range(8)] for u in range(8)]


class Bits:
    def __init__(self):
        self.out, self.acc, self.n = bytearray(), 0, 0

    def put(self, code, length):
        self.acc = (self.acc << length) | code
        self.n += length
        while self.n >= 8:
            b = (self.acc >> (self.n - 8)) & 255
            self.out.append(b)
            if b == 255:
                self.out.append(0)
            self.n -= 8

    def flush(self):
        if self.n > 0:
            self.put((1 << (8 - self.n)) - 1, 8 - self.n)


def magnitude(v):
    n = abs(v).bit_length()
    return n, (v if v >= 0 else v + (1 << n) - 1)


def encode_block(bits, block, quant, prev, dc, ac):
    rows = [[sum(COS[u][x] * block[y * 8 + x] for x in range(8)) / 2 for u in range(8)] for y in range(8)]
    coef = [0] * 64
    for v in range(8):
        for u in range(8):
            s = sum(COS[v][y] * rows[y][u] for y in range(8)) / 2
            coef[v * 8 + u] = int(round(s / quant[v * 8 + u]))
    z = [coef[ZIG[i]] for i in range(64)]
    n, m = magnitude(z[0] - prev)
    bits.put(*dc[n])
    if n:
        bits.put(m, n)
    run = 0
    for i in range(1, 64):
        if z[i] == 0:
            run += 1
            continue
        while run > 15:
            bits.put(*ac[0xF0])
            run -= 16
        n, m = magnitude(z[i])
        bits.put(*ac[(run << 4) | n])
        bits.put(m, n)
        run = 0
    if run:
        bits.put(*ac[0x00])
    return z[0]


def jpeg(w, h, pixel):
    """pixel(x, y) -> (r, g, b). A baseline JFIF, 4:4:4."""
    def seg(marker, data):
        return bytes((0xFF, marker)) + (len(data) + 2).to_bytes(2, "big") + data  # the length counts itself

    def dht(cls, ident, table):
        counts, values = table
        return bytes([(cls << 4) | ident]) + bytes(counts) + bytes(values)

    out = bytearray(b"\xff\xd8")
    out += seg(0xE0, b"JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00")
    out += seg(0xDB, b"\x00" + bytes(QL[ZIG[i]] for i in range(64)) + b"\x01" + bytes(QC[ZIG[i]] for i in range(64)))
    out += seg(0xC0, b"\x08" + h.to_bytes(2, "big") + w.to_bytes(2, "big") + b"\x03\x01\x11\x00\x02\x11\x01\x03\x11\x01")
    out += seg(0xC4, dht(0, 0, DC_L) + dht(1, 0, AC_L) + dht(0, 1, DC_C) + dht(1, 1, AC_C))
    out += seg(0xDA, b"\x03\x01\x00\x02\x11\x03\x11\x00\x3f\x00")
    bits, prev = Bits(), [0, 0, 0]
    for by in range(0, h, 8):
        for bx in range(0, w, 8):
            ys, cbs, crs = [], [], []
            for y in range(8):
                for x in range(8):
                    r, g, b = pixel(min(bx + x, w - 1), min(by + y, h - 1))
                    ys.append(0.299 * r + 0.587 * g + 0.114 * b - 128)
                    cbs.append(-0.1687 * r - 0.3313 * g + 0.5 * b)
                    crs.append(0.5 * r - 0.4187 * g - 0.0813 * b)
            prev[0] = encode_block(bits, ys, QL, prev[0], HUFF["dcl"], HUFF["acl"])
            prev[1] = encode_block(bits, cbs, QC, prev[1], HUFF["dcc"], HUFF["acc"])
            prev[2] = encode_block(bits, crs, QC, prev[2], HUFF["dcc"], HUFF["acc"])
    bits.flush()
    out += bits.out + b"\xff\xd9"
    return bytes(out)


COVERS = {}


def cover(alb, size):
    key = (alb, size)
    if key not in COVERS:
        colour = next(a[3] for a in ALBUMS if a[0] == alb)
        seed = sum(map(ord, alb))

        def pixel(x, y):
            u, v = x / size, y / size
            t = 0.55 + 0.45 * math.sin(6 * u + seed) * math.cos(5 * v + seed / 3)
            d = math.hypot(u - 0.62, v - 0.4)
            ring = 1.0 if abs(d - 0.22) < 0.035 else 0.0
            return tuple(min(255, int(c * (0.35 + 0.65 * t * (1 - v * 0.5)) + 200 * ring)) for c in colour)
        COVERS[key] = jpeg(size, size, pixel)
    return COVERS[key]


# -- the API's shapes -------------------------------------------------------------------------

def images(host, alb):
    base = "http://%s/img/%s" % (host, alb)
    return [{"url": base + "-240.jpg", "height": 640, "width": 640}, {"url": base + "-240.jpg", "height": 300, "width": 300},
            {"url": base + "-64.jpg", "height": 64, "width": 64}]


def artist_obj(aid):
    return {"id": aid, "name": ARTISTS[aid], "type": "artist", "uri": "spotify:artist:" + aid}


def album_obj(host, alb, full=False):
    a = next(x for x in ALBUMS if x[0] == alb)
    o = {"id": alb, "name": a[1], "type": "album", "uri": "spotify:album:" + alb, "images": images(host, alb),
         "artists": [artist_obj(a[2])], "total_tracks": len(a[4]), "release_date": "2026-03-14"}
    if full:
        o["tracks"] = {"items": [track_obj(host, t, album=False) for t in album_tracks(alb)], "total": len(a[4])}
    return o


def album_tracks(alb):
    return [t for t in TRACKS if TRACKS[t]["album"] == alb]


def track_obj(host, tid, album=True):
    t = TRACKS[tid]
    o = {"id": tid, "name": t["name"], "type": "track", "uri": "spotify:track:" + tid, "duration_ms": t["duration_ms"],
         "track_number": t["track_number"], "explicit": False, "artists": [artist_obj(t["artist"])]}
    if album:
        o["album"] = album_obj(host, t["album"])
    return o


def playlist_obj(host, p):
    pid, name, tracks = p
    return {"id": pid, "name": name, "type": "playlist", "uri": "spotify:playlist:" + pid,
            "images": images(host, TRACKS[tracks[0]]["album"]), "owner": {"display_name": "You", "id": "me"},
            "tracks": {"total": len(tracks), "href": "/v1/playlists/%s/tracks" % pid}, "description": ""}


def current(now=None):
    """The track playing and where in it, stepping on past ended ones."""
    s = STATE
    if not s["list"]:
        return None, 0
    now = now or time.time()
    while True:
        tid = s["list"][s["index"]]
        dur = TRACKS[tid]["duration_ms"]
        pos = s["progress"] + (int((now - s["since"]) * 1000) if s["playing"] else 0)
        if pos < dur:
            return tid, pos
        # Ended: the next, as repeat says.
        s["since"] += (dur - s["progress"]) / 1000.0
        s["progress"] = 0
        if s["repeat"] == "track":
            continue
        if s["queue"]:
            s["list"].insert(s["index"] + 1, s["queue"].pop(0))
        if s["index"] + 1 < len(s["list"]):
            s["index"] += 1
        elif s["repeat"] == "context":
            s["index"] = 0
        else:
            s["playing"], s["progress"] = False, 0
            return tid, 0


def set_position(ms):
    STATE["progress"], STATE["since"] = ms, time.time()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        sys.stderr.write("spotify-mock: " + fmt % args + "\n")

    def send(self, status, obj=None, ctype="application/json", raw=None, headers=None):
        data = raw if raw is not None else (json.dumps(obj).encode() if obj is not None else b"")
        self.send_response(status)
        if data or status != 204:
            self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)

    def err(self, status, message, reason=None, headers=None):
        body = {"error": {"status": status, "message": message}}
        if reason:
            body["error"]["reason"] = reason
        self.send(status, body, headers=headers)

    def body(self):
        n = int(self.headers.get("Content-Length", "0") or 0)
        return self.rfile.read(n) if n else b""

    def handle_any(self, method):
        u = urllib.parse.urlsplit(self.path)
        q = dict(urllib.parse.parse_qsl(u.query))
        host = self.headers.get("Host", "127.0.0.1")
        raw = self.body() if method in ("POST", "PUT", "DELETE") else b""
        if self.server.log:
            with open(self.server.log, "a", encoding="utf-8", newline="\n") as f:
                f.write(json.dumps({"method": method, "path": self.path, "body": raw.decode(errors="replace")}) + "\n")
        if u.path == "/authorize" and method == "GET":
            code = "mock-code-%d" % random.randint(1000, 9999)
            STATE["codes"][code] = q.get("code_challenge", "")
            back = q.get("redirect_uri", "") + "?" + urllib.parse.urlencode({"code": code, "state": q.get("state", "")})
            return self.send(302, raw=b"", headers={"Location": back})
        if u.path == "/api/token" and method == "POST":
            return self.token(dict(urllib.parse.parse_qsl(raw.decode())))
        if u.path.startswith("/img/") and method == "GET":
            name = u.path[5:-4]
            alb, _, size = name.rpartition("-")
            if any(a[0] == alb for a in ALBUMS):
                with LOCK:
                    data = cover(alb, max(16, min(320, int(size or 64))))
                return self.send(200, raw=data, ctype="image/jpeg")
            return self.err(404, "no such image")
        if not u.path.startswith("/v1/"):
            return self.err(404, "Service not found")
        auth = self.headers.get("Authorization", "")
        tok = auth[7:] if auth.startswith("Bearer ") else ""
        with LOCK:
            STATE["count"] += 1
            if tok not in STATE["tokens"]:
                return self.err(401, "Invalid access token")
            if STATE["tokens"][tok] < time.time():
                return self.err(401, "The access token expired")
            if self.server.rate and STATE["count"] % self.server.rate == 0:
                return self.err(429, "API rate limit exceeded", headers={"Retry-After": "1"})
            return self.api(method, u.path[3:], q, raw, host)

    def token(self, form):
        grant = form.get("grant_type")
        if not form.get("client_id"):
            return self.send(400, {"error": "invalid_client", "error_description": "client_id is missing"})
        with LOCK:
            if grant == "refresh_token":
                if form.get("refresh_token") not in STATE["refresh"]:
                    return self.send(400, {"error": "invalid_grant", "error_description": "Invalid refresh token"})
            elif grant == "authorization_code":
                challenge = STATE["codes"].pop(form.get("code", ""), None)
                verifier = form.get("code_verifier", "")
                expect = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest()).rstrip(b"=").decode()
                if challenge is None or challenge != expect:
                    return self.send(400, {"error": "invalid_grant", "error_description": "code_verifier was incorrect"})
            else:
                return self.send(400, {"error": "unsupported_grant_type"})
            STATE["n"] += 1
            access = "mock-access-%d" % STATE["n"]
            refresh = "mock-refresh-%d" % STATE["n"]
            STATE["tokens"][access] = time.time() + self.server.token_life
            STATE["refresh"].add(refresh)
        return self.send(200, {"access_token": access, "token_type": "Bearer", "expires_in": self.server.token_life,
                               "refresh_token": refresh, "scope": "user-read-playback-state user-modify-playback-state"})

    def player_state(self, host):
        s = STATE
        if s["device"] is None:
            return None
        tid, pos = current()
        dev = dict(next(d for d in DEVICES if d["id"] == s["device"]), is_active=True)
        return {"device": dev, "shuffle_state": s["shuffle"], "repeat_state": s["repeat"], "timestamp": int(time.time() * 1000),
                "progress_ms": pos, "is_playing": s["playing"], "item": track_obj(host, tid) if tid else None,
                "currently_playing_type": "track", "context": {"type": s["context"].split(":")[1], "uri": s["context"]}}

    def api(self, method, path, q, raw, host):
        s = STATE
        if path == "/me" and method == "GET":
            return self.send(200, {"id": "me", "display_name": "Nyrf Tester", "product": "free" if self.server.free else "premium"})
        if path.startswith("/me/player") and method in ("PUT", "POST") and self.server.free:
            return self.err(403, "Player command failed: Premium required", "PREMIUM_REQUIRED")
        if path == "/me/player" and method == "GET":
            st = self.player_state(host)
            return self.send(200, st) if st else self.send(204)
        if path == "/me/player/devices":
            return self.send(200, {"devices": [dict(d, is_active=d["id"] == s["device"], is_private_session=False,
                                                    is_restricted=False) for d in DEVICES]})
        if path == "/me/player" and method == "PUT":
            b = json.loads(raw or b"{}")
            ids = b.get("device_ids") or []
            if not ids or not any(d["id"] == ids[0] for d in DEVICES):
                return self.err(404, "Device not found")
            current()
            tid, pos = current()
            s["device"] = ids[0]
            set_position(pos)
            if b.get("play"):
                s["playing"] = True
            return self.send(204)
        if path.startswith("/me/player/") and s["device"] is None and path != "/me/player/recently-played":
            return self.err(404, "Player command failed: No active device found", "NO_ACTIVE_DEVICE")
        if path == "/me/player/play" and method == "PUT":
            b = json.loads(raw or b"{}")
            if "context_uri" in b:
                kind, cid = b["context_uri"].split(":")[1:3]
                lst = album_tracks(cid) if kind == "album" else next(p[2] for p in PLAYLISTS if p[0] == cid)
                s["context"], s["list"] = b["context_uri"], list(lst)
                off = b.get("offset", {})
                s["index"] = off.get("position", 0) if "position" in off else (
                    s["list"].index(off["uri"].split(":")[2]) if "uri" in off else 0)
                set_position(b.get("position_ms", 0))
            elif "uris" in b:
                s["context"], s["list"], s["index"] = "spotify:collection:tracks", [x.split(":")[2] for x in b["uris"]], 0
                off = b.get("offset", {})
                if "position" in off:
                    s["index"] = off["position"]
                set_position(b.get("position_ms", 0))
            else:
                _, pos = current()
                set_position(pos)
            s["playing"] = True
            return self.send(204)
        if path == "/me/player/pause" and method == "PUT":
            _, pos = current()
            set_position(pos)
            s["playing"] = False
            return self.send(204)
        if path in ("/me/player/next", "/me/player/previous") and method == "POST":
            current()
            if path.endswith("next"):
                if s["queue"]:
                    s["list"].insert(s["index"] + 1, s["queue"].pop(0))
                s["index"] = (s["index"] + 1) % len(s["list"])
            else:
                _, pos = current()
                if pos < 3000:
                    s["index"] = (s["index"] - 1) % len(s["list"])
            set_position(0)
            return self.send(204)
        if path == "/me/player/seek" and method == "PUT":
            set_position(int(q.get("position_ms", "0")))
            return self.send(204)
        if path == "/me/player/volume" and method == "PUT":
            for d in DEVICES:
                if d["id"] == s["device"]:
                    d["volume_percent"] = max(0, min(100, int(q.get("volume_percent", "50"))))
            return self.send(204)
        if path == "/me/player/shuffle" and method == "PUT":
            s["shuffle"] = q.get("state") == "true"
            return self.send(204)
        if path == "/me/player/repeat" and method == "PUT":
            s["repeat"] = q.get("state", "off")
            return self.send(204)
        if path == "/me/player/queue" and method == "GET":
            tid, _ = current()
            upcoming = s["queue"] + s["list"][s["index"] + 1:]
            return self.send(200, {"currently_playing": track_obj(host, tid) if tid else None,
                                   "queue": [track_obj(host, t) for t in upcoming[:20]]})
        if path == "/me/player/queue" and method == "POST":
            uri = q.get("uri", "")
            if not uri.startswith("spotify:track:") or uri[14:] not in TRACKS:
                return self.err(400, "Invalid track uri")
            s["queue"].append(uri[14:])
            return self.send(204)
        if path == "/me/player/recently-played":
            items = [{"track": track_obj(host, t), "played_at": "2026-12-24T08:00:00Z"} for t in s["recent"]]
            return self.send(200, {"items": items, "limit": 20})
        if path == "/search":
            qq, types, out = q.get("q", "").lower(), q.get("type", "track").split(","), {}
            if "track" in types:
                out["tracks"] = {"items": [track_obj(host, t) for t in TRACKS if qq in TRACKS[t]["name"].lower()
                                           or qq in ARTISTS[TRACKS[t]["artist"]].lower()][:20]}
            if "album" in types:
                out["albums"] = {"items": [album_obj(host, a[0]) for a in ALBUMS if qq in a[1].lower()
                                           or qq in ARTISTS[a[2]].lower()]}
            if "artist" in types:
                out["artists"] = {"items": [dict(artist_obj(k), images=images(host, next(a[0] for a in ALBUMS if a[2] == k)))
                                            for k, v in ARTISTS.items() if qq in v.lower()]}
            if "playlist" in types:
                out["playlists"] = {"items": [playlist_obj(host, p) for p in PLAYLISTS if qq in p[1].lower()]}
            return self.send(200, out)
        if path == "/me/playlists":
            return self.send(200, {"items": [playlist_obj(host, p) for p in PLAYLISTS], "total": len(PLAYLISTS)})
        if path.startswith("/playlists/"):
            parts = path.split("/")
            p = next((x for x in PLAYLISTS if x[0] == parts[2]), None)
            if p is None:
                return self.err(404, "Not found")
            if len(parts) > 3 and parts[3] == "tracks":
                return self.send(200, {"items": [{"track": track_obj(host, t), "added_at": "2026-12-01T00:00:00Z"} for t in p[2]],
                                       "total": len(p[2])})
            return self.send(200, playlist_obj(host, p))
        if path.startswith("/albums/"):
            parts = path.split("/")
            if not any(a[0] == parts[2] for a in ALBUMS):
                return self.err(404, "Not found")
            if len(parts) > 3 and parts[3] == "tracks":
                return self.send(200, {"items": [track_obj(host, t, album=False) for t in album_tracks(parts[2])]})
            return self.send(200, album_obj(host, parts[2], full=True))
        if path == "/me/tracks/contains":
            return self.send(200, [i in s["liked"] for i in q.get("ids", "").split(",") if i])
        if path == "/me/tracks":
            if method == "GET":
                return self.send(200, {"items": [{"track": track_obj(host, t), "added_at": "2026-12-01T00:00:00Z"}
                                                 for t in sorted(s["liked"])], "total": len(s["liked"])})
            ids = [i for i in q.get("ids", "").split(",") if i]
            for i in ids:
                (s["liked"].add if method == "PUT" else s["liked"].discard)(i)
            return self.send(200 if method == "PUT" else 200, raw=b"")
        return self.err(404, "Service not found: " + path)

    def do_GET(self):
        self.handle_any("GET")

    def do_POST(self):
        self.handle_any("POST")

    def do_PUT(self):
        self.handle_any("PUT")

    def do_DELETE(self):
        self.handle_any("DELETE")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", type=int, default=8790)
    ap.add_argument("--token-life", type=int, default=3600, help="seconds an access token lasts")
    ap.add_argument("--free", action="store_true", help="a free account: player commands answer 403")
    ap.add_argument("--no-device", action="store_true", help="start with no device active")
    ap.add_argument("--rate", type=int, default=0, help="every Nth request is a 429")
    ap.add_argument("--log", help="every request appended here, a JSON object a line")
    a = ap.parse_args()
    if a.no_device:
        STATE["device"] = None
    def warm():
        # Every cover drawn now, not on the first request for it: pure Python takes seconds a picture.
        for alb in ALBUMS:
            for size in (64, 240):
                with LOCK:
                    cover(alb[0], size)
    threading.Thread(target=warm, daemon=True).start()
    srv = ThreadingHTTPServer(("0.0.0.0", a.port), Handler)
    srv.token_life, srv.free, srv.rate, srv.log = a.token_life, a.free, a.rate, a.log
    print("mock Spotify on port %d" % a.port)
    sys.stdout.flush()
    srv.serve_forever()


if __name__ == "__main__":
    main()
