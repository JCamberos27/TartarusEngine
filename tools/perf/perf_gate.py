"""Compares a --perf-bench run against the stored baseline and fails on a frame-time regression.

    python tools/perf/perf_gate.py --baseline tests/perf/baseline.csv --run build/perf/run1/bench.csv
    python tools/perf/perf_gate.py --make-baseline tests/perf/baseline.csv build/perf/b1/bench.csv build/perf/b2/bench.csv ...

Both files are TARTARUS_PERF_CSV output (tools/perf/run-bench.ps1 writes one). Either may hold several runs
concatenated (header lines repeat); each stat then takes the median across them, which drops one noisy run. One run
per scene was not enough: a ~1 ms scene read 10-16 % slow in one run out of a few, with nothing changed.
--flagged-out writes the scene files that failed, one per line, for local-gate.ps1 to bench again.

A (scene, phase) regresses when a stat is worse than the baseline by BOTH the relative and the absolute margin:
the relative margin alone would flag 0.05 ms of noise on a 1 ms scene, the absolute one alone a real 20 % loss on
a 0.5 ms scene. p99 gets a looser margin, since 500 frames give it only 5 samples. Any p99 over the frame budget
(16.6 ms, 60 fps) also fails.
"""
import argparse
import csv
import statistics
import sys
from collections import defaultdict

STATS = ("p50", "p95", "p99")
REL = {"p50": 0.05, "p95": 0.05, "p99": 0.15}
ABS_MS = {"p50": 0.15, "p95": 0.25, "p99": 1.0}
BUDGET_MS = 16.6


def read(path):
    """{(scene, phase): {stat: [values, one per run]}} from the 'all' rows."""
    out = defaultdict(lambda: defaultdict(list))
    with open(path, newline="", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            if row.get("scene") == "scene" or row.get("row") != "all":
                continue  # a repeated header (concatenated runs) or a row of another kind
            key = (row["scene"], row["phase"])
            for s in STATS:
                if row.get(s):
                    out[key][s].append(float(row[s]))
    return out


def make_baseline(out_path, run_paths):
    """Concatenates runs into one baseline, keeping only the frame-time rows and the cpu./gpu. halves."""
    header, rows = None, []
    for path in run_paths:
        with open(path, newline="", encoding="utf-8") as f:
            for r in csv.reader(f):
                if r and r[0] == "scene":
                    header = header or r
                elif len(r) > 3 and (r[2] in ("all", "after2s") or
                                     (r[2] == "half" and (r[3].startswith("cpu.") or r[3].startswith("gpu.frame")))):
                    rows.append(r)
    with open(out_path, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(header)
        w.writerows(rows)
    print(f"wrote {out_path}: {len(run_paths)} file(s), {len(rows)} rows")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--baseline")
    ap.add_argument("--run")
    ap.add_argument("--make-baseline", nargs="+", metavar=("OUT", "RUN"))
    ap.add_argument("--budget-ms", type=float, default=BUDGET_MS)
    ap.add_argument("--flagged-out", help="write the scene files that failed here, one per line")
    args = ap.parse_args()
    if args.make_baseline:
        if len(args.make_baseline) < 2:
            ap.error("--make-baseline needs the output file and at least one run")
        return make_baseline(args.make_baseline[0], args.make_baseline[1:])
    if not args.baseline or not args.run:
        ap.error("--baseline and --run are required")

    base, run = read(args.baseline), read(args.run)
    if not run:
        print("perf gate: the run has no 'all' rows - did the bench run?")
        return 2

    failures = 0
    flagged = set()
    print(f"{'scene':<30} {'phase':<10} {'runs':>4} " + " ".join(f"{s:>21}" for s in STATS))
    for key in sorted(run):
        cells = []
        for s in STATS:
            now = statistics.median(run[key][s]) if run[key][s] else None
            was = statistics.median(base[key][s]) if base.get(key, {}).get(s) else None
            mark = " "
            if now is not None and was is not None:
                if now - was > ABS_MS[s] and now > was * (1 + REL[s]):
                    mark = "!"
                    failures += 1
                    flagged.add(key[0])
            if now is not None and s == "p99" and now > args.budget_ms:
                mark = "B"
                failures += 1
                flagged.add(key[0])
            if now is None:
                cells.append(f"{'-':>21}")
            elif was is None:
                cells.append(f"{now:8.3f} (new){'':>8}{mark}")
            else:
                cells.append(f"{was:7.3f} -> {now:7.3f}{(now / was - 1) * 100 if was else 0:+5.0f}%{mark}")
        runs = max(len(v) for v in run[key].values())
        print(f"{key[0]:<30} {key[1]:<10} {runs:>4} " + " ".join(cells))
    missing = sorted(set(base) - set(run))
    for key in missing:
        print(f"{key[0]:<30} {key[1]:<10} missing from the run")
    failures += len(missing)
    if args.flagged_out:
        with open(args.flagged_out, "w", encoding="utf-8") as f:
            f.writelines(f"{scene}\n" for scene in sorted(flagged))

    print()
    print("! = regressed past the margin, B = p99 over the frame budget")
    print(f"perf gate: {'FAIL' if failures else 'PASS'} ({failures} problem(s))")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
