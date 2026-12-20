<#
.SYNOPSIS
    Verify Positron ARMV4I PE binary compliance via VS2008 dumpbin.
#>
param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release"
)

$ErrorActionPreference = "Stop"

function Find-VS2008Root {
    $candidates = @()
    if ($env:VS90COMNTOOLS) {
        $candidates += (Split-Path -Parent (Split-Path -Parent $env:VS90COMNTOOLS))
    }
    $candidates += "C:\Program Files (x86)\Microsoft Visual Studio 9.0"
    $candidates += "C:\Program Files\Microsoft Visual Studio 9.0"
    foreach ($c in $candidates) {
        if ($c -and (Test-Path (Join-Path $c "VC\bin\dumpbin.exe"))) { return $c }
    }
    throw "VS2008 dumpbin.exe not found."
}

$repoRoot = Split-Path -Parent $PSScriptRoot
$vsRoot   = Find-VS2008Root
$dumpbin  = Join-Path $vsRoot "VC\bin\dumpbin.exe"
$env:PATH = (Join-Path $vsRoot "Common7\IDE") + ";" + (Join-Path $vsRoot "VC\bin") + ";" + $env:PATH

$targets = @(
    @{ Path = "positron_tls\bin\$Configuration\positron_tls.dll";               Kind = "leaf_dll" },
    @{ Path = "positron_json\bin\$Configuration\positron_json.dll";             Kind = "leaf_dll" },
    @{ Path = "positron_archive\bin\$Configuration\positron_archive.dll";       Kind = "leaf_dll" },
    @{ Path = "positron_image\bin\$Configuration\positron_image.dll";           Kind = "leaf_dll" },
    @{ Path = "positron_media\bin\$Configuration\positron_media.dll";           Kind = "leaf_dll" },
    @{ Path = "positron_script\bin\$Configuration\positron_script.dll";         Kind = "leaf_dll" },
    @{ Path = "positron_db\bin\$Configuration\positron_db.dll";                 Kind = "dll" },
    @{ Path = "positron_runtime\bin\$Configuration\positron_runtime.dll";       Kind = "dll" },
    @{ Path = "positron_http\bin\$Configuration\positron_http.dll";             Kind = "dll" },
    @{ Path = "positron_core\bin\$Configuration\positron_core.dll";             Kind = "dll" },
    @{ Path = "positron_browser\bin\$Configuration\positron_browser.dll";       Kind = "dll" },
    @{ Path = "positron_app\bin\$Configuration\positron.exe";                   Kind = "app" },
    @{ Path = "test_host\bin\$Configuration\test_host.exe";                     Kind = "app" },
    @{ Path = "device_tools\bin\$Configuration\positron_process_cleanup.exe";   Kind = "cleanup" },
    @{ Path = "device_tools\db_file_probe\bin\$Configuration\positron_db_file_probe.exe"; Kind = "tool" }
)

$forbiddenGlobal = @(
    "MSVCR90.dll", "MSVCR90D.dll", "MSVCP90.dll", "MSVCP90D.dll",
    "MFC90U.dll", "MFC90UD.dll", "IMAGING.dll", "AYGSHELL.dll",
    "WININET.dll", "toolhelp.dll"
)
$forbiddenDll = @("commctrl.dll")
# COREDLL.dll ordinals absent from Windows CE 5.0 (STANDARDSDK_500):
# 1877=MulDiv, 1883=AlphaBlend, 1985=GetWindowOrgEx, 1988=GetViewportOrgEx
$forbiddenCoreOrdinals = @{
    1877 = "MulDiv"
    1883 = "AlphaBlend"
    1985 = "GetWindowOrgEx"
    1988 = "GetViewportOrgEx"
}

$failures = @()
foreach ($t in $targets) {
    $full = Join-Path $repoRoot $t.Path
    if (-not (Test-Path $full)) { $failures += "Missing binary: $($t.Path)"; continue }
    $hdr = (& $dumpbin /headers $full | Out-String)
    $imp = (& $dumpbin /imports $full | Out-String)
    $mach = ($hdr -split "`r?`n" | Select-String "machine \(" | Select-Object -First 1)
    $subv = ($hdr -split "`r?`n" | Select-String "subsystem version" | Select-Object -First 1)
    $subs = ($hdr -split "`r?`n" | Select-String "subsystem \(" | Select-Object -First 1)
    $dlls = @($imp -split "`r?`n" | ForEach-Object {
        if ($_ -match '^\s+([A-Za-z0-9_\-\.]+\.dll)\s*$') { $Matches[1] }
    })
    $leaf = Split-Path $full -Leaf
    if (-not $mach -or $mach.ToString() -notmatch "1C2 machine \(Thumb\)") {
        $failures += "${leaf}: expected 1C2 Thumb machine, got '$mach'"
    }
    if (-not $subv -or $subv.ToString() -notmatch "5\.00\s+subsystem version") {
        $failures += "${leaf}: expected 5.00 subsystem version (CE5/WM5 compat), got '$subv'"
    }
    if (-not $subs -or $subs.ToString() -notmatch "Windows CE GUI") {
        $failures += "${leaf}: expected Windows CE GUI subsystem, got '$subs'"
    }
    if (-not ($dlls | Where-Object { $_ -ieq "COREDLL.dll" })) {
        $failures += "${leaf}: missing COREDLL.dll import"
    }
    $inCoreDll = $false
    foreach ($line in ($imp -split "`r?`n")) {
        if ($line -match '^\s+Summary\s*$') { break }
        if ($line -match '^\s+([A-Za-z0-9_\-\.]+\.dll)\s*$') {
            $inCoreDll = ($Matches[1] -ieq "COREDLL.dll")
            continue
        }
        if ($inCoreDll -and $line -match '^\s+Ordinal\s+(\d+)\s*$') {
            $ord = [int]$Matches[1]
            if ($forbiddenCoreOrdinals.ContainsKey($ord)) {
                $failures += "${leaf}: forbidden CE5-missing COREDLL.dll ordinal $ord ($($forbiddenCoreOrdinals[$ord]))"
            }
        }
    }
    foreach ($d in $dlls) {
        if ($forbiddenGlobal | Where-Object { $_ -ieq $d }) {
            $failures += "${leaf}: forbidden import $d"
        }
        if (($t.Kind -eq "dll" -or $t.Kind -eq "leaf_dll") -and
            ($forbiddenDll | Where-Object { $_ -ieq $d })) {
            $failures += "${leaf}: public DLL must not import $d"
        }
        if ($t.Kind -eq "leaf_dll" -and $d -imatch '^positron_.*\.dll$') {
            $failures += "${leaf}: leaf DLL must not import product DLL $d"
        }
        if ($t.Kind -eq "cleanup" -and $d -imatch '^positron_.*\.dll$') {
            $failures += "${leaf}: cleanup tool must not import product DLL $d"
        }
    }
}

if ($failures.Count -gt 0) {
    foreach ($f in $failures) { Write-Error $f }
    throw "PE binary compliance gate FAILED ($($failures.Count) violation(s))."
}
Write-Host ("PE compliance gate OK [{0}]: {1} ARMV4I binaries verified." -f $Configuration, $targets.Count)
exit 0
