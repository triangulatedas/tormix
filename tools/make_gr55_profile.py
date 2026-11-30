#!/usr/bin/env python3
"""Write the built-in Roland GR-55 profile (libmidi/profiles/gr-55.json).

Guitar mode only. Sources:
  Preset names: the "Preset Patch List" table in GR FloorBoard's midi.xml (the open-source
  GR-55 editor, https://sourceforge.net/projects/grfloorboard/, file midi.xml; 120 names
  per sound style, 01-1 to 40-3), checked against Roland's GR-55_PA.pdf and
  GR-55_Additional_PatchList.pdf (31-1 to 40-3).
  Program change ("FIX" map), from the user's GR-55 with PC TX on (2026-11-30): bank MSB
  and program change on a running index, LSB 0. User 01-1..99-3 = index 0-296 (MSB 0-2);
  presets LEAD, RHYTHM, OTHER 01-1..40-3 = index 2048-2407 (MSB 16-18).
  The unit's order is LEAD, RHYTHM, OTHER, USER. User patches have no fixed names: Tormix
  reads them from the unit (Tools > SysEx), numbered here until then.

    python3 tools/make_gr55_profile.py path/to/midi.xml libmidi/profiles
"""
import argparse
import os
import xml.etree.ElementTree as ET

from tormix_profile import write_profile

STYLES = ["LEAD", "RHYTHM", "OTHER"]
USER_PATCHES = 297
PRESET_FIRST = 2048


def number(k):
    """Patch index within a style (0-based) -> "01-1"."""
    return f"{k // 3 + 1:02}-{k % 3 + 1}"


def preset_names(midi_xml):
    root = ET.parse(midi_xml).getroot()
    for el in root.iter("DATA"):
        if el.get("abbr") == "Preset Patch List":
            lists = [[p.get("desc") for p in sub if p.tag == "PARAM"] for sub in el if sub.tag == "DATA"]
            if len(lists) < 3 or any(len(l) != 120 for l in lists[:3]):
                raise SystemExit("unexpected Preset Patch List shape")
            return dict(zip(STYLES, lists))
    raise SystemExit("no Preset Patch List in " + midi_xml)


def patch(index, name):
    return [index // 128, 0, index % 128, name, ""]


def gr55(midi_xml):
    names = preset_names(midi_xml)
    groups = []
    for s, style in enumerate(STYLES):
        groups.append({"name": style, "drums": False, "patches": [
            patch(PRESET_FIRST + s * 120 + k, f"{number(k)} {n}") for k, n in enumerate(names[style])]})
    groups.append({"name": "USER", "drums": False,
                   "patches": [patch(k, number(k)) for k in range(USER_PATCHES)]})
    return {
        "format": "tormix-instrument", "version": 1,
        "id": "gr-55", "name": "Roland GR-55", "manufacturer": "Roland",
        "ports": ["GR-55"], "channel": 1,
        "volumeCc": False, "panCc": False, "programChange": True, "bank": "msb+lsb",
        "source": "Preset names: GR FloorBoard midi.xml, checked against GR-55_PA.pdf; "
                  "bank MSB + PC on an index: user 0-296, presets 2048-2407 (captured from the unit)",
        "groups": groups,
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("midi_xml")
    ap.add_argument("outdir")
    args = ap.parse_args()
    p = gr55(args.midi_xml)
    path = os.path.join(args.outdir, f"{p['id']}.json")
    print(f"{path}: {write_profile(p, path)} patches")


if __name__ == "__main__":
    main()
