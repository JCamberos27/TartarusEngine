# Runs --perf-bench over the refactor's benchmark set, one scene at a time, and writes each run's log plus one
# combined CSV (TARTARUS_PERF_CSV rows) to -Out. Used to record tests/perf/baseline.csv and by local-gate.ps1.
#
# -Runs N benches the set N times, round-robin (every scene once, then every scene again): a slow stretch of the
# machine (clocks, thermals, a background task) then lands on one run of several scenes, not on every run of one
# scene, and perf_gate.py's median per scene drops it. -Only limits the set to the named scene files (e.g.
# smoke_play_controller.json) and -Append adds to -Out's CSV instead of starting a new one: local-gate.ps1 reruns
# only the scenes that flagged that way.
#
# The engine is a GUI-subsystem binary in Release: a bare call returns at once (#351), so every run goes through
# Start-Process -Wait. Runs are strictly sequential: two at once share the GPU and both read slow.
#
#   powershell -File tools\perf\run-bench.ps1 -Out build\perf\run1
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$Exe = "build\Release\TartarusEngine.exe",
    [string[]]$Scenes = @(
        "tests\smoke-scenes\smoke_lighting.json",
        "tests\smoke-scenes\smoke_decals.json",
        "tests\smoke-scenes\smoke_shadow_budget.json",
        "tests\smoke-scenes\smoke_play_controller.json",
        "project\Scenes\TestRange.json",
        "project\Scenes\Forest.json"
    ),
    [int]$Runs = 1,
    [string[]]$Only = @(),
    [switch]$Append,
    [int]$TimeoutMinutes = 20
)
$ErrorActionPreference = "Stop"
$root = Resolve-Path (Join-Path $PSScriptRoot "..\..")
Set-Location $root
if (-not (Test-Path $Exe)) { throw "no engine at $Exe - build Release first" }
if (Get-Process TartarusEngine -ErrorAction SilentlyContinue) {
    throw "TartarusEngine is already running: close it first, it would share the GPU with the bench"
}
New-Item -ItemType Directory -Force $Out | Out-Null
$csv = Join-Path (Resolve-Path $Out) "bench.csv"
if ((Test-Path $csv) -and -not $Append) { Remove-Item $csv }
$env:TARTARUS_PERF_CSV = $csv

$Only = @($Only | ForEach-Object { $_ -split "," } | Where-Object { $_ }) # "a,b" when passed through -File
if ($Only.Count) {
    $Scenes = @($Scenes | Where-Object { $Only -contains [IO.Path]::GetFileName($_) })
    if (-not $Scenes.Count) { throw "-Only matched none of the scenes: $($Only -join ', ')" }
}
$failed = 0
for ($run = 1; $run -le $Runs; $run++) {
    foreach ($scene in $Scenes) {
        if (-not (Test-Path $scene)) { if ($run -eq 1) { Write-Host "SKIP $scene (not found)" }; continue }
        $name = [IO.Path]::GetFileNameWithoutExtension($scene)
        $tag = if ($Append) { "$name.re$run" } elseif ($Runs -gt 1) { "$name.$run" } else { $name }
        $log = Join-Path $Out "$tag.log"
        $sw = [Diagnostics.Stopwatch]::StartNew()
        $p = Start-Process -FilePath $Exe -ArgumentList "--perf-bench", $scene -NoNewWindow -PassThru `
            -RedirectStandardOutput $log -RedirectStandardError (Join-Path $Out "$tag.err.log")
        $null = $p.Handle # read the handle now, or ExitCode stays empty once the process is gone
        if (-not $p.WaitForExit($TimeoutMinutes * 60 * 1000)) {
            Stop-Process -Id $p.Id -Force
            Write-Host "FAIL $tag timed out after $TimeoutMinutes min"
            $failed++
            continue
        }
        Write-Host ("{0,-30} exit {1}  {2:n0} s" -f $tag, $p.ExitCode, $sw.Elapsed.TotalSeconds)
        if ($p.ExitCode -ne 0) { $failed++ }
    }
}
Write-Host "CSV: $csv"
exit $failed
