# Measures sound packs, so choosing and levelling sounds starts from numbers instead of guesses.
#
#   python tools/audio/catalogue.py --out docs/audio "Tactical=C:/staging/Tactical Shooter Pack" "Stride=G:/.../Stride (Footsteps)"
#   python tools/audio/catalogue.py --out docs/audio --append "LoW=C:/staging/Lord of War"
#
# Each argument is <pack label>=<folder>; every .wav/.flac/.ogg under the folder is read (never written). For each file:
#   length, format, integrated loudness (BS.1770, LUFS) and the loudest 400 ms (max momentary, the useful level of a one-shot),
#   true peak (4x oversampled, dBTP), crest factor (peak over RMS), band balance (below 250 Hz / 250 Hz-4 kHz / above 4 kHz),
#   spectral centroid, attack (10 % to 90 % of the first hit's peak), tail (the first hit's peak until it falls 60 dB, or the end),
#   onsets, and the hit regions (start-end of each hit: what a sound event's "start"/"end" pick out of a multi-hit recording),
#   with a plain-language description built from those numbers.
# Writes <out>/catalogue.csv (one row per file) and <out>/CATALOGUE.md (per folder tables). Paths are pack-relative: the
# payloads stay on the Drive, only their names and numbers are in git.
import argparse
import csv
import os
import sys
from pathlib import Path

import numpy as np
import pyloudnorm as pyln
import soundfile as sf
from scipy.signal import resample_poly

EXTS = {".wav", ".flac", ".ogg"}
COLUMNS = ["pack", "file", "seconds", "rate", "channels", "format", "lufs_i", "lufs_m_max", "dbtp", "crest_db",
           "low_pct", "mid_pct", "high_pct", "centroid_hz", "attack_ms", "tail_s", "hits", "regions", "description"]


def db(x, floor=-150.0):
    return float(max(floor, 20.0 * np.log10(max(float(x), 1e-12))))


def k_weighted_power(x, rate):
    # The BS.1770 K-weighting (pyloudnorm's two filters), then the per-sample channel-summed power.
    meter = pyln.Meter(rate)
    y = x.copy()
    for f in meter._filters.values():
        y = np.stack([f.apply_filter(y[:, c]) for c in range(y.shape[1])], axis=1)
    weights = np.array([1.0, 1.0, 1.0, 1.41, 1.41][: y.shape[1]] + [1.0] * max(0, y.shape[1] - 5))
    return (y * y * weights[None, :]).sum(axis=1), meter


def max_momentary(power, rate):
    w = int(0.4 * rate)
    if len(power) < w:
        return -0.691 + 10.0 * np.log10(max(power.sum() / w, 1e-20))
    c = np.concatenate([[0.0], np.cumsum(power)])
    hop = max(1, int(0.01 * rate))
    ms = (c[w::hop] - c[:-w:hop][: len(c[w::hop])]) / w
    return float(-0.691 + 10.0 * np.log10(max(ms.max(), 1e-20)))


def envelope_db(mono, rate, win_ms=5.0):
    n = max(1, int(rate * win_ms / 1000.0))
    frames = len(mono) // n
    if frames == 0:
        return np.array([db(np.abs(mono).max() if len(mono) else 0.0)]), n
    e = np.sqrt((mono[: frames * n].reshape(frames, n) ** 2).mean(axis=1))
    return 20.0 * np.log10(np.maximum(e, 1e-9)), n


def onsets_and_regions(env, hop, rate):
    # Hits, from the 5 ms envelope: a hit starts where the level rises 12 dB above its recent minimum (within 45 dB of the file's
    # peak); a new hit needs the last one to have decayed 20 dB below its own peak first (rattles inside one movement stay one hit).
    # A region runs from 5 ms before the hit to the next hit, or to where it fell 50 dB below its peak.
    peak = env.max()
    on = []
    hit_peak = None
    low = env[0]
    decayed = True
    for i in range(1, len(env)):
        v = env[i]
        if hit_peak is not None:
            hit_peak = max(hit_peak, v)
            if v < hit_peak - 20.0:
                decayed = True
        if decayed:
            low = min(low, v)
            if v > peak - 45.0 and v - low > 12.0:
                on.append(i)
                hit_peak, decayed, low = v, False, v
        else:
            low = v
    if not on and len(env):
        on = [int(np.argmax(env > peak - 45.0))]
    regions = []
    for k, i in enumerate(on):
        end = on[k + 1] if k + 1 < len(on) else len(env)
        seg = env[i:end]
        top = int(np.argmax(seg))
        below = np.nonzero(seg[top:] < seg[top] - 50.0)[0]
        stop = i + top + (int(below[0]) if len(below) else len(seg) - top)
        regions.append((max(0.0, i * hop / rate - 0.005), stop * hop / rate))
    return [max(0.0, i * hop / rate - 0.005) for i in on], regions


def describe(m):
    words = []
    c = m["centroid_hz"]
    words.append("dark" if c < 800 else "warm" if c < 2500 else "bright" if c < 5000 else "very bright")
    if m["low_pct"] >= 40:
        words.append("heavy low end")
    elif m["low_pct"] < 8:
        words.append("thin low end")
    a = m["attack_ms"]
    words.append("sharp transient" if a < 3 else "quick attack" if a < 25 else "soft onset")
    if m["crest_db"] >= 22:
        words.append("very peaky")
    elif m["crest_db"] < 11:
        words.append("dense / compressed")
    t = m["tail_s"]
    words.append("dry" if t < 0.15 else "short tail" if t < 0.6 else "medium tail" if t < 2.0 else "long tail")
    if m["hits"] > 1:
        words.append(f"{m['hits']} hits")
    if m["dbtp"] > -0.1:
        words.append("touches full scale")
    return ", ".join(words)


