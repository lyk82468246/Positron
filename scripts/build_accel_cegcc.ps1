<#
.SYNOPSIS
    Build Positron ARMv6 and ARMv7-A acceleration plugins via WSL2 CeGCC,
    normalize PE headers for WM 6.1/6.5, and run dumpbin disassembly gates.
#>
$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$drive = $repoRoot.Substring(0, 1).ToLowerInvariant()
$wslPath = "/mnt/" + $drive + ($repoRoot.Substring(2) -replace '\\', '/')

Write-Host "=== Building CeGCC ARMv6 & ARMv7 plugins via WSL2 ==="
# Ensure shell script has LF line endings before running under sh
$shFile = Join-Path $PSScriptRoot "build_accel_cegcc.sh"
$shText = [IO.File]::ReadAllText($shFile, [Text.Encoding]::UTF8).Replace("`r`n", "`n")
[IO.File]::WriteAllText($shFile, $shText, (New-Object Text.UTF8Encoding($false)))

& wsl -e sh "$wslPath/scripts/build_accel_cegcc.sh"
if ($LASTEXITCODE -ne 0) {
    throw "CeGCC plugin build failed with exit code $LASTEXITCODE"
}

Write-Host "=== Running PE & Disassembly compliance gate ==="
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "verify_arm_binaries.ps1") -Configuration Release -AccelOnly
if ($LASTEXITCODE -ne 0) {
    throw "Accel plugin PE/disassembly gate FAILED!"
}
Write-Host "=== CeGCC ARMv6 & ARMv7 plugins verified ==="
exit 0
