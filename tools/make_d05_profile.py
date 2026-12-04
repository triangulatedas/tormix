#!/usr/bin/env python3
"""Write the built-in Roland D-05 profile (libmidi/profiles/d-05.json) from Roland's
D-05_ParameterGuide_eng02_W.pdf (downloaded to vendor-docs/, not in the repo):

  MIDI Implementation, "Bank Select": MSB 87, LSB 0-7 = user banks U1-U8, LSB 8-13 =
  preset banks P1-P6; program 0-63 = patch 11-88 (row 1-8, number 1-8).
  Sound List (page 23 on): the preset patches by bank, 8 rows of 8, each marked W/D/S
  (Whole, Dual, Split). User patches have no fixed names: they are imported from a bulk
  dump (Tools > SysEx, one user bank per dump), numbered here until then.

    python3 tools/make_d05_profile.py vendor-docs/D-05_ParameterGuide_eng02_W.pdf libmidi/profiles
Needs pypdf (a scratch venv is fine).
"""
import argparse
import json
import os
import re

from pypdf import PdfReader

from tormix_profile import write_profile

MODES = {"W": "Whole", "D": "Dual", "S": "Split"}


def preset_banks(pdf):
    """[(bank title, [(name, mode) x 64])] for P1-P6, from the Sound List."""
    reader = PdfReader(pdf)
    text = "\n".join(p.extract_text() or "" for p in reader.pages)
    start = text.index("Preset Patches")
    lines = [l.strip() for l in text[start:].splitlines()]
    banks, current, pending, in_table = [], None, [], False
    for line in lines:
        m = re.match(r"^P(\d) \((.*)\)$", line)
        if m:
            if current:
                banks.append(current)
            current = (f"P{m.group(1)}: {m.group(2).split(':', 1)[-1].strip()}", [])
            pending, in_table = [], False  # what was between the banks (reverb tables) isn't a name
            continue
        if current is None:
            continue
        if line.startswith("No."):
            in_table = True
            continue
        if not in_table:
            continue
        if len(current[1]) == 64 and len(banks) == 5:  # the last bank is complete
            break
        if not line or line.startswith("No.") or line.startswith("BANK") or re.fullmatch(r"\d", line):
            continue
        if line.startswith("===") or re.fullmatch(r"\d+", line):
            continue
        # "Name (D)" on one line, or "Name" then "(D)".
        m = re.match(r"^(.*?)\s*\(([WDS])\)$", line)
        if m:
            name = (m.group(1) or " ".join(pending)).strip()
            pending = []
            if len(current[1]) < 64:
                current[1].append((name, MODES[m.group(2)]))
        else:
            pending.append(line)
    if current:
        banks.append(current)
    banks = banks[:6]
    for title, patches in banks:
        if len(patches) != 64:
            raise SystemExit(f"{title}: found {len(patches)} patches, expected 64")
    return banks


D50_CODE = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz1234567890-"


def user_bank_names(path):
    """The 64 patch names in a D-05/D-50 bulk dump of one user bank (.syx; DT1 or DAT,
    model 14, 3-byte addresses; patch k's name: 18 chars at 02-00-00 + k*448 + 384)."""
    with open(path, "rb") as f:
        data = f.read()
    mem = {}
    i = 0
    while i < len(data):
        if data[i] != 0xF0:
            i += 1
            continue
        j = data.index(0xF7, i)
        m = data[i:j + 1]
        i = j + 1
        if len(m) < 10 or m[1] != 0x41 or m[3] != 0x14 or m[4] not in (0x12, 0x42):
            continue
        body = m[5:-2]
        if (sum(body) + m[-2]) % 128:
            raise SystemExit(f"{path}: bad checksum")
        at = (body[0] << 14) | (body[1] << 7) | body[2]
        for k, b in enumerate(body[3:]):
            mem[at + k] = b
    names = []
    for k in range(64):
        at = (2 << 14) + k * 448 + 384
        try:
            names.append("".join(D50_CODE[mem[at + c]] for c in range(18)).rstrip())
        except KeyError:
            raise SystemExit(f"{path}: patch {k + 1} is missing; dump the whole bank")
    return names


def imported_user_banks(path):
    """{bank 0-7: [64 names]} from a D-05 profile imported in Tormix (bank MSB 87, LSB 0-7)."""
    with open(path, encoding="utf-8") as f:
        prof = json.load(f)
    banks = {}
    for g in prof.get("groups", []):
        for msb, lsb, program, name, *_ in g["patches"]:
            if msb == 87 and 0 <= lsb <= 7:
                banks.setdefault(lsb, [None] * 64)[program] = name
    return {b: names for b, names in banks.items() if all(n is not None for n in names)}


def d05(pdf, factory=None, factory_profile=None):
    from_profile = imported_user_banks(factory_profile) if factory_profile else {}
    groups = []
    for u in range(8):
        dump = os.path.join(factory, f"U{u + 1}.syx") if factory else None
        if dump and os.path.exists(dump):
            names = user_bank_names(dump)
            title = f"U{u + 1}: User {u + 1} (factory)"
        elif u in from_profile:
            names = from_profile[u]
            title = f"U{u + 1}: User {u + 1} (factory)"
        else:
            names = [f"U{u + 1}-{n // 8 + 1}{n % 8 + 1}" for n in range(64)]
            title = f"U{u + 1}: User {u + 1}"
        groups.append({"name": title, "drums": False,
                       "patches": [[87, u, n, names[n], ""] for n in range(64)]})
    for b, (title, patches) in enumerate(preset_banks(pdf)):
        groups.append({"name": title, "drums": False,
                       "patches": [[87, 8 + b, n, name, mode] for n, (name, mode) in enumerate(patches)]})
    return {
        "format": "tormix-instrument", "version": 1,
        "id": "d-05", "name": "Roland D-05", "manufacturer": "Roland",
        "ports": ["D-05"],
        "volumeCc": True, "panCc": False, "programChange": True, "bank": "msb+lsb",
        "source": "D-05 Parameter Guide: bank MSB 87, LSB 0-7 user U1-U8, 8-13 preset P1-P6; Sound List",
        "groups": groups,
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pdf")
    ap.add_argument("outdir")
    ap.add_argument("--factory", help="folder with U1.syx .. U8.syx (factory user banks)")
    ap.add_argument("--factory-profile", help="a D-05 list imported in Tormix with the factory user banks")
    args = ap.parse_args()
    p = d05(args.pdf, args.factory, args.factory_profile)
    path = os.path.join(args.outdir, f"{p['id']}.json")
    print(f"{path}: {write_profile(p, path)} patches")


if __name__ == "__main__":
    main()
