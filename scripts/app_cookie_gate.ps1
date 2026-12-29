# Consume a complete Debug package deployed by the formal module-audit gate
# and verify EXE shared HTTP cookie jar (navigation + subresources + document.cookie).
param(
    [Parameter(Mandatory=$true)][string] $RemoteRoot,
    [Parameter(Mandatory=$true)][string] $LocalRunRoot,
    [ValidatePattern('^app-cookie(?:-[a-z0-9]+)*$')]
    [string] $AttemptName = 'app-cookie'
)
$ErrorActionPreference = 'Stop'
function Get-Sha256([string] $path)
{
    $stream = [IO.File]::OpenRead($path)
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        return [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '')
    } finally {
        $sha.Dispose()
        $stream.Dispose()
    }
}
if ([Environment]::Is64BitProcess) { throw 'Run via 32-bit PowerShell (SysWOW64).' }
if ($RemoteRoot -match '(^|\\)\.\.?($|\\)' -or $RemoteRoot -notmatch '^(?:\\[^\\]+)?\\Temp\\Positron-device-gate\\[A-Za-z0-9._-]+$') {
    throw 'Expected an explicit deployment under Positron-device-gate.'
}
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$runRoot = [IO.Path]::GetFullPath((Join-Path $repoRoot $LocalRunRoot))
$stageRoot = Join-Path $runRoot 'stage'
$auditPath = Join-Path $runRoot 'module-audit-result.txt'
$audit = Get-Content -LiteralPath $auditPath -Raw -Encoding UTF8
if ($audit -notmatch '(?m)^status=PASS\s*$' -or
        $audit -notmatch '(?m)^remote_root=' + [regex]::Escape($RemoteRoot) + '\s*$' -or
        $audit -notmatch 'holders=0 unavailable=0') {
    throw 'The matching formal deployment must have a successful module audit.'
}
$gate = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'device_gate.ps1') -Raw -Encoding UTF8
$source = [regex]::Match($gate, "(?s)\`$rapiSource = @'\r?\n(.*?)\r?\n'@")
if (!$source.Success) { throw 'RAPI helper not found.' }
Add-Type -TypeDefinition $source.Groups[1].Value -Language CSharp
$evidenceRoot = Join-Path $runRoot $AttemptName
if (Test-Path $evidenceRoot) { throw 'Never overwrite an earlier acceptance attempt.' }
$roundtripRoot = Join-Path $evidenceRoot 'roundtrip'
New-Item -ItemType Directory -Path $roundtripRoot -Force | Out-Null
$connected = $false
try {
    [PositronDeviceRapi]::Connect()
    $connected = $true
    $before = [PositronDeviceRapi]::SnapshotCrashDumps()
    $remoteAudit = $RemoteRoot + '\module-audit.log'
    [PositronDeviceRapi]::DeleteFileIfExists($remoteAudit)
    [void] [PositronDeviceRapi]::LaunchProcess(
        ($RemoteRoot + '\positron_process_cleanup.exe'), $null, '--audit-modules')
    $localAudit = Join-Path $evidenceRoot 'module-audit.log'
    $deadline = (Get-Date).AddSeconds(30)
    $auditOk = $false
    do {
        if ([PositronDeviceRapi]::TryCopyFileFromDevice($remoteAudit, $localAudit)) {
            $text = Get-Content -LiteralPath $localAudit -Raw -Encoding UTF8
            if ($text -match '(?m)^module_audit holders=(\d+) unavailable=(\d+)\s*$') {
                if ($Matches[1] -ne '0' -or $Matches[2] -ne '0') {
                    throw 'DLL holders or unavailable snapshot prevent launch.'
                }
                $auditOk = $true
                break
            }
        }
        Start-Sleep -Milliseconds 150
    } while ((Get-Date) -lt $deadline)
    if (!$auditOk) { throw 'Pre-launch module audit timed out.' }
    . (Join-Path $PSScriptRoot 'app_stage_binaries.ps1')
    $files = @(Get-PositronAppStageBinaries -StageRoot $stageRoot)
    foreach ($file in $files) {
        $local = Join-Path $roundtripRoot $file.Name
        if (![PositronDeviceRapi]::TryCopyFileFromDevice(($RemoteRoot + '\' + $file.Name), $local)) {
            throw ('Cannot read back ' + $file.Name)
        }
        if ((Get-Sha256 $local) -ne (Get-Sha256 $file.FullName)) {
            throw ('Mixed deployment: ' + $file.Name)
        }
    }
    $remoteLog = '\Temp\positron-debug.log'
    $localLog = Join-Path $evidenceRoot 'positron-debug.log'
    [PositronDeviceRapi]::DeleteFileIfExists($remoteLog)
    $appPid = [PositronDeviceRapi]::LaunchProcess(
        ($RemoteRoot + '\positron.exe'), $null, '--selftest-cookies')
    $deadline = (Get-Date).AddSeconds(90)
    $complete = $false
    do {
        if ([PositronDeviceRapi]::TryCopyFileFromDevice($remoteLog, $localLog)) {
            $text = Get-Content -LiteralPath $localLog -Raw -Encoding UTF8
            if ($text -match 'cookie-session selftest FAILED|cookie-jar close FAILED') {
                throw ('EXE cookie selftest failed. See ' + $localLog)
            }
            if ($text -match ('debug-session pid={0}\b' -f $appPid) -and
                    $text -match 'positron cookie-session selftest OK' -and
                    $text -match 'positron cookie-jar close OK') {
                $complete = $true
                break
            }
        }
        Start-Sleep -Milliseconds 200
    } while ((Get-Date) -lt $deadline)
    if (!$complete) { throw 'Timed out waiting for EXE cookie selftest log.' }

    # Post-exit module audit (holders=0 confirms clean process exit).
    $postAuditLocal = Join-Path $evidenceRoot 'post-module-audit.log'
    $postOk = $false
    $deadline = (Get-Date).AddSeconds(30)
    do {
        [PositronDeviceRapi]::DeleteFileIfExists($remoteAudit)
        [void] [PositronDeviceRapi]::LaunchProcess(
            ($RemoteRoot + '\positron_process_cleanup.exe'), $null, '--audit-modules')
        Start-Sleep -Milliseconds 400
        if ([PositronDeviceRapi]::TryCopyFileFromDevice($remoteAudit, $postAuditLocal)) {
            $pt = Get-Content -LiteralPath $postAuditLocal -Raw -Encoding UTF8
            if ($pt -match '(?m)^module_audit holders=0 unavailable=0\s*$') {
                $postOk = $true
                break
            }
        }
    } while ((Get-Date) -lt $deadline)
    if (!$postOk) { throw 'Post-exit module audit did not reach holders=0.' }

    $after = [PositronDeviceRapi]::SnapshotCrashDumps()
    foreach ($entry in $after.GetEnumerator()) {
        if (!$before.ContainsKey($entry.Key) -or $before[$entry.Key] -ne $entry.Value) {
            throw ('New crash dump: ' + $entry.Key)
        }
    }
    $summary = @(
        'status=PASS',
        ('pid=' + $appPid),
        ('binary_roundtrip=' + $files.Count + '/' + $files.Count),
        'cookie_selftest=OK',
        'cookie_jar_close=OK',
        'post_module_audit=holders=0 unavailable=0',
        'crash_check=PASS',
        'new_crash_dump_count=0'
    )
    Set-Content -LiteralPath (Join-Path $evidenceRoot 'result.txt') -Value $summary -Encoding UTF8
    $summary | ForEach-Object { Write-Host ('[app-cookie-gate] ' + $_) }
} finally {
    if ($connected) { [PositronDeviceRapi]::Disconnect() }
}