def measure(path):
    info = sf.info(str(path))
    x, rate = sf.read(str(path), dtype="float64", always_2d=True)
    n, ch = x.shape
    mono = x.mean(axis=1)
    peak = np.abs(x).max() if n else 0.0
    rms = np.sqrt((x * x).mean()) if n else 0.0
    tp = 0.0
    for c in range(ch):
        tp = max(tp, np.abs(resample_poly(x[:, c], 4, 1)).max() if n > 32 else np.abs(x[:, c]).max())
    power, meter = k_weighted_power(x, rate)
    lufs_i = meter.integrated_loudness(x) if n >= int(0.4 * rate) else float("nan")
    spec = np.abs(np.fft.rfft(mono * np.hanning(n))) ** 2 if n > 16 else np.zeros(2)
    freqs = np.fft.rfftfreq(n, 1.0 / rate) if n > 16 else np.zeros(2)
    total = spec.sum() or 1.0
    env, hop = envelope_db(mono, rate)
    onsets, regions = onsets_and_regions(env, hop, rate)
    # Attack and tail of the first hit, from a finer (1 ms) envelope: attack 10 % -> 90 % of the hit's first 150 ms peak, tail from
    # that peak until it falls 60 dB (or the hit ends).
    fine, fh = envelope_db(mono, rate, 1.0)
    first = int(onsets[0] * rate / fh) if onsets else 0
    end = int(onsets[1] * rate / fh) if len(onsets) > 1 else len(fine)
    seg = fine[first:end] if end > first else fine
    pk = int(np.argmax(seg[: max(1, int(0.15 * rate / fh))]))
    lin = 10.0 ** (seg[: pk + 1] / 20.0)
    top = lin.max() if len(lin) else 1.0
    a10 = int(np.argmax(lin >= 0.1 * top)) if len(lin) else 0
    a90 = int(np.argmax(lin >= 0.9 * top)) if len(lin) else 0
    after = np.nonzero(seg[pk:] < seg[pk] - 60.0)[0]
    tail = (after[0] if len(after) else len(seg) - pk) * fh / rate
    m = {
        "seconds": round(n / rate, 3), "rate": rate, "channels": ch, "format": info.subtype,
        "lufs_i": round(lufs_i, 1) if np.isfinite(lufs_i) else "",
        "lufs_m_max": round(max_momentary(power, rate), 1),
        "dbtp": round(db(tp), 2), "crest_db": round(db(peak) - db(rms), 1),
        "low_pct": round(100.0 * spec[freqs < 250].sum() / total, 1),
        "mid_pct": round(100.0 * spec[(freqs >= 250) & (freqs < 4000)].sum() / total, 1),
        "high_pct": round(100.0 * spec[freqs >= 4000].sum() / total, 1),
        "centroid_hz": round(float((freqs * spec).sum() / total)),
        "attack_ms": round(max(0, a90 - a10) * fh * 1000.0 / rate, 1),
        "tail_s": round(tail, 3), "hits": len(onsets),
        "regions": " ".join(f"{s:.3f}-{e:.3f}" for s, e in regions),
    }
    m["description"] = describe(m)
    return m


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--append", action="store_true", help="keep the rows of other packs already in catalogue.csv")
    ap.add_argument("packs", nargs="+", help="<label>=<folder>")
    args = ap.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    rows = []
    labels = set()
    for spec in args.packs:
        label, _, folder = spec.partition("=")
        labels.add(label)
        root = Path(folder)
        files = sorted(p for p in root.rglob("*") if p.suffix.lower() in EXTS and p.is_file() and not p.name.startswith("._"))
        print(f"{label}: {len(files)} files", flush=True)
        for i, p in enumerate(files):
            try:
                m = measure(p)
            except Exception as e:  # a broken file is listed, not fatal
                m = {"description": f"unreadable: {e}"}
            rows.append({"pack": label, "file": p.relative_to(root).as_posix(), **m})
            if (i + 1) % 50 == 0:
                print(f"  {i + 1}/{len(files)}", flush=True)
    csv_path = out / "catalogue.csv"
    if args.append and csv_path.exists():
        with open(csv_path, newline="", encoding="utf-8") as f:
            rows = [r for r in csv.DictReader(f) if r["pack"] not in labels] + rows
    rows.sort(key=lambda r: (r["pack"], r["file"].lower()))
    with open(csv_path, "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=COLUMNS, extrasaction="ignore")
        w.writeheader()
        w.writerows(rows)
    write_markdown(out / "CATALOGUE.md", rows)
    print(f"{len(rows)} rows -> {csv_path}")


def write_markdown(path, rows):
    lines = ["# Sound catalogue", "",
             "Generated by `tools/audio/catalogue.py` (do not edit by hand). Loudness is the loudest 400 ms (LUFS, max momentary);",
             "peak is true peak (dBTP). Regions are the hits inside a file, in seconds, for a sound event's `start`/`end`.", ""]
    folder = None
    for r in rows:
        key = r["pack"] + " / " + (os.path.dirname(r["file"]) or ".")
        if key != folder:
            folder = key
            lines += ["", f"## {key}", "", "| File | Length | Loudness | Peak | Hits | Description |", "|---|---|---|---|---|---|"]
        lines.append(f"| {os.path.basename(r['file'])} | {r.get('seconds', '')} s | {r.get('lufs_m_max', '')} | "
                     f"{r.get('dbtp', '')} | {r.get('hits', '')} | {r.get('description', '')} |")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


if __name__ == "__main__":
    sys.exit(main())
