param(
    [string] $Candidate = "next222",
    [ValidateSet("Debug", "Release")]
    [string] $Configuration = "Debug",
    [int] $TimeoutSeconds = 1200,
    [string] $RemoteBase = "",
    [string] $TestSelection = "",
    [switch] $EnableJavaScript,
    [switch] $ForceTerminatePositron,
    [switch] $ModuleAuditOnly,
    [switch] $PreserveDeployment,
    [string] $PlatformName = "",
    [string] $DeviceName = ""
)

$ErrorActionPreference = "Stop"

function Write-Stage([string] $message)
{
    Write-Host ("[device-gate] " + $message)
}

function Get-RapiWriteChunkBytes([int] $attempt)
{
    if ($attempt -eq 1) { return 16384 }
    if ($attempt -eq 2) { return 1024 }
    throw 'RAPI copy permits only the initial attempt and one bounded retry.'
}

function Get-ConfiguredTests([string] $iniPath)
{
    $selection = $null
    $autoCount = 0
    foreach ($line in Get-Content -LiteralPath $iniPath -Encoding UTF8) {
        $trimmed = $line.Trim()
        if ($trimmed.Length -eq 0 -or $trimmed.StartsWith("#") -or
                $trimmed.StartsWith(";")) {
            continue
        }
        if ($trimmed -match "^auto\s*=\s*(.+)$") {
            if ($Matches[1] -notmatch '^1\s*(#.*)?$') {
                throw "The automatic device gate requires auto=1 in $iniPath."
            }
            $autoCount++
        }
        if ($trimmed -match "^tests\s*=\s*(.+)$") {
            if ($null -ne $selection) {
                throw "Duplicate tests= in $iniPath."
            }
            $selection = $Matches[1]
        }
    }
    if ($autoCount -ne 1) {
        throw "The automatic device gate requires exactly one auto=1 in $iniPath."
    }
    if ([string]::IsNullOrEmpty($selection)) {
        throw "No tests= selection was found in $iniPath."
    }

    $hostSource = [IO.File]::ReadAllText(
            (Join-Path $repoRoot 'test_host\main.c'), [Text.Encoding]::UTF8)
    $dispatchStart = $hostSource.IndexOf('static int run_configured_tests(')
    if ($dispatchStart -lt 0) { throw 'Cannot locate the host test dispatcher.' }
    $available = New-Object 'System.Collections.Generic.HashSet[string]'
    foreach ($entry in [regex]::Matches($hostSource.Substring($dispatchStart),
            '(?m)^\s*case (\d+):\s*ok\s*=')) {
        [void] $available.Add($entry.Groups[1].Value)
    }
    if ($available.Count -eq 0) { throw 'Host test dispatcher is empty.' }
    # TEST7 and TEST7b are dispatched together before the numbered switch.
    [void] $available.Add('7')
    [void] $available.Add('999')
    [void] $available.Add('7b')
    $maximum = ($available | Where-Object { $_ -match '^\d+$' } |
            ForEach-Object { [int] $_ } | Measure-Object -Maximum).Maximum
    $selection = ($selection -split '#', 2)[0]
    $tests = New-Object "System.Collections.Generic.HashSet[string]"
    foreach ($token in ($selection -split "[,\s]+")) {
        if ([string]::IsNullOrEmpty($token)) {
            continue
        }
        if ($token -match "^(\d+)-(\d+)$") {
            $first = [int] $Matches[1]
            $last = [int] $Matches[2]
            if ($last -lt $first) {
                throw "Descending test range is invalid: $token."
            }
            if ($first -lt 1 -or $last -gt $maximum) {
                throw "Test range is outside the host dispatcher: $token."
            }
            if ($first -le 999 -and $last -ge 999 -and $first -ne $last) {
                throw 'TEST999 must be selected separately from ranges.'
            }
            for ($number = $first; $number -le $last; $number++) {
                [void] $tests.Add($number.ToString())
            }
        } elseif ($token -match "^\d+$") {
            [void] $tests.Add(([int] $token).ToString())
        } elseif ($token.ToLowerInvariant() -eq "7b") {
            [void] $tests.Add("7b")
        } else {
            throw "Invalid test selector: $token."
        }
    }
    foreach ($test in $tests) {
        if (!$available.Contains($test)) {
            throw "TEST $test is unavailable in test_host; refusing deployment of $iniPath."
        }
    }
    if ($tests.Count -eq 0) { throw "Empty test selection in $iniPath." }
    return $tests
}

