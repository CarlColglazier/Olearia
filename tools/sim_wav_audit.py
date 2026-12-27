#!/usr/bin/env python3
"""Render --wav outputs for every build/sim/sim_* binary and audit audio health."""

import glob
import math
import os
import struct
import subprocess
import sys
import wave


def audit_wav(path: str):
    with wave.open(path, "rb") as w:
        nch, sw, sr, nf = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
        raw = w.readframes(nf)
    if sw != 2 or nf == 0:
        return False, f"unexpected format sw={sw} nf={nf}"
    samples = struct.unpack(f"<{nf * nch}h", raw)
    vals = [s / 32768.0 for s in samples]
    peak = max(abs(x) for x in vals)
    rms = math.sqrt(sum(x * x for x in vals) / len(vals))
    dc = sum(vals) / len(vals)
    clips = sum(1 for x in vals if abs(x) >= 0.999)

    issues = []
    if rms < 1e-4:
        issues.append(f"silent (rms={rms:.5f})")
    if abs(dc) > 0.08:
        issues.append(f"high DC ({dc:+.4f})")
    if clips > 0:
        issues.append(f"clipped ({clips} samples)")

    msg = f"rms={rms:.4f} peak={peak:.4f} dc={dc:+.5f} clips={clips}"
    if issues:
        return False, f"{msg} | FAIL: {', '.join(issues)}"
    return True, msg


def main() -> int:
    bins = sorted(
        p for p in glob.glob("build/sim/sim_*")
        if os.path.isfile(p) and os.access(p, os.X_OK) and not p.endswith(".o")
    )
    if not bins:
        print("No simulator binaries found in build/sim/sim_* (run `make sim` first).", file=sys.stderr)
        return 1

    failed = 0
    for sim_bin in bins:
        name = os.path.basename(sim_bin)[4:]
        wav_path = f"build/sim/{name}.wav"
        res = subprocess.run([sim_bin, "--wav", wav_path], capture_output=True, text=True)
        if res.returncode != 0:
            print(f"[FAIL] {name:12s} | sim exit={res.returncode}")
            failed += 1
            continue
        ok, stats = audit_wav(wav_path)
        tag = "OK  " if ok else "FAIL"
        print(f"[{tag}] {name:12s} | {stats}")
        if not ok:
            failed += 1

    print(f"[WAV AUDIT] checked={len(bins)} failed={failed}")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
