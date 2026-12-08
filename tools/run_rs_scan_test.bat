@echo off
setlocal
set "ROOT=%~dp0"
set "PS=%LOCALAPPDATA%\Microsoft\WindowsApps\pwsh.exe"
if not exist "%PS%" set "PS=pwsh"
echo Requesting administrator privileges (one UAC prompt)...
if "%~1"=="" (
  powershell -NoProfile -Command "Start-Process -FilePath '%PS%' -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-File','%ROOT%rs_scan_test.ps1' -Verb RunAs -Wait"
) else (
  powershell -NoProfile -Command "Start-Process -FilePath '%PS%' -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-File','%ROOT%rs_scan_test.ps1','-RunDirectory','%~1' -Verb RunAs -Wait"
)
endlocal
