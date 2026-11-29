#!/usr/bin/env python3
"""Convert the INTEGRA-7 patch cache from cubase_patchnames (integra-7.json) into an
Open Quantum Mixer instrument profile (libmidi/profiles/integra-7.json).

The source lists every preset the INTEGRA-7 reported over sysex, with its program
change sequence as six hex digits: bank MSB, bank LSB, program (0-based).

    python3 tools/convert_cubase_patchnames.py ../cubase_patchnames/src/integra-7.json \
        libmidi/profiles/integra-7.json

Studio Sets are left out: they are user memory on the INTEGRA-7 and are selected on
the control channel, not a part's channel. Only preset (factory) sets are taken.
"""
import argparse
import json

from oqm_profile import write_profile

# Roland's own spelling of the categories (the source uses enum names).
CATEGORY_NAMES = {
    "Unassigned": "",
    "Accordion_Harmonica": "Accordion/Harmonica",
    "Bell_Mallet": "Bell/Mallet",
    "Plucked_Stroke": "Plucked/Stroke",
    "Vox_Choir": "Vox/Choir",
    "Synth_Pad_Strings": "Synth Pad/Strings",
    "Synth_Seq_Pop": "Synth Seq/Pop",
    "Beat_Groove": "Beat&Groove",
    "Sound_FX": "Sound FX",
}

# Groups in the order the INTEGRA-7 itself lists its banks; sets keep their source order.
BANK_ORDER = [
    ("SuperNatural Tone Bank", "SuperNATURAL"),
    ("PCM Tone Bank", "PCM"),
    ("GM2 Tone Bank", "GM2"),
    ("SuperNatural Expansion Bank", "SuperNATURAL Expansion"),
    ("PCM Expansion Bank", "PCM Expansion"),
    ("SRX Expansion Bank", "SRX"),
]
SKIP_BANKS = {"Studio Sets"}


def category(name):
    return CATEGORY_NAMES.get(name, name.replace("_", " "))


def convert(src):
    banks = {tb["name"]: tb for tb in src["tone_banks"] if tb}
    unknown = set(banks) - {b for b, _ in BANK_ORDER} - SKIP_BANKS
    if unknown:
        raise SystemExit(f"unknown tone banks in source: {sorted(unknown)}")

    groups = []
    seen = set()
    for bank, short in BANK_ORDER:
        tb = banks.get(bank)
        if not tb:
            continue
        sets = [ps for ps in tb["patch_sets"] if ps.get("set_type", "Preset") == "Preset"]
        # Tones before drum kits within a bank, otherwise source order.
        sets.sort(key=lambda ps: ps.get("patch_mode") == "Drums")
        for ps in sets:
            patches = []
            for p in ps["patches"]:
                prog = p["program"]
                msb, lsb, pc = int(prog[0:2], 16), int(prog[2:4], 16), int(prog[4:6], 16)
                if (msb, lsb, pc) in seen:
                    continue
                seen.add((msb, lsb, pc))
                patches.append([msb, lsb, pc, p["patch_name"].strip(), category(p["category"])])
            if patches:
                groups.append({
                    "name": f"{short} / {ps['name']}",
                    "drums": ps.get("patch_mode") == "Drums",
                    "patches": patches,
                })
    return {
        "format": "oqm-instrument",
        "version": 1,
        "id": "integra-7",
        "name": "Roland INTEGRA-7",
        "manufacturer": "Roland",
        "ports": ["INTEGRA-7"],
        "volumeCc": True,
        "panCc": True,
        "programChange": True,
        "bank": "msb+lsb",
        "source": "Preset names read from an INTEGRA-7 over sysex with cubase_patchnames",
        "groups": groups,
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("source")
    ap.add_argument("output")
    args = ap.parse_args()
    with open(args.source, encoding="utf-8") as f:
        profile = convert(json.load(f))
    write_profile(profile, args.output)
    n = sum(len(g["patches"]) for g in profile["groups"])
    print(f"{args.output}: {len(profile['groups'])} groups, {n} patches")


if __name__ == "__main__":
    main()
