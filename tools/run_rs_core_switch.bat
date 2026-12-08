@echo off
setlocal
set "ROOT=%~dp0"
set "PS=%LOCALAPPDATA%\Microsoft\WindowsApps\pwsh.exe"
if not exist "%PS%" set "PS=pwsh"
if "%~1"=="" (
  echo usage: run_rs_core_switch.bat on^|off
  exit /b 1
)
echo Requesting administrator privileges (one UAC prompt)...
powershell -NoProfile -Command "Start-Process -FilePath '%PS%' -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-File','%ROOT%rs_core_switch.ps1','-Mode','%~1' -Verb RunAs -Wait"
endlocal
