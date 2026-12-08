# rs.exe quick acceptance + install (stage C).
#
# 1) rs --bench flowtary : one bounded-by-the-service full-volume scan, then 5 timed
#    in-memory queries. Verifies the real C: scan works and records build time/entries.
# 2) rs --install        : copies rs.exe to Program Files, registers one SYSTEM
#    scheduled task per fixed NTFS drive, starts it, passes the installing user's SID
#    so an ordinary Flowtary process can open \\.\pipe\rs-search-<drive>.
#
# Run from run_rs_install.bat (one UAC prompt) or an elevated pwsh 7 shell.
# No Windows Search change is made; Flowtary keeps WSearch as a further fallback.
#requires -Version 7.0
#requires -RunAsAdministrator
[CmdletBinding()]
param(
    [string]$RsExe = 'C:\Users\user\Desktop\everything\WinRust\plugins\rust-search\target\release\rs.exe',
    [string]$BenchTerm = 'flowtary'
)
$ErrorActionPreference = 'Stop'
$repoRoot = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
$allowed = [IO.Path]::GetFullPath((Join-Path $repoRoot 'logs/indexer')) + [IO.Path]::DirectorySeparatorChar
if (-not (Test-Path -LiteralPath $RsExe)) { throw "Missing rs.exe: $RsExe" }
$runDir = Join-Path $allowed ('rs-install-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
if (Test-Path -LiteralPath $runDir) { throw 'RunDirectory must not exist' }
$null = New-Item -ItemType Directory -Path $runDir

$rsHash = (Get-FileHash -LiteralPath $RsExe -Algorithm SHA256).Hash
$sid = ((whoami /user /fo csv /nh) -replace '"', '' -split ',')[-1].Trim()
[ordered]@{
    started_utc = (Get-Date).ToUniversalTime().ToString('o')
    rs_exe = $RsExe
    rs_sha256 = $rsHash
    user_sid = $sid
    bench_term = $BenchTerm
} | ConvertTo-Json | Set-Content -LiteralPath "$runDir/manifest.json" -Encoding utf8

function Save-Output([string]$Path, [scriptblock]$Action) {
    & $Action 2>&1 | Tee-Object -FilePath $Path
}

Write-Host "== rs --bench $BenchTerm (real C: scan, no service, no system change) =="
Save-Output "$runDir/bench.log" { & $RsExe --bench $BenchTerm }
if ($LASTEXITCODE -ne 0) { throw "rs --bench failed (exit $LASTEXITCODE)" }

Write-Host '== rs --install (SYSTEM tasks + pipe ACL for this user) =='
Save-Output "$runDir/install.log" { & $RsExe --install --allow $sid }
if ($LASTEXITCODE -ne 0) { throw "rs --install failed (exit $LASTEXITCODE)" }

Write-Host '== waiting for the C: service pipe =='
$up = $false
for ($i = 0; $i -lt 150; $i++) {
    try {
        $c = [System.IO.Pipes.NamedPipeClientStream]::new('.', 'rs-search-C', [System.IO.Pipes.PipeDirection]::InOut)
        $c.Connect(200)
        $c.Dispose()
        $up = $true
        break
    } catch { Start-Sleep -Seconds 2 }
}
Write-Host "pipe_ready=$up"
Start-Sleep -Seconds 2   # let the service loop finish the probe connection

Write-Host '== client query through the pipe =='
Save-Output "$runDir/query.log" { & $RsExe $BenchTerm }
$tasks = Get-ScheduledTask -TaskName 'rs-search*' -ErrorAction SilentlyContinue |
    Select-Object TaskName, State
$tasks | ConvertTo-Json | Set-Content -LiteralPath "$runDir/tasks.json" -Encoding utf8
$tasks | Format-Table -AutoSize

[ordered]@{
    completed_utc = (Get-Date).ToUniversalTime().ToString('o')
    pipe_ready = $up
    bench_exit = 0
    install_exit = 0
} | ConvertTo-Json | Set-Content -LiteralPath "$runDir/summary.json" -Encoding utf8
Write-Host "Results: $runDir"
if (-not $up) { exit 1 }
