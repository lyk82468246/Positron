<#
.SYNOPSIS
    Stage and run Win32 (x86) test_host.exe regressions directly on the dev host.
#>
param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",
    [string]$Tests = "8,80,81,82,86,1237,1238,1239,1312,1314,1315,1316,1317,1318,1319,1325,1326,1327,1331,1336,1337,1341,1342,1350,1364,1365,1366,1367,1368,1369,1370,1371,1374,1377,1378,1379,1380,1381,1382,1383,1384,1385,1386,1388,1390,1391,1392,1393,1396,1397,1398,1399,1400,1401,1402,1403,1404,1405,1406,1407,1408,999",
    [switch]$SkipBuild
)

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot

if (-not $SkipBuild) {
    & cmd /c "`"$repoRoot\scripts\build_win32.bat`" $Configuration"
    if ($LASTEXITCODE -ne 0) { throw "Win32 $Configuration build failed." }
}

$stage = Join-Path $repoRoot ("tmp\win32-test-run-" + $Configuration.ToLower())
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Path $stage, "$stage\fonts", "$stage\fixtures" -Force | Out-Null

$dlls = @(
    "positron_tls", "positron_json", "positron_archive", "positron_runtime",
    "positron_media", "positron_http", "positron_core", "positron_image",
    "positron_script", "positron_browser", "positron_db"
)
foreach ($d in $dlls) {
    Copy-Item -Force (Join-Path $repoRoot "$d\bin\Win32\$Configuration\$d.dll") $stage
}
$accelDll = Join-Path $repoRoot "positron_accel\bin\Win32\$Configuration\positron_accel_x86.dll"
if (Test-Path -LiteralPath $accelDll) {
    Copy-Item -Force $accelDll $stage
}
Copy-Item -Force (Join-Path $repoRoot "test_host\bin\Win32\$Configuration\test_host.exe") $stage
Copy-Item -Force (Join-Path $repoRoot "assets\fonts\*.ttf") "$stage\fonts"
Copy-Item -Force (Join-Path $repoRoot "test_host\fixtures\*.*") "$stage\fixtures"
$mediaFixtures = Join-Path $repoRoot "test_host\fixtures\media"
if (Test-Path -LiteralPath $mediaFixtures) {
    Copy-Item -Recurse -Force $mediaFixtures "$stage\fixtures\media"
}

@(
    "auto=1"
    "javascript=1"
    "tests=$Tests"
) | Set-Content -Encoding ASCII (Join-Path $stage "test_host.ini")

$sw = [Diagnostics.Stopwatch]::StartNew()
$proc = Start-Process -FilePath (Join-Path $stage "test_host.exe") -WorkingDirectory $stage -PassThru -Wait
$sw.Stop()

$logPath = Join-Path $stage "test_host.log"
if (-not (Test-Path $logPath)) {
    throw "test_host.log was not created (exit=$($proc.ExitCode))."
}
$logText = Get-Content -LiteralPath $logPath -Raw -Encoding UTF8
$okCount = ([regex]::Matches($logText, '(?m)^\[INFO\] TEST \S+ OK\b')).Count
$errCount = ([regex]::Matches($logText, '(?m)^\[ERROR\]')).Count
$passCount = ([regex]::Matches($logText, '(?m)^\[INFO\] TESTBENCH PASS\b')).Count

Write-Host ("Win32 test_host [{0}]: exit={1} elapsed={2}ms ok={3} errors={4} pass={5}" -f `
    $Configuration, $proc.ExitCode, $sw.ElapsedMilliseconds, $okCount, $errCount, $passCount)

if ($proc.ExitCode -ne 0 -or $errCount -ne 0 -or $passCount -ne 1) {
    Get-Content -LiteralPath $logPath -Tail 30 | Write-Host
    throw "Win32 host regression FAILED. See $logPath"
}
Write-Host ("Win32 host regression PASSED. Log: " + $logPath)
exit 0
