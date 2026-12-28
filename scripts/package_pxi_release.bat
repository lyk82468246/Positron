@echo off
setlocal

REM Package and optionally publish official example PXI apps to the rolling 'pxi' pre-release.
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0package_pxi_release.ps1" %*
exit /b %ERRORLEVEL%
