# Batched, resumable C: USN cursor probe.
#
# Each batch runs one bounded `probe-volume --mechanism enum-usn` call (at most 4
# pages ~= 9,700 records), then the process really exits: every volume handle and
# pool allocation made by that batch is released before the next one starts.
# Machine-wide counters are sampled inside every batch (3s preflight + 10s
# cooldown) and collected into one curve here. No index is built, no directory is
# enumerated, no journal is created, and nothing is installed.
#
# Run from run_usn_cursor_probe.bat (one UAC prompt) or an elevated pwsh 7 shell.
# Example: .\usn_cursor_probe.ps1 -Batches 24 -GapSeconds 8
# Each batch = 4 pages (~9,700 records) plus 3s preflight and 10s in-process
# cooldown. The process exits between batches, so each batch's volume handle and
# kernel allocations are released before the next starts. Change -Batches to
# cover more of C:; stop early with Ctrl+C if you need the machine back (the
# current batch's resource guard also stops it automatically).
#requires -Version 7.0
#requires -RunAsAdministrator
[CmdletBinding()]
param(
    [string]$RunDirectory,
    [ValidateRange(1,400)][int]$Batches = 24,
    [ValidateRange(0,30)][int]$GapSeconds = 8,
    [ValidateRange(30,180)][int]$BatchTimeoutSec = 120
)
$ErrorActionPreference = 'Stop'
$repoRoot = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
$allowed = [IO.Path]::GetFullPath((Join-Path $repoRoot 'logs/indexer')) + [IO.Path]::DirectorySeparatorChar
$binary = Join-Path $repoRoot 'indexer/target/release/flowtary-indexer.exe'
if (-not (Test-Path -LiteralPath $binary)) { throw "Missing indexer binary: $binary" }
if (-not $RunDirectory) {
    $RunDirectory = Join-Path $allowed ('usn-cursor-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
}
$RunDirectory = [IO.Path]::GetFullPath($RunDirectory)
if (-not $RunDirectory.StartsWith($allowed, [StringComparison]::OrdinalIgnoreCase)) { throw 'RunDirectory must be under logs/indexer' }
if (Test-Path -LiteralPath $RunDirectory) { throw 'RunDirectory must not exist (each run is a fresh directory)' }

function Write-State([string]$Phase, [System.Collections.IDictionary]$Detail = @{}) {
    [ordered]@{schema=1;phase=$Phase;updated_utc=(Get-Date).ToUniversalTime().ToString('o');pid=$PID;detail=$Detail} |
        ConvertTo-Json -Depth 6 | Set-Content -LiteralPath "$RunDirectory/state.json" -Encoding utf8
}

$process = $null
try {
    $null = New-Item -ItemType Directory -Path $RunDirectory
    Write-State 'preparing'
    & "$env:SystemRoot/System32/fltmc.exe" filters > "$RunDirectory/filters.txt"
    & "$env:SystemRoot/System32/fltmc.exe" instances -v C: > "$RunDirectory/C-filter-instances.txt"

    $volume = Get-Volume -DriveLetter C
    $logical = Get-CimInstance Win32_LogicalDisk -Filter "DeviceID='C:'"
    if ($volume.FileSystem -ne 'NTFS') { throw 'C: is not NTFS' }
    @{schema=3;machine_name=$env:COMPUTERNAME;rollback_snapshot='';volume_guid=[string]$volume.Path;
      drive='C';volume_label=[string]$volume.FileSystemLabel;authorized_host_test=$true;
      backing_vhd=$null;volume_serial=[Convert]::ToUInt32($logical.VolumeSerialNumber,16)} |
        ConvertTo-Json | Set-Content -LiteralPath "$RunDirectory/manifest.json" -Encoding utf8NoBOM
    Copy-Item -LiteralPath $binary -Destination "$RunDirectory/indexer-tested.exe"
    $binaryHash = (Get-FileHash -LiteralPath "$RunDirectory/indexer-tested.exe" -Algorithm SHA256).Hash

    $cursor = [uint64]0
    $totalRecords = [uint64]0
    $rows = [System.Collections.Generic.List[object]]::new()
    $stopReason = 'batch-limit'
    $reachedEnd = $false
    $guardStopped = $false

    for ($i = 1; $i -le $Batches; $i++) {
        $batchTag = 'batch-{0:d3}' -f $i
        $batchDir = Join-Path $RunDirectory $batchTag
        $null = New-Item -ItemType Directory -Path $batchDir
        $reportPath = Join-Path $batchDir 'report.json'
        $errPath = Join-Path $batchDir 'stderr.log'
        $metricsPath = Join-Path $batchDir 'samples.jsonl'

        $psi = [Diagnostics.ProcessStartInfo]::new()
        $psi.FileName = "$RunDirectory/indexer-tested.exe"
        $psi.UseShellExecute = $false; $psi.CreateNoWindow = $true
        $psi.RedirectStandardOutput = $true; $psi.RedirectStandardError = $true
        foreach ($arg in @('probe-volume','--host-volume-probe','--mechanism','enum-usn',
                           '--pages','4','--start-frn',"$cursor",
                           '--manifest',"$RunDirectory/manifest.json",'--metrics',$metricsPath)) {
            $psi.ArgumentList.Add($arg)
        }
        $process = [Diagnostics.Process]::new(); $process.StartInfo = $psi
        $null = $process.Start()
        try { $process.PriorityClass = [Diagnostics.ProcessPriorityClass]::Idle } catch { }
        Write-State 'batch-running' @{batch=$i;start_frn=$cursor;child_pid=$process.Id}

        $stdoutTask = $process.StandardOutput.ReadToEndAsync()
        $stderrTask = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit($BatchTimeoutSec * 1000)) {
            try { $process.Kill(); $null = $process.WaitForExit(3000) } catch { }
            throw "Batch $i exceeded its $BatchTimeoutSec second deadline"
        }
        $stdout = $stdoutTask.Result; $stderr = $stderrTask.Result
        $exitCode = $process.ExitCode; $process.Dispose(); $process = $null
        $stdout | Set-Content -LiteralPath $reportPath -Encoding utf8
        $stderr | Set-Content -LiteralPath $errPath -Encoding utf8

        if ($exitCode -ne 0) { throw "Batch $i failed (exit $exitCode): $stderr" }
        $report = $stdout | ConvertFrom-Json
        if ($report.native_volume_open_attempts -ne 1) { throw "Batch $i audit failed: volume opens != 1" }
        $ok = $report.result.Ok
        if (-not $ok) { throw "Batch $i returned no Ok result: $($report.result.Err)" }
        if ($report.cancelled_by_guard_or_caller) {
            $guardStopped = $true; $stopReason = "resource-guard-cancelled-at-batch-$i"; break
        }

        $batchRecords = [uint64]$ok.file_records_observed
        $totalRecords += $batchRecords
        $reachedEnd = [bool]$ok.reached_volume_end
        $nextCursor = [uint64]$ok.next_frn_cursor
        if ($nextCursor -le $cursor -and -not $reachedEnd) { throw "Batch $i made no forward cursor progress" }

        $samples = @()
        if (Test-Path -LiteralPath $metricsPath) {
            $samples = @(Get-Content -LiteralPath $metricsPath | ForEach-Object { $_ | ConvertFrom-Json })
        }
        $first = if ($samples.Count -gt 0) { $samples[0] } else { $null }
        $last = if ($samples.Count -gt 0) { $samples[-1] } else { $null }
        $row = [ordered]@{
            batch=$i;start_frn=$cursor;next_frn_cursor=$nextCursor;
            records_this_batch=$batchRecords;records_total=$totalRecords;
            reached_volume_end=$reachedEnd;pages_returned=$ok.pages_returned;
            native_io_stats=$report.native_io_stats;
            first=if($first){[ordered]@{phase=$first.phase;handles=$first.system_handles;commit=$first.commit_bytes;
                pool_paged=$first.pool_paged_bytes;pool_nonpaged=$first.pool_nonpaged_bytes;cpu=$first.cpu_percent}}else{$null};
            last=if($last){[ordered]@{phase=$last.phase;handles=$last.system_handles;commit=$last.commit_bytes;
                pool_paged=$last.pool_paged_bytes;pool_nonpaged=$last.pool_nonpaged_bytes;cpu=$last.cpu_percent}}else{$null};
            sample_count=$samples.Count
        }
        $rows.Add($row)
        $row | ConvertTo-Json -Depth 6 -Compress | Add-Content -LiteralPath "$RunDirectory/batches.jsonl" -Encoding utf8
        Write-Host ("batch {0,3}: +{1,6} records (total {2,8}), cursor {3}, samples {4}" -f $i,$batchRecords,$totalRecords,$nextCursor,$samples.Count)
        $cursor = $nextCursor
        Write-State 'batch-done' @{batch=$i;records_total=$totalRecords;next_frn_cursor=$cursor}
        if ($reachedEnd) { $stopReason = "volume-end-at-batch-$i"; break }
        if ($GapSeconds -gt 0) { Start-Sleep -Seconds $GapSeconds }
    }

    if ($rows.Count -gt 0) {
        $base = $rows[0].first
        $tail = $rows[-1].last
        $handlesDelta = if ($base -and $tail -and $null -ne $base.handles -and $null -ne $tail.handles) { [int64]$tail.handles - [int64]$base.handles } else { $null }
        $poolDeltaMb = if ($base -and $tail) { [math]::Round((([int64]$tail.pool_nonpaged) - [int64]$base.pool_nonpaged)/1MB,2) } else { $null }
    } else {
        $handlesDelta = $null; $poolDeltaMb = $null
    }
    $watch = ($null -ne $handlesDelta -and [math]::Abs($handlesDelta) -gt 500) -or ($null -ne $poolDeltaMb -and [math]::Abs($poolDeltaMb) -gt 64)
    [ordered]@{
        schema=1;completed_utc=(Get-Date).ToUniversalTime().ToString('o');
        binary_sha256=$binaryHash;batches_run=$rows.Count;records_total=$totalRecords;
        final_cursor=$cursor;reached_volume_end=$reachedEnd;resource_guard_stopped=$guardStopped;
        stop_reason=$stopReason;system_handles_delta=$handlesDelta;nonpaged_pool_delta_mb=$poolDeltaMb;
        review_resource_trend=$watch;
        note='Deltas compare first vs last in-process samples across separate processes; background activity is included and this is not a leak proof.'
    } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath "$RunDirectory/summary.json" -Encoding utf8
    Write-State 'completed' @{batches_run=$rows.Count;records_total=$totalRecords;stop_reason=$stopReason}
    Write-Host ''
    Write-Host "Done. $($rows.Count) batches, $totalRecords records, stop=$stopReason"
    Write-Host "System handles delta: $(if($null -eq $handlesDelta){'n/a'}else{$handlesDelta}) ; nonpaged pool delta: $(if($null -eq $poolDeltaMb){'n/a'}else{$poolDeltaMb}) MiB"
    Write-Host "Results: $RunDirectory"
} catch {
    $_ | Out-String | Set-Content -LiteralPath "$RunDirectory/failure.log" -Encoding utf8
    Write-State 'failed' @{message=$_.Exception.Message}
    Write-Host "FAILED: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
} finally {
    if ($process) {
        if (-not $process.HasExited) { try { $process.Kill(); $null = $process.WaitForExit(3000) } catch { } }
        $process.Dispose()
    }
}
