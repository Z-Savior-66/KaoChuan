@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0environment\collect-diagnostics.ps1"
pause
