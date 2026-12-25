@echo off
setlocal

set "ROOT=%~dp0.."
set "SLN=%ROOT%\Positron.sln"
set "CFG=Debug"
set "ACTION=Build"
set "PLATFORM=Win32"
set "LOG=%ROOT%\vs2008-win32-build.log"

if not "%~1"=="" set "CFG=%~1"
if /I not "%CFG%"=="Debug" if /I not "%CFG%"=="Release" goto :usage

if not "%~2"=="" set "ACTION=%~2"
if /I "%ACTION%"=="build" set "ACTION=Build"
if /I "%ACTION%"=="rebuild" set "ACTION=Rebuild"
if /I "%ACTION%"=="clean" set "ACTION=Clean"
if /I not "%ACTION%"=="Build" if /I not "%ACTION%"=="Rebuild" if /I not "%ACTION%"=="Clean" goto :usage

set "DEVENV="
if defined VS90COMNTOOLS if exist "%VS90COMNTOOLS%..\IDE\devenv.com" set "DEVENV=%VS90COMNTOOLS%..\IDE\devenv.com"
if not defined DEVENV if exist "%ProgramFiles(x86)%\Microsoft Visual Studio 9.0\Common7\IDE\devenv.com" set "DEVENV=%ProgramFiles(x86)%\Microsoft Visual Studio 9.0\Common7\IDE\devenv.com"
if not defined DEVENV if exist "%ProgramFiles%\Microsoft Visual Studio 9.0\Common7\IDE\devenv.com" set "DEVENV=%ProgramFiles%\Microsoft Visual Studio 9.0\Common7\IDE\devenv.com"
if not defined DEVENV goto :missing

if exist "%LOG%" del /Q "%LOG%"
if /I not "%ACTION%"=="Clean" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%ROOT%\positron_app\prepare_resources.ps1" -OutputDirectory "%ROOT%\positron_app\bin\Win32\%CFG%"
    if errorlevel 1 exit /b 1
)
if /I "%CFG%"=="Debug" if /I "%ACTION%"=="Build" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%ROOT%\positron_app\write_build_time.ps1" -OutputDirectory "%ROOT%\positron_app\bin\Win32\%CFG%" -IfDirty
    if errorlevel 1 exit /b 1
)
if /I "%CFG%"=="Debug" if /I "%ACTION%"=="Rebuild" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%ROOT%\positron_app\write_build_time.ps1" -OutputDirectory "%ROOT%\positron_app\bin\Win32\%CFG%"
    if errorlevel 1 exit /b 1
)
echo VS2008: "%DEVENV%"
echo Solution: "%SLN%"
echo Action: %ACTION% "%CFG%|%PLATFORM%" (sequential project order)
echo Log: "%LOG%"
echo.

rem Build in strict topological order to avoid VS2008 parallel VCBuildHelper deadlocks/races.
for %%P in (
    positron_json
    positron_archive
    positron_script
    positron_tls
    positron_db
    positron_runtime
    positron_http
    positron_browser
    positron_expat
    positron_libjpeg
    positron_netsurf
    positron_hubbub
    positron_libcss
    positron_libdom
    positron_libsvgtiny
    positron_image
    positron_core
    positron_media
    positron_accel_x86
    test_host
    positron_app
) do (
    echo [Win32/%CFG%] %ACTION% %%P ...
    "%DEVENV%" "%SLN%" /%ACTION% "%CFG%|%PLATFORM%" /Project "%%P" /Out "%LOG%"
    if errorlevel 1 (
        echo WIN32 BUILD FAILED on %%P. See "%LOG%".
        exit /b 1
    )
)

echo.
echo WIN32 BUILD SUCCEEDED (21 projects). See "%LOG%".
exit /b 0

:usage
echo Usage: scripts\build_win32.bat [Debug^|Release] [build^|rebuild^|clean]
exit /b 2

:missing
echo ERROR: Visual Studio 2008 devenv.com was not found.
echo Install VS2008 or define VS90COMNTOOLS.
exit /b 3
