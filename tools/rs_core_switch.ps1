# Switch the C: search pipe between WinRust's rs.exe task and Flowtary's own
# indexer `serve-rs` (stage D validation). Reversible: -Mode off restores the
# rs-search-C task that rs --install registered.
#
#   rs_core_switch.ps1 -Mode on    stop rs-search-C, start Flowtary-RsSearch-Test-C
#   rs_core_switch.ps1 -Mode off   stop/remove the test task, restart rs-search-C
#
# Run elevated (one UAC prompt through run_rs_core_switch.bat). The test task runs
# as SYSTEM but uses the real pipe name, so Flowtary's ordinary user client sees it.
#requires -Version 7.0
#requires -RunAsAdministrator
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][ValidateSet('on', 'off')][string]$Mode,
    [string]$IndexerExe = ''
)
$ErrorActionPreference = 'Stop'
$repoRoot = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
if (-not $IndexerExe) { $IndexerExe = Join-Path $repoRoot 'indexer/target/release/flowtary-indexer.exe' }
$runRoot = Join-Path $repoRoot 'logs/indexer'
$runDir = Join-Path $runRoot ('rs-core-switch-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
$null = New-Item -ItemType Directory -Path $runDir

$testTask = 'Flowtary-RsSearch-Test-C'
$rsTask = 'rs-search-C'
$sid = ((whoami /user /fo csv /nh) -replace '"', '' -split ',')[-1].Trim()

function Test-Pipe([string]$Name, [int]$TimeoutMs = 300) {
    try {
        $c = [System.IO.Pipes.NamedPipeClientStream]::new('.', $Name, [System.IO.Pipes.PipeDirection]::InOut)
        $c.Connect($TimeoutMs)
        $c.Dispose()
        return $true
    } catch { return $false }
}

function Wait-Pipe([string]$Name, [bool]$Want, [int]$Seconds = 180) {
    for ($i = 0; $i -lt $Seconds; $i++) {
        if ((Test-Pipe $Name) -eq $Want) { return $true }
        Start-Sleep -Seconds 1
    }
    return $false
}

[ordered]@{ mode = $Mode; started_utc = (Get-Date).ToUniversalTime().ToString('o'); indexer = $IndexerExe; sid = $sid } |
    ConvertTo-Json | Set-Content -LiteralPath "$runDir/manifest.json" -Encoding utf8

if ($Mode -eq 'on') {
    if (-not (Test-Path -LiteralPath $IndexerExe)) { throw "missing indexer: $IndexerExe" }
    Write-Host 'stopping WinRust rs-search-C ...'
    Get-ScheduledTask -TaskName $rsTask -ErrorAction SilentlyContinue | Stop-ScheduledTask -ErrorAction SilentlyContinue
    if (-not (Wait-Pipe 'rs-search-C' $false 30)) { throw 'rs-search-C pipe is still up after stopping the task' }

    Write-Host 'registering/starting Flowtary test task ...'
    Unregister-ScheduledTask -TaskName $testTask -Confirm:$false -ErrorAction SilentlyContinue
    # Metrics/snapshot live under SYSTEM's profile; the exe dir log is admin-readable.
    $action = New-ScheduledTaskAction -Execute $IndexerExe -Argument "serve-rs --drive C --allow $sid --batch-records 200000 --batch-gap-ms 100"
    $settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -AllowStartIfOnBatteries `
        -DontStopIfGoingOnBatteries -Priority 4 -RestartCount 3 -RestartInterval (New-TimeSpan -Minutes 1)
    $trigger = New-ScheduledTaskTrigger -AtStartup
    Register-ScheduledTask -TaskName $testTask -Action $action -Trigger $trigger -Settings $settings `
        -User SYSTEM -RunLevel Highest -Force | Out-Null
    Start-ScheduledTask -TaskName $testTask
    $up = Wait-Pipe 'rs-search-C' $true 180
    Write-Host "serve-rs pipe up=$up"
    Get-ScheduledTask -TaskName $testTask | Select-Object TaskName, State |
        ConvertTo-Json | Set-Content -LiteralPath "$runDir/tasks.json" -Encoding utf8
    [ordered]@{ completed_utc = (Get-Date).ToUniversalTime().ToString('o'); pipe = $up; mode = 'on' } |
        ConvertTo-Json | Set-Content -LiteralPath "$runDir/summary.json" -Encoding utf8
    Write-Host "Results: $runDir"
    if (-not $up) { exit 1 }
    exit 0
}

Write-Host 'stopping/removing Flowtary test task ...'
Get-ScheduledTask -TaskName $testTask -ErrorAction SilentlyContinue | Stop-ScheduledTask -ErrorAction SilentlyContinue
Unregister-ScheduledTask -TaskName $testTask -Confirm:$false -ErrorAction SilentlyContinue
if (-not (Wait-Pipe 'rs-search-C' $false 30)) { throw 'test pipe is still up after stopping the task' }

Write-Host 'restarting WinRust rs-search-C ...'
Start-ScheduledTask -TaskName $rsTask
$up = Wait-Pipe 'rs-search-C' $true 120
Write-Host "rs-search-C pipe up=$up"
[ordered]@{ completed_utc = (Get-Date).ToUniversalTime().ToString('o'); pipe = $up; mode = 'off' } |
    ConvertTo-Json | Set-Content -LiteralPath "$runDir/summary.json" -Encoding utf8
Write-Host "Results: $runDir"
if (-not $up) { exit 1 }
