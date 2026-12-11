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
#   4. --perf-bench over tools\perf\run-bench.ps1's scenes, then perf_gate.py against tests\perf\baseline.csv
param(
    [string]$Exe = "build\Release\TartarusEngine.exe",
    [switch]$SkipEditor,
    [switch]$SkipPerf
)
$ErrorActionPreference = "Stop"
$root = Resolve-Path (Join-Path $PSScriptRoot "..\..")
Set-Location $root
$out = Join-Path $root "build\gate"
New-Item -ItemType Directory -Force $out | Out-Null
if (Get-Process TartarusEngine -ErrorAction SilentlyContinue) { throw "close TartarusEngine first: the gate needs the GPU to itself" }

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
    powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "run-bench.ps1") -Out (Join-Path $out "perf") -Exe $Exe
    $bench = $LASTEXITCODE
    python (Join-Path $PSScriptRoot "perf_gate.py") --baseline (Join-Path $root "tests\perf\baseline.csv") --run (Join-Path $out "perf\bench.csv")
    $results["perf"] = if ($bench -ne 0) { "bench $bench" } else { $LASTEXITCODE }
}

$failed = @($results.Keys | Where-Object { $results[$_] -ne 0 })
Write-Host ""
Write-Host $(if ($failed.Count) { "LOCAL GATE: FAIL ($($failed -join ', '))" } else { "LOCAL GATE: PASS" })
exit $failed.Count
