#!/usr/bin/env python3
"""Score the note finder (libaudio's find_notes) on recordings with known notes
(tools/make_note_recordings.py).

    cmake --build build --target find_notes
    python3 tools/score_notes.py build/note-recordings/tuning [--only piano] [--details]
    python3 tools/score_notes.py build/note-recordings/tuning --only one-bass --as many

A note is found when its key is right and it starts within --within seconds (0.05). Per instrument:
  P       how much of what was found is right      R    how much of what was played was found
  F       both in one number (1 = perfect)
  ends    of the notes found, how many end about right (within 50 ms, or a fifth of the note)
  octave  wrong notes one or more octaves from one that starts there
  late    how late the notes found start, on average
"""
import argparse
import collections
import glob
import json
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor


def finder(given):
    """The program: given, else built in one of the usual build folders next to this script."""
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    for path in [given] if given else [os.path.join(repo, b, "tests", "find_notes") for b in ("build", "build-linux")]:
        if os.access(path, os.X_OK):
            return path
    sys.exit("no find_notes: build it (cmake --build build --target find_notes) or give --finder PATH")


def match(played, found, within):
    """{index in played: index in found}, each found note used once."""
    pairs, used = {}, set()
    for i, (start, _, key, _) in enumerate(played):
        near = [(abs(n[0] - start), j) for j, n in enumerate(found) if j not in used and n[2] == key and abs(n[0] - start) <= within]
        if near:
            pairs[i] = min(near)[1]
            used.add(pairs[i])
    return pairs


def details(name, played, found, pairs):
    """What the wrong notes are, against the notes sounding there, and which were missed."""
    kinds, right = collections.Counter(), set(pairs.values())
    for j, n in enumerate(found):
        if j in right:
            continue
        there = [p for p in played if p[0] - 0.05 <= n[0] <= p[1] + 0.15]
        if not there:
            kinds["in silence"] += 1
        elif any(p[2] == n[2] for p in there):
            kinds["same key again"] += 1
        else:
            kinds[f"{min((n[2] - p[2] for p in there), key=abs):+d} keys"] += 1
    print(f"{name}: {len(played)} played, {len(found)} found, {len(pairs)} right")
    print("  wrong: ", ", ".join(f"{k} x{c}" for k, c in kinds.most_common(10)) or "none")
    print("  missed:", ", ".join(f"key {p[2]} at {p[0]:.2f}" for i, p in enumerate(played) if i not in pairs) or "none")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder")
    ap.add_argument("--only", default="", help="recordings with this in their name")
    ap.add_argument("--as", dest="voices", choices=["one", "many"], help="find them this way, not as their name says")
    ap.add_argument("--within", type=float, default=0.05)
    ap.add_argument("--details", action="store_true", help="list each recording's mistakes")
    ap.add_argument("--finder", help="the find_notes program")
    args = ap.parse_args()
    program = finder(args.finder)
    wavs = sorted(w for w in glob.glob(os.path.join(glob.escape(args.folder), "*.wav")) if args.only in os.path.basename(w))
    if not wavs:
        sys.exit(f"no recordings in {args.folder}")

    def find(wav):
        voices = args.voices or os.path.basename(wav).split("-")[0]
        out = subprocess.run([program, voices, wav], capture_output=True, text=True, check=True).stdout
        return [(float(a), float(b), int(k), int(v)) for a, b, k, v in (row.split() for row in out.splitlines())]

    with ThreadPoolExecutor(4) as pool:  # the finder itself uses every core
        results = list(pool.map(find, wavs))
    sums = collections.defaultdict(collections.Counter)
    for wav, found in zip(wavs, results):
        name = os.path.basename(wav)[:-4]
        kind, instrument = name.split("-")[:2]
        with open(wav[:-4] + ".json") as f:
            played = json.load(f)
        pairs = match(played, found, args.within)
        right = set(pairs.values())
        if args.details:
            details(name, played, found, pairs)
        for row in ((kind, "ALL"), (kind, instrument)):
            s = sums[row]
            s["played"] += len(played)
            s["found"] += len(found)
            s["right"] += len(pairs)
            for i, j in pairs.items():
                start, end = played[i][:2]
                s["late"] += found[j][0] - start
                s["ends"] += abs(found[j][1] - end) < max(0.05, 0.2 * (end - start))
            s["octave"] += sum(1 for j, n in enumerate(found) if j not in right and any(
                abs(n[0] - p[0]) < 0.05 and n[2] != p[2] and (n[2] - p[2]) % 12 == 0 for p in played))
    print(f"{'':16}     P     R     F  ends  octave   late")
    for (kind, instrument), s in sorted(sums.items()):
        right, any_right = s["right"], max(1, s["right"])
        print(f"{kind:5}{instrument:11} {right / max(1, s['found']):.3f} {right / max(1, s['played']):.3f} "
              f"{2 * right / max(1, s['played'] + s['found']):.3f}  {s['ends'] / any_right:.2f}  {s['octave']:6} {s['late'] / any_right * 1000:+4.0f} ms")


if __name__ == "__main__":
    main()
