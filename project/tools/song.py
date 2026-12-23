#!/usr/bin/env python3
"""First Light: the song in ~/Music, made here rather than recorded.

Eight bars in D major at 96 beats a minute, D A Bm G D A G D: a plucked
melody (Karplus-Strong - a burst of noise round a short delay line, so it
rings like a string), a plucked bass, a quiet arpeggio of the chord in
eighths, a soft pad under it, and a kick and a tick that come in after the
first bar. Mono, 22 050 Hz, 16 bits, with its title and artist in an INFO
list. Plain Python - no numpy - so anyone can make it again:

    python tools/song.py rootfs/home/root/Music/first-light.wav
"""
import math
import random
import struct
import sys

RATE = 22050
BEAT = 60 / 96
BAR = 4 * BEAT
BARS = 8
TAIL = 2.5  # the last chord left to ring
N = int((BARS * BAR + TAIL) * RATE)
out = [0.0] * N
rng = random.Random(1)


def hz(midi):
    return 440.0 * 2 ** ((midi - 69) / 12)


def pluck(at, midi, secs, level, bright=0.5):
    """A string: noise in a delay line, each pass averaged with the next."""
    f = hz(midi)
    period = max(2, int(RATE / f))
    line = [rng.uniform(-1, 1) for _ in range(period)]
    start = int(at * RATE)
    keep = 0.996 if midi < 50 else 0.993
    for i in range(int(secs * RATE)):
        if start + i >= N:
            break
        j = i % period
        v = line[j]
        nxt = line[(j + 1) % period]
        line[j] = keep * (bright * v + (1 - bright) * nxt) if i >= period else v
        env = 1.0 if i > 40 else i / 40
        out[start + i] += level * env * v


def pad(at, midis, secs, level):
    """Sines with a slow rise and fall, a little apart in pitch so they shimmer."""
    start = int(at * RATE)
    n = int(secs * RATE)
    rise, fall = int(0.35 * RATE), int(0.6 * RATE)
    for m in midis:
        for detune in (-0.0015, 0.0015):
            w = 2 * math.pi * hz(m) * (1 + detune) / RATE
            for i in range(n):
                if start + i >= N:
                    break
                env = min(1.0, i / rise, (n - i) / fall)
                out[start + i] += level * env * math.sin(w * i)


def kick(at, level):
    start = int(at * RATE)
    phase = 0.0
    for i in range(int(0.25 * RATE)):
        if start + i >= N:
            break
        t = i / RATE
        phase += 2 * math.pi * (45 + 90 * math.exp(-t * 30)) / RATE
        out[start + i] += level * math.exp(-t * 14) * math.sin(phase)


def tick(at, level):
    start = int(at * RATE)
    prev = 0.0
    for i in range(int(0.05 * RATE)):
        if start + i >= N:
            break
        x = rng.uniform(-1, 1)
        hp = x - prev  # the high part of noise: a tick, not a hiss
        prev = x
        out[start + i] += level * math.exp(-i / RATE * 90) * hp


D3, E3, Fs3, G3, A3, B3 = 50, 52, 54, 55, 57, 59
chords = [  # root for the bass, notes for the pad and the arpeggio
    (38, (50, 54, 57)),  # D
    (45, (49, 52, 57)),  # A
    (47, (50, 54, 59)),  # Bm
    (43, (50, 55, 59)),  # G
    (38, (50, 54, 57)),  # D
    (45, (49, 52, 57)),  # A
    (43, (50, 55, 59)),  # G
    (38, (50, 54, 57)),  # D
]
# The tune: (beat in the bar, note, beats long).
melody = [
    [(0, 78, 1), (1, 81, 1), (2, 76, 2)],
    [(0, 76, 1.5), (1.5, 73, 0.5), (2, 69, 2)],
    [(0, 74, 1), (1, 78, 1), (2, 83, 2)],
    [(0, 81, 1), (1, 79, 1), (2, 74, 2)],
    [(0, 78, 1), (1, 81, 1), (2, 86, 2)],
    [(0, 85, 1), (1, 83, 0.5), (1.5, 81, 0.5), (2, 76, 2)],
    [(0, 79, 1), (1, 83, 1), (2, 81, 1), (3, 78, 1)],
    [(0, 74, 4)],
]

for b, (root, notes) in enumerate(chords):
    t0 = b * BAR
    last = b == BARS - 1
    pad(t0, notes, BAR + (TAIL if last else 0.3), 0.035)
    pluck(t0, root, BAR + (TAIL if last else 0), 0.30, 0.6)
    if not last:
        pluck(t0 + 2 * BEAT, root + 12 if b % 2 else root + 7, 2 * BEAT, 0.20, 0.6)
    arp = [notes[0] + 12, notes[1] + 12, notes[2] + 12, notes[1] + 24]
    for e in range(8 if not last else 1):
        pluck(t0 + e * BEAT / 2, arp[[0, 1, 2, 3, 2, 1, 2, 1][e]], BEAT, 0.07, 0.45)
    for beat, note, length in melody[b]:
        pluck(t0 + beat * BEAT, note, length * BEAT + (TAIL if last else 0.4), 0.22, 0.5)
    if 0 < b < BARS - 1:
        kick(t0, 0.5)
        kick(t0 + 2 * BEAT, 0.42)
        for e in range(1, 8, 2):
            tick(t0 + e * BEAT / 2, 0.05 if b > 1 else 0.03)

# A gentle end; then the peaks (the kick, mostly) rounded off by a soft
# limit, so the rest can be heard; then 16 bits, the loudest at 85 %.
fade = int(1.5 * RATE)
for i in range(fade):
    out[N - fade + i] *= 1 - i / fade
peak = max(abs(v) for v in out) or 1.0
out = [math.tanh(2.2 * v / peak) / math.tanh(2.2) for v in out]
pcm = b"".join(struct.pack("<h", int(max(-1.0, min(1.0, v * 0.85)) * 32767)) for v in out)


def chunk(tag, data):
    return tag + struct.pack("<I", len(data)) + data + (b"\0" if len(data) & 1 else b"")


fmt = struct.pack("<HHIIHH", 1, 1, RATE, RATE * 2, 2, 16)
info = b"INFO" + chunk(b"INAM", b"First Light\0") + chunk(b"IART", b"nyrf\0")
body = chunk(b"fmt ", fmt) + chunk(b"LIST", info) + chunk(b"data", pcm)
open(sys.argv[1], "wb").write(b"RIFF" + struct.pack("<I", 4 + len(body)) + b"WAVE" + body)
print("%s: %.1f s, %d bytes" % (sys.argv[1], N / RATE, 12 + len(body)))
