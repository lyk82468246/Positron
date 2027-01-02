@echo off
REM Phase 2 staging: copy built artifacts to the WM6 emulator shared
REM folder C:\WMShare\.
REM
REM VS2008 Smart Device deploy is broken for this project
REM (see docs\history\PHASE1.md).
REM Workaround: use the emulator's shared folder. This script collects
REM the runtime binaries, test fixtures and optional test selection file we need. Optional arg 2
REM selects an alternate folder.

setlocal
set CFG=Debug
if not "%~1"=="" set CFG=%~1

set ROOT=%~dp0..
set STAGE=C:\WMShare
if not "%~2"=="" set STAGE=%~2

echo Building %CFG% artifacts incrementally before staging ...
call "%ROOT%\scripts\build.bat" "%CFG%" build || goto :buildfail

if not exist "%STAGE%" mkdir "%STAGE%"

echo Staging %CFG% artifacts to %STAGE% ...
copy /Y "%ROOT%\positron_tls\bin\%CFG%\positron_tls.dll"   "%STAGE%\" || goto :fail
copy /Y "%ROOT%\positron_json\bin\%CFG%\positron_json.dll" "%STAGE%\" || goto :fail
copy /Y "%ROOT%\positron_archive\bin\%CFG%\positron_archive.dll" "%STAGE%\" || goto :fail
copy /Y "%ROOT%\positron_runtime\bin\%CFG%\positron_runtime.dll" "%STAGE%\" || goto :fail
copy /Y "%ROOT%\positron_media\bin\%CFG%\positron_media.dll" "%STAGE%\" || goto :fail
copy /Y "%ROOT%\positron_http\bin\%CFG%\positron_http.dll" "%STAGE%\" || goto :fail
copy /Y "%ROOT%\positron_core\bin\%CFG%\positron_core.dll" "%STAGE%\" || goto :fail
copy /Y "%ROOT%\positron_image\bin\%CFG%\positron_image.dll" "%STAGE%\" || goto :fail
copy /Y "%ROOT%\positron_script\bin\%CFG%\positron_script.dll" "%STAGE%\" || goto :fail
copy /Y "%ROOT%\positron_browser\bin\%CFG%\positron_browser.dll" "%STAGE%\" || goto :fail
copy /Y "%ROOT%\positron_db\bin\%CFG%\positron_db.dll"       "%STAGE%\" || goto :fail
if exist "%ROOT%\positron_accel\bin\%CFG%\positron_accel_armv5te.dll"   copy /Y "%ROOT%\positron_accel\bin\%CFG%\positron_accel_armv5te.dll"   "%STAGE%\" || goto :fail
if exist "%ROOT%\positron_accel\bin\%CFG%\positron_accel_armv6.dll"     copy /Y "%ROOT%\positron_accel\bin\%CFG%\positron_accel_armv6.dll"     "%STAGE%\" || goto :fail
if exist "%ROOT%\positron_accel\bin\%CFG%\positron_accel_armv6_vfp.dll" copy /Y "%ROOT%\positron_accel\bin\%CFG%\positron_accel_armv6_vfp.dll" "%STAGE%\" || goto :fail
if exist "%ROOT%\positron_accel\bin\%CFG%\positron_accel_armv7.dll"     copy /Y "%ROOT%\positron_accel\bin\%CFG%\positron_accel_armv7.dll"     "%STAGE%\" || goto :fail
copy /Y "%ROOT%\positron_app\bin\%CFG%\positron.exe"         "%STAGE%\" || goto :fail
copy /Y "%ROOT%\test_host\bin\%CFG%\test_host.exe"         "%STAGE%\" || goto :fail
copy /Y "%ROOT%\device_tools\bin\%CFG%\positron_process_cleanup.exe" "%STAGE%\" || goto :fail
copy /Y "%ROOT%\device_tools\db_file_probe\bin\%CFG%\positron_db_file_probe.exe" "%STAGE%\" || goto :fail
copy /Y "%ROOT%\test_host\test_host.ini"                   "%STAGE%\" || goto :fail
if not exist "%STAGE%\licenses" mkdir "%STAGE%\licenses"
copy /Y "%ROOT%\third_party\miniz\LICENSE" "%STAGE%\licenses\miniz-LICENSE.txt" || goto :fail
if not exist "%STAGE%\fonts" mkdir "%STAGE%\fonts"
copy /Y "%ROOT%\assets\fonts\PositronSymbolsBasic.ttf" "%STAGE%\fonts\" || goto :fail
copy /Y "%ROOT%\assets\fonts\PositronSymbols.ttf" "%STAGE%\fonts\" || goto :fail
copy /Y "%ROOT%\assets\fonts\PositronEmoji.ttf"   "%STAGE%\fonts\" || goto :fail
copy /Y "%ROOT%\third_party\noto-symbols\OFL.txt" "%STAGE%\fonts\OFL-NotoSymbols.txt" || goto :fail
copy /Y "%ROOT%\third_party\noto-symbols2\OFL.txt" "%STAGE%\fonts\OFL-NotoSymbols2.txt" || goto :fail
copy /Y "%ROOT%\third_party\noto-emoji\OFL.txt"    "%STAGE%\fonts\OFL-NotoEmoji.txt" || goto :fail
if not exist "%STAGE%\fixtures" mkdir "%STAGE%\fixtures"
copy /Y "%ROOT%\test_host\fixtures\iana-logo-homepage.svg" "%STAGE%\fixtures\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\iana-logo-header-notext.svg" "%STAGE%\fixtures\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\jquery-3.5.1.min.js" "%STAGE%\fixtures\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\bootstrap-4.6.2.min.js" "%STAGE%\fixtures\" || goto :fail
if not exist "%STAGE%\fixtures\media" mkdir "%STAGE%\fixtures\media"
copy /Y "%ROOT%\test_host\fixtures\media\*.mp4" "%STAGE%\fixtures\media\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\media\*.aac" "%STAGE%\fixtures\media\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\media\*.avi" "%STAGE%\fixtures\media\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\media\*.flv" "%STAGE%\fixtures\media\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\media\*.h264" "%STAGE%\fixtures\media\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\media\*.mp3" "%STAGE%\fixtures\media\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\media\*.ts" "%STAGE%\fixtures\media\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\media\*.mpg" "%STAGE%\fixtures\media\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\media\*.amr" "%STAGE%\fixtures\media\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\media\*.wav" "%STAGE%\fixtures\media\" || goto :fail
copy /Y "%ROOT%\test_host\fixtures\media\*.pcm" "%STAGE%\fixtures\media\" || goto :fail

echo.
echo Done. In the emulator, open File Explorer -^> Storage Card
echo and run positron.exe for the standalone browser app, or test_host.exe
echo for the regression harness, from the shared-folder equivalent of %STAGE%.
echo.
exit /b 0

:buildfail
echo.
echo FAILED. Incremental %CFG% build did not complete; nothing was staged.
exit /b 1

:fail
echo.
echo FAILED. Did you build the solution for configuration "%CFG%"?
echo Also close any running test_host.exe that may lock the old binaries,
echo or stage to another folder: scripts\stage.bat %CFG% C:\WMShare\Positron-next
exit /b 1
