#!/usr/bin/env python3
"""Write the built-in Alesis MidiVerb 4 profile (libmidi/profiles/midiverb-4.json) from
Alesis's documents (alesis.com/products/view/midiverb4; downloaded to vendor-docs/, not in
the repo):

  midiverb4_programchart.pdf: the 128 Preset programs, "NN Name Description Type"; names
  are up to 8 characters.
  midiverb_iv_refmanual.pdf, "Receiving Program Changes" (p. 58): with Program Change
  Enable "On", a program change recalls the same number in the current bank; "a Controller
  0 with a value of 0 will select the Preset bank, while a value of 1 or higher will select
  the User bank". User programs have no fixed names: numbered here until read from a dump.

    python3 tools/make_midiverb4_profile.py vendor-docs/midiverb4_programchart.pdf libmidi/profiles
Needs pypdf (a scratch venv is fine).
"""
import argparse
import os
import re

from pypdf import PdfReader

from tormix_profile import write_profile

NAME_LEN = 8


def preset_names(pdf):
    text = "\n".join(p.extract_text() or "" for p in PdfReader(pdf).pages)
    names = {}
    for line in text.splitlines():
        m = re.match(r"^(?:# NAME D T )?(\d{2,3}) (.+)$", line.strip())
        if not m or int(m.group(1)) > 127 or int(m.group(1)) in names:
            continue
        # The name is the first words that fit in 8 characters; the description follows.
        words = m.group(2).split()
        name = words[0]
        for w in words[1:]:
            if len(name) + 1 + len(w) > NAME_LEN:
                break
            name += " " + w
        names[int(m.group(1))] = name
    missing = [n for n in range(128) if n not in names]
    if missing:
        raise SystemExit(f"preset names missing: {missing}")
    return [names[n] for n in range(128)]


def midiverb4(pdf):
    presets = preset_names(pdf)
    return {
        "format": "tormix-instrument", "version": 1,
        "id": "midiverb-4", "name": "Alesis MidiVerb 4", "manufacturer": "Alesis",
        "ports": ["MidiVerb 4"],
        "volumeCc": False, "panCc": False, "programChange": True, "bank": "msb",
        "source": "Alesis MidiVerb 4 Program Chart; Reference Manual p. 58: CC0 0 = Preset bank, "
                  "1 = User bank (Program Change Enable On)",
        "groups": [
            {"name": "Preset", "drums": False,
             "patches": [[0, -1, n, f"{n:03} {presets[n]}", ""] for n in range(128)]},
            {"name": "User", "drums": False,
             "patches": [[1, -1, n, f"User {n:03}", ""] for n in range(128)]},
        ],
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pdf")
    ap.add_argument("outdir")
    args = ap.parse_args()
    p = midiverb4(args.pdf)
    path = os.path.join(args.outdir, f"{p['id']}.json")
    print(f"{path}: {write_profile(p, path)} patches")


if __name__ == "__main__":
    main()
