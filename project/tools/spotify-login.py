#!/usr/bin/env python3
"""Signs nyrf in to Spotify, once, from any computer with a browser.

    python tools/spotify-login.py [--client-id ID] [--no-browser]

Spotify's sign-in page needs JavaScript, which nyrf's browser does not
run, so the signing in happens here instead, and what nyrf needs comes
out of it: your app's Client ID and a refresh token, with which nyrf asks
for access tokens itself from then on.

First, once: make an app at https://developer.spotify.com/dashboard
(free; "Web API"), and give it the redirect URI

    http://127.0.0.1:8888/callback

exactly. Its Client ID is on the app's page. Then run this script: it
opens the browser at Spotify's sign-in, you agree, and Spotify sends the
browser back to this script, which trades the code for the tokens - the
Authorization Code flow with PKCE, so no client secret is needed or kept.

What it writes is ~/.config/spotify on nyrf's home, two lines:

    client_id=...
    refresh_token=...

If a volume labelled NYRFHOME is attached - nyrf's home partition, which
Windows, macOS and Linux can open - it offers to write the file straight
onto it. If not, it prints the two values: paste them into the Spotify
app's sign-in page in nyrf, or put the file into nyrf's ~/.config with
`serve` (nyrf's file sharing) or a USB stick.

Controlling playback needs Spotify Premium: nyrf is a Spotify Connect
remote, and plays nothing itself - Spotify's audio is protected.

For tests, --accounts and --api point it at tools/mock_spotify.py, and
the file it writes then says so too. Only the standard library is used.
"""

import argparse
import base64
import hashlib
import json
import os
import secrets
import string
import sys
import threading
import urllib.parse
import urllib.request
import webbrowser
from http.server import BaseHTTPRequestHandler, HTTPServer

REDIRECT = "http://127.0.0.1:8888/callback"
SCOPES = ("user-read-playback-state user-modify-playback-state user-read-currently-playing user-read-recently-played "
          "user-library-read user-library-modify playlist-read-private playlist-read-collaborative user-read-private")
LABELS = ("NYRFHOME", "NYRF-HOME", "NYRF_HOME")


def pkce():
    verifier = "".join(secrets.choice(string.ascii_letters + string.digits + "-._~") for _ in range(64))
    challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest()).rstrip(b"=").decode()
    return verifier, challenge


class Catch(BaseHTTPRequestHandler):
    """The one request that matters: Spotify sending the browser back."""
    result = {}

    def log_message(self, *a):
        pass

    def do_GET(self):
        u = urllib.parse.urlsplit(self.path)
        if u.path != "/callback":
            self.send_response(404)
            self.end_headers()
            return
        Catch.result = dict(urllib.parse.parse_qsl(u.query))
        ok = "code" in Catch.result
        page = ("<h2>%s</h2><p>%s</p>" % (("nyrf is signed in to Spotify", "You can close this tab: the script has the rest.")
                                          if ok else ("Spotify said no", Catch.result.get("error", "no code came back"))))
        data = ("<!doctype html><meta charset=utf-8><title>nyrf and Spotify</title>"
                "<body style='font:16px system-ui;margin:3em'>%s</body>" % page).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def volumes():
    """Mounted volumes with nyrf's home label: their roots."""
    found = []
    if os.name == "nt":
        import ctypes
        bitmask = ctypes.windll.kernel32.GetLogicalDrives()
        for i in range(26):
            if not bitmask & (1 << i):
                continue
            root = "%s:\\" % chr(65 + i)
            name = ctypes.create_unicode_buffer(261)
            if ctypes.windll.kernel32.GetVolumeInformationW(root, name, 261, None, None, None, None, 0):
                if name.value.upper() in LABELS:
                    found.append(root)
    else:
        user = os.environ.get("USER", "")
        for base in ("/Volumes", "/media/" + user, "/run/media/" + user, "/media", "/mnt"):
            for label in LABELS + tuple(l.lower() for l in LABELS):
                p = os.path.join(base, label)
                if os.path.isdir(p) and p not in found:
                    found.append(p)
    return found


def post(url, form):
    req = urllib.request.Request(url, data=urllib.parse.urlencode(form).encode(),
                                 headers={"Content-Type": "application/x-www-form-urlencoded"})
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return json.loads(r.read())
    except urllib.error.HTTPError as e:
        body = e.read().decode(errors="replace")
        sys.exit("spotify-login: the token request was refused (%d): %s" % (e.code, body))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument("--client-id", help="your app's Client ID, from developer.spotify.com")
    ap.add_argument("--no-browser", action="store_true", help="print the address to open instead")
    ap.add_argument("--accounts", default="https://accounts.spotify.com", help="for tests: the accounts service")
    ap.add_argument("--api", default="", help="for tests: the Web API's address, written into the file")
    ap.add_argument("--out", help="write the file here instead of asking")
    ap.add_argument("--yes", action="store_true", help="write onto a NYRFHOME volume without asking")
    a = ap.parse_args()

    cid = a.client_id or input("Your Spotify app's Client ID (developer.spotify.com/dashboard): ").strip()
    if not cid:
        sys.exit("spotify-login: a Client ID is needed")
    verifier, challenge = pkce()
    state = secrets.token_urlsafe(16)
    url = a.accounts.rstrip("/") + "/authorize?" + urllib.parse.urlencode({
        "client_id": cid, "response_type": "code", "redirect_uri": REDIRECT, "code_challenge_method": "S256",
        "code_challenge": challenge, "state": state, "scope": SCOPES})

    try:
        srv = HTTPServer(("127.0.0.1", 8888), Catch)
    except OSError as e:
        sys.exit("spotify-login: port 8888 is in use (%s): close what uses it and try again" % e)
    t = threading.Thread(target=srv.handle_request, daemon=True)
    t.start()
    print("\nSign in to Spotify in the browser, and agree to let nyrf control playback.")
    if a.no_browser or not webbrowser.open(url):
        print("Open this address:\n\n  " + url + "\n")
    t.join(timeout=300)
    srv.server_close()
    got = Catch.result
    if "code" not in got:
        sys.exit("spotify-login: no sign-in came back%s" % (": " + got["error"] if "error" in got else " within five minutes"))
    if got.get("state") != state:
        sys.exit("spotify-login: the answer was not for this sign-in (state differs): try again")

    tokens = post(a.accounts.rstrip("/") + "/api/token", {
        "grant_type": "authorization_code", "code": got["code"], "redirect_uri": REDIRECT, "client_id": cid,
        "code_verifier": verifier})
    refresh = tokens.get("refresh_token")
    if not refresh:
        sys.exit("spotify-login: Spotify gave no refresh token: %s" % tokens)
    text = "client_id=%s\nrefresh_token=%s\n" % (cid, refresh)
    if a.api:
        text += "base=%s\n" % a.api
    if a.accounts != "https://accounts.spotify.com":
        text += "accounts=%s\n" % a.accounts

    target = a.out
    if target is None:
        for root in volumes():
            path = os.path.join(root, ".config", "spotify")
            answer = "y" if a.yes else input("nyrf's home is at %s - write %s there? [Y/n] " % (root, path)).strip().lower()
            if answer in ("", "y", "yes"):
                target = path
                break
    if target:
        os.makedirs(os.path.dirname(target) or ".", exist_ok=True)
        with open(target, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        print("\nWritten: %s\nStart nyrf and open Spotify." % target)
    else:
        print("\nSigned in. No NYRFHOME volume is attached, so type these into the Spotify app's")
        print("sign-in page in nyrf (or save them as ~/.config/spotify there):\n")
        print("  Client ID      " + cid)
        print("  Refresh token  " + refresh + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
