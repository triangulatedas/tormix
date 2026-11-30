#!/usr/bin/env python3
"""Write the built-in profiles for devices whose MIDI behaviour is small enough to type in
from Roland's documents (downloaded to vendor-docs/, not in the repo):

  MC-101  MC-101_MIDIImpleChart_eng03_W.pdf (v1.60): program change switches clips 0-15
          on a track's channel (scenes 0-127 on the control channel); no sysex, so tones
          can't be chosen over MIDI.
  SE-02   SE-02_MIDI_Imple_Chart_eng01_W.pdf: bank select CC0 "0-3: A, B, C, User",
          program 0-127; CC7 volume, no pan; knob CCs on page 2. Owner's manual: 384
          preset patches (A-C) and 128 user patches, shown by number only.
  TD-25   TD-25_MIDI_Implementation_Chart_e01_W.pdf: program change 0-35 (v1.10 and later)
          selects the kit; TD-25_SoundList_e01_W.pdf: 6 styles x 6 variations, variations
          4-6 are user kits. Program = (variation - 1) * 6 + style: all styles' variation 1
          first (PC 0 Custom Maple, 1 Rock Stage, ..., 6 Pop), checked on the unit. Pad notes: Roland's V-Drums default note map (the Parameter
          Guide lists the pads but not the numbers); 12 of them confirmed on the user's
          TD-25 (2026-11-30, USB, channel 10), which also sent CC 4 (hi-hat pedal) and
          CC 16/17/18 (snare/ride/AUX strike position).

    python3 tools/make_roland_profiles.py libmidi/profiles
"""
import argparse
import os

from tormix_profile import write_profile

MC101_CC = {
    1: "Modulation", 5: "Portamento Time", 7: "Volume", 10: "Pan", 11: "Expression",
    64: "Hold", 65: "Portamento", 66: "Sostenuto", 67: "Soft", 68: "Legato Foot Switch",
    71: "Resonance", 72: "Release Time", 73: "Attack Time", 74: "Cutoff", 75: "Decay Time",
    76: "Vibrato Rate", 77: "Vibrato Depth", 78: "Vibrato Delay",
    80: "FILTER Knob", 81: "MOD Knob", 82: "FX Knob", 83: "SOUND Knob",
    84: "Portamento Control", 91: "Reverb Send", 92: "Chorus Send",
}

# SE-02 MIDI Implementation Chart, page 2 ("CC# / Patch parameter").
SE02_CC = {
    5: "Glide", 9: "Glide Type", 13: "Wheel", 16: "XMOD O2>Filter", 17: "XMOD O3>Osc",
    18: "XMOD O3>PW", 19: "Osc 2 Range", 20: "Osc 2 Waveform", 21: "Osc Sync",
    22: "Osc 1 Range", 24: "Osc 1 Waveform", 25: "Osc 3 Range", 26: "Osc 3 Waveform",
    27: "Osc 1 Fine", 28: "Osc 2 Fine", 29: "Osc Env 1", 30: "Osc 3 Keyboard",
    31: "Osc XMOD to Mod Wheel", 41: "Mix Noise", 47: "Filter Attack 1", 48: "Mix Osc 1",
    49: "Mix Osc 2", 50: "Mix Osc 3", 51: "Mix Feedback", 52: "Filter Decay 1",
    53: "Filter Sustain 1", 56: "Filter Sustain 2", 57: "Filter Key Track 1/3",
    58: "Filter Key Track 2/3", 59: "Filter Contour", 60: "Filter Multi Trigger",
    61: "Filter Normal/Invert", 62: "Filter Release", 63: "Filter Gate/LFO",
    71: "Filter Emphasis", 73: "Filter Attack 2", 74: "Filter Cutoff", 75: "Filter Decay 2",
    80: "Mod Sensitivity", 81: "Dynamics", 82: "Delay Time", 83: "Delay Regen",
    84: "Aftertouch Sens 1", 85: "Aftertouch Sens 2", 87: "Bend Range", 91: "Delay Amount",
    102: "LFO Rate", 103: "LFO > Osc", 104: "LFO Wave", 105: "LFO > Filter",
    106: "LFO Mod Wheel Osc", 107: "LFO Mod Wheel Filter", 108: "LFO Mode", 109: "LFO Sync",
    112: "Octave Shift", 113: "Transpose", 114: "Transpose Switch", 115: "Patch Volume",
}

