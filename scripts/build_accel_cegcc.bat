@echo off
setlocal
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0build_accel_cegcc.ps1" %*
exit /b %ERRORLEVEL%
