# The refactor's local gate: what every refactor PR must pass on the reference PC before it merges, on top of CI.
# CI runs on software GL without the Drive's assets, so it can't see frame times, real-GPU pictures or the scenes
# that load external content; this script covers those.
#
#   powershell -File tools\perf\local-gate.ps1            # full gate
#   powershell -File tools\perf\local-gate.ps1 -SkipEditor # without the ~20 min editor UI suite
#
# Steps (each one's log is under build\gate\):
#   1. --unit-tests with TARTARUS_REQUIRE_ASSETS=1 (a test skipped for missing content fails)
#   2. --smoke-test with TARTARUS_GOLDEN=check (tests/golden)
#   3. --editor-tests, all suites including scenes:
#   4. --perf-bench over tools\perf\run-bench.ps1's scenes, -PerfRuns times round-robin, then perf_gate.py against
#      tests\perf\baseline.csv on the median of the runs. A scene that still fails is benched -PerfRuns more times
#      and judged again on all its runs: a real regression stays, a slow stretch of the machine washes out.
param(
    [string]$Exe = "build\Release\TartarusEngine.exe",
    [int]$PerfRuns = 3,
    [switch]$SkipEditor,
    [switch]$SkipPerf
)
$ErrorActionPreference = "Stop"
$root = Resolve-Path (Join-Path $PSScriptRoot "..\..")
Set-Location $root
$out = Join-Path $root "build\gate"
New-Item -ItemType Directory -Force $out | Out-Null
# The perf steps need the GPU to themselves; the correctness steps share it. Another checkout's engine (a worktree's)
# counts too: it competes for the same GPU.
if (-not $SkipPerf -and (Get-Process TartarusEngine -ErrorAction SilentlyContinue)) { throw "close TartarusEngine first: the gate needs the GPU to itself" }

$results = [ordered]@{}
function Invoke-Engine([string]$name, [string[]]$arguments, [hashtable]$envVars, [int]$minutes) {
    foreach ($k in $envVars.Keys) { Set-Item "env:$k" $envVars[$k] }
    $log = Join-Path $out "$name.log"
    $p = Start-Process -FilePath $Exe -ArgumentList $arguments -NoNewWindow -PassThru -RedirectStandardOutput $log `
        -RedirectStandardError (Join-Path $out "$name.err.log")
    $null = $p.Handle
    $ok = $p.WaitForExit($minutes * 60 * 1000)
    if (-not $ok) { Stop-Process -Id $p.Id -Force }
    foreach ($k in $envVars.Keys) { Remove-Item "env:$k" -ErrorAction SilentlyContinue }
    $code = if ($ok) { $p.ExitCode } else { "timeout" }
    $script:results[$name] = $code
    Write-Host ("{0,-14} {1}" -f $name, $(if ($code -eq 0) { "PASS" } else { "FAIL ($code) - $log" }))
}

Invoke-Engine "unit-tests" @("--unit-tests") @{ TARTARUS_REQUIRE_ASSETS = "1" } 15
Invoke-Engine "smoke-golden" @("--smoke-test") @{ TARTARUS_GOLDEN = "check"; TARTARUS_GOLDEN_DIR = (Join-Path $root "tests\golden") } 15
if (-not $SkipEditor) { Invoke-Engine "editor-tests" @("--editor-tests") @{} 40 }
if (-not $SkipPerf) {
    $perfOut = Join-Path $out "perf"
    $bench = Join-Path $PSScriptRoot "run-bench.ps1"
    $gate = @((Join-Path $PSScriptRoot "perf_gate.py"), "--baseline", (Join-Path $root "tests\perf\baseline.csv"),
        "--run", (Join-Path $perfOut "bench.csv"), "--flagged-out", (Join-Path $out "perf-flagged.txt"))
    powershell -NoProfile -ExecutionPolicy Bypass -File $bench -Out $perfOut -Exe $Exe -Runs $PerfRuns
    $benchFailed = $LASTEXITCODE
    python @gate
    $verdict = $LASTEXITCODE
    $flagged = @(Get-Content (Join-Path $out "perf-flagged.txt") -ErrorAction SilentlyContinue | Where-Object { $_ })
    if ($benchFailed -eq 0 -and $verdict -ne 0 -and $flagged.Count) {
        Write-Host ""
        Write-Host "perf: benching $($flagged -join ', ') $PerfRuns more times before failing"
        powershell -NoProfile -ExecutionPolicy Bypass -File $bench -Out $perfOut -Exe $Exe -Runs $PerfRuns -Append -Only ($flagged -join ",")
        $benchFailed = $LASTEXITCODE
        python @gate
        $verdict = $LASTEXITCODE
    }
    $results["perf"] = if ($benchFailed -ne 0) { "bench $benchFailed" } else { $verdict }
}

$failed = @($results.Keys | Where-Object { $results[$_] -ne 0 })
Write-Host ""
Write-Host $(if ($failed.Count) { "LOCAL GATE: FAIL ($($failed -join ', '))" } else { "LOCAL GATE: PASS" })
exit $failed.Count
