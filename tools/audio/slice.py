# Finds the regions sound events play out of longer recordings, as recorded (nothing is edited: the engine plays a
# [start, end] region of the original file).
#
#   python tools/audio/slice.py steps <file.wav> --gap 0.4 --max 0.45 --n 16
#       A footstep sequence (a walk or a run recorded in one take): each step's onset, a region from just before it to
#       just before the next (at most --max seconds), the --n most even in level, spread over the take. JSON takes.
#   python tools/audio/slice.py hits <file.wav> [--floor 40]
#       Every hit: onset, peak dBFS and the quiet that follows it. For chopping a foley take by hand.
#
# Needs numpy and soundfile.
import argparse
import json
import sys

import numpy as np
import soundfile as sf


def envelope(path, hop_s=0.005):
    x, sr = sf.read(path, always_2d=True)
    m = np.abs(x).max(axis=1)
    hop = max(1, int(sr * hop_s))
    n = len(m) // hop
    peak = m[: n * hop].reshape(n, hop).max(axis=1)
    return 20.0 * np.log10(np.maximum(peak, 1e-7)), hop_s, len(m) / sr


def onsets(env, hop, min_gap, floor_db):
    # A rise of 9 dB over the last 30 ms, above the take's peak minus floor_db, at least min_gap after the last one.
    top = env.max()
    look = max(1, int(0.03 / hop))
    out = []
    for i in range(look, len(env)):
        if env[i] < top - floor_db:
            continue
        if env[i] - env[i - look : i].min() < 9.0:
            continue
        t = i * hop
        if out and t - out[-1] < min_gap:
            continue
        # Back to where the rise starts.
        j = i
        while j > 0 and env[j - 1] < env[j] - 0.5 and i - j < look:
            j -= 1
        out.append(j * hop)
    return out


def cmd_steps(a):
    env, hop, length = envelope(a.file)
    ons = [t for t in onsets(env, hop, a.gap, a.floor) if a.skip <= t <= length - a.skip]
    regions = []
    for k, t in enumerate(ons):
        nxt = ons[k + 1] if k + 1 < len(ons) else length
        start = max(0.0, t - 0.012)
        end = min(t + a.max, nxt - 0.015, length)
        if end - start < 0.08:
            continue
        i0, i1 = int(start / hop), int(end / hop)
        regions.append((start, end, float(env[i0:i1].max())))
    if not regions:
        print("[]")
        return
    levels = np.array([r[2] for r in regions])
    med = float(np.median(levels))
    # The even ones: within 4 dB of the take's median step.
    keep = [r for r in regions if abs(r[2] - med) <= a.spread]
    if len(keep) > a.n:
        idx = np.linspace(0, len(keep) - 1, a.n).round().astype(int)
        keep = [keep[i] for i in idx]
    takes = [{"file": a.name or a.file, "start": round(s, 3), "end": round(e, 3)} for s, e, _ in keep]
    print(json.dumps(takes, indent=2))
    print(f"# {len(ons)} onsets, {len(regions)} regions, kept {len(keep)}, median peak {med:.1f} dBFS", file=sys.stderr)


def cmd_hits(a):
    env, hop, length = envelope(a.file)
    ons = onsets(env, hop, a.gap, a.floor)
    for k, t in enumerate(ons):
        nxt = ons[k + 1] if k + 1 < len(ons) else length
        seg = env[int(t / hop) : int(nxt / hop)]
        print(f"{t:7.3f}  peak {seg.max():6.1f} dBFS  next {nxt:7.3f}")
    print(f"# {length:.3f} s", file=sys.stderr)


def main():
    p = argparse.ArgumentParser()
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("steps")
    s.add_argument("file")
    s.add_argument("--name", help="the path to write in the takes (project-relative)")
    s.add_argument("--gap", type=float, default=0.4)
    s.add_argument("--max", type=float, default=0.45)
    s.add_argument("--n", type=int, default=16)
    s.add_argument("--floor", type=float, default=30.0)
    s.add_argument("--spread", type=float, default=4.0)
    s.add_argument("--skip", type=float, default=0.3)
    h = sub.add_parser("hits")
    h.add_argument("file")
    h.add_argument("--gap", type=float, default=0.05)
    h.add_argument("--floor", type=float, default=40.0)
    a = p.parse_args()
    {"steps": cmd_steps, "hits": cmd_hits}[a.cmd](a)


if __name__ == "__main__":
    main()
