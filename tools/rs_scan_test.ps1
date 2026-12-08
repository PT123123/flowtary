# Stage D acceptance: a fresh, batched, guarded C: scan with Flowtary's own
# indexer core. No pipe, no SYSTEM task, no system change: --scan-only writes a
# complete snapshot into a throwaway run directory and exits.
#
# Evidence: scan.log (JSON line + checkpoint lines), metrics/*.jsonl (the six
# machine counters sampled by the guard), summary.json (first/last deltas).
# Run through run_rs_scan_test.bat (one UAC prompt) or an elevated pwsh 7 shell.
#requires -Version 7.0
#requires -RunAsAdministrator
[CmdletBinding()]
param(
    [string]$IndexerExe = '',
    [ValidateRange(10000, 1000000)][int]$BatchRecords = 200000,
    [ValidateRange(0, 10000)][int]$BatchGapMs = 100,
    # Reuse an existing run directory to exercise partial-index resume.
    [string]$RunDirectory = ''
)
$ErrorActionPreference = 'Stop'
$repoRoot = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
if (-not $IndexerExe) { $IndexerExe = Join-Path $repoRoot 'indexer/target/release/flowtary-indexer.exe' }
if (-not (Test-Path -LiteralPath $IndexerExe)) { throw "missing indexer: $IndexerExe" }
if (-not $RunDirectory) { $RunDirectory = Join-Path $repoRoot ('logs/indexer/rs-scan-' + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
$runDir = $RunDirectory
$snapshot = Join-Path $runDir 'snapshot'
$metrics = Join-Path $runDir 'metrics'
$null = New-Item -ItemType Directory -Force -Path $snapshot, $metrics
$log = Join-Path $runDir 'serve-rs.log'
$t0 = Get-Date

& $IndexerExe serve-rs --drive C --scan-only --batch-records $BatchRecords --batch-gap-ms $BatchGapMs `
    --snapshot-dir $snapshot --metrics-dir $metrics --log $log 2>&1 |
    Tee-Object -FilePath (Join-Path $runDir 'scan.log')
$code = $LASTEXITCODE

$entries = $null
$scanLine = Get-Content (Join-Path $runDir 'scan.log') -ErrorAction SilentlyContinue |
    Where-Object { $_ -like '{*' } | Select-Object -Last 1
if ($scanLine) { $entries = ($scanLine | ConvertFrom-Json).entries }

$samples = @()
$mfile = Get-ChildItem (Join-Path $metrics '*.jsonl') -ErrorAction SilentlyContinue |
    Sort-Object LastWriteTime | Select-Object -Last 1
if ($mfile) { $samples = @(Get-Content $mfile.FullName | ForEach-Object { $_ | ConvertFrom-Json }) }
$first = if ($samples.Count) { $samples[0] } else { $null }
$last = if ($samples.Count) { $samples[-1] } else { $null }
$violations = 0
foreach ($s in $samples) { $violations += @($s.guard_violations).Count }
$checkpoints = @(Get-Content $log -ErrorAction SilentlyContinue | Where-Object { $_ -like 'checkpoint:*' }).Count

[ordered]@{
    schema = 1
    completed_utc = (Get-Date).ToUniversalTime().ToString('o')
    exit_code = $code
    elapsed_seconds = [math]::Round(((Get-Date) - $t0).TotalSeconds, 2)
    entries = $entries
    snapshot_bytes = if (Test-Path (Join-Path $snapshot 'index-C.bin')) { (Get-Item (Join-Path $snapshot 'index-C.bin')).Length } else { 0 }
    partial_left = Test-Path (Join-Path $snapshot 'index-C.partial.bin')
    checkpoint_lines = $checkpoints
    guard_samples = $samples.Count
    guard_violation_total = $violations
    system_handles_first = if ($first) { $first.system_handles } else { $null }
    system_handles_last = if ($last) { $last.system_handles } else { $null }
    nonpaged_first = if ($first) { $first.pool_nonpaged_bytes } else { $null }
    nonpaged_last = if ($last) { $last.pool_nonpaged_bytes } else { $null }
    process_private_peak = if ($samples.Count) { ($samples | Measure-Object -Property process_private_bytes -Maximum).Maximum } else { $null }
    metrics_file = if ($mfile) { $mfile.FullName } else { '' }
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $runDir 'summary.json') -Encoding utf8

Write-Host "entries=$entries checkpoints=$checkpoints samples=$($samples.Count) violations=$violations exit=$code"
Write-Host "Results: $runDir"
if ($code -ne 0 -or -not $entries) { exit 1 }
