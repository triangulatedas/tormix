#!/usr/bin/env python3
"""Make recordings with known notes, to score the note finder with (tools/score_notes.py):
random tunes and chords, played by a General MIDI soundfont through fluidsynth.

    python3 tools/make_note_recordings.py GeneralUser-GS.sf2 [--out build/note-recordings]

Three sets, the same every time for the same soundfont:
  tuning   the finder's constants were chosen on these: change it with these
  tunes    the same instruments, other tunes
  unseen   other instruments: look at these last, to see that a change holds in general

Each recording is <one|many>-<instrument>-<number>.wav, with its notes in a .json of the same
name: [[start, end, key, velocity], ...] in seconds. A recording of your own scored with those
names in a folder of its own works too.
"""
import argparse
import array
import json
import os
import random
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

# Instrument: (GM program from 0, lowest keys of its bass, chords and melody)
CHORDS = {
    "piano": (0, (36, 53, 67)), "epiano": (4, (36, 53, 67)), "organ": (16, (36, 53, 67)),
    "nylon": (24, (40, 50, 62)), "steel": (25, (40, 50, 62)), "cleangtr": (27, (40, 50, 62)),
    "strings": (48, (36, 53, 67)),
}
# Instrument: (GM program from 0, (lowest key, range in scale steps))
LINES = {
    "bass": (33, (28, 12)), "pickbass": (34, (28, 12)), "voice": (53, (52, 12)), "sax": (65, (50, 12)),
    "flute": (73, (62, 12)), "violin": (40, (57, 14)), "lead": (81, (55, 14)), "trumpet": (56, (55, 10)),
    "pianomel": (0, (50, 14)),
}
UNSEEN_CHORDS = {
    "brightpno": (1, (36, 53, 67)), "epiano2": (5, (36, 53, 67)), "harpsi": (6, (36, 53, 67)),
    "vibes": (11, (53, 60, 72)), "jazzgtr": (26, (40, 50, 62)), "mutedgtr": (28, (40, 50, 62)),
}
UNSEEN_LINES = {
    "acbass": (32, (28, 12)), "fretless": (35, (28, 12)), "cello": (42, (38, 14)), "clarinet": (71, (52, 14)),
    "oboe": (68, (60, 12)), "horn": (60, (45, 12)), "square": (80, (55, 14)), "altosax": (66, (50, 12)),
    "jazzlead": (26, (50, 14)),
}
SETS = {
    "tuning": (CHORDS, LINES, (1, 2)),
    "tunes": (CHORDS, LINES, (21,)),
    "unseen": (UNSEEN_CHORDS, UNSEEN_LINES, (31, 32)),
}
MAJOR = [0, 2, 4, 5, 7, 9, 11]


