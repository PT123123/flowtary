@echo off
setlocal
set "ROOT=%~dp0"
set "PS=%LOCALAPPDATA%\Microsoft\WindowsApps\pwsh.exe"
if not exist "%PS%" set "PS=pwsh"
echo Requesting administrator privileges (one UAC prompt)...
powershell -NoProfile -Command "Start-Process -FilePath '%PS%' -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-File','%ROOT%usn_cursor_probe.ps1' -Verb RunAs -Wait"
endlocal
