"""Writing Open Quantum Mixer instrument profiles (libmidi/profiles/*.json).

The format is described in libmidi/src/profile_file.cpp. Written one patch per line so
diffs stay small and the files stay readable.
"""
import json


def write_profile(profile, path):
    with open(path, "w", encoding="utf-8") as f:
        f.write("{\n")
        for k, v in profile.items():
            if k == "groups":
                continue
            f.write(f"  {json.dumps(k)}: {json.dumps(v, ensure_ascii=False)},\n")
        groups = profile.get("groups", [])
        f.write('  "groups": [\n')
        for gi, g in enumerate(groups):
            f.write(f'    {{"name": {json.dumps(g["name"], ensure_ascii=False)}, '
                    f'"drums": {json.dumps(g.get("drums", False))}, "patches": [\n')
            for pi, p in enumerate(g["patches"]):
                comma = "," if pi + 1 < len(g["patches"]) else ""
                f.write(f"      {json.dumps(p, ensure_ascii=False)}{comma}\n")
            f.write("    ]}" + ("," if gi + 1 < len(groups) else "") + "\n")
        f.write("  ]\n}\n")
    return sum(len(g["patches"]) for g in groups)
