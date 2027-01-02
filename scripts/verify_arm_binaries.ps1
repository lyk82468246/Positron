<#
.SYNOPSIS
    Verify Positron ARMV4I PE binary compliance via VS2008 dumpbin.
#>
param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",
    [switch]$AccelOnly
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
    @{ Path = "device_tools\db_file_probe\bin\$Configuration\positron_db_file_probe.exe"; Kind = "tool" },
    @{ Path = "positron_cab\bin\$Configuration\positron_setup.dll";             Kind = "cleanup" }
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
if (-not $AccelOnly) {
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
}

# Verify optional multi-ISA acceleration plugins (PE + dumpbin /disasm hard gate).
$accelSpecs = @(
    @{ Path = "positron_accel\bin\$Configuration\positron_accel_armv5te.dll";   Kind = "armv5te";   Required = (-not $AccelOnly) },
    @{ Path = "positron_accel\bin\$Configuration\positron_accel_armv6.dll";     Kind = "armv6";     Required = $AccelOnly },
    @{ Path = "positron_accel\bin\$Configuration\positron_accel_armv6_vfp.dll"; Kind = "armv6_vfp"; Required = $AccelOnly },
    @{ Path = "positron_accel\bin\$Configuration\positron_accel_armv7.dll";     Kind = "armv7";     Required = $AccelOnly }
)
$accelChecked = 0
foreach ($a in $accelSpecs) {
    $full = Join-Path $repoRoot $a.Path
    if (-not (Test-Path $full)) {
        if ($a.Required) {
            $failures += "Missing required accel plugin: $($a.Path)"
        }
        continue
    }
    $accelChecked++
    $leaf = Split-Path $full -Leaf
    $hdr = (& $dumpbin /headers $full | Out-String)
    $imp = (& $dumpbin /imports $full | Out-String)
    $dis = (& $dumpbin /disasm $full | Out-String)
    $mach = ($hdr -split "`r?`n" | Select-String "machine \(" | Select-Object -First 1)
    $subv = ($hdr -split "`r?`n" | Select-String "subsystem version" | Select-Object -First 1)
    $subs = ($hdr -split "`r?`n" | Select-String "subsystem \(" | Select-Object -First 1)
    $dlls = @($imp -split "`r?`n" | ForEach-Object {
        if ($_ -match '^\s+([A-Za-z0-9_\-\.]+\.dll)\s*$') { $Matches[1] }
    })

    if (-not $mach -or $mach.ToString() -notmatch "1C2 machine \(Thumb\)") {
        $failures += "${leaf}: expected 1C2 Thumb machine, got '$mach'"
    }
    if (-not $subv -or $subv.ToString() -notmatch "5\.00\s+subsystem version") {
        $failures += "${leaf}: expected 5.00 subsystem version, got '$subv'"
    }
    if (-not $subs -or $subs.ToString() -notmatch "Windows CE GUI") {
        $failures += "${leaf}: expected Windows CE GUI subsystem, got '$subs'"
    }
    # Forbid d16-d31 / q8-q15 across ALL plugins (WinCE 5.2 FPU context-switch red line!)
    if ($dis -match '(?i)\b(d1[6-9]|d2[0-9]|d3[01]|q[89]|q1[0-5])\b') {
        $failures += "${leaf}: FORBIDDEN d16-d31 / q8-q15 register usage detected in disasm!"
    }

    if ($a.Kind -eq "armv5te") {
        if ($dlls.Count -ne 1 -or $dlls[0] -ine "COREDLL.dll") {
            $failures += "${leaf}: armv5te plugin must import COREDLL.dll only, got: $($dlls -join ', ')"
        }
        if ($dis -notmatch '(?i)\bsmulbb\b' -or $dis -notmatch '(?i)\bumlal\b' -or $dis -notmatch '(?i)\bclz\b') {
            $failures += "${leaf}: expected ARMv5TE instructions (smulbb/umlal/clz) in disasm"
        }
        if ($dis -match '(?i)\b(fmuls|fmuld|fadds|vmul\.f|vadd\.f)\b') {
            $failures += "${leaf}: armv5te plugin must not contain VFP instructions"
        }
    } elseif ($a.Kind -eq "armv6" -or $a.Kind -eq "armv6_vfp" -or $a.Kind -eq "armv7") {
        if ($dlls.Count -ne 0) {
            $failures += "${leaf}: CeGCC plugin must have 0 external DLL imports, got: $($dlls -join ', ')"
        }
        $textBlock = [regex]::Match($hdr, 'SECTION HEADER #\d+\r?\n\s+\.text name[\s\S]*?(?=SECTION HEADER #|\z)').Value
        if ([string]::IsNullOrEmpty($textBlock) -or $textBlock -match '(?m)^\s+Write\s*$') {
            $failures += "${leaf}: .text section missing or writable (run fix_cegcc_pe.py)"
        }
        if ($dis -notmatch '(?i)\bumaal\b' -or $dis -notmatch '(?i)\brev\b' -or $dis -notmatch '(?i)\buxtb16\b' -or $dis -notmatch '(?i)\busad8\b') {
            $failures += "${leaf}: expected ARMv6 SIMD instructions (umaal/rev/uxtb16/usad8) in disasm"
        }
        if ($a.Kind -eq "armv6") {
            if ($dis -match '(?i)(\brbit\b|\bE6FF[0-9A-F]F3[0-9A-F]\b)') {
                $failures += "${leaf}: armv6 plugin must NOT contain ARMv7 rbit instruction"
            }
            if ($dis -match '(?i)\b(fmuls|fmuld|fadds|flds|fsts|vmul\.f|vadd\.f|vcvt\.|vldr|vstr)\b') {
                $failures += "${leaf}: armv6 plugin must be vfp=0 (no VFP instructions)"
            }
        } elseif ($a.Kind -eq "armv6_vfp") {
            if ($dis -match '(?i)(\brbit\b|\bE6FF[0-9A-F]F3[0-9A-F]\b)') {
                $failures += "${leaf}: armv6_vfp plugin must NOT contain ARMv7 rbit instruction"
            }
            if ($dis -notmatch '(?i)\b(fmuls|flds|vmul\.f|vldr)\b') {
                $failures += "${leaf}: armv6_vfp plugin expected VFPv2 (d0-d15) instructions in disasm"
            }
        } else {
            if ($dis -notmatch '(?i)(\brbit\b|\bE6FF[0-9A-F]F3[0-9A-F]\b)') {
                $failures += "${leaf}: armv7 plugin must contain ARMv7 rbit probe instruction"
            }
            if ($dis -notmatch '(?i)\b(fmuls|flds|vmul\.f|vldr)\b') {
                $failures += "${leaf}: armv7 plugin expected VFPv3-D16 (d0-d15) instructions in disasm"
            }
        }
    }
}

if ($failures.Count -gt 0) {
    foreach ($f in $failures) { Write-Error $f }
    throw "PE binary compliance gate FAILED ($($failures.Count) violation(s))."
}
if ($AccelOnly) {
    Write-Host ("Accel PE & disasm gate OK [{0}]: {1} plugin(s) verified." -f $Configuration, $accelChecked)
} else {
    Write-Host ("PE compliance gate OK [{0}]: {1} ARMV4I binaries + {2} accel plugin(s) verified." -f $Configuration, $targets.Count, $accelChecked)
}
exit 0
