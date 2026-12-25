#!/usr/bin/env python3
"""Write assets/ui/hold_music.wav: the built-in melody of a held call.

A small lounge tune written for sosip, in the manner of the answering
machines of the 2000s: electric piano, pad, bass, a flute-like lead and a tiny
drum machine. 16 bars that loop without a seam; 8 kHz mono, as the telephone
line carries it. Run from anywhere: python assets/make_hold_music.py
"""
import array
import math
import random
import wave
from pathlib import Path

RATE, BPM, BARS = 8000, 100, 16
BEAT = 60 / BPM
TOTAL = round(BARS * 4 * BEAT * RATE)
mix = [0.0] * TOTAL

CHORDS = [  # bass note, then the piano's voicing (MIDI)
    (48, (64, 67, 71, 74)), (45, (64, 67, 72, 76)), (50, (65, 69, 72, 76)), (43, (65, 69, 71, 76)),
    (52, (62, 67, 71, 74)), (45, (61, 67, 71, 76)), (50, (65, 69, 72, 77)), (43, (65, 69, 71, 74)),
    (53, (64, 69, 72, 76)), (46, (62, 68, 72, 74)), (52, (62, 67, 71, 76)), (45, (61, 67, 70, 76)),
    (50, (65, 69, 72, 76)), (43, (65, 68, 71, 76)), (48, (64, 67, 71, 74)), (43, (65, 69, 72, 74)),
]
LEAD = [  # per bar: (beat, length in beats, MIDI note)
    [(0, 1.5, 79), (1.5, .5, 76), (2, 1.75, 74)], [(0.5, .5, 72), (1, 1, 76), (2, 1.5, 81)],
    [(0, 1, 77), (1, .5, 76), (1.5, 2, 74)], [(0.5, .5, 71), (1, .5, 74), (1.5, 2, 79)],
    [(0, 1.5, 78), (1.5, .5, 79), (2, 1.5, 74)], [(0, .75, 76), (1, .75, 73), (2, 1.5, 79)],
    [(0, .5, 77), (.5, .5, 81), (1, 2.5, 84)], [(0, 1, 83), (1.5, .5, 79), (2, 1.5, 77)],
    [(0, 2, 76), (2.5, .5, 77), (3, 1, 81)], [(0, 1.5, 80), (1.5, .5, 77), (2, 1.5, 74)],
    [(0, 1, 79), (1, 1, 78), (2, 1.5, 74)], [(0.5, .5, 73), (1, .5, 76), (1.5, 2, 82)],
    [(0, 1.5, 81), (1.5, .5, 77), (2, 1.5, 74)], [(0, .5, 76), (.5, .5, 74), (1, 2, 71)],
    [(0, 3, 72)], [(1, .5, 74), (1.5, .5, 77), (2, 1.5, 79)],
]


def add(at: float, seconds: float, voice):
    """Mix voice(t) in from `at` seconds; what runs past the end starts the loop."""
    start = round(at * RATE)
    for i in range(round(seconds * RATE)):
        mix[(start + i) % TOTAL] += voice(i / RATE)


def hz(midi: float) -> float:
    return 440 * 2 ** ((midi - 69) / 12)


def edges(t: float, length: float, attack: float, release: float) -> float:
    return max(0.0, min(1.0, t / attack, (length - t) / release))


def piano(at, length, midi, level):
    f, end = 2 * math.pi * hz(midi), length + .25
    add(at, end, lambda t: level * edges(t, end, .004, .2) * math.exp(-2.2 * t)
        * math.sin(f * t + 1.1 * math.exp(-5 * t) * math.sin(2 * f * t)))


def pad(at, length, midi, level):
    f, end = hz(midi), length + .4
    add(at, end, lambda t: level * edges(t, end, .35, .5) * sum(
        math.sin(2 * math.pi * f * d * t) + .3 * math.sin(4 * math.pi * f * d * t) for d in (.997, 1.003)))


def bass(at, length, midi, level):
    # The line cuts everything below 300 Hz: the overtones carry the note.
    f = 2 * math.pi * hz(midi)
    add(at, length, lambda t: level * edges(t, length, .006, .05) * math.exp(-1.5 * t)
        * (math.sin(f * t) + .8 * math.sin(2 * f * t) + .5 * math.sin(3 * f * t) + .25 * math.sin(4 * f * t)))


def lead(at, length, midi, level):
    f, end = 2 * math.pi * hz(midi), length + .08
    add(at, end, lambda t: level * edges(t, end, .04, .1)
        * (math.sin(f * t + .035 * min(1, t * 3) * f / 100 * math.sin(2 * math.pi * 5.2 * t))
           + .22 * math.sin(2 * f * t) + .08 * math.sin(3 * f * t)))


noise = random.Random(2000)


def hat(at, level, decay):
    last = [0.0]

    def voice(t):
        now = noise.uniform(-1, 1)
        out, last[0] = now - last[0], now
        return level * math.exp(-t * decay) * out
    add(at, .12, voice)


def rim(at, level):
    add(at, .05, lambda t: level * math.exp(-90 * t) * (math.sin(2 * math.pi * 1700 * t) + math.sin(2 * math.pi * 820 * t)))


for bar in range(BARS):
    root, voicing = CHORDS[bar]
    beat = lambda b: (bar * 4 + b) * BEAT  # noqa: B023
    for b, n in ((0, 1.2), (1.5, .9), (2.5, 1.2)):
        for k, m in enumerate(voicing):
            piano(beat(b) + k * .006, n * BEAT, m, .075)
    for m in voicing[:3]:
        pad(beat(0), 4 * BEAT, m, .018)
    for b, n, m in ((0, 1.4, root), (1.5, .45, root), (2, 1.4, root + 7), (3.5, .45, root)):
        bass(beat(b), n * BEAT, m, .13)
    for b, n, m in LEAD[bar]:
        lead(beat(b), n * BEAT, m, .15)
    for half in range(8):
        hat(beat(half / 2), .035 if half % 2 else .02, 45)
    for b in (0, 1.5, 3) if bar % 2 == 0 else (1, 2.5):
        rim(beat(b), .06)

peak = max(abs(v) for v in mix)
data = array.array("h", (round(v / peak * 22000) for v in mix))
target = Path(__file__).resolve().parent / "ui" / "hold_music.wav"
with wave.open(str(target), "wb") as out:
    out.setnchannels(1)
    out.setsampwidth(2)
    out.setframerate(RATE)
    out.writeframes(data.tobytes())
rms = math.sqrt(sum(v * v for v in data) / len(data))
print(f"{TOTAL / RATE:.1f} s, {target.stat().st_size} bytes, rms {rms:.0f}")