def scale(root, step):
    return root + 12 * (step // 7) + MAJOR[step % 7]


def tidy(notes):
    """In order; a key struck again ends its note before, and never twice at once."""
    out = []
    for start, end, key, velocity in sorted(notes):
        if any(abs(start - n[0]) < 0.06 and n[2] == key for n in out):
            continue
        for n in out:
            if n[2] == key and n[1] > start - 0.01:
                n[1] = start - 0.01
        out.append([start, end, key, velocity])
    return [n for n in out if n[1] - n[0] > 0.06]


def chords(r, low, middle, high):
    """12 bars: a bass note, a triad (held, repeated or broken) and a melody."""
    notes, t, root = [], 0.3, r.randrange(12)
    bass, triad, tune = (k + (root - k) % 12 for k in (low, middle, high))
    for bar in range(12):
        step, beat = r.choice([0, 3, 4, 5, 1, 2]), r.uniform(0.4, 0.65)
        notes.append((t, t + beat * 3.7, scale(bass, step), r.randint(60, 105)))
        for n in (0, 2, 4):
            key = scale(triad, step + n)
            if bar % 3 == 0:
                notes.append((t + r.uniform(0, 0.012), t + beat * 3.6, key, r.randint(50, 95)))
            elif bar % 3 == 1:
                for q in (0, 2):
                    notes.append((t + q * beat + r.uniform(0, 0.012), t + (q + 1.7) * beat, key, r.randint(50, 95)))
            else:
                notes.append((t + (n / 2 + 1) * beat, t + 3.8 * beat, key, r.randint(50, 95)))
        q = 0
        while q < 4:
            beats = min(r.choice([0.5, 0.5, 1, 1, 2]), 4 - q)
            if r.random() < 0.85:
                notes.append((t + q * beat, t + (q + beats * 0.92) * beat, scale(tune, r.randrange(0, 9)), r.randint(65, 115)))
            q += beats
        t += 4 * beat
    return tidy(notes)


def line(r, low, steps):
    """60 notes and rests, one at a time, from staccato to legato."""
    notes, t, step, root = [], 0.3, steps // 2, r.randrange(12)
    for _ in range(60):
        length = r.choice([0.15, 0.25, 0.25, 0.4, 0.5, 0.8])
        if r.random() < 0.12:
            t += length
            continue
        if r.random() > 0.2:
            step = max(0, min(steps, step + r.choice([-3, -2, -1, -1, 1, 1, 2, 4])))
        notes.append((t, t + length * r.choice([0.7, 0.95, 0.98]), scale(low + (root - low) % 12, step), r.randint(60, 115)))
        t += length
    return tidy(notes)


def write_midi(path, program, notes, detune):
    """Format 0, a tick a millisecond; `detune` in semitones, as pitch bend."""
    bend = 8192 + int(detune / 2 * 8192)
    events = [(0, 0, bytes([0xC0, program])), (0, 1, bytes([0xE0, bend & 127, bend >> 7]))]
    for start, end, key, velocity in notes:
        events.append((round(start * 1000), 3, bytes([0x90, key, velocity])))
        events.append((round(end * 1000), 2, bytes([0x80, key, 64])))
    data, now = b"\0\xff\x51\x03" + (500000).to_bytes(3, "big"), 0
    for at, _, message in sorted(events, key=lambda e: e[:2]):
        wait, delta = at - now, []
        while True:
            delta.insert(0, (wait & 127) | (128 if delta else 0))
            wait >>= 7
            if not wait:
                break
        data += bytes(delta) + message
        now = at
    data += b"\0\xff\x2f\0"
    with open(path, "wb") as f:
        f.write(b"MThd" + struct.pack(">IHHH", 6, 0, 1, 500) + b"MTrk" + struct.pack(">I", len(data)) + data)


def silent(wav):
    with open(wav, "rb") as f:
        data = f.read()
    start = data.index(b"data") + 8
    samples = array.array("f", data[start:start + (len(data) - start) // 4 * 4])
    return max(samples, default=0) < 1e-3


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("soundfont")
    ap.add_argument("--out", default="build/note-recordings")
    args = ap.parse_args()
    if not os.path.isfile(args.soundfont):
        sys.exit(f"no soundfont {args.soundfont}")

    def record(job):
        folder, kind, name, program, keys, number = job
        r = random.Random(f"{name}{number}")
        notes = (chords if kind == "many" else line)(r, *keys)
        base = os.path.join(folder, f"{kind}-{name}-{number}")
        write_midi(base + ".mid", program, notes, r.choice([0, 0, 0.2, -0.3]))
        with open(base + ".json", "w") as f:
            json.dump(notes, f)
        subprocess.run(["fluidsynth", "-ni", "-q", "-g", "0.5", "-r", "48000", "-O", "float", "-T", "wav", "-F", base + ".wav",
                        args.soundfont, base + ".mid"], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return base if silent(base + ".wav") else None  # a soundfont without that instrument

    jobs = []
    for name, (many, one, numbers) in SETS.items():
        folder = os.path.join(args.out, name)
        os.makedirs(folder, exist_ok=True)
        for kind, instruments in (("many", many), ("one", one)):
            jobs += [(folder, kind, i, program, keys, n) for i, (program, keys) in instruments.items() for n in numbers]
    with ThreadPoolExecutor(min(8, os.cpu_count() or 1)) as pool:
        quiet = [b for b in pool.map(record, jobs) if b]
    if quiet:
        sys.exit(f"{len(quiet)} of {len(jobs)} recordings are silent: the soundfont lacks those instruments ({quiet[0]}...)")
    print(f"{len(jobs)} recordings in {args.out}")


if __name__ == "__main__":
    main()
