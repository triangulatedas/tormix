#!/usr/bin/env python3
"""Make recordings of a synthetic singer with known notes, to score the note finder with
(tools/score_notes.py): scoops up into notes, vibrato, glides, breath, consonants, notes a
little out of tune, and a room's noise and hum.

    python3 tools/make_sung_recordings.py [--out build/note-recordings]
    python3 tools/score_notes.py build/note-recordings/sung

Two sets, the same every time: change the finder with `sung`, then see that it holds on
`sung-check` (other tunes). Four voices, each in a quiet room (noise at -60 dB) and a noisy one
(-42 dB). The files are as tools/make_note_recordings.py makes them. Needs numpy.
"""
import argparse
import json
import os
import random
import struct

import numpy as np

RATE = 48000
MAJOR = [0, 2, 4, 5, 7, 9, 11]
VOICES = {"bassv": 41, "tenor": 50, "alto": 57, "soprano": 62}  # the lowest key
ROOMS = {"quiet": -60, "noisy": -42}  # dB
SETS = {"sung": (1, 2, 3), "sung-check": (11, 12, 13)}
FORMANTS = {"a": (800, 1200, 2600), "e": (450, 1900, 2600), "o": (450, 800, 2600), "i": (300, 2200, 2900), "u": (330, 750, 2500)}


def write_wav(path, samples):
    data = samples.astype("<f4").tobytes()
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 3, 1, RATE, RATE * 4, 4, 32))
        f.write(b"data" + struct.pack("<I", len(data)) + data)


def tune(r, low):
    """45 notes and rests: [start, end, key, velocity]."""
    notes, t, step = [], 0.4, 4
    for _ in range(45):
        length = r.choice([0.2, 0.3, 0.3, 0.45, 0.6, 1.0])
        if r.random() < 0.15:
            t += length
            continue
        if r.random() > 0.2:
            step = max(0, min(10, step + r.choice([-4, -2, -1, -1, 1, 1, 2, 4])))
        notes.append([t, t + length * r.choice([0.85, 0.97, 1.0]), low + 12 * (step // 7) + MAJOR[step % 7], r.randint(60, 110)])
        t += length
    return notes


def sing(seed, low, noise_db):
    r, noise = random.Random(seed), np.random.default_rng(seed)
    notes = tune(r, low)
    n = int((notes[-1][1] + 0.6) * RATE) if notes else RATE
    out, before = np.zeros(n), None
    for start, end, key, velocity in notes:
        a, b = int(start * RATE), min(n, int((end + 0.03) * RATE))
        t = np.arange(b - a) / RATE
        # The pitch, in cents from the key: a little off, sliding into place, then vibrato.
        off = r.gauss(0, 12)
        slide = -r.choice([0, 60, 150, 250]) * np.exp(-t / 0.035)
        if before and start - before[0] < 0.03:  # legato: from the note before
            slide = (before[1] - key) * 100 * np.exp(-t / 0.02)
        vibrato = r.uniform(20, 70) * np.clip((t - 0.2) / 0.25, 0, 1) * np.sin(2 * np.pi * r.uniform(5, 6.2) * t)
        hz = 440 * 2 ** ((key - 69) / 12 + (off + slide + vibrato) / 1200)
        phase = 2 * np.pi * np.cumsum(hz) / RATE
        formants = FORMANTS[r.choice("aeiou")]
        tone = np.zeros(b - a)
        for h in range(1, 36):
            at = hz * h
            if at.max() > 9000:
                break
            vowel = sum(w / (1 + ((at - c) / width) ** 2) for c, width, w in zip(formants, (90, 120, 180), (1, 0.6, 0.3)))
            tone += np.sin(h * phase + h) * h ** -1.0 * vowel + 0.15 * np.sin(h * phase) * h ** -1.6
        level = np.clip(t / r.uniform(0.015, 0.06), 0, 1) * np.clip((end + 0.03 - start - t) / 0.05, 0, 1) * (velocity / 110) ** 2
        out[a:b] += (tone + 0.03 * noise.standard_normal(b - a)) * level  # with breath
        if r.random() < 0.5:  # a consonant just before
            c = max(0, a - int(r.uniform(0.03, 0.08) * RATE))
            out[c:a] += 0.09 * np.diff(noise.standard_normal(a - c + 1)) * np.hanning(a - c)
        before = (end, key)
    out *= 0.35 / max(1e-9, np.abs(out).max())
    rumble = np.cumsum(noise.standard_normal(n))
    rumble -= np.convolve(rumble, np.ones(2001) / 2001, "same")
    hum = np.sin(2 * np.pi * 50 * np.arange(n) / RATE)
    out += 10 ** (noise_db / 20) * (0.6 * noise.standard_normal(n) + 0.8 * rumble / rumble.std() + 0.5 * hum)
    return out, notes


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default="build/note-recordings")
    args = ap.parse_args()
    count = 0
    for name, seeds in SETS.items():
        folder = os.path.join(args.out, name)
        os.makedirs(folder, exist_ok=True)
        for voice, low in VOICES.items():
            for seed in seeds:
                for room, noise_db in ROOMS.items():
                    samples, notes = sing(seed * 100 + low, low, noise_db)
                    base = os.path.join(folder, f"one-{voice}{room}-{seed}")
                    write_wav(base + ".wav", samples)
                    with open(base + ".json", "w") as f:
                        json.dump(notes, f)
                    count += 1
    print(f"{count} recordings in {args.out}")


if __name__ == "__main__":
    main()
