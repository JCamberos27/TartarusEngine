# Performance budget and the refactor's gate

The engine targets **60 fps at 1080p on a mid-range PC** (GTX 1660 / RTX 3060 class): p99 frame time ≤ 16.6 ms on
the benchmark scenes, for mid-size levels with under 20 animated characters.

## Frame budget (16.6 ms)

| Slice | Budget | Bench bucket |
|---|---|---|
| Simulation (gameplay systems) | ≤ 3.0 ms | `cpu.sim` |
| Animation | ≤ 1.5 ms | (inside `cpu.sim` until Phase 5 splits it) |
| Physics | ≤ 2.0 ms, overlapped with other work | `cpu.physics` |
| Render CPU (extract, cull, submit) | ≤ 4.0 ms | `cpu.render` |
| GPU | ≤ 12.0 ms | `gpu.frame` |

The CPU slices run in parallel once the job system lands (Phase 2), so their sum may exceed the frame. What has to
fit is the main thread's critical path.

## The gate

`tools/perf/local-gate.ps1` runs before every refactor PR merges, on the reference PC:

1. `--unit-tests` with `TARTARUS_REQUIRE_ASSETS=1`: a test skipped for missing content fails.
2. `--smoke-test` with `TARTARUS_GOLDEN=check`: each scene's Scene view on frame 95, shrunk to 480 px, against
   `tests/golden/<scene>.png`. More than 0.5 % of pixels moving more than 24 levels fails the scene; the picture
   that failed is written to `tests/golden/failed/`.
3. `--editor-tests`, every suite including `scenes:` (CI skips it: no assets there).
4. `--perf-bench` over the benchmark scenes (`tools/perf/run-bench.ps1`), then `tools/perf/perf_gate.py` against
   `tests/perf/baseline.csv`.

### Perf thresholds

A scene/phase regresses when a stat is worse by **both** margins:

| Stat | Relative | Absolute |
|---|---|---|
| p50 | 5 % | 0.15 ms |
| p95 | 5 % | 0.25 ms |
| p99 | 15 % | 1.0 ms |

Any p99 over 16.6 ms fails regardless. Measured run-to-run noise on the reference PC is about ±3 % on p50/p95, up to
9 % on p95 of the Forest edit phase, which is why the absolute margins exist.

### Recording a new baseline or new golden images

Only when a change is meant to move the numbers or the look:

```powershell
powershell -File tools\perf\run-bench.ps1 -Out build\perf\b1   # three times: b1, b2, b3
python tools\perf\perf_gate.py --make-baseline tests\perf\baseline.csv build\perf\b1\bench.csv build\perf\b2\bench.csv build\perf\b3\bench.csv
```

```powershell
$env:TARTARUS_GOLDEN = "update"; Start-Process build\Release\TartarusEngine.exe --smoke-test -Wait; Remove-Item env:TARTARUS_GOLDEN
```

The baseline keeps the frame-time rows of three runs; the gate takes the median of each stat across them.

## Profiling

Release and editor builds carry Tracy (`TARTARUS_PROFILE`, on by default; off for shipping builds). Run the
[Tracy 0.11.1 viewer](https://github.com/wolfpld/tracy/releases/tag/v0.11.1) and connect to localhost while the
engine runs: every `PROFILE_SCOPE` shows as a zone on the timeline. The client collects nothing until a viewer
connects, and listens on localhost only.
