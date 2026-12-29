<################################################################################
  Debug-only positron.exe capture helper.

  Full run (stage, deploy, launch, and take an initial log snapshot):
    scripts\debug_capture.bat -Configuration Debug

  Launch with application arguments for unattended Positron checks:
    scripts\debug_capture.bat -Configuration Debug `
        -AppArguments '--url https://example.com/ --click "#menu"'
    scripts\debug_capture.bat -Configuration Debug `
        -AppArguments '--url https://example.com/ --eval "..."'

  Keep pulling the log while the user exercises the running application:
    scripts\debug_capture.bat -PullOnly `
        -RemoteRoot "\SDMMC\Temp\Positron-device-gate\debug-capture-..." `
        -FollowSeconds 300

  A full run enumerates mounted external storage volumes, picks the one with
  the largest absolute free space meeting deployment requirements, and falls
  back to the internal Temp root only when no external volume qualifies or
  accepts deployment (failing if internal storage is also insufficient).
  PullOnly always uses the explicitly supplied root.

  The WMDC device must already be connected.  This helper never selects,
  cradles or resets a device.  Pass -ForceTerminatePositron when a stale
  positron.exe must be removed before the captured process is launched.
################################################################################>

param(
    [ValidateSet("Debug", "Release")]
    [string] $Configuration = "Debug",
    [string] $RemoteRoot = "",
    [string] $LocalRunRoot = "",
    [switch] $PullOnly,
    [int] $FollowSeconds = 0,
    [switch] $ForceTerminatePositron,
    [string] $AppArguments = ""
)

$ErrorActionPreference = "Stop"

function Write-Capture([string] $message)
{
    Write-Host ("[debug-capture] " + $message)
}

