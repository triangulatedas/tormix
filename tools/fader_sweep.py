#!/usr/bin/env python3
"""Step one fader through fixed positions so its dB readout can be noted in
Universal Control. Uses tormix-cli; restores the fader to 0 (-inf) at the end.

    python3 tools/fader_sweep.py [--param mix.main.input.23.level] [--hold 5]
"""
import argparse
import subprocess
import sys
import time

STEPS = [68, 64, 60, 56, 52, 51, 50, 48, 44, 40, 36, 32, 28, 24, 20, 16, 12, 8, 4, 2, 1]


def set_value(cli, param, value):
    r = subprocess.run([cli, "set", param, f"{value:.6f}"], capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stderr.strip(), file=sys.stderr)
    return r.returncode == 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cli", default="build/apps/tormix-cli/tormix-cli")
    ap.add_argument("--param", default="mix.main.input.23.level")
    ap.add_argument("--hold", type=float, default=5.0)
    a = ap.parse_args()
    try:
        for i, k in enumerate(STEPS, 1):
            v = k / 68
            ok = set_value(a.cli, a.param, v)
            print(f"step {i:2d}: {k:2d}/68 = {v:.4f}{'' if ok else '  (FAILED)'}", flush=True)
            time.sleep(a.hold)
    finally:
        set_value(a.cli, a.param, 0.0)
        print("restored to 0 (-inf)", flush=True)


if __name__ == "__main__":
    main()