TD25_STYLES = [
    ("STANDARD", ["Custom Maple", "Pop", "Studio"]),
    ("ROCK", ["Rock Stage", "Hard Rock", "Vintage"]),
    ("METAL", ["Speed Metal", "Heavy", "Metal Live"]),
    ("JAZZ", ["Jazz Session", "Fusion", "Brushes"]),
    ("FUNK", ["Dry Funk", "Soul Jam", "RnB"]),
    ("ELECTRO", ["House 909", "Ambient 808", "Elec Drums"]),
]


def mc101():
    return {
        "format": "tormix-instrument", "version": 1,
        "id": "mc-101", "name": "Roland MC-101", "manufacturer": "Roland",
        "ports": ["MC-101"],
        "volumeCc": True, "panCc": True, "programChange": True, "bank": "none",
        "source": "MC-101 MIDI Implementation Chart v1.60: program change = clip 0-15 on the track channel",
        "groups": [{"name": "Clips (track channel)", "drums": False,
                    "patches": [[-1, -1, n, f"Clip {n + 1}", ""] for n in range(16)]}],
        "ccNames": {str(k): v for k, v in MC101_CC.items()},
    }


def se02():
    groups = []
    for msb, bank in enumerate(["A", "B", "C", "User"]):
        groups.append({"name": f"Bank {bank}" + (" (user)" if bank == "User" else ""), "drums": False,
                       "patches": [[msb, -1, n, f"{bank[0]}-{n + 1:03d}", ""] for n in range(128)]})
    return {
        "format": "tormix-instrument", "version": 1,
        "id": "se-02", "name": "Roland SE-02", "manufacturer": "Roland",
        "ports": ["SE-02"],
        "volumeCc": True, "panCc": False, "programChange": True, "bank": "msb",
        "source": "SE-02 MIDI Implementation Chart: CC0 0-3 = banks A, B, C, User; patches have numbers, not names",
        "groups": groups,
        "ccNames": {str(k): v for k, v in SE02_CC.items()},
    }


# Roland's V-Drums default note map. Confirmed on the unit: 36 38 40 43 44 45 46 48 51 52 55 26.
TD25_NOTES = {
    36: "Kick", 38: "Snare Head", 40: "Snare Rim", 37: "Snare XStick", 23: "Snare Brush",
    48: "Tom1 Head", 50: "Tom1 Rim", 45: "Tom2 Head", 47: "Tom2 Rim", 43: "Tom3 Head", 58: "Tom3 Rim",
    46: "HH Open Bow", 26: "HH Open Edge", 42: "HH Close Bow", 22: "HH Close Edge", 44: "HH Pedal",
    49: "Crash1 Bow", 55: "Crash1 Edge", 57: "Crash2 Bow", 52: "Crash2 Edge",
    51: "Ride Bow", 59: "Ride Edge", 53: "Ride Bell", 27: "AUX Head", 28: "AUX Rim",
    # Not Roland's default: the user's unit sends 21 for Crash2 Bow (their Pad Note Number
    # setting; a crash added on CRASH2). Harmless on default units, which never send 21.
    21: "Crash2 Bow",
}
TD25_CC = {4: "HH Pedal", 16: "Snare Position", 17: "Ride Position", 18: "AUX Position"}


def td25():
    patches = []
    for s, (style, presets) in enumerate(TD25_STYLES):
        for v in range(6):
            name = presets[v] if v < 3 else f"User Kit ({style.title()} {v + 1})"
            patches.append([-1, -1, v * 6 + s, name, style.title()])  # program: variation-major
    groups = [{"name": style.title(), "drums": True, "patches": [p for p in patches if p[4] == style.title()]}
              for style, _ in TD25_STYLES]
    return {
        "format": "tormix-instrument", "version": 1,
        "id": "td-25", "name": "Roland TD-25", "manufacturer": "Roland",
        "ports": ["TD-25"], "channel": 10,
        "volumeCc": False, "panCc": False, "programChange": True, "bank": "none",
        "source": "TD-25 MIDI Implementation Chart (program 0-35, v1.10+) and Sound List; program = (variation-1)*6 + style; "
                  "V-Drums default notes; kit order and notes confirmed on the unit (USB, ch 10)",
        "drumNotes": {str(k): v for k, v in sorted(TD25_NOTES.items())},
        "ccNames": {str(k): v for k, v in TD25_CC.items()},
        "groups": groups,
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("outdir")
    args = ap.parse_args()
    for make in (mc101, se02, td25):
        p = make()
        path = os.path.join(args.outdir, f"{p['id']}.json")
        print(f"{path}: {write_profile(p, path)} patches")


if __name__ == "__main__":
    main()