function Get-RunRoot([string] $requested, [string] $stamp)
{
    if ([string]::IsNullOrEmpty($requested)) {
        return Join-Path $repoRoot ("tmp\device-runs\debug-capture-" + $stamp)
    }
    if ([IO.Path]::IsPathRooted($requested)) {
        return [IO.Path]::GetFullPath($requested).TrimEnd("\")
    }
    return [IO.Path]::GetFullPath((Join-Path $repoRoot $requested)).TrimEnd("\")
}

function Get-RelativePath([string] $root, [string] $path)
{
    $rootUri = New-Object Uri(($root.TrimEnd("\") + "\"))
    $pathUri = New-Object Uri($path)
    return [Uri]::UnescapeDataString(
            $rootUri.MakeRelativeUri($pathUri).ToString()).Replace("/", "\")
}

function Get-RemoteOwnerRoot([string] $path)
{
    if ($path -match "^(\\[^\\]+\\Temp\\Positron-device-gate)\\") {
        return $Matches[1]
    }
    return "\Temp\Positron-device-gate"
}

function Ensure-RemoteDirectoryTree([string] $path)
{
    $current = ""
    foreach ($segment in ($path.Trim("\") -split "\\")) {
        if (![string]::IsNullOrEmpty($segment)) {
            $current += "\" + $segment
            [PositronDeviceRapi]::EnsureDirectory($current)
        }
    }
}

function Receive-DebugLog([string] $remotePath, [string] $localPath)
{
    for ($attempt = 0; $attempt -lt 5; $attempt++) {
        try {
            if ([PositronDeviceRapi]::TryCopyFileFromDevice(
                    $remotePath, $localPath)) {
                return $true
            }
        } catch {
            if ($attempt -eq 4) {
                throw
            }
        }
        Start-Sleep -Milliseconds 250
    }
    return $false
}

function Invoke-ProcessCleanup([string] $root)
{
    $cleanupExe = $root + "\positron_process_cleanup.exe"
    $remoteCleanupLog = $root + "\process-cleanup.log"
    $localCleanupLog = Join-Path $runRoot "process-cleanup.log"
    $summary = $null
    [PositronDeviceRapi]::DeleteFileIfExists($remoteCleanupLog)
    Write-Capture "starting isolated process cleanup helper"
    $cleanupPid = [PositronDeviceRapi]::LaunchProcess(
            $cleanupExe, $root, $null)
    Write-Capture ("cleanup helper pid={0}" -f $cleanupPid)
    $deadline = (Get-Date).AddSeconds(30)
    while ($null -eq $summary -and (Get-Date) -lt $deadline) {
        if ([PositronDeviceRapi]::TryCopyFileFromDevice(
                $remoteCleanupLog, $localCleanupLog)) {
            $text = Get-Content -LiteralPath $localCleanupLog -Raw -Encoding UTF8
            $match = [regex]::Match($text,
                    "(?m)^summary target_count=\d+ failed=\d+.*$")
            if ($match.Success) { $summary = $match.Value.Trim() }
        }
        if ($null -eq $summary) { Start-Sleep -Milliseconds 250 }
    }
    if ($null -eq $summary -or $summary -notmatch "\bfailed=0\b") {
        throw "Process cleanup did not confirm success; preserving the old application log."
    }
    Write-Capture ("process cleanup completed: " + $summary)
}

function Copy-StageToDevice([string] $stagePath, [string] $root)
{
    $files = @(Get-ChildItem -LiteralPath $stagePath -Recurse -File |
        Sort-Object -Property FullName)
    if ($files.Count -eq 0) {
        throw "Local stage is empty: $stagePath"
    }

    Ensure-RemoteDirectoryTree $root
    foreach ($file in $files) {
        $relative = Get-RelativePath $stagePath $file.FullName
        $remotePath = $root + "\" + $relative
        $parent = Split-Path -Parent $remotePath
        Ensure-RemoteDirectoryTree $parent
    }

    $index = 0
    foreach ($file in $files) {
        $index++
        $relative = Get-RelativePath $stagePath $file.FullName
        $remotePath = $root + "\" + $relative
        $copied = $false
        for ($attempt = 1; $attempt -le 2; $attempt++) {
            try {
                Write-Capture ("copying {0}/{1}: {2}" -f
                        $index, $files.Count, $relative)
                [PositronDeviceRapi]::CopyFileToDevice(
                        $file.FullName, $remotePath)
                $copied = $true
                break
            } catch {
                $message = $_.Exception.ToString()
                $retryable = $message -match
                        "RAPI=0x80072746|RAPI=0x80072775|device=5"
                if (!$retryable -or $attempt -eq 2) {
                    throw
                }
                Write-Capture ("reconnecting after transient copy failure: " +
                        $relative)
                [PositronDeviceRapi]::Disconnect()
                Start-Sleep -Milliseconds 300
                [PositronDeviceRapi]::Connect()
            }
        }
        if (!$copied) {
            throw "Copy did not complete: $relative"
        }
    }
    return $files.Count
}

if ([Environment]::Is64BitProcess) {
    throw "Run scripts\debug_capture.bat so the 32-bit WMDC RAPI client is used."
}
if ($FollowSeconds -lt 0) {
    throw "FollowSeconds cannot be negative."
}

$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
$runStamp = Get-Date -Format "yyyyMMdd-HHmmss"
$runRoot = Get-RunRoot $LocalRunRoot $runStamp
$localLog = Join-Path $runRoot "positron-debug.log"
$remoteLog = "\Temp\positron-debug.log"
$automaticRemoteRoot = [string]::IsNullOrEmpty($RemoteRoot)
$fallbackRemoteRoot = "\Temp\Positron-device-gate\debug-capture-" + $runStamp

if ($automaticRemoteRoot) {
    if ($PullOnly) {
        throw "-RemoteRoot is required with -PullOnly."
    }
} elseif ($RemoteRoot -match "(^|\\)\.\.?($|\\)" -or $RemoteRoot -notmatch
        "^(?:\\[^\\]+)?\\Temp\\Positron-device-gate\\[A-Za-z0-9._-]+$") {
    throw "Refusing unexpected remote root: $RemoteRoot"
}

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null

if (!$PullOnly) {
    $stageScript = Join-Path $repoRoot "scripts\stage.bat"
    $stagePath = Join-Path $runRoot "stage"
    Write-Capture ("staging $Configuration into $stagePath")
    Push-Location $repoRoot
    try {
        & $stageScript $Configuration $stagePath
        $stageExit = $LASTEXITCODE
    } finally {
        Pop-Location
    }
    if ($stageExit -ne 0) {
        throw "scripts\stage.bat failed with exit code $stageExit."
    }
    if (!(Test-Path -LiteralPath (Join-Path $stagePath "positron.exe") -PathType Leaf)) {
        throw "Staged payload is missing positron.exe: $stagePath"
    }
}

$deviceGate = Join-Path $repoRoot "scripts\device_gate.ps1"
$deviceGateText = Get-Content -LiteralPath $deviceGate -Raw -Encoding UTF8
$rapiMatch = [regex]::Match($deviceGateText,
        "(?s)\`$rapiSource = @'\r?\n(.*?)\r?\n'@")
if (!$rapiMatch.Success) {
    throw "Could not extract the RAPI helper from scripts\device_gate.ps1."
}
Add-Type -TypeDefinition $rapiMatch.Groups[1].Value -Language CSharp

$connected = $false
$remotePid = $null
$logFound = $false
$lastLogLength = -1

try {
    Write-Capture "connecting to the current WMDC device"
    [PositronDeviceRapi]::Connect()
    $connected = $true

    if (!$PullOnly) {
        $stageFiles = @(Get-ChildItem -LiteralPath $stagePath -Recurse -File)
        $payloadBytes = [uint64] 0
        foreach ($sf in $stageFiles) { $payloadBytes += [uint64]$sf.Length }
        $requiredBytes = $payloadBytes + [uint64] 1048576

        if ($automaticRemoteRoot) {
            $volumes = @([PositronDeviceRapi]::EnumerateExternalVolumes())
            foreach ($v in $volumes) {
                Write-Capture ("enumerated external volume: {0} free={1} total={2} api={3}" -f
                        $v.RootPath, [uint64]$v.Storage.FreeBytes,
                        [uint64]$v.Storage.TotalBytes, $v.Storage.Api)
            }
            $qualifying = @($volumes | Where-Object {
                $null -ne $_.Storage -and $_.Storage.Available -and
                $_.Storage.PathSpecific -and [uint64]$_.Storage.TotalBytes -gt 0 -and
                [uint64]$_.Storage.FreeBytes -ge $requiredBytes
            } | Sort-Object @{Expression = { [uint64]$_.Storage.FreeBytes }; Descending = $true},
                            @{Expression = { [string]$_.RootPath }; Ascending = $true})
            $deployed = $false
            foreach ($vol in $qualifying) {
                $candidateRoot = $vol.RootPath.TrimEnd("\") +
                        "\Temp\Positron-device-gate\debug-capture-" + $runStamp
                Write-Capture ("trying external volume {0} (free={1} >= required={2})" -f
                        $candidateRoot, [uint64]$vol.Storage.FreeBytes, $requiredBytes)
                try {
                    Ensure-RemoteDirectoryTree (Get-RemoteOwnerRoot $candidateRoot)
                    $fileCount = Copy-StageToDevice $stagePath $candidateRoot
                    $RemoteRoot = $candidateRoot
                    $deployed = $true
                    break
                } catch {
                    Write-Capture ("external deployment root {0} failed; trying next candidate: {1}" -f
                            $candidateRoot, $_.Exception.Message)
                    if ($connected) {
                        [PositronDeviceRapi]::Disconnect()
                        $connected = $false
                        Start-Sleep -Milliseconds 300
                        [PositronDeviceRapi]::Connect()
                        $connected = $true
                    }
                    try {
                        [void] [PositronDeviceRapi]::DeleteDirectoryTreeBestEffort(
                                $candidateRoot)
                    } catch {
                        Write-Capture ("could not remove partial external root; " +
                                "preserving it for diagnosis: {0}" -f
                                $_.Exception.Message)
                    }
                }
            }
            if (!$deployed) {
                Write-Capture ("no external storage volume satisfied deployment (required={0}); checking internal flash fallback {1}" -f
                        $requiredBytes, $fallbackRemoteRoot)
                $internalProbe = [PositronDeviceRapi]::QueryVolumeStorage("\Temp")
                if (!$internalProbe.Available) {
                    $internalProbe = [PositronDeviceRapi]::QueryObjectStoreStorage()
                }
                if (!$internalProbe.Available) {
                    throw "No external storage volume qualified and internal flash free space could not be queried."
                }
                if ([uint64]$internalProbe.FreeBytes -lt $requiredBytes) {
                    throw ("No external storage volume qualified and internal flash storage is insufficient: free={0} bytes, required={1} bytes (api={2})." -f
                            [uint64]$internalProbe.FreeBytes, $requiredBytes, $internalProbe.Api)
                }
                $RemoteRoot = $fallbackRemoteRoot
                Ensure-RemoteDirectoryTree (Get-RemoteOwnerRoot $RemoteRoot)
                $fileCount = Copy-StageToDevice $stagePath $RemoteRoot
            }
        } else {
            Ensure-RemoteDirectoryTree (Get-RemoteOwnerRoot $RemoteRoot)
            $fileCount = Copy-StageToDevice $stagePath $RemoteRoot
        }
        Write-Capture ("deployed {0} files to {1}" -f $fileCount, $RemoteRoot)

        if ($ForceTerminatePositron) {
            $previousLog = Join-Path $runRoot "previous-positron-debug.log"
            [void] (Receive-DebugLog $remoteLog $previousLog)
            Invoke-ProcessCleanup $RemoteRoot
        }

        [PositronDeviceRapi]::DeleteFileIfExists($remoteLog)
        $remoteExe = $RemoteRoot + "\positron.exe"
        if ([string]::IsNullOrEmpty($AppArguments)) {
            $remoteCommandLine = $null
            Write-Capture ("launching {0}" -f $remoteExe)
        } else {
            $remoteCommandLine = $AppArguments
            Write-Capture ("launching {0} with application arguments" -f
                    $remoteExe)
        }
        $remotePid = [PositronDeviceRapi]::LaunchProcess(
                $remoteExe, $RemoteRoot, $remoteCommandLine)
        Write-Capture ("remote pid={0}" -f $remotePid)
    }

    $deadline = (Get-Date).AddSeconds($FollowSeconds)
    do {
        $logFound = Receive-DebugLog $remoteLog $localLog
        if ($logFound) {
            $lastLogLength = (Get-Item -LiteralPath $localLog).Length
            Write-Capture ("log snapshot: {0} bytes -> {1}" -f
                    $lastLogLength, $localLog)
        } elseif ($FollowSeconds -eq 0) {
            Write-Capture "log is not available yet; exercise the app and run -PullOnly to capture it"
        }
        if ((Get-Date) -ge $deadline -or $FollowSeconds -eq 0) {
            break
        }
        Start-Sleep -Seconds 1
    } while ($true)

    Write-Capture ("LOCAL_RUN_ROOT={0}" -f $runRoot)
    Write-Capture ("REMOTE_ROOT={0}" -f $RemoteRoot)
    Write-Capture ("REMOTE_LOG={0}" -f $remoteLog)
    Write-Capture ("LOCAL_LOG={0}" -f $localLog)
    if ($null -ne $remotePid) {
        Write-Capture ("REMOTE_PID={0}" -f $remotePid)
    }
} finally {
    if ($connected) {
        [PositronDeviceRapi]::Disconnect()
    }
}

exit 0