function Get-RelativePath([string] $root, [string] $path)
{
    $rootUri = New-Object Uri(($root.TrimEnd("\") + "\"))
    $pathUri = New-Object Uri($path)
    return [Uri]::UnescapeDataString(
            $rootUri.MakeRelativeUri($pathUri).ToString()).Replace("/", "\")
}

function Get-Sha256([string] $path)
{
    $sha256 = [Security.Cryptography.SHA256]::Create()
    $stream = [IO.File]::OpenRead($path)
    try {
        $bytes = $sha256.ComputeHash($stream)
        return [BitConverter]::ToString($bytes).Replace("-", "")
    } finally {
        $stream.Dispose()
        $sha256.Dispose()
    }
}

function Write-ResultFile(
        [string] $path,
        [string] $status,
        [string] $target,
        [string] $remoteRoot,
        [string] $exitCode,
        [string[]] $checks)
{
    $lines = @(
        "status=$status",
        "target=$target",
        "remote_root=$remoteRoot",
        "remote_exit_code=$exitCode"
    )
    $lines += $checks
    Set-Content -LiteralPath $path -Value $lines -Encoding UTF8
}

function Get-CompletionMarker([string] $logText)
{
    if ($logText -match "(?m)^\[INFO\] TESTBENCH PASS\s*$") {
        return "PASS"
    }
    if ($logText -match "(?m)^\[ERROR\] TESTBENCH FAIL\s*$") {
        return "FAIL"
    }
    return "none"
}

function Receive-CompleteRemoteLog(
        [string] $remotePath,
        [string] $localPath)
{
    $firstText = $null
    for ($attempt = 0; $attempt -lt 2; $attempt++) {
        if (![PositronDeviceRapi]::TryCopyFileFromDevice(
                $remotePath, $localPath)) {
            return $false
        }
        $text = Get-Content -LiteralPath $localPath -Raw -Encoding UTF8
        if ((Get-CompletionMarker $text) -eq "none") {
            return $false
        }
        if ($attempt -eq 0) {
            $firstText = $text
            Start-Sleep -Milliseconds 250
        } elseif ($text -ne $firstText) {
            return $false
        }
    }
    return $true
}

function Remove-RemoteDirectorySafely([string] $remotePath)
{
    for ($attempt = 0; $attempt -lt 2; $attempt++) {
        try {
            [PositronDeviceRapi]::DeleteDirectoryTree($remotePath)
            return $true
        } catch {
            if ($attempt -eq 0) {
                Start-Sleep -Milliseconds 250
            }
        }
    }
    return $false
}

function Remove-RemoteDirectoryBestEffort([string] $remotePath)
{
    for ($attempt = 0; $attempt -lt 2; $attempt++) {
        try {
            if ([PositronDeviceRapi]::DeleteDirectoryTreeBestEffort(
                    $remotePath)) {
                return $true
            }
        } catch {
            if ($attempt -eq 0) {
                Start-Sleep -Milliseconds 250
            }
        }
    }
    return $false
}

function Ensure-RemoteOwnerRoot([string] $ownerRoot)
{
    $ownerDirectory = ""
    foreach ($segment in ($ownerRoot.Trim("\") -split "\\")) {
        if (![string]::IsNullOrEmpty($segment)) {
            $ownerDirectory += "\" + $segment
            Write-Stage "ensuring remote owner directory: $ownerDirectory"
            [PositronDeviceRapi]::EnsureDirectory($ownerDirectory)
        }
    }
}

function Get-RemoteGatePaths(
        [string] $ownerRoot,
        [string] $candidate,
        [string] $runStamp,
        [string] $executableName)
{
    $root = $ownerRoot.TrimEnd("\") + "\" + $candidate + "-" + $runStamp
    return New-Object PSObject -Property @{
        OwnerRoot = $ownerRoot.TrimEnd("\")
        Root = $root
        Exe = $root + "\" + $executableName
        Log = $root + "\test_host.log"
    }
}

function Get-RemoteDirectorySet(
        [string] $root,
        [object[]] $payload,
        [string] $stageRoot)
{
    $directories = New-Object "System.Collections.Generic.HashSet[string]"
    [void] $directories.Add($root)
    foreach ($file in $payload) {
        $relative = Get-RelativePath $stageRoot $file.FullName
        $remotePath = $root + "\" + $relative
        $remoteDirectory = Split-Path -Parent $remotePath
        if (![string]::IsNullOrEmpty($remoteDirectory)) {
            $currentDirectory = ""
            foreach ($segment in ($remoteDirectory.Trim("\") -split "\\")) {
                if (![string]::IsNullOrEmpty($segment)) {
                    $currentDirectory += "\" + $segment
                    [void] $directories.Add($currentDirectory)
                }
            }
        }
    }
    return $directories
}

function Get-RemoteBaseSelection(
        [bool] $automatic,
        [bool] $probeAvailable,
        [bool] $pathSpecific,
        [uint64] $freeBytes,
        [uint64] $requiredBytes)
{
    if (!$automatic) {
        return "explicit"
    }
    if ($probeAvailable -and $pathSpecific -and
            $freeBytes -ge $requiredBytes) {
        return "external"
    }
    return "internal_fallback"
}

function Select-RemoteDeploymentBase(
        [bool] $automatic,
        [string] $explicitRemoteBase,
        [object[]] $externalVolumes,
        [uint64] $requiredBytes,
        [string] $fallbackRemoteBase)
{
    if (!$automatic) {
        $trimmed = $explicitRemoteBase.TrimEnd("\")
        return New-Object PSObject -Property @{
            Selection = "explicit"
            RemoteBase = $trimmed
            PreferredRemoteBase = $trimmed
            SelectedVolume = $null
            QualifyingExternalBases = @()
            FallbackReason = "none"
        }
    }

    $allVolumes = @()
    if ($null -ne $externalVolumes) {
        $allVolumes = @($externalVolumes | Where-Object { $null -ne $_ })
    }
    $probed = @($allVolumes | Where-Object {
        $null -ne $_.Storage -and $_.Storage.Available -and
        $_.Storage.PathSpecific -and [uint64]$_.Storage.TotalBytes -gt 0
    } | Sort-Object @{Expression = { [uint64]$_.Storage.FreeBytes }; Descending = $true},
                    @{Expression = { [string]$_.RootPath }; Ascending = $true})
    $qualifying = @($probed | Where-Object {
        [uint64]$_.Storage.FreeBytes -ge $requiredBytes
    })

    if ($qualifying.Count -gt 0) {
        $best = $qualifying[0]
        $qualifyingBases = @($qualifying | ForEach-Object {
            ($_.RootPath.TrimEnd("\") + "\Temp\Positron-device-gate")
        })
        return New-Object PSObject -Property @{
            Selection = "external"
            RemoteBase = $qualifyingBases[0]
            PreferredRemoteBase = $qualifyingBases[0]
            SelectedVolume = $best
            QualifyingExternalBases = $qualifyingBases
            FallbackReason = "none"
        }
    }

    if ($allVolumes.Count -eq 0) {
        $reason = "no mounted external storage volumes detected"
        $preferred = "none"
    } elseif ($probed.Count -eq 0) {
        $names = ($allVolumes | ForEach-Object { $_.RootPath }) -join ", "
        $reason = "mounted external volumes ($names) did not expose path-specific free space"
        $preferred = $allVolumes[0].RootPath.TrimEnd("\") + "\Temp\Positron-device-gate"
    } else {
        $best = $probed[0]
        $reason = ("no external storage volume meets required {0} bytes (largest: {1} free={2} total={3})" -f
                $requiredBytes, $best.RootPath, [uint64]$best.Storage.FreeBytes,
                [uint64]$best.Storage.TotalBytes)
        $preferred = $best.RootPath.TrimEnd("\") + "\Temp\Positron-device-gate"
    }

    return New-Object PSObject -Property @{
        Selection = "internal_fallback"
        RemoteBase = $fallbackRemoteBase.TrimEnd("\")
        PreferredRemoteBase = $preferred
        SelectedVolume = if ($probed.Count -gt 0) { $probed[0] } else { $null }
        QualifyingExternalBases = @()
        FallbackReason = $reason
    }
}

if ($Candidate -notmatch "^[A-Za-z0-9][A-Za-z0-9._-]*$") {
    throw "Candidate must contain only letters, digits, dot, underscore or dash."
}
if ($TimeoutSeconds -lt 30) {
    throw "TimeoutSeconds must be at least 30."
}
if ($ModuleAuditOnly -and $ForceTerminatePositron) {
    throw "-ModuleAuditOnly cannot be combined with -ForceTerminatePositron."
}
if (![string]::IsNullOrEmpty($RemoteBase) -and
        ($RemoteBase -notmatch "^\\[^\\]+\\[^\\]+" -or
         $RemoteBase -match "(^|\\)\.\.?($|\\)")) {
    throw "RemoteBase must be an absolute device path with at least two non-dot segments."
}
if ([Environment]::Is64BitOperatingSystem -and [Environment]::Is64BitProcess) {
    $ps32 = Join-Path $env:WINDIR "SysWOW64\WindowsPowerShell\v1.0\powershell.exe"
    if (!(Test-Path -LiteralPath $ps32)) {
        throw "32-bit Windows PowerShell not found at $ps32."
    }
    $fwd = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $MyInvocation.MyCommand.Path)
    foreach ($kv in $PSBoundParameters.GetEnumerator()) {
        if ($kv.Value -is [switch]) {
            if ($kv.Value.IsPresent) { $fwd += ("-" + $kv.Key) }
        } else {
            $fwd += ("-" + $kv.Key)
            $fwd += [string]$kv.Value
        }
    }
    & $ps32 @fwd
    exit $LASTEXITCODE
}
if (![Environment]::Is64BitOperatingSystem) {
    throw "Run scripts\device_gate.bat on a 64-bit host with the 32-bit WMDC RAPI client."
}
if (![string]::IsNullOrEmpty($PlatformName) -or
        ![string]::IsNullOrEmpty($DeviceName)) {
    throw "-PlatformName and -DeviceName are not valid for the RAPI gate. RAPI always consumes WMDC's current connected device and never selects a VMID or target."
}
# An empty -RemoteBase enumerates mounted external volumes, selects the one
# with the largest absolute free space meeting deployment requirements, and
# falls back to internal flash (\Temp\Positron-device-gate) only if no external
# volume qualifies.  An explicit -RemoteBase stays strict and never moves.
$preferredRemoteBase = "none"
$fallbackRemoteBase = "\Temp\Positron-device-gate"
$automaticRemoteBase = [string]::IsNullOrEmpty($RemoteBase)
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
$stageScript = Join-Path $PSScriptRoot "stage.bat"

$runStamp = Get-Date -Format "yyyyMMdd-HHmmss"
$runRoot = Join-Path $repoRoot ("tmp\device-runs\" + $runStamp + "-" + $Candidate)
$localStage = Join-Path $runRoot "stage"
$localLog = Join-Path $runRoot "test_host.log"
$localCleanupLog = Join-Path $runRoot "process-cleanup.log"
$localModuleAuditLog = Join-Path $runRoot "module-audit.log"
$resultPath = Join-Path $runRoot "device-gate-result.txt"
$manifestPath = Join-Path $runRoot "payload-sha256.txt"
$preflightPath = Join-Path $runRoot "device-gate-preflight.txt"
New-Item -ItemType Directory -Path $localStage -Force | Out-Null

Write-Stage "building and staging $Candidate ($Configuration)"
& $stageScript $Configuration $localStage
if ($LASTEXITCODE -ne 0) {
    throw "scripts\stage.bat failed with exit code $LASTEXITCODE."
}

$required = @(
    "positron_tls.dll",
    "positron_json.dll",
    "positron_archive.dll",
    "positron_runtime.dll",
    "positron_media.dll",
    "positron_db.dll",
    "positron_http.dll",
    "positron_core.dll",
    "positron_image.dll",
    "positron_script.dll",
    "positron_browser.dll",
    "test_host.exe",
    "positron_process_cleanup.exe",
    "test_host.ini",
    "fonts\PositronSymbolsBasic.ttf",
    "fonts\PositronSymbols.ttf",
    "fonts\PositronEmoji.ttf"
)
foreach ($relative in $required) {
    if (!(Test-Path -LiteralPath (Join-Path $localStage $relative))) {
        throw "Staged payload is missing $relative."
    }
}

$stagedIni = Join-Path $localStage "test_host.ini"
if (![string]::IsNullOrEmpty($TestSelection)) {
    if ($TestSelection -match "[\r\n]") {
        throw "TestSelection must be a single tests= value."
    }
    $iniText = [IO.File]::ReadAllText($stagedIni, [Text.Encoding]::UTF8)
    if ($iniText -notmatch "(?m)^\s*tests\s*=.*$") {
        throw "The staged test_host.ini has no tests= line to override."
    }
    $iniText = [regex]::Replace($iniText,
            "(?m)^\s*tests\s*=.*$", "tests=" + $TestSelection, 1)
    [IO.File]::WriteAllText($stagedIni, $iniText,
            (New-Object Text.UTF8Encoding($false)))
    Write-Stage "staged test override: $TestSelection"
}
if ($EnableJavaScript) {
    $iniText = [IO.File]::ReadAllText($stagedIni, [Text.Encoding]::UTF8)
    if ($iniText -notmatch "(?m)^\s*javascript\s*=") {
        throw "The staged test_host.ini has no javascript= line to override."
    }
    $iniText = [regex]::Replace($iniText,
            "(?m)^\s*javascript\s*=.*$", "javascript=1", 1)
    [IO.File]::WriteAllText($stagedIni, $iniText,
            (New-Object Text.UTF8Encoding($false)))
    Write-Stage "staged browser JavaScript override: javascript=1"
}
if ($ForceTerminatePositron) {
    Write-Stage "force cleanup enabled: remote helper will terminate exact positron.exe/test_host-run-* matches before loading product DLLs"
}

$expectedTests = Get-ConfiguredTests $stagedIni
$payloadFiles = @(Get-ChildItem -LiteralPath $localStage -Recurse -File)
$manifest = foreach ($file in ($payloadFiles | Sort-Object FullName)) {
    $relative = Get-RelativePath $localStage $file.FullName
    $hash = Get-Sha256 $file.FullName
    "$hash  $relative"
}
Set-Content -LiteralPath $manifestPath -Value $manifest -Encoding ASCII

$payloadBytesValue = ($payloadFiles | Measure-Object -Property Length -Sum).Sum
if ($null -eq $payloadBytesValue) {
    $payloadBytesValue = 0
}
$storagePayloadBytes = [uint64] $payloadBytesValue
$storageReserveBytes = [uint64] 1048576
$storageRequiredBytes = $storagePayloadBytes + $storageReserveBytes
$internalCacheReserveBytes = [uint64] 65536
$priorEvidenceRoot = Join-Path $runRoot "prior-logs"
New-Item -ItemType Directory -Path $priorEvidenceRoot -Force | Out-Null

$rapiSource = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;

public static class PositronDeviceRapi
{
    private const uint GENERIC_READ = 0x80000000;
    private const uint GENERIC_WRITE = 0x40000000;
    private const uint FILE_SHARE_READ = 0x00000001;
    private const uint FILE_SHARE_WRITE = 0x00000002;
    private const uint CREATE_ALWAYS = 2;
    private const uint OPEN_EXISTING = 3;
    private const uint FILE_ATTRIBUTE_READONLY = 0x00000001;
    private const uint FILE_ATTRIBUTE_HIDDEN = 0x00000002;
    private const uint FILE_ATTRIBUTE_SYSTEM = 0x00000004;
    private const uint FILE_ATTRIBUTE_DIRECTORY = 0x00000010;
    private const uint FILE_ATTRIBUTE_INROM = 0x00000040;
    private const uint FILE_ATTRIBUTE_NORMAL = 0x00000080;
    private const uint FILE_ATTRIBUTE_TEMPORARY = 0x00000100;
    private const uint FILE_ATTRIBUTE_ROMMODULE = 0x00002000;
    private const uint INVALID_FILE_ATTRIBUTES = 0xffffffff;

    [StructLayout(LayoutKind.Sequential)]
    private struct StartupInfo
    {
        public uint cb;
        public IntPtr lpReserved;
        public IntPtr lpDesktop;
        public IntPtr lpTitle;
        public uint dwX;
        public uint dwY;
        public uint dwXSize;
        public uint dwYSize;
        public uint dwXCountChars;
        public uint dwYCountChars;
        public uint dwFillAttribute;
        public uint dwFlags;
        public ushort wShowWindow;
        public ushort cbReserved2;
        public IntPtr lpReserved2;
        public IntPtr hStdInput;
        public IntPtr hStdOutput;
        public IntPtr hStdError;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct ProcessInformation
    {
        public IntPtr hProcess;
        public IntPtr hThread;
        public uint dwProcessId;
        public uint dwThreadId;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct FileTime
    {
        public uint dwLowDateTime;
        public uint dwHighDateTime;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct CeFindData
    {
        public uint dwFileAttributes;
        public FileTime ftCreationTime;
        public FileTime ftLastAccessTime;
        public FileTime ftLastWriteTime;
        public uint nFileSizeHigh;
        public uint nFileSizeLow;
        public uint dwOID;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)]
        public string cFileName;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct RapiInit
    {
        public uint cbSize;
        public IntPtr heRapiInit;
        public int hrRapiInit;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct StoreInformation
    {
        public uint dwStoreSize;
        public uint dwFreeSize;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct LargeInteger
    {
        public uint LowPart;
        public uint HighPart;

        public ulong ToUInt64()
        {
            return ((ulong) HighPart << 32) | LowPart;
        }
    }

    public sealed class StorageProbe
    {
        public bool Available;
        public bool PathSpecific;
        public string Api;
        public string Scope;
        public ulong FreeBytes;
        public ulong TotalBytes;
        public ulong TotalFreeBytes;

        public StorageProbe(bool available, bool pathSpecific,
                string api, string scope, ulong freeBytes,
                ulong totalBytes, ulong totalFreeBytes)
        {
            Available = available;
            PathSpecific = pathSpecific;
            Api = api;
            Scope = scope;
            FreeBytes = freeBytes;
            TotalBytes = totalBytes;
            TotalFreeBytes = totalFreeBytes;
        }
    }

    public sealed class VolumeInfo
    {
        public string Name;
        public string RootPath;
        public uint Attributes;
        public StorageProbe Storage;

        public VolumeInfo(string name, string rootPath, uint attributes,
                StorageProbe storage)
        {
            Name = name;
            RootPath = rootPath;
            Attributes = attributes;
            Storage = storage;
        }
    }

    private const uint WAIT_OBJECT_0 = 0x00000000;
    private const uint WAIT_TIMEOUT = 0x00000102;
    private const uint WAIT_FAILED = 0xffffffff;
    private const uint RAPI_INIT_TIMEOUT_MS = 30000;
    /* Some WM6 DMA images reset the RAPI stream when a full 32 KiB packet
     * starts at the 512 KiB boundary.  Keep both directions below that
     * legacy boundary while retaining bounded transfer overhead. */
    private const int RAPI_TRANSFER_CHUNK_BYTES = 16384;

    [DllImport("rapi.dll", ExactSpelling = true)]
    private static extern int CeRapiInitEx(ref RapiInit init);

    [DllImport("rapi.dll", ExactSpelling = true)]
    private static extern int CeRapiUninit();

    [DllImport("rapi.dll", ExactSpelling = true)]
    private static extern int CeRapiGetError();

    [DllImport("rapi.dll", ExactSpelling = true)]
    private static extern uint CeGetLastError();

    [DllImport("rapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeGetDiskFreeSpaceEx(
        string directoryName, out LargeInteger freeBytesAvailableToCaller,
        out LargeInteger totalNumberOfBytes,
        out LargeInteger totalNumberOfFreeBytes);

    [DllImport("rapi.dll", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeGetStoreInformation(
        out StoreInformation storeInformation);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern uint WaitForSingleObject(
        IntPtr handle, uint milliseconds);

    [DllImport("rapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeCreateDirectory(
        string pathName, IntPtr securityAttributes);

    [DllImport("rapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern uint CeGetFileAttributes(string fileName);

    [DllImport("rapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern IntPtr CeCreateFile(
        string fileName, uint desiredAccess, uint shareMode,
        IntPtr securityAttributes, uint creationDisposition,
        uint flagsAndAttributes, IntPtr templateFile);

    [DllImport("rapi.dll", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeReadFile(
        IntPtr file, [Out] byte[] buffer, uint bytesToRead,
        out uint bytesRead, IntPtr overlapped);

    [DllImport("rapi.dll", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeWriteFile(
        IntPtr file, byte[] buffer, uint bytesToWrite,
        out uint bytesWritten, IntPtr overlapped);

    [DllImport("rapi.dll", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeCloseHandle(IntPtr handle);

    [DllImport("rapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeMoveFile(
        string existingFileName, string newFileName);

    [DllImport("rapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern IntPtr CeFindFirstFile(
        string fileName, out CeFindData findData);

    [DllImport("rapi.dll", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeFindNextFile(
        IntPtr findHandle, out CeFindData findData);

    [DllImport("rapi.dll", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeFindClose(IntPtr findHandle);

    [DllImport("rapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeDeleteFile(string fileName);

    [DllImport("rapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeSetFileAttributes(
        string fileName, uint fileAttributes);

    [DllImport("rapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeRemoveDirectory(string pathName);

    [DllImport("rapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CeCreateProcess(
        string imageName, string commandLine,
        IntPtr processAttributes, IntPtr threadAttributes,
        [MarshalAs(UnmanagedType.Bool)] bool inheritHandles,
        uint creationFlags, IntPtr environment, string currentDirectory,
        ref StartupInfo startupInfo,
        out ProcessInformation processInformation);

    private static bool IsInvalidHandle(IntPtr handle)
    {
        return handle == new IntPtr(-1);
    }

    private static IOException CreateRemoteException(string operation)
    {
        uint deviceError = CeGetLastError();
        uint rapiError = unchecked((uint) CeRapiGetError());
        return new IOException(String.Format(
            "{0} failed (RAPI=0x{1:x8}, device={2}).",
            operation, rapiError, deviceError));
    }

    public static void Connect()
    {
        RapiInit init = new RapiInit();
        uint waitResult;
        int result;

        init.cbSize = (uint) Marshal.SizeOf(typeof(RapiInit));
        // CeRapiInitEx creates this event and returns its handle.  Supplying
        // or waiting on a caller-created event makes initialization hang.
        init.heRapiInit = IntPtr.Zero;
        init.hrRapiInit = 0;
        result = CeRapiInitEx(ref init);
        if (result < 0) {
            throw new InvalidOperationException(String.Format(
                "CeRapiInitEx failed (HRESULT=0x{0:x8}).",
                unchecked((uint) result)));
        }
        if (init.heRapiInit == IntPtr.Zero) {
            CeRapiUninit();
            throw new InvalidOperationException(
                "CeRapiInitEx succeeded without returning an event handle.");
        }
        waitResult = WaitForSingleObject(init.heRapiInit,
                RAPI_INIT_TIMEOUT_MS);
        if (waitResult == WAIT_TIMEOUT) {
            CeRapiUninit();
            throw new TimeoutException(
                "CeRapiInitEx timed out after 30 seconds; WMDC's current " +
                "RAPI session did not become ready.");
        }
        if (waitResult == WAIT_FAILED) {
            int error = Marshal.GetLastWin32Error();
            CeRapiUninit();
            throw new InvalidOperationException(String.Format(
                "WaitForSingleObject(CeRapiInitEx) failed (Win32={0}).",
                error));
        }
        if (waitResult != WAIT_OBJECT_0) {
            CeRapiUninit();
            throw new InvalidOperationException(String.Format(
                "WaitForSingleObject(CeRapiInitEx) returned 0x{0:x8}.",
                waitResult));
        }
        if (init.hrRapiInit < 0) {
            CeRapiUninit();
            throw new InvalidOperationException(String.Format(
                "CeRapiInitEx completed with HRESULT=0x{0:x8}.",
                unchecked((uint) init.hrRapiInit)));
        }
    }

    public static void Disconnect()
    {
        CeRapiUninit();
    }

    public static StorageProbe QueryVolumeStorage(string directoryName)
    {
        LargeInteger freeBytesAvailableToCaller;
        LargeInteger totalNumberOfBytes;
        LargeInteger totalNumberOfFreeBytes;

        try {
            if (CeGetDiskFreeSpaceEx(directoryName,
                    out freeBytesAvailableToCaller,
                    out totalNumberOfBytes,
                    out totalNumberOfFreeBytes)) {
                return new StorageProbe(true, true,
                    "CeGetDiskFreeSpaceEx", "volume",
                    freeBytesAvailableToCaller.ToUInt64(),
                    totalNumberOfBytes.ToUInt64(),
                    totalNumberOfFreeBytes.ToUInt64());
            }
        } catch (EntryPointNotFoundException) {
            // Older ActiveSync/RAPI builds do not export this API.
        } catch (MissingMethodException) {
            // Keep the explicit unavailable result for old CLR/RAPI combinations.
        }

        return new StorageProbe(false, false, "unavailable", "volume",
            0, 0, 0);
    }

    public static StorageProbe QueryObjectStoreStorage()
    {
        StoreInformation storeInformation;

        try {
            if (CeGetStoreInformation(out storeInformation)) {
                return new StorageProbe(true, false,
                    "CeGetStoreInformation", "object-store",
                    storeInformation.dwFreeSize,
                    storeInformation.dwStoreSize,
                    storeInformation.dwFreeSize);
            }
        } catch (EntryPointNotFoundException) {
            // Fall through to an explicit unavailable result.
        } catch (MissingMethodException) {
            // Fall through to an explicit unavailable result.
        }

        return new StorageProbe(false, false, "unavailable", "unknown",
            0, 0, 0);
    }

    public static StorageProbe QueryStorage(string directoryName)
    {
        StorageProbe volume = QueryVolumeStorage(directoryName);
        if (volume.Available) {
            return volume;
        }
        return QueryObjectStoreStorage();
    }

    public static void EnsureDirectory(string path)
    {
        if (CeCreateDirectory(path, IntPtr.Zero)) {
            return;
        }
        uint attributes = CeGetFileAttributes(path);
        if (attributes != INVALID_FILE_ATTRIBUTES &&
                (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            return;
        }
        throw CreateRemoteException("CeCreateDirectory(" + path + ")");
    }

    public static void CopyFileToDevice(string localPath, string remotePath)
    {
        CopyFileToDevice(localPath, remotePath, RAPI_TRANSFER_CHUNK_BYTES);
    }

    public static void CopyFileToDevice(string localPath, string remotePath,
            int writeChunkBytes)
    {
        if (writeChunkBytes != RAPI_TRANSFER_CHUNK_BYTES &&
                writeChunkBytes != 1024) {
            throw new ArgumentOutOfRangeException("writeChunkBytes");
        }
        string temporaryPath = remotePath + ".part-" +
                Guid.NewGuid().ToString("N");
        IntPtr remote = CeCreateFile(temporaryPath, GENERIC_WRITE, 0,
            IntPtr.Zero, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, IntPtr.Zero);
        if (IsInvalidHandle(remote)) {
            throw CreateRemoteException(
                    "CeCreateFile(" + temporaryPath + ")");
        }
        try {
            using (FileStream local = new FileStream(localPath, FileMode.Open,
                    FileAccess.Read, FileShare.Read)) {
                /* The 16 KiB request size avoids a reproducible WM6/RAPI
                 * reset at the 512 KiB boundary on some DMA images.  The
                 * unique temporary path still prevents a partial write from
                 * becoming visible as the final payload. */
                byte[] buffer = new byte[writeChunkBytes];
                int count;
                while ((count = local.Read(buffer, 0, buffer.Length)) > 0) {
                    uint written;
                    if (!CeWriteFile(remote, buffer, (uint) count,
                            out written, IntPtr.Zero) || written != (uint) count) {
                        throw CreateRemoteException(
                            "CeWriteFile(" + temporaryPath + ")");
                    }
                }
            }
        }
        finally {
            CeCloseHandle(remote);
        }
        if (!CeMoveFile(temporaryPath, remotePath)) {
            throw CreateRemoteException(
                    "CeMoveFile(" + temporaryPath + " -> " + remotePath + ")");
        }
    }

    public static bool TryCopyFileFromDevice(
            string remotePath, string localPath)
    {
        IntPtr remote = CeCreateFile(remotePath, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, IntPtr.Zero, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, IntPtr.Zero);
        if (IsInvalidHandle(remote)) {
            return false;
        }
        try {
            using (FileStream local = new FileStream(localPath,
                    FileMode.Create, FileAccess.Write, FileShare.Read)) {
                byte[] buffer = new byte[RAPI_TRANSFER_CHUNK_BYTES];
                while (true) {
                    uint read;
                    if (!CeReadFile(remote, buffer, (uint) buffer.Length,
                            out read, IntPtr.Zero)) {
                        /* The test host keeps the log handle open while it
                         * appends.  On WM6/RAPI 1 a concurrent read can open
                         * successfully and still fail one CeReadFile call
                         * (typically ERROR_ACCESS_DENIED).  Treat that
                         * snapshot as not ready; the caller will retry from
                         * the beginning and the completion marker remains
                         * the authority for success. */
                        return false;
                    }
                    if (read == 0) {
                        break;
                    }
                    local.Write(buffer, 0, (int) read);
                }
            }
            return true;
        }
        finally {
            CeCloseHandle(remote);
        }
    }

    public static void DeleteFileIfExists(string remotePath)
    {
        if (CeGetFileAttributes(remotePath) == INVALID_FILE_ATTRIBUTES) {
            return;
        }
        if (!CeDeleteFile(remotePath) &&
                CeGetFileAttributes(remotePath) != INVALID_FILE_ATTRIBUTES) {
            throw CreateRemoteException("CeDeleteFile(" + remotePath + ")");
        }
    }

    public static uint LaunchProcess(
        string imageName, string currentDirectory, string commandLine)
    {
        StartupInfo startupInfo = new StartupInfo();
        startupInfo.cb = (uint) Marshal.SizeOf(typeof(StartupInfo));
        ProcessInformation processInformation;
        /* Windows CE documents lpCurrentDirectory as unsupported.  Some
         * WM6 images reject a non-NULL value even though file transfer to
         * the same directory succeeds; the executable path is absolute, so
         * no working directory is needed by the gate. */
        currentDirectory = null;
        if (!CeCreateProcess(imageName, commandLine, IntPtr.Zero, IntPtr.Zero,
                false, 0, IntPtr.Zero, currentDirectory,
                ref startupInfo, out processInformation)) {
            throw CreateRemoteException("CeCreateProcess(" + imageName + ")");
        }
        try {
            return processInformation.dwProcessId;
        }
        finally {
            if (processInformation.hThread != IntPtr.Zero) {
                CeCloseHandle(processInformation.hThread);
            }
            if (processInformation.hProcess != IntPtr.Zero) {
                CeCloseHandle(processInformation.hProcess);
            }
        }
    }

    private static List<CeFindData> FindChildren(string directory)
    {
        List<CeFindData> children = new List<CeFindData>();
        CeFindData data;
        IntPtr find = CeFindFirstFile(
            directory.TrimEnd('\\') + "\\*", out data);
        if (IsInvalidHandle(find)) {
            uint error = CeGetLastError();
            if (error == 2 || error == 18) {
                return children;
            }
            throw CreateRemoteException(
                "CeFindFirstFile(" + directory + ")");
        }
        try {
            do {
                if (data.cFileName != "." && data.cFileName != "..") {
                    children.Add(data);
                }
            } while (CeFindNextFile(find, out data));
            if (CeGetLastError() != 18) {
                throw CreateRemoteException("CeFindNextFile(" + directory + ")");
            }
        }
        finally {
            CeFindClose(find);
        }
        return children;
    }

    public static string[] ListSubdirectories(string directory)
    {
        List<string> names = new List<string>();
        foreach (CeFindData child in FindChildren(directory)) {
            if ((child.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                names.Add(child.cFileName);
            }
        }
        return names.ToArray();
    }

    public static VolumeInfo[] EnumerateExternalVolumes()
    {
        const uint requiredFlags = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_TEMPORARY;
        const uint excludedFlags = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN |
            FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_INROM | FILE_ATTRIBUTE_ROMMODULE;
        List<VolumeInfo> volumes = new List<VolumeInfo>();
        foreach (CeFindData child in FindChildren("\\")) {
            if (string.IsNullOrEmpty(child.cFileName)) {
                continue;
            }
            if ((child.dwFileAttributes & requiredFlags) != requiredFlags) {
                continue;
            }
            if ((child.dwFileAttributes & excludedFlags) != 0) {
                continue;
            }
            if (child.cFileName.Equals("Network", StringComparison.OrdinalIgnoreCase)) {
                continue;
            }
            string rootPath = "\\" + child.cFileName;
            StorageProbe probe = QueryVolumeStorage(rootPath);
            volumes.Add(new VolumeInfo(child.cFileName, rootPath,
                    child.dwFileAttributes, probe));
        }
        return volumes.ToArray();
    }

    public static Dictionary<string, string> SnapshotCrashDumps()
    {
        Dictionary<string, string> files = new Dictionary<string, string>();
        string root = @"\Windows\System\DumpFiles";
        uint attributes = CeGetFileAttributes(root);
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            uint error = CeGetLastError();
            if (error == 2 || error == 3) return files;
            throw CreateRemoteException("Crash dump directory query");
        }
        SnapshotCrashDumpDirectory(root, 0, files);
        return files;
    }

    private static void SnapshotCrashDumpDirectory(string directory, int depth,
            Dictionary<string, string> files)
    {
        if (depth > 4 || files.Count > 512)
            throw new InvalidOperationException("Crash dump inventory exceeds its bound.");
        foreach (CeFindData child in FindChildren(directory)) {
            string path = directory.TrimEnd('\\') + "\\" + child.cFileName;
            if ((child.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                SnapshotCrashDumpDirectory(path, depth + 1, files);
            } else if (path.EndsWith(".kdmp", StringComparison.OrdinalIgnoreCase)) {
                files[path] = child.nFileSizeHigh + ":" + child.nFileSizeLow +
                    ":" + child.ftLastWriteTime.dwHighDateTime + ":" +
                    child.ftLastWriteTime.dwLowDateTime;
            }
        }
    }

    public static void DeleteDirectoryTree(string directory)
    {
        foreach (CeFindData child in FindChildren(directory)) {
            string path = directory.TrimEnd('\\') + "\\" + child.cFileName;
            if ((child.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                DeleteDirectoryTree(path);
            } else if (!CeDeleteFile(path)) {
                throw CreateRemoteException("CeDeleteFile(" + path + ")");
            }
        }
        if (!CeRemoveDirectory(directory)) {
            throw CreateRemoteException("CeRemoveDirectory(" + directory + ")");
        }
    }

    private static bool TryClearFileAttributes(string path)
    {
        try {
            return CeSetFileAttributes(path, FILE_ATTRIBUTE_NORMAL);
        } catch (EntryPointNotFoundException) {
            return false;
        } catch (MissingMethodException) {
            return false;
        }
    }

    public static bool DeleteDirectoryTreeBestEffort(string directory)
    {
        bool complete = true;
        foreach (CeFindData child in FindChildren(directory)) {
            string path = directory.TrimEnd('\\') + "\\" + child.cFileName;
            if ((child.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                if (!DeleteDirectoryTreeBestEffort(path)) {
                    complete = false;
                }
            } else if (!CeDeleteFile(path)) {
                if (!TryClearFileAttributes(path) ||
                        !CeDeleteFile(path)) {
                    complete = false;
                }
            }
        }
        if (!CeRemoveDirectory(directory)) {
            if (!TryClearFileAttributes(directory) ||
                    !CeRemoveDirectory(directory)) {
                complete = false;
            }
        }
        return complete;
    }
}
'@
Add-Type -TypeDefinition $rapiSource -Language CSharp

function Invoke-RemoteProcessCleanup([string] $executable,
        [string] $remoteLogPath, [string] $localLogPath,
        [int] $timeoutSeconds)
{
    $cleanupPid = 0
    $cleanupDeadline = (Get-Date).AddSeconds($timeoutSeconds)
    $summary = $null

    if ([string]::IsNullOrEmpty($executable) -or
            [string]::IsNullOrEmpty($remoteLogPath) -or
            [string]::IsNullOrEmpty($localLogPath) -or $timeoutSeconds -le 0) {
        throw "Invalid process-cleanup arguments."
    }
    Write-Stage "starting isolated process cleanup helper"
    $cleanupPid = [PositronDeviceRapi]::LaunchProcess(
            $executable, (Split-Path -Parent $executable), $null)
    Write-Stage ("started process cleanup helper id {0}" -f $cleanupPid)
    while ($null -eq $summary -and (Get-Date) -lt $cleanupDeadline) {
        if ([PositronDeviceRapi]::TryCopyFileFromDevice(
                $remoteLogPath, $localLogPath)) {
            $cleanupText = Get-Content -LiteralPath $localLogPath -Raw `
                    -Encoding UTF8
            $cleanupMatch = [regex]::Match($cleanupText,
                    "(?m)^summary target_count=\d+ failed=\d+.*$")
            if ($cleanupMatch.Success) {
                $summary = $cleanupMatch.Value.Trim()
            }
        }
        if ($null -eq $summary) {
            Start-Sleep -Milliseconds 250
        }
    }
    if ($null -eq $summary) {
        throw "The process cleanup helper did not produce a complete summary."
    }
    if ($summary -notmatch "\bfailed=0\b") {
        throw ("The process cleanup helper failed: {0}" -f $summary)
    }
    Write-Stage ("process cleanup completed: {0}" -f $summary)
    return @{
        ProcessId = $cleanupPid
        Summary = $summary
        LogRetrieved = $true
    }
}

function Invoke-RemoteModuleAudit([string] $executable,
        [string] $remoteLogPath, [string] $localLogPath,
        [int] $timeoutSeconds)
{
    $auditPid = 0
    $auditDeadline = (Get-Date).AddSeconds($timeoutSeconds)
    $summary = $null

    if ([string]::IsNullOrEmpty($executable) -or
            [string]::IsNullOrEmpty($remoteLogPath) -or
            [string]::IsNullOrEmpty($localLogPath) -or $timeoutSeconds -le 0) {
        throw "Invalid module-audit arguments."
    }
    Write-Stage "starting read-only device module audit"
    $auditPid = [PositronDeviceRapi]::LaunchProcess(
            $executable, (Split-Path -Parent $executable), "--audit-modules")
    Write-Stage ("started module-audit helper id {0}" -f $auditPid)
    while ($null -eq $summary -and (Get-Date) -lt $auditDeadline) {
        if ([PositronDeviceRapi]::TryCopyFileFromDevice(
                $remoteLogPath, $localLogPath)) {
            $auditText = Get-Content -LiteralPath $localLogPath -Raw `
                    -Encoding UTF8
            # A successful RAPI read can observe the newly created, empty
            # log before the guest writes its summary. Keep the same bounded
            # wait; empty or partial snapshots never confirm an empty holder set.
            if (![string]::IsNullOrEmpty($auditText)) {
                $auditMatch = [regex]::Match($auditText,
                        "(?m)^module_audit holders=\d+ unavailable=\d+\s*$")
                if ($auditMatch.Success) {
                    $summary = $auditMatch.Value.Trim()
                }
            }
        }
        if ($null -eq $summary) {
            Start-Sleep -Milliseconds 250
        }
    }
    if ($null -eq $summary) {
        throw "The device module-audit helper did not produce a complete summary."
    }
    if ($summary -notmatch "\bholders=0\b" -or
            $summary -notmatch "\bunavailable=0\b") {
        throw ("The device module audit did not confirm an empty holder set: " +
                $summary)
    }
    Write-Stage ("device module audit completed: {0}" -f $summary)
    return @{
        ProcessId = $auditPid
        Summary = $summary
        LogRetrieved = $true
    }
}

$targetDescription = "WMDC current RAPI connection"
try {
    $wmdc = Get-ItemProperty -LiteralPath `
            "HKCU:\Software\Microsoft\Windows CE Services" -ErrorAction Stop
    if (![string]::IsNullOrEmpty([string] $wmdc.DeviceOemInfo)) {
        $targetDescription += " / " + [string] $wmdc.DeviceOemInfo
    }
} catch {
    Write-Stage "WMDC target metadata is unavailable; RAPI remains authoritative"
}

$remoteOwnerRoot = $null
$remoteRoot = $null
$remoteExe = $null
$remoteLog = $null
$remoteBaseSelection = if ($automaticRemoteBase) {
    "not_selected"
} else {
    "explicit"
}
$remoteBaseFallbackReason = ""
$enumeratedExternalVolumesSummary = "none"
$preferredStorageApi = "not_queried"
$preferredStorageScope = "unknown"
$preferredStorageFreeBytes = [uint64] 0
$preferredStorageTotalBytes = [uint64] 0
$preferredStorageTotalFreeBytes = [uint64] 0
$preferredStorageCheck = "not_run"
# Windows Mobile can keep an executable module mapped by its basename after a
# timed-out run. Give each remote launch a unique basename to reduce stale
# path/name reuse; a timed-out process still requires normal device cleanup.
$remoteExecutableName = "test_host-run-" + $runStamp + ".exe"
$remoteExe = $remoteRoot + "\" + $remoteExecutableName
$remoteLog = $remoteRoot + "\test_host.log"
$remoteCleanupExe = $remoteRoot + "\positron_process_cleanup.exe"
$remoteCleanupLog = $remoteRoot + "\process-cleanup.log"
$remoteModuleAuditLog = $remoteRoot + "\module-audit.log"
$remoteCommandLine = if ($ForceTerminatePositron) {
    "--force-terminate-positron"
} else {
    $null
}
$remoteProcessId = 0
$remoteCleanupProcessId = 0
$moduleAuditProcessId = 0
$forceCleanupSummary = "not_requested"
$forceCleanupLogRetrieved = $false
$moduleAuditSummary = "not_run"
$moduleAuditLogRetrieved = $false
$moduleAuditCheck = "not_run"
$timedOut = $false
$recoveredAfterTimeout = $false
$remoteExitCode = "not_exposed_by_rapi"
$completionMarker = "none"
$checkLines = @()
$rapiConnected = $false
$storageApi = "not_queried"
$storageScope = "unknown"
$storageFreeBytes = [uint64] 0
$storageTotalBytes = [uint64] 0
$storageTotalFreeBytes = [uint64] 0
$storageCheck = "not_run"
$targetStorageApi = "not_queried"
$targetStorageScope = "unknown"
$targetStorageFreeBytes = [uint64] 0
$targetStorageTotalBytes = [uint64] 0
$targetStorageTotalFreeBytes = [uint64] 0
$targetStorageCheck = "not_run"
$internalStorageApi = "not_queried"
$internalStorageScope = "unknown"
$internalStorageFreeBytes = [uint64] 0
$internalStorageTotalBytes = [uint64] 0
$internalStorageTotalFreeBytes = [uint64] 0
$internalStorageCheck = "not_run"
$priorCleanupRemoved = @()
$priorCleanupPreserved = @()
$spaceReclaimAttempted = $false
$spaceReclaimRemoved = @()
$spaceReclaimPartial = @()
$spaceReclaimPreserved = @()
$spaceReclaimRecheck = "not_run"
$currentCleanup = "not_attempted"
$completeLogRetrieved = $false
$crashCheck = 'not_run'
$archiveWriterCheck = 'NOT_REQUESTED'
$newCrashDumps = @()

try {
    Write-Stage "opening the current GUI-connected WMDC target"
    try {
        [PositronDeviceRapi]::Connect()
        $rapiConnected = $true
    } catch {
        if ($_.Exception.ToString() -match "8007007e") {
            throw "WMDC's 32-bit RAPI client could not load a required module (0x8007007E). scripts\device_gate.bat already audits and repairs the known legacy COM paths before launch. Run scripts\repair_wmdc_rapi.bat -AuditOnly; if it reports status=PASS, investigate a missing DLL dependency instead of rewriting the known registrations."
        }
        throw "Could not open WMDC's current RAPI connection. Confirm that exactly one device is already connected in the GUI; the gate never connects, selects, cradles, starts or resets a device. $($_.Exception.Message)"
    }
    Write-Stage "using existing target: $targetDescription"

    $orderedPayload = @($payloadFiles | Sort-Object @{Expression = {
        if ($_.Name -eq "test_host.exe") { 2 }
        elseif ($_.Name -eq "test_host.ini") { 1 }
        else { 0 }
    }}, FullName)

    $applyRemoteBase = {
        param([string] $basePath)
        $script:selectedRemoteBase = $basePath.TrimEnd("\")
        $paths = Get-RemoteGatePaths $script:selectedRemoteBase $Candidate $runStamp `
                $remoteExecutableName
        $script:remoteOwnerRoot = $paths.OwnerRoot
        $script:remoteRoot = $paths.Root
        $script:remoteExe = $paths.Exe
        $script:remoteLog = $paths.Log
        $script:remoteCleanupExe = $script:remoteRoot + "\positron_process_cleanup.exe"
        $script:remoteCleanupLog = $script:remoteRoot + "\process-cleanup.log"
        $script:remoteModuleAuditLog = $script:remoteRoot + "\module-audit.log"
        $script:remoteDirectories = Get-RemoteDirectorySet $script:remoteRoot `
                $orderedPayload $localStage
    }

    $cleanupPriorDirectories = {
        Write-Stage "checking prior gate directories under $remoteOwnerRoot"
        foreach ($oldName in [PositronDeviceRapi]::ListSubdirectories(
                $remoteOwnerRoot)) {
            $oldPath = $remoteOwnerRoot + "\" + $oldName
            if ($oldPath -eq $remoteRoot) {
                continue
            }
            if ($PreserveDeployment) {
                $priorCleanupPreserved += "$oldPath (diagnostic preservation)"
                continue
            }
            if ($oldName -notmatch
                    "^[A-Za-z0-9][A-Za-z0-9._-]*-\d{8}-\d{6}$") {
                Write-Stage "preserving unrecognized remote directory: $oldPath"
                $priorCleanupPreserved += "$oldPath (unrecognized)"
                continue
            }

            $oldRemoteLog = $oldPath + "\test_host.log"
            $oldLocalLog = Join-Path $priorEvidenceRoot ($oldName + ".log")
            Write-Stage "retrieving prior gate log before cleanup: $oldRemoteLog"
            if (!(Receive-CompleteRemoteLog $oldRemoteLog $oldLocalLog)) {
                Write-Stage "preserving prior gate directory (log is missing or incomplete): $oldPath"
                $priorCleanupPreserved += "$oldPath (log incomplete)"
                continue
            }
            if (Remove-RemoteDirectorySafely $oldPath) {
                Write-Stage "removed prior gate directory after complete log retrieval: $oldPath"
                $priorCleanupRemoved += $oldPath
            } else {
                Write-Stage "preserving prior gate directory (cleanup failed): $oldPath"
                $priorCleanupPreserved += "$oldPath (cleanup failed)"
            }
        }
    }

    $evaluateStorage = {
        $targetStorageCheck = "not_run"
        $internalStorageCheck = "not_run"
        $storageCheck = "not_run"
        $storageFailure = $null
        $targetInfo = [PositronDeviceRapi]::QueryVolumeStorage($remoteOwnerRoot)
        $internalInfo = [PositronDeviceRapi]::QueryObjectStoreStorage()
        $targetStorageApi = $targetInfo.Api
        $targetStorageScope = $targetInfo.Scope
        $targetStorageFreeBytes = [uint64] $targetInfo.FreeBytes
        $targetStorageTotalBytes = [uint64] $targetInfo.TotalBytes
        $targetStorageTotalFreeBytes = [uint64] $targetInfo.TotalFreeBytes
        $internalStorageApi = $internalInfo.Api
        $internalStorageScope = $internalInfo.Scope
        $internalStorageFreeBytes = [uint64] $internalInfo.FreeBytes
        $internalStorageTotalBytes = [uint64] $internalInfo.TotalBytes
        $internalStorageTotalFreeBytes = [uint64] $internalInfo.TotalFreeBytes

        $knownObjectStorePath = $remoteOwnerRoot -match
                '(?i)^\\(Temp|Windows|Program Files|My Documents|Application Data)(?:\\|$)'
        if (!$targetInfo.Available -and $knownObjectStorePath -and
                $internalInfo.Available) {
            $targetInfo = $internalInfo
            $targetStorageApi = $targetInfo.Api
            $targetStorageScope = $targetInfo.Scope
            $targetStorageFreeBytes = [uint64] $targetInfo.FreeBytes
            $targetStorageTotalBytes = [uint64] $targetInfo.TotalBytes
            $targetStorageTotalFreeBytes = [uint64] $targetInfo.TotalFreeBytes
            Write-Stage "target volume API unavailable; using the internal object-store probe for the known object-store path"
        }

        $storageApi = $targetStorageApi
        $storageScope = $targetStorageScope
        $storageFreeBytes = $targetStorageFreeBytes
        $storageTotalBytes = $targetStorageTotalBytes
        $storageTotalFreeBytes = $targetStorageTotalFreeBytes
        Write-Stage (("target storage preflight: api={0} scope={1} free={2} " +
                "required={3} total={4}") -f $targetStorageApi,
                $targetStorageScope, $targetStorageFreeBytes,
                $storageRequiredBytes, $targetStorageTotalBytes)
        Write-Stage (("internal object-store preflight: api={0} free={1} " +
                "cache_reserve={2} total={3}") -f $internalStorageApi,
                $internalStorageFreeBytes, $internalCacheReserveBytes,
                $internalStorageTotalBytes)
        if (!$targetInfo.Available) {
            if ($knownObjectStorePath -and !$internalInfo.Available) {
                $targetStorageCheck = "UNAVAILABLE"
                $storageCheck = "UNAVAILABLE"
                $storageFailure = ("Could not query free device storage for {0}; the gate " +
                    "retrieved complete prior logs before cleanup but will not " +
                    "deploy without a storage API.") -f $remoteOwnerRoot
            } else {
                $targetStorageCheck = "UNAVAILABLE_PATH_SCOPE"
                $storageCheck = "UNAVAILABLE_PATH_SCOPE"
                $storageFailure = ("Could not query path-level free storage for {0}; " +
                    "the gate will not deploy an unknown or external target using " +
                    "only an object-store number.") -f $remoteOwnerRoot
            }
        } elseif (!$targetInfo.PathSpecific -and !$knownObjectStorePath) {
            $targetStorageCheck = "UNAVAILABLE_PATH_SCOPE"
            $storageCheck = "UNAVAILABLE_PATH_SCOPE"
            $storageFailure = ("RAPI exposed only object-store free space while the deployment " +
                    "target is {0}; refusing a path-unsafe deployment.") -f $remoteOwnerRoot
        } elseif ($targetInfo.PathSpecific -and
                $targetStorageFreeBytes -lt $storageRequiredBytes) {
            $targetStorageCheck = "INSUFFICIENT_TARGET"
            $storageCheck = "INSUFFICIENT_TARGET"
            $storageFailure = ("Insufficient target-volume storage at {0}: free={1} bytes, " +
                    "required={2} bytes (payload={3}, reserve={4}, api={5}).") -f
                    $remoteOwnerRoot, $targetStorageFreeBytes, $storageRequiredBytes,
                    $storagePayloadBytes, $storageReserveBytes, $storageApi
        } elseif ($targetInfo.PathSpecific) {
            $targetStorageCheck = "PASS"
            if (!$internalInfo.Available) {
                $internalStorageCheck = "UNAVAILABLE_ADVISORY"
                $storageCheck = "PASS_TARGET_ONLY"
                Write-Stage "internal object-store probe unavailable; continuing on the path-specific target-volume check"
            } elseif ($internalStorageFreeBytes -lt $internalCacheReserveBytes) {
                $internalStorageCheck = "LOW_ADVISORY"
                $storageCheck = "PASS_WITH_INTERNAL_WARNING"
                Write-Stage "internal object-store space is below the cache advisory floor; target-volume capacity is sufficient, so deployment continues with a warning"
            } else {
                $internalStorageCheck = "PASS"
                $storageCheck = "PASS"
            }
        } elseif ($targetStorageFreeBytes -lt $storageRequiredBytes) {
            $targetStorageCheck = "INSUFFICIENT_OBJECT_STORE"
            $storageCheck = "INSUFFICIENT_OBJECT_STORE"
            $storageFailure = ("Insufficient object-store storage at {0}: free={1} bytes, " +
                    "required={2} bytes (payload={3}, reserve={4}, api={5}).") -f
                    $remoteOwnerRoot, $targetStorageFreeBytes, $storageRequiredBytes,
                    $storagePayloadBytes, $storageReserveBytes, $targetStorageApi
        } elseif (!$internalInfo.Available) {
            $targetStorageCheck = "PASS_COARSE"
            $internalStorageCheck = "UNAVAILABLE_ADVISORY"
            $storageCheck = "PASS_COARSE"
            Write-Stage "object-store fallback is available for the known internal target; cache probe is unavailable"
        } else {
            $targetStorageCheck = "PASS_COARSE"
            if ($internalStorageFreeBytes -lt $internalCacheReserveBytes) {
                $internalStorageCheck = "LOW_ADVISORY"
                $storageCheck = "PASS_COARSE_WITH_INTERNAL_WARNING"
                Write-Stage "internal object-store space is below the cache advisory floor; the coarse target check remains sufficient for this known internal path"
            } else {
                $internalStorageCheck = "PASS"
                $storageCheck = "PASS_COARSE"
            }
        }
        if (!$internalInfo.Available -and $internalStorageCheck -eq "not_run") {
            $internalStorageCheck = "UNAVAILABLE_ADVISORY"
            Write-Stage "internal object-store space could not be queried; this is advisory for an external target"
        } elseif ($internalInfo.Available -and
                $internalStorageCheck -eq "not_run") {
            if ($internalStorageFreeBytes -lt $internalCacheReserveBytes) {
                $internalStorageCheck = "LOW_ADVISORY"
            } else {
                $internalStorageCheck = "PASS"
            }
        }
        if ($storageCheck -eq "not_run") {
            $storageCheck = $targetStorageCheck
        }
    }

    if ($automaticRemoteBase) {
        $enumeratedVolumes = @([PositronDeviceRapi]::EnumerateExternalVolumes())
        if ($enumeratedVolumes.Count -gt 0) {
            $volDescriptions = @()
            foreach ($vol in $enumeratedVolumes) {
                $volDesc = "{0}(api={1},free={2},total={3})" -f $vol.RootPath,
                        $vol.Storage.Api, [uint64]$vol.Storage.FreeBytes,
                        [uint64]$vol.Storage.TotalBytes
                $volDescriptions += $volDesc
                Write-Stage ("enumerated external volume: {0} free={1} total={2} api={3}" -f
                        $vol.RootPath, [uint64]$vol.Storage.FreeBytes,
                        [uint64]$vol.Storage.TotalBytes, $vol.Storage.Api)
            }
            $enumeratedExternalVolumesSummary = $volDescriptions -join "|"
        } else {
            Write-Stage "no mounted external storage volumes detected under \"
        }

        $baseChoice = Select-RemoteDeploymentBase $true "" $enumeratedVolumes `
                $storageRequiredBytes $fallbackRemoteBase
        $preferredRemoteBase = $baseChoice.PreferredRemoteBase
        $remoteBaseSelection = $baseChoice.Selection
        $remoteBaseFallbackReason = if ($baseChoice.FallbackReason -eq "none") {
            ""
        } else {
            $baseChoice.FallbackReason
        }
        if ($null -ne $baseChoice.SelectedVolume -and
                $null -ne $baseChoice.SelectedVolume.Storage) {
            $preferredStorageApi = $baseChoice.SelectedVolume.Storage.Api
            $preferredStorageScope = $baseChoice.SelectedVolume.Storage.Scope
            $preferredStorageFreeBytes = [uint64]$baseChoice.SelectedVolume.Storage.FreeBytes
            $preferredStorageTotalBytes = [uint64]$baseChoice.SelectedVolume.Storage.TotalBytes
            $preferredStorageTotalFreeBytes = [uint64]$baseChoice.SelectedVolume.Storage.TotalFreeBytes
        }

        $externalReady = $false
        if ($baseChoice.Selection -eq "external") {
            foreach ($candidateBase in $baseChoice.QualifyingExternalBases) {
                Write-Stage "selecting external deployment root (largest qualifying free space): $candidateBase"
                $remoteBaseSelection = "external"
                & $applyRemoteBase $candidateBase
                try {
                    Ensure-RemoteOwnerRoot $remoteOwnerRoot
                    . $cleanupPriorDirectories
                    . $evaluateStorage
                    $preferredStorageApi = $targetStorageApi
                    $preferredStorageScope = $targetStorageScope
                    $preferredStorageFreeBytes = $targetStorageFreeBytes
                    $preferredStorageTotalBytes = $targetStorageTotalBytes
                    $preferredStorageTotalFreeBytes = $targetStorageTotalFreeBytes
                    $preferredStorageCheck = $storageCheck
                    $preferredSelection = Get-RemoteBaseSelection $true `
                            ($null -eq $storageFailure) `
                            ($targetStorageCheck -eq "PASS") `
                            $targetStorageFreeBytes $storageRequiredBytes
                    if ($preferredSelection -eq "external") {
                        $externalReady = $true
                        break
                    }
                    $remoteBaseFallbackReason = $storageFailure
                    Write-Stage ("external deployment root did not pass storage preflight; trying next candidate ($storageFailure)")
                } catch {
                    $remoteBaseFallbackReason = ("external volume {0} unavailable: {1}" -f
                            $candidateBase, $_.Exception.Message)
                    $preferredStorageCheck = "UNAVAILABLE_DIRECTORY"
                    Write-Stage ("external deployment root {0} unavailable; trying next candidate ({1})" -f
                            $candidateBase, $_.Exception.Message)
                }
            }
        } else {
            $preferredStorageCheck = if ($null -ne $baseChoice.SelectedVolume -and
                    $baseChoice.SelectedVolume.Storage.Available -and
                    $baseChoice.SelectedVolume.Storage.PathSpecific) {
                "INSUFFICIENT_TARGET"
            } elseif ($enumeratedVolumes.Count -gt 0) {
                "UNAVAILABLE_PATH_SCOPE"
            } else {
                "NO_EXTERNAL_VOLUME"
            }
        }

        if (!$externalReady) {
            Write-Stage ("falling back to internal flash deployment root $fallbackRemoteBase ($remoteBaseFallbackReason)")
            $remoteBaseSelection = "internal_fallback"
            & $applyRemoteBase $fallbackRemoteBase
            Ensure-RemoteOwnerRoot $remoteOwnerRoot
            . $cleanupPriorDirectories
            . $evaluateStorage
        }
    } else {
        $remoteBaseSelection = "explicit"
        $preferredRemoteBase = $RemoteBase.TrimEnd("\")
        & $applyRemoteBase $RemoteBase
        Ensure-RemoteOwnerRoot $remoteOwnerRoot
        . $cleanupPriorDirectories
        . $evaluateStorage
    }

    if ($null -ne $storageFailure -and
            ($targetStorageCheck -eq "INSUFFICIENT_TARGET" -or
             $targetStorageCheck -eq "INSUFFICIENT_OBJECT_STORE")) {
        $spaceReclaimAttempted = $true
        Write-Stage "target storage is insufficient; attempting emergency cleanup of stale gate directories"
        foreach ($oldName in [PositronDeviceRapi]::ListSubdirectories(
                $remoteOwnerRoot)) {
            $oldPath = $remoteOwnerRoot + "\" + $oldName
            if ($oldPath -eq $remoteRoot) {
                continue
            }
            if ($oldName -notmatch
                    "^[A-Za-z0-9][A-Za-z0-9._-]*-\d{8}-\d{6}$") {
                Write-Stage "preserving unrecognized remote directory during emergency cleanup: $oldPath"
                $spaceReclaimPreserved += "$oldPath (unrecognized)"
                continue
            }

            $oldRemoteLog = $oldPath + "\test_host.log"
            $oldLocalLog = Join-Path $priorEvidenceRoot ($oldName +
                    "-space-reclaim.log")
            Write-Stage "retrieving prior gate log before emergency space cleanup: $oldRemoteLog"
            $logComplete = Receive-CompleteRemoteLog $oldRemoteLog $oldLocalLog
            if ($logComplete) {
                Write-Stage "emergency cleanup captured a complete prior log: $oldPath"
            } else {
                Write-Stage "preserving prior gate directory during emergency cleanup (complete log unavailable): $oldPath"
                $spaceReclaimPreserved += "$oldPath (log incomplete)"
                continue
            }
            if (Remove-RemoteDirectoryBestEffort $oldPath) {
                $spaceReclaimRemoved += "$oldPath (complete log)"
                Write-Stage "removed prior gate directory during emergency space cleanup: $oldPath"
            } else {
                Write-Stage "emergency cleanup removed what it could but a remote file or directory remains: $oldPath"
                $spaceReclaimPartial += "$oldPath (remote file or directory remains)"
            }
        }
        . $evaluateStorage
        $spaceReclaimRecheck = $storageCheck
        if ($null -eq $storageFailure) {
            Write-Stage "emergency cleanup reclaimed enough storage; deployment may continue"
        } else {
            Write-Stage "emergency cleanup did not reclaim enough storage; deployment remains blocked"
        }
    }
    $preflightLines = @(
        "remote_base=$remoteOwnerRoot",
        "remote_base_mode=$(if ($automaticRemoteBase) { 'automatic' } else { 'explicit' })",
        "remote_base_selection=$remoteBaseSelection",
        "enumerated_external_volumes=$enumeratedExternalVolumesSummary",
        "preferred_remote_base=$preferredRemoteBase",
        "fallback_remote_base=$fallbackRemoteBase",
        "remote_base_fallback_reason=$remoteBaseFallbackReason",
        "preferred_storage_api=$preferredStorageApi",
        "preferred_storage_scope=$preferredStorageScope",
        "preferred_storage_free_bytes=$preferredStorageFreeBytes",
        "preferred_storage_total_free_bytes=$preferredStorageTotalFreeBytes",
        "preferred_storage_total_bytes=$preferredStorageTotalBytes",
        "preferred_storage_check=$preferredStorageCheck",
        "storage_api=$storageApi",
        "storage_scope=$storageScope",
        "storage_free_bytes=$storageFreeBytes",
        "storage_total_free_bytes=$storageTotalFreeBytes",
        "storage_total_bytes=$storageTotalBytes",
        "storage_payload_bytes=$storagePayloadBytes",
        "storage_reserve_bytes=$storageReserveBytes",
        "storage_required_bytes=$storageRequiredBytes",
        "storage_check=$storageCheck",
        "target_storage_api=$targetStorageApi",
        "target_storage_scope=$targetStorageScope",
        "target_storage_free_bytes=$targetStorageFreeBytes",
        "target_storage_total_free_bytes=$targetStorageTotalFreeBytes",
        "target_storage_total_bytes=$targetStorageTotalBytes",
        "target_storage_check=$targetStorageCheck",
        "internal_storage_api=$internalStorageApi",
        "internal_storage_scope=$internalStorageScope",
        "internal_storage_free_bytes=$internalStorageFreeBytes",
        "internal_storage_total_free_bytes=$internalStorageTotalFreeBytes",
        "internal_storage_total_bytes=$internalStorageTotalBytes",
        "internal_cache_reserve_bytes=$internalCacheReserveBytes",
        "internal_storage_check=$internalStorageCheck",
        "prior_cleanup_removed_count=$($priorCleanupRemoved.Count)",
        "prior_cleanup_preserved_count=$($priorCleanupPreserved.Count)",
        "space_reclaim_attempted=$spaceReclaimAttempted",
        "space_reclaim_recheck=$spaceReclaimRecheck",
        "space_reclaim_removed_count=$($spaceReclaimRemoved.Count)",
        "space_reclaim_partial_count=$($spaceReclaimPartial.Count)",
        "space_reclaim_preserved_count=$($spaceReclaimPreserved.Count)"
    )
    if ($priorCleanupRemoved.Count -gt 0) {
        $preflightLines += "prior_cleanup_removed=$($priorCleanupRemoved -join '|')"
    }
    if ($priorCleanupPreserved.Count -gt 0) {
        $preflightLines += "prior_cleanup_preserved=$($priorCleanupPreserved -join '|')"
    }
    if ($spaceReclaimRemoved.Count -gt 0) {
        $preflightLines += "space_reclaim_removed=$($spaceReclaimRemoved -join '|')"
    }
    if ($spaceReclaimPreserved.Count -gt 0) {
        $preflightLines += "space_reclaim_preserved=$($spaceReclaimPreserved -join '|')"
    }
    if ($spaceReclaimPartial.Count -gt 0) {
        $preflightLines += "space_reclaim_partial=$($spaceReclaimPartial -join '|')"
    }
    Set-Content -LiteralPath $preflightPath -Value $preflightLines -Encoding UTF8
    if ($null -ne $storageFailure) {
        throw $storageFailure
    }
    foreach ($remoteDirectory in ($remoteDirectories | Sort-Object Length)) {
        Write-Stage "creating remote directory: $remoteDirectory"
        [PositronDeviceRapi]::EnsureDirectory($remoteDirectory)
    }
    $index = 0
    foreach ($file in $orderedPayload) {
        $index++
        $relative = Get-RelativePath $localStage $file.FullName
        if ($relative -eq "test_host.exe") {
            $remotePath = $remoteExe
        } else {
            $remotePath = $remoteRoot + "\" + $relative
        }
        Write-Stage "deploying $index/$($orderedPayload.Count): $relative"
        $copySucceeded = $false
        for ($copyAttempt = 1; $copyAttempt -le 2; $copyAttempt++) {
            try {
                [PositronDeviceRapi]::CopyFileToDevice(
                        $file.FullName, $remotePath,
                        (Get-RapiWriteChunkBytes $copyAttempt))
                $copySucceeded = $true
                break
            } catch {
                $copyMessage = $_.Exception.ToString()
                $retryableCopy = $copyMessage -match
                        "RAPI=0x80072746|RAPI=0x80072775|device=5"
                if (!$retryableCopy -or $copyAttempt -eq 2) {
                    throw
                }
                Write-Stage (("transient RAPI copy failure for {0}; " +
                        "reopening current session and retrying once with 1 KiB writes") -f $relative)
                if ($rapiConnected) {
                    [PositronDeviceRapi]::Disconnect()
                    $rapiConnected = $false
                }
                Start-Sleep -Seconds 1
                [PositronDeviceRapi]::Connect()
                $rapiConnected = $true
            }
        }
        if (!$copySucceeded) {
            throw "Copy did not complete for $relative."
        }
    }

    if ($ForceTerminatePositron) {
        Write-Stage "starting isolated process cleanup helper before test_host"
        $cleanupResult = Invoke-RemoteProcessCleanup $remoteCleanupExe `
                $remoteCleanupLog $localCleanupLog 30
        $remoteCleanupProcessId = $cleanupResult.ProcessId
        $forceCleanupSummary = $cleanupResult.Summary
        $forceCleanupLogRetrieved = $cleanupResult.LogRetrieved
    }

    $moduleAuditResult = Invoke-RemoteModuleAudit $remoteCleanupExe `
            $remoteModuleAuditLog $localModuleAuditLog 30
    $moduleAuditProcessId = $moduleAuditResult.ProcessId
    $moduleAuditSummary = $moduleAuditResult.Summary
    $moduleAuditLogRetrieved = $moduleAuditResult.LogRetrieved
    $moduleAuditCheck = "PASS"

    if ($ModuleAuditOnly) {
        if ($PreserveDeployment) {
            $currentCleanup = "preserved_for_diagnosis"
            Write-Stage "preserving module-audit deployment: $remoteRoot"
        } elseif (Remove-RemoteDirectorySafely $remoteRoot) {
            $currentCleanup = "removed_after_module_audit"
            Write-Stage "removed module-audit deployment: $remoteRoot"
        } else {
            $currentCleanup = "preserved_cleanup_failed"
            Write-Stage "preserving module-audit deployment because cleanup failed: $remoteRoot"
        }
        $auditOnlyResultPath = Join-Path $runRoot "module-audit-result.txt"
        Set-Content -LiteralPath $auditOnlyResultPath -Value @(
                "status=PASS",
                "module_audit_check=$moduleAuditCheck",
                "module_audit_summary=$moduleAuditSummary",
                "module_audit_process_id=$moduleAuditProcessId",
                "module_audit_log=$localModuleAuditLog",
                "remote_root=$remoteRoot",
                "current_cleanup=$currentCleanup"
        ) -Encoding UTF8
        Write-Stage "module audit only PASS evidence=$runRoot"
        [PositronDeviceRapi]::Disconnect()
        $rapiConnected = $false
        exit 0
    }

    $crashBefore = [PositronDeviceRapi]::SnapshotCrashDumps()
    Write-Stage "recorded pre-run crash dump inventory: $($crashBefore.Count) files"
    Write-Stage "starting $remoteExe"
    $remoteProcessId = [PositronDeviceRapi]::LaunchProcess(
            $remoteExe, $remoteRoot, $remoteCommandLine)
    Write-Stage "started remote process id $remoteProcessId"

    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ($completionMarker -eq "none") {
        if ((Get-Date) -ge $deadline) {
            $timedOut = $true
            break
        }
        if ([PositronDeviceRapi]::TryCopyFileFromDevice(
                $remoteLog, $localLog)) {
            $partialLog = Get-Content -LiteralPath $localLog -Raw -Encoding UTF8
            $partialMarker = Get-CompletionMarker $partialLog
            if ($partialMarker -ne "none") {
                $completionMarker = $partialMarker
            }
        }
        if ($completionMarker -eq "none") {
            Start-Sleep -Seconds 1
        }
    }
    if ($timedOut) {
        Write-Stage "timeout reached; reopening current session for one final complete-log snapshot"
        if ($rapiConnected) {
            [PositronDeviceRapi]::Disconnect()
            $rapiConnected = $false
        }
        try {
            [PositronDeviceRapi]::Connect()
            $rapiConnected = $true
            if (Receive-CompleteRemoteLog $remoteLog $localLog) {
                $completionMarker = Get-CompletionMarker(
                        (Get-Content -LiteralPath $localLog -Raw -Encoding UTF8))
                $timedOut = $false
                $recoveredAfterTimeout = $true
                Write-Stage "recovered complete test_host.log after timeout window"
            }
        } catch {
            Write-Stage ("final log recovery after timeout failed: " +
                    $_.Exception.Message)
        }
        if ($timedOut) {
            [void] [PositronDeviceRapi]::TryCopyFileFromDevice(
                    $remoteLog, $localLog)
            $timeoutCleanupError = $null
            if ($ForceTerminatePositron) {
                try {
                    if (!$rapiConnected) {
                        [PositronDeviceRapi]::Connect()
                        $rapiConnected = $true
                    }
                    $cleanupResult = Invoke-RemoteProcessCleanup `
                            $remoteCleanupExe $remoteCleanupLog `
                            $localCleanupLog 30
                    $remoteCleanupProcessId = $cleanupResult.ProcessId
                    $forceCleanupSummary = $cleanupResult.Summary
                    $forceCleanupLogRetrieved = $cleanupResult.LogRetrieved
                } catch {
                    $timeoutCleanupError = $_.Exception.Message
                    Write-Stage ("timeout force cleanup failed: {0}" -f
                            $timeoutCleanupError)
                }
            }
            if ($null -ne $timeoutCleanupError) {
                throw ("The device gate timed out after {0} seconds and the " +
                        "requested force cleanup failed: {1}") -f
                        $TimeoutSeconds, $timeoutCleanupError
            }
            if ($ForceTerminatePositron) {
                throw ("The device gate timed out after {0} seconds; force " +
                        "cleanup completed: {1}. The deployment is preserved " +
                        "for diagnosis.") -f $TimeoutSeconds,
                        $forceCleanupSummary
            }
            throw ("The device gate timed out after {0} seconds. RAPI 1 does " +
                    "not expose a safe remote wait/terminate API; rerun with " +
                    "-ForceTerminatePositron to clean exact stale targets.") -f
                    $TimeoutSeconds
        }
    }

    Start-Sleep -Milliseconds 500
    Write-Stage "receiving complete test_host.log"
    if (!(Receive-CompleteRemoteLog $remoteLog $localLog)) {
        throw "The completed remote test_host.log could not be received."
    }
    $completeLogRetrieved = $true
    $finalLogText = Get-Content -LiteralPath $localLog -Raw -Encoding UTF8
    $finalMarker = Get-CompletionMarker $finalLogText
    if ($finalMarker -ne $completionMarker) {
        throw ("The completed remote test_host.log changed its completion " +
                "marker from {0} to {1} while it was being received.") -f
                $completionMarker, $finalMarker
    }
    # TEST1376 produces a ZIP in this isolated deployment. Pull it BEFORE
    # cleanup and require independent PC decoding, not just DLL roundtrip.
    if ($expectedTests.Contains('1376')) {
        $archiveWriterCheck = 'FAIL'
        try {
            $archiveZip = Join-Path $runRoot 'archive-writer-check.zip'
            if ($finalLogText -notmatch '(?m)^\[INFO\] TEST 1376 OK\s*$') {
                throw 'TEST1376 did not complete successfully.'
            }
            if (![PositronDeviceRapi]::TryCopyFileFromDevice(
                    ($remoteRoot + '\archive-writer-check.zip'), $archiveZip)) {
                throw 'Could not retrieve the device ZIP artifact.'
            }
            $verification = & python (Join-Path $repoRoot 'scripts\verify_archive_writer.py') $archiveZip 2>&1
            $verifyExit = $LASTEXITCODE
            $verification | Set-Content -LiteralPath (Join-Path $runRoot 'archive-writer-interop.txt') -Encoding UTF8
            if ($verifyExit -ne 0) { throw "Independent ZIP verification exited $verifyExit." }
            $archiveWriterCheck = 'PASS'
        } catch {
            Write-Stage ('Archive writer interoperability failed: ' + $_.Exception.Message)
        }
    }
    # PASS is a log marker, not proof of a crash-free run. Allow the OS dump
    # writer to finish before comparing the inventory and cleaning binaries.
    Start-Sleep -Seconds 3
    try {
        $crashAfter = [PositronDeviceRapi]::SnapshotCrashDumps()
        $newCrashDumps = @($crashAfter.Keys | Where-Object {
            !$crashBefore.ContainsKey($_) -or $crashBefore[$_] -ne $crashAfter[$_]
        })
        $crashCheck = if ($newCrashDumps.Count) { 'NEW_DUMPS' } else { 'PASS' }
        $dumpIndex = 0
        foreach ($dump in $newCrashDumps) {
            $dumpIndex++
            $localDump = Join-Path $runRoot ("crash-$dumpIndex.kdmp")
            if (![PositronDeviceRapi]::TryCopyFileFromDevice($dump, $localDump)) {
                Write-Stage "could not retrieve new crash dump: $dump"
            }
        }
    } catch {
        $crashCheck = 'UNAVAILABLE'
        Write-Stage ("crash inventory check failed: " + $_.Exception.Message)
    }
    if ($crashCheck -ne 'PASS') {
        $currentCleanup = 'preserved_crash_evidence'
        Write-Stage "preserving deployment: crash_check=$crashCheck"
    } elseif ($archiveWriterCheck -eq 'FAIL') {
        $currentCleanup = "preserved_archive_interop_failure"
        Write-Stage "preserving deployment: Archive artifact verification failed"
    } elseif ($PreserveDeployment) {
        $currentCleanup = "preserved_for_diagnosis";
        Write-Stage "preserving current deployment for diagnosis: $remoteRoot"
    } elseif (Remove-RemoteDirectorySafely $remoteRoot) {
        $currentCleanup = "removed_after_complete_log"
        Write-Stage "removed current gate directory after complete log retrieval: $remoteRoot"
    } else {
        $currentCleanup = "preserved_cleanup_failed"
        Write-Stage "preserving current gate directory because cleanup failed: $remoteRoot"
    }
} finally {
    if ($rapiConnected) {
        [PositronDeviceRapi]::Disconnect()
    }
}

$logText = Get-Content -LiteralPath $localLog -Raw -Encoding UTF8
$metricOk = $logText -match "(?m)^Device metrics: screen=\d+x\d+ dpi=\d+\s*$"
$coreModuleMatches = @([regex]::Matches($logText,
        "(?m)^Core module path: (.+)\s*$"))
$coreModuleMatch = if ($coreModuleMatches.Count -gt 0) {
    $coreModuleMatches[$coreModuleMatches.Count - 1]
} else {
    $null
}
$coreModulePath = if ($coreModuleMatch.Success) {
    $coreModuleMatch.Groups[1].Value.Trim()
} else {
    "unavailable"
}
$expectedCoreModulePath = ($remoteRoot.TrimEnd("\") + "\positron_core.dll").ToLowerInvariant()
$coreModuleCheck = if (!$coreModuleMatch.Success) {
    "UNAVAILABLE"
} elseif ($coreModulePath.ToLowerInvariant() -eq $expectedCoreModulePath) {
    "PASS"
} else {
    "STALE_MODULE"
}
$coreModuleHolders = @([regex]::Matches($logText,
        "(?m)^Core module holder: (.+)\s*$") | ForEach-Object {
    $_.Groups[1].Value.Trim()
})
$forceTerminationMatch = [regex]::Match($logText,
        "(?m)^Force termination summary: (.+)\s*$")
$forceTerminationSummary = if ($forceTerminationMatch.Success) {
    $forceTerminationMatch.Groups[1].Value.Trim()
} else {
    "not_requested"
}
$forceTerminationCheck = if (!$ForceTerminatePositron) {
    "NOT_REQUESTED"
} elseif (!$forceTerminationMatch.Success) {
    "UNAVAILABLE"
} elseif ($forceTerminationSummary -match "\bfailed=0\b") {
    "PASS"
} else {
    "FAIL"
}
$forceCleanupCheck = if (!$ForceTerminatePositron) {
    "NOT_REQUESTED"
} elseif (!$forceCleanupLogRetrieved) {
    "UNAVAILABLE"
} elseif ($forceCleanupSummary -match "\bfailed=0\b") {
    "PASS"
} else {
    "FAIL"
}
$errorCount = ([regex]::Matches($logText, "(?m)^\[ERROR\]")).Count
$failCount = ([regex]::Matches($logText, "(?m)^\[[A-Z]+\].*\bFAIL\b")).Count
$passCount = ([regex]::Matches($logText, "(?m)^\[INFO\] TESTBENCH PASS\s*$")).Count

$actualTests = New-Object "System.Collections.Generic.HashSet[string]"
foreach ($match in [regex]::Matches($logText,
        "(?m)^\[INFO\] TEST (7b|\d+) OK(?:\b|\s|\()")) {
    [void] $actualTests.Add($match.Groups[1].Value.ToLowerInvariant())
}
$missing = @($expectedTests | Where-Object { !$actualTests.Contains($_) } |
        Sort-Object { if ($_ -eq "7b") { 7.5 } else { [double] $_ } })
$unexpected = @($actualTests | Where-Object { !$expectedTests.Contains($_) } |
        Sort-Object { if ($_ -eq "7b") { 7.5 } else { [double] $_ } })

$routeOk = $true
if ($expectedTests.Contains("13")) {
    $routes = @(
        "example\.com/",
        "www\.iana\.org/help/example-domains",
        "www\.iana\.org/domains/reserved"
    )
    foreach ($route in $routes) {
        if ($logText -notmatch ("(?ms)^\[INFO\] TEST 13 NAV " + $route +
                "\r?\ncompleted=1\b")) {
            $routeOk = $false
        }
    }
}

$checkLines += "archive_writer_interop=$archiveWriterCheck"
$checkLines += "metrics_ok=$metricOk"
$checkLines += "core_module_check=$coreModuleCheck"
$checkLines += "core_module_path=$coreModulePath"
$checkLines += "core_module_expected=$expectedCoreModulePath"
$checkLines += "core_module_holders=$($coreModuleHolders -join '|')"
$checkLines += "force_terminate_positron=$ForceTerminatePositron"
$checkLines += "force_termination_summary=$forceTerminationSummary"
$checkLines += "force_termination_check=$forceTerminationCheck"
$checkLines += "force_cleanup_summary=$forceCleanupSummary"
$checkLines += "force_cleanup_log_retrieved=$forceCleanupLogRetrieved"
$checkLines += "force_cleanup_check=$forceCleanupCheck"
$checkLines += "module_audit_summary=$moduleAuditSummary"
$checkLines += "module_audit_process_id=$moduleAuditProcessId"
$checkLines += "module_audit_log_retrieved=$moduleAuditLogRetrieved"
$checkLines += "module_audit_check=$moduleAuditCheck"
$checkLines += "selected_test_count=$($expectedTests.Count)"
$checkLines += "observed_ok_test_count=$($actualTests.Count)"
$checkLines += "missing_tests=$($missing -join ',')"
$checkLines += "unexpected_tests=$($unexpected -join ',')"
$checkLines += "error_count=$errorCount"
$checkLines += "fail_count=$failCount"
$checkLines += "testbench_pass_count=$passCount"
$checkLines += "test13_route_ok=$routeOk"
$checkLines += "completion_marker=$completionMarker"
$checkLines += "log_recovered_after_timeout=$recoveredAfterTimeout"
$checkLines += "remote_base_mode=$(if ($automaticRemoteBase) { 'automatic' } else { 'explicit' })"
$checkLines += "remote_base_selection=$remoteBaseSelection"
$checkLines += "preferred_remote_base=$preferredRemoteBase"
$checkLines += "fallback_remote_base=$fallbackRemoteBase"
$checkLines += "remote_base_fallback_reason=$remoteBaseFallbackReason"
$checkLines += "preferred_storage_api=$preferredStorageApi"
$checkLines += "preferred_storage_scope=$preferredStorageScope"
$checkLines += "preferred_storage_free_bytes=$preferredStorageFreeBytes"
$checkLines += "preferred_storage_total_free_bytes=$preferredStorageTotalFreeBytes"
$checkLines += "preferred_storage_total_bytes=$preferredStorageTotalBytes"
$checkLines += "preferred_storage_check=$preferredStorageCheck"
$checkLines += "storage_api=$storageApi"
$checkLines += "storage_scope=$storageScope"
$checkLines += "storage_free_bytes=$storageFreeBytes"
$checkLines += "storage_total_free_bytes=$storageTotalFreeBytes"
$checkLines += "storage_total_bytes=$storageTotalBytes"
$checkLines += "storage_payload_bytes=$storagePayloadBytes"
$checkLines += "storage_reserve_bytes=$storageReserveBytes"
$checkLines += "storage_required_bytes=$storageRequiredBytes"
$checkLines += "storage_check=$storageCheck"
$checkLines += "target_storage_api=$targetStorageApi"
$checkLines += "target_storage_scope=$targetStorageScope"
$checkLines += "target_storage_free_bytes=$targetStorageFreeBytes"
$checkLines += "target_storage_total_free_bytes=$targetStorageTotalFreeBytes"
$checkLines += "target_storage_total_bytes=$targetStorageTotalBytes"
$checkLines += "target_storage_check=$targetStorageCheck"
$checkLines += "internal_storage_api=$internalStorageApi"
$checkLines += "internal_storage_scope=$internalStorageScope"
$checkLines += "internal_storage_free_bytes=$internalStorageFreeBytes"
$checkLines += "internal_storage_total_free_bytes=$internalStorageTotalFreeBytes"
$checkLines += "internal_storage_total_bytes=$internalStorageTotalBytes"
$checkLines += "internal_cache_reserve_bytes=$internalCacheReserveBytes"
$checkLines += "internal_storage_check=$internalStorageCheck"
$checkLines += "prior_cleanup_removed_count=$($priorCleanupRemoved.Count)"
$checkLines += "prior_cleanup_preserved_count=$($priorCleanupPreserved.Count)"
$checkLines += "space_reclaim_attempted=$spaceReclaimAttempted"
$checkLines += "space_reclaim_recheck=$spaceReclaimRecheck"
$checkLines += "space_reclaim_removed_count=$($spaceReclaimRemoved.Count)"
$checkLines += "space_reclaim_partial_count=$($spaceReclaimPartial.Count)"
$checkLines += "space_reclaim_preserved_count=$($spaceReclaimPreserved.Count)"
if ($spaceReclaimRemoved.Count -gt 0) {
    $checkLines += "space_reclaim_removed=$($spaceReclaimRemoved -join '|')"
}
if ($spaceReclaimPreserved.Count -gt 0) {
    $checkLines += "space_reclaim_preserved=$($spaceReclaimPreserved -join '|')"
}
if ($spaceReclaimPartial.Count -gt 0) {
    $checkLines += "space_reclaim_partial=$($spaceReclaimPartial -join '|')"
}
$checkLines += "current_cleanup=$currentCleanup"
$checkLines += "complete_log_retrieved=$completeLogRetrieved"
$checkLines += "crash_check=$crashCheck"
$checkLines += "new_crash_dump_count=$($newCrashDumps.Count)"
$checkLines += "new_crash_dumps=$($newCrashDumps -join '|')"

$storageGateOk = $storageCheck -match "^PASS"
$passed = ($archiveWriterCheck -ne 'FAIL') -and $storageGateOk -and $coreModuleCheck -eq 'PASS' -and
        $moduleAuditCheck -eq 'PASS' -and
        (($forceTerminationCheck -eq 'PASS' -and
          $forceCleanupCheck -eq 'PASS') -or
         $forceTerminationCheck -eq 'NOT_REQUESTED') -and
        $crashCheck -eq 'PASS' -and
        $completionMarker -eq "PASS" -and $metricOk -and
        $missing.Count -eq 0 -and $unexpected.Count -eq 0 -and
        $errorCount -eq 0 -and $failCount -eq 0 -and
        $passCount -eq 1 -and $routeOk
$status = if (!$passed) { "FAIL" } elseif ($PreserveDeployment) {
    "DIAGNOSTIC_ONLY"
} else { "PASS" }
Write-ResultFile $resultPath $status $targetDescription $remoteRoot `
        $remoteExitCode $checkLines

Write-Stage "result=$status evidence=$runRoot"
foreach ($line in $checkLines) {
    Write-Host ("  " + $line)
}
if (!$passed) {
    exit 1
}
exit 0
