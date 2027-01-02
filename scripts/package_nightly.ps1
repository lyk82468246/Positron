[CmdletBinding()]
param(
    [ValidateSet("Auto", "Debug", "Release")]
    [string] $Configuration = "Auto",
    [ValidateSet("All", "Armv4i", "Win32")]
    [string] $Platform = "All",
    [string] $Repository = "",
    [string] $Tag = "nightly",
    [string] $OutputDirectory = "",
    [switch] $SkipUpload
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version 2.0

function Invoke-CheckedText([string] $FilePath, [string[]] $Arguments)
{
    $output = & $FilePath @Arguments 2>&1
    $exitCode = $LASTEXITCODE
    if ($exitCode -ne 0) {
        $details = ($output | ForEach-Object { $_.ToString() }) -join "`n"
        throw ("{0} failed with exit code {1}.`n{2}" -f $FilePath,
                $exitCode, $details.Trim())
    }
    return (($output | ForEach-Object { $_.ToString() }) -join "`n").Trim()
}

function Invoke-GhCaptured([string[]] $Arguments)
{
    # Windows PowerShell promotes native stderr to NativeCommandError when
    # ErrorActionPreference is Stop. Keep gh's exit code and text together so
    # expected probes (such as a missing first release) remain controllable.
    $preference = $ErrorActionPreference
    try {
        $ErrorActionPreference = "Continue"
        $output = & gh @Arguments 2>&1
        $exitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $preference
    }
    return [pscustomobject]@{
        ExitCode = $exitCode
        Output = $output
    }
}

function Get-Sha256([string] $Path)
{
    $algorithm = New-Object System.Security.Cryptography.SHA256Managed
    $stream = [IO.File]::OpenRead($Path)
    try {
        $bytes = $algorithm.ComputeHash($stream)
        return ([BitConverter]::ToString($bytes).Replace("-", "")).ToLowerInvariant()
    } finally {
        $stream.Dispose()
        $algorithm.Dispose()
    }
}

function Add-TestRange([System.Collections.Generic.List[string]] $Ranges,
        [int] $Start, [int] $End)
{
    if ($Start -le $End) {
        if ($Start -eq $End) {
            [void] $Ranges.Add(("{0}" -f $Start))
        } else {
            [void] $Ranges.Add(("{0}-{1}" -f $Start, $End))
        }
    }
}

function Convert-TestNumbersToSelection([int[]] $Numbers)
{
    $ranges = New-Object "System.Collections.Generic.List[string]"
    if ($null -eq $Numbers -or $Numbers.Length -eq 0) {
        return @()
    }
    $start = $Numbers[0]
    $end = $Numbers[0]
    for ($index = 1; $index -lt $Numbers.Length; $index++) {
        if ($Numbers[$index] -eq ($end + 1)) {
            $end = $Numbers[$index]
        } else {
            Add-TestRange $ranges $start $end
            $start = $Numbers[$index]
            $end = $Numbers[$index]
        }
    }
    Add-TestRange $ranges $start $end
    return $ranges.ToArray()
}

function Get-ArtifactSpecs([string] $TargetPlatform, [string] $Config)
{
    $binSubdir = $Config
    if ($TargetPlatform -eq "Win32") {
        $binSubdir = ("Win32\{0}" -f $Config)
    }
    return @(
        @{ Relative = ("positron_tls\bin\{0}\positron_tls.dll" -f $binSubdir); Archive = "positron_tls.dll" },
        @{ Relative = ("positron_json\bin\{0}\positron_json.dll" -f $binSubdir); Archive = "positron_json.dll" },
        @{ Relative = ("positron_archive\bin\{0}\positron_archive.dll" -f $binSubdir); Archive = "positron_archive.dll" },
        @{ Relative = ("positron_runtime\bin\{0}\positron_runtime.dll" -f $binSubdir); Archive = "positron_runtime.dll" },
        @{ Relative = ("positron_db\bin\{0}\positron_db.dll" -f $binSubdir); Archive = "positron_db.dll" },
        @{ Relative = ("positron_media\bin\{0}\positron_media.dll" -f $binSubdir); Archive = "positron_media.dll" },
        @{ Relative = ("positron_http\bin\{0}\positron_http.dll" -f $binSubdir); Archive = "positron_http.dll" },
        @{ Relative = ("positron_core\bin\{0}\positron_core.dll" -f $binSubdir); Archive = "positron_core.dll" },
        @{ Relative = ("positron_image\bin\{0}\positron_image.dll" -f $binSubdir); Archive = "positron_image.dll" },
        @{ Relative = ("positron_script\bin\{0}\positron_script.dll" -f $binSubdir); Archive = "positron_script.dll" },
        @{ Relative = ("positron_browser\bin\{0}\positron_browser.dll" -f $binSubdir); Archive = "positron_browser.dll" },
        @{ Relative = ("positron_app\bin\{0}\positron.exe" -f $binSubdir); Archive = "positron.exe" },
        @{ Relative = ("test_host\bin\{0}\test_host.exe" -f $binSubdir); Archive = "test_host.exe" }
    )
}

function Resolve-PlatformConfiguration([string] $RepoRoot, [string] $TargetPlatform,
        [string] $RequestedConfig)
{
    if ($RequestedConfig -ne "Auto") {
        return $RequestedConfig
    }
    $completeConfigurations = @()
    foreach ($candidate in @("Debug", "Release")) {
        $candidateSpecs = Get-ArtifactSpecs $TargetPlatform $candidate
        $candidateFiles = @()
        $candidateComplete = $true
        foreach ($spec in $candidateSpecs) {
            $sourcePath = Join-Path $RepoRoot $spec.Relative
            if (!(Test-Path -LiteralPath $sourcePath -PathType Leaf)) {
                $candidateComplete = $false
                break
            }
            $candidateFiles += Get-Item -LiteralPath $sourcePath
        }
        if ($candidateComplete) {
            $oldest = $candidateFiles[0].LastWriteTimeUtc
            foreach ($candidateFile in $candidateFiles) {
                if ($candidateFile.LastWriteTimeUtc -lt $oldest) {
                    $oldest = $candidateFile.LastWriteTimeUtc
                }
            }
            $completeConfigurations += [pscustomobject]@{
                Configuration = $candidate
                OldestArtifact = $oldest
            }
        }
    }
    if ($completeConfigurations.Count -eq 0) {
        throw ("Neither Debug nor Release has a complete set of {0} package binaries." -f $TargetPlatform)
    }
    $selected = $completeConfigurations |
        Sort-Object -Property OldestArtifact -Descending |
        Select-Object -First 1
    return $selected.Configuration
}

function Get-PlatformArchiveName([string] $TargetPlatform)
{
    if ($TargetPlatform -eq "Win32") {
        return "positron-nightly-win32-x86.zip"
    }
    return "positron-nightly-wm-ce5-armv4i.zip"
}

function Get-PlatformDisplayName([string] $TargetPlatform)
{
    if ($TargetPlatform -eq "Win32") {
        return "Win32 x86 (Windows desktop portable, static CRT /MT, PE subsystem 5.00)"
    }
    return "WM6 / WM5 / CE 5.0 ARMV4I (single binary, PE subsystem 5.00)"
}

$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
if ([string]::IsNullOrEmpty($OutputDirectory)) {
    $outputRoot = Join-Path $repoRoot "tmp\nightly"
} elseif ([IO.Path]::IsPathRooted($OutputDirectory)) {
    $outputRoot = [IO.Path]::GetFullPath($OutputDirectory)
} else {
    $outputRoot = [IO.Path]::GetFullPath((Join-Path $repoRoot $OutputDirectory))
}

if ($Tag -notmatch "^[A-Za-z][A-Za-z0-9._-]*$") {
    throw "Tag must start with a letter and contain only letters, digits, dot, underscore or dash."
}

$notesSource = Join-Path $repoRoot "docs\NIGHTLY_RELEASE.md"
$mainSource = Join-Path $repoRoot "test_host\main.c"
if (!(Test-Path -LiteralPath $notesSource -PathType Leaf)) {
    throw "Release notes source is missing: $notesSource"
}
if (!(Test-Path -LiteralPath $mainSource -PathType Leaf)) {
    throw "test_host/main.c is missing; cannot derive the test range."
}

$mainText = [IO.File]::ReadAllText($mainSource, [Text.Encoding]::UTF8)
if ($mainText -notmatch "#define\s+TEST_MAX_NUMBER\s+(\d+)") {
    throw "Could not find TEST_MAX_NUMBER in $mainSource."
}
$testMax = [int] $Matches[1]

$dispatchMatch = [regex]::Match($mainText,
        "(?s)static\s+int\s+run_configured_tests\s*\(.*?default:\s*ok\s*=\s*FALSE;\s*break;")
if (!$dispatchMatch.Success) {
    throw "Could not find the test dispatch terminator in $mainSource."
}
$dispatchText = $dispatchMatch.Value
$testNumbers = New-Object "System.Collections.Generic.List[int]"
foreach ($match in [regex]::Matches($dispatchText, "(?m)^\s*case\s+(\d+)\s*:")) {
    $number = [int] $match.Groups[1].Value
    if ($number -gt $testMax) {
        throw ("Test dispatch case {0} exceeds TEST_MAX_NUMBER {1}." -f
                $number, $testMax)
    }
    if (!$testNumbers.Contains($number)) {
        [void] $testNumbers.Add($number)
    }
}
# TEST7b is a deliberate non-numeric branch beside case 7. The completion
# beep number is read from the source instead of being copied into a range.
if ($dispatchText -notmatch "number\s*==\s*7") {
    throw "Could not find the TEST7/TEST7b dispatch branch in $mainSource."
}
if (!$testNumbers.Contains(7)) {
    [void] $testNumbers.Add(7)
}

# A manual-only fixture is a real test, but it cannot be placed in the
# default auto=1 package: its implementation deliberately returns FALSE when
# automation is enabled. Discover those IDs from the source message instead
# of maintaining another hand-written test catalogue.
$manualOnlyNumbers = New-Object "System.Collections.Generic.List[int]"
foreach ($match in [regex]::Matches($mainText,
        '(?m)show_error\s*\(\s*L"TEST\s+(\d+)\s+SKIPPED"\s*,\s*"This test is manual-only')) {
    $manualNumber = [int] $match.Groups[1].Value
    if ($manualNumber -gt $testMax) {
        throw ("Manual-only TEST{0} exceeds TEST_MAX_NUMBER {1}." -f
                $manualNumber, $testMax)
    }
    if (!$manualOnlyNumbers.Contains($manualNumber)) {
        [void] $manualOnlyNumbers.Add($manualNumber)
    }
}
foreach ($manualNumber in $manualOnlyNumbers) {
    [void] $testNumbers.Remove($manualNumber)
}
if ($mainText -notmatch "#define\s+TEST_COMPLETION_BEEP_NUMBER\s+(\d+)") {
    throw "Could not find TEST_COMPLETION_BEEP_NUMBER in $mainSource."
}
$completionBeepNumber = [int] $Matches[1]
if ($completionBeepNumber -gt $testMax) {
    throw ("Completion beep TEST{0} exceeds TEST_MAX_NUMBER {1}." -f
            $completionBeepNumber, $testMax)
}
$testNumbers.Sort()
$allArmTests = ((Convert-TestNumbersToSelection $testNumbers.ToArray()) +
        @("7b", [string] $completionBeepNumber)) -join ","
$manualOnlyNumbers.Sort()
$manualOnlyTests = (Convert-TestNumbersToSelection $manualOnlyNumbers.ToArray()) -join ","
$win32DefaultTests = "8,80-82,86,1314-1319,1325-1327,1336,1342,1350,1388,1390-1393,1396-1402,999"

$targetPlatforms = @("Armv4i", "Win32")
if ($Platform -eq "Armv4i") {
    $targetPlatforms = @("Armv4i")
} elseif ($Platform -eq "Win32") {
    $targetPlatforms = @("Win32")
}

$assetSpecs = @(
    @{ Relative = "third_party\miniz\LICENSE"; Archive = "licenses\miniz-LICENSE.txt" },
    @{ Relative = "third_party\ffmpeg-3.4.14\COPYING.LGPLv2.1"; Archive = "licenses\COPYING.LGPLv2.1" },
    @{ Relative = "assets\fonts\PositronSymbolsBasic.ttf"; Archive = "fonts\PositronSymbolsBasic.ttf" },
    @{ Relative = "assets\fonts\PositronSymbols.ttf"; Archive = "fonts\PositronSymbols.ttf" },
    @{ Relative = "assets\fonts\PositronEmoji.ttf"; Archive = "fonts\PositronEmoji.ttf" },
    @{ Relative = "third_party\noto-symbols\OFL.txt"; Archive = "fonts\OFL-NotoSymbols.txt" },
    @{ Relative = "third_party\noto-symbols2\OFL.txt"; Archive = "fonts\OFL-NotoSymbols2.txt" },
    @{ Relative = "third_party\noto-emoji\OFL.txt"; Archive = "fonts\OFL-NotoEmoji.txt" },
    @{ Relative = "LICENSE"; Archive = "LICENSE" },
    @{ Relative = "THIRD_PARTY.md"; Archive = "THIRD_PARTY.md" }
)

# Include root fixtures (JS/SVG regression inputs) alongside pinned media fixtures.
$fixtureRoot = Join-Path $repoRoot "test_host\fixtures"
foreach ($rootFixture in @(Get-ChildItem -LiteralPath $fixtureRoot -File | Sort-Object Name)) {
    $assetSpecs += @{
        Relative = ("test_host\fixtures\" + $rootFixture.Name)
        Archive = ("fixtures\" + $rootFixture.Name)
    }
}

# The automatic dispatch includes the compressed-media contract. Ship its
# pinned inputs, provenance and hashes instead of requiring a desktop codec.
$mediaFixtureRoot = Join-Path $repoRoot 'test_host\fixtures\media'
$mediaPin = Get-Content -LiteralPath (Join-Path $mediaFixtureRoot 'manifest.json') `
        -Raw -Encoding UTF8 | ConvertFrom-Json
foreach ($fixture in $mediaPin.files) {
    if ($fixture.file -notmatch '^[a-z0-9-]+\.(mp4|aac|avi|flv|h264|mp3|ts|mpg|amr|wav|pcm)$') {
        throw 'Invalid media fixture filename in manifest.'
    }
    $fixturePath = Join-Path $mediaFixtureRoot $fixture.file
    if ((Get-Sha256 $fixturePath) -ne $fixture.sha256 -or
            (Get-Item -LiteralPath $fixturePath).Length -ne $fixture.bytes) {
        throw ("Media fixture pin mismatch: " + $fixture.file)
    }
    $assetSpecs += @{ Relative = ("test_host\fixtures\media\" + $fixture.file);
                     Archive = ("fixtures\media\" + $fixture.file) }
}
foreach ($mediaNotice in @('README.md', 'manifest.json')) {
    $assetSpecs += @{ Relative = ("test_host\fixtures\media\" + $mediaNotice);
                     Archive = ("fixtures\media\" + $mediaNotice) }
}

foreach ($spec in $assetSpecs) {
    $sourcePath = Join-Path $repoRoot $spec.Relative
    if (!(Test-Path -LiteralPath $sourcePath -PathType Leaf)) {
        throw ("Required package asset is missing: {0}" -f $sourcePath)
    }
}

$platformPlans = @()
foreach ($targetPlatform in $targetPlatforms) {
    $resolvedConfig = Resolve-PlatformConfiguration $repoRoot $targetPlatform $Configuration
    $specs = Get-ArtifactSpecs $targetPlatform $resolvedConfig
    foreach ($spec in $specs) {
        $sourcePath = Join-Path $repoRoot $spec.Relative
        if (!(Test-Path -LiteralPath $sourcePath -PathType Leaf)) {
            throw ("Required {0} ({1}) package input is missing: {2}" -f
                    $targetPlatform, $resolvedConfig, $sourcePath)
        }
    }
    $optionalAccel = @()
    $includedAccelNames = @()
    $missingAccelNames = @()
    if ($targetPlatform -eq "Armv4i") {
        foreach ($accelName in @("positron_accel_armv5te.dll", "positron_accel_armv6.dll", "positron_accel_armv6_vfp.dll", "positron_accel_armv7.dll")) {
            $relAccel = ("positron_accel\bin\{0}\{1}" -f $resolvedConfig, $accelName)
            if (Test-Path -LiteralPath (Join-Path $repoRoot $relAccel) -PathType Leaf) {
                $optionalAccel += @{ Relative = $relAccel; Archive = $accelName }
                $includedAccelNames += $accelName
            } else {
                $missingAccelNames += $accelName
            }
        }
        if ($missingAccelNames.Count -gt 0) {
            Write-Warning ("Armv4i ({0}) nightly ZIP is missing optional accel DLL(s): {1}. Run scripts\build_accel_cegcc.bat {0} and scripts\build.bat {0} first to include all ARM ISA plugins." -f
                    $resolvedConfig, ($missingAccelNames -join ", "))
        }
    } elseif ($targetPlatform -eq "Win32") {
        $accelName = "positron_accel_x86.dll"
        $relAccel = ("positron_accel\bin\Win32\{0}\{1}" -f $resolvedConfig, $accelName)
        if (Test-Path -LiteralPath (Join-Path $repoRoot $relAccel) -PathType Leaf) {
            $optionalAccel += @{ Relative = $relAccel; Archive = $accelName }
            $includedAccelNames += $accelName
        } else {
            Write-Warning ("Win32 ({0}) nightly ZIP is missing optional accel DLL: {1}." -f $resolvedConfig, $accelName)
        }
    }
    $platformPlans += [pscustomobject]@{
        Platform = $targetPlatform
        Configuration = $resolvedConfig
        ArchiveName = (Get-PlatformArchiveName $targetPlatform)
        DisplayName = (Get-PlatformDisplayName $targetPlatform)
        ArtifactSpecs = ($specs + $optionalAccel)
        AccelPlugins = $includedAccelNames
    }
}

$python = Get-Command python -ErrorAction SilentlyContinue
if ($null -eq $python) {
    throw "Python 3 was not found; it is required to write a guaranteed ZIP_STORED archive."
}

New-Item -ItemType Directory -Path $outputRoot -Force | Out-Null
$workRoot = Join-Path $outputRoot ("package-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $workRoot -Force | Out-Null
$topSumsPath = Join-Path $outputRoot "SHA256SUMS.txt"
$releaseNotesPath = Join-Path $workRoot "RELEASE-NOTES.md"

try {
    Push-Location $repoRoot

    $commit = Invoke-CheckedText "git" @("rev-parse", "HEAD")
    $shortCommit = Invoke-CheckedText "git" @("rev-parse", "--short", "HEAD")
    $generatedUtc = [DateTime]::UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ")
    $baseNotes = [IO.File]::ReadAllText($notesSource, [Text.Encoding]::UTF8)

    $builtArchives = @()
    foreach ($plan in $platformPlans) {
        $platWork = Join-Path $workRoot $plan.Platform
        New-Item -ItemType Directory -Path $platWork -Force | Out-Null
        $zipPath = Join-Path $outputRoot $plan.ArchiveName
        $iniPath = Join-Path $platWork "test_host.ini"
        $readmePath = Join-Path $platWork "NIGHTLY-README.md"
        $manifestPath = Join-Path $platWork "SHA256SUMS.txt"
        $zipInputPath = Join-Path $platWork "zip-input.tsv"

        if ($plan.Platform -eq "Win32") {
            $iniLines = @(
                "# Positron nightly (Win32 x86): verified desktop host regression subset.",
                "# Launch positron.exe directly for desktop browsing, or run test_host.exe for automated regressions.",
                "# Edit tests= to run additional cases; set auto=0 for manual prompts.",
                "auto=1",
                "javascript=1",
                ("tests=" + $win32DefaultTests)
            )
            $selectedTests = $win32DefaultTests
        } else {
            if ($manualOnlyNumbers.Count -gt 0) {
                $iniLines = @(
                    "# Positron nightly (ARMV4I): all automation-safe tests currently dispatched by test_host/main.c.",
                    "# The list is generated from run_configured_tests; it is not copied from the smoke INI.",
                    ("# Manual-only tests omitted from auto=1: " + $manualOnlyTests + "."),
                    "# For full manual coverage, append those IDs to tests=, set auto=0, and set javascript=1 when required.",
                    "# Edit tests= for a partial run; change auto=0 for manual prompts.",
                    "auto=1",
                    "javascript=0",
                    ("tests=" + $allArmTests)
                )
            } else {
                $iniLines = @(
                    "# Positron nightly (ARMV4I): all tests currently dispatched by test_host/main.c.",
                    "# The list is generated from run_configured_tests; it is not copied from the smoke INI.",
                    "# Edit tests= for a partial run; change auto=0 for manual prompts.",
                    "auto=1",
                    "javascript=0",
                    ("tests=" + $allArmTests)
                )
            }
            $selectedTests = $allArmTests
        }
        [IO.File]::WriteAllText($iniPath, (($iniLines -join "`r`n") + "`r`n"),
                (New-Object Text.UTF8Encoding($false)))

        $accelListText = "none"
        if ($plan.AccelPlugins.Count -gt 0) {
            $accelListText = ($plan.AccelPlugins -join ", ")
        }
        $pkgNotesLines = @(
            "",
            "---",
            "",
            "Package metadata",
            ("- Target: " + $plan.DisplayName),
            ("- Configuration: " + $plan.Configuration),
            ("- Source commit: " + $commit),
            ("- Generated (UTC): " + $generatedUtc),
            ("- Archive: " + $plan.ArchiveName + " (ZIP store / no compression)"),
            ("- Optional CPU accel plugins: " + $accelListText),
            ("- Available test ceiling: TEST_MAX_NUMBER " + $testMax),
            ("- Default test_host.ini selection: " + $selectedTests)
        )
        if ($plan.Platform -eq "Armv4i" -and $manualOnlyNumbers.Count -gt 0) {
            $pkgNotesLines += ("- Manual-only tests omitted from auto=1: " + $manualOnlyTests)
        }
        $pkgNotes = $baseNotes + ($pkgNotesLines -join "`r`n")
        [IO.File]::WriteAllText($readmePath, $pkgNotes,
                (New-Object Text.UTF8Encoding($false)))

        $packageFiles = @()
        foreach ($spec in ($plan.ArtifactSpecs + $assetSpecs)) {
            $packageFiles += [pscustomobject]@{
                Source = Join-Path $repoRoot $spec.Relative
                Archive = $spec.Archive
            }
        }
        $packageFiles += [pscustomobject]@{ Source = $iniPath; Archive = "test_host.ini" }
        $packageFiles += [pscustomobject]@{ Source = $readmePath; Archive = "NIGHTLY-README.md" }

        $manifestLines = @(
            "# SHA-256 checksums for the stored nightly package entries",
            ("# target=" + $plan.Platform),
            ("# configuration=" + $plan.Configuration),
            ("# commit=" + $commit)
        )
        foreach ($file in $packageFiles) {
            $manifestLines += ((Get-Sha256 $file.Source) + "  " + $file.Archive)
        }
        [IO.File]::WriteAllText($manifestPath, (($manifestLines -join "`r`n") + "`r`n"),
                (New-Object Text.UTF8Encoding($false)))

        $zipInputLines = @()
        foreach ($file in $packageFiles) {
            $zipInputLines += ($file.Source + "`t" + $file.Archive)
        }
        $zipInputLines += ($manifestPath + "`tSHA256SUMS.txt")
        [IO.File]::WriteAllText($zipInputPath,
                (($zipInputLines -join "`r`n") + "`r`n"),
                (New-Object Text.UTF8Encoding($false)))

        $zipOutput = & $python.Source (Join-Path $PSScriptRoot "write_stored_zip.py") `
                --manifest $zipInputPath --output $zipPath 2>&1
        if ($LASTEXITCODE -ne 0) {
            $details = ($zipOutput | ForEach-Object { $_.ToString() }) -join "`n"
            throw ("write_stored_zip.py failed for {0}.`n{1}" -f $plan.ArchiveName, $details.Trim())
        }
        $entryCount = (($zipOutput | Select-String -Pattern "stored_entries=(\d+)" |
                Select-Object -First 1).Matches.Groups[1].Value)
        if ([string]::IsNullOrEmpty($entryCount)) {
            throw ("write_stored_zip.py did not report the stored entry count for {0}." -f $plan.ArchiveName)
        }
        $zipHash = Get-Sha256 $zipPath
        $builtArchives += [pscustomobject]@{
            Platform = $plan.Platform
            DisplayName = $plan.DisplayName
            Configuration = $plan.Configuration
            ArchiveName = $plan.ArchiveName
            ZipPath = $zipPath
            Sha256 = $zipHash
            EntryCount = $entryCount
            SelectedTests = $selectedTests
            AccelPlugins = $accelListText
        }
    }

    $topSumLines = @()
    foreach ($built in $builtArchives) {
        $topSumLines += ($built.Sha256 + "  " + $built.ArchiveName)
    }
    [IO.File]::WriteAllText($topSumsPath, (($topSumLines -join "`r`n") + "`r`n"),
            (New-Object Text.UTF8Encoding($false)))

    $releaseMetaLines = @(
        "",
        "---",
        "",
        "## Release metadata",
        ("- Source commit: " + $commit),
        ("- Generated (UTC): " + $generatedUtc),
        ("- Available test ceiling: TEST_MAX_NUMBER " + $testMax)
    )
    foreach ($built in $builtArchives) {
        $releaseMetaLines += @(
            "",
            ("### " + $built.ArchiveName),
            ("- Target: " + $built.DisplayName),
            ("- Configuration: " + $built.Configuration),
            ("- Format: ZIP store / no compression (" + $built.EntryCount + " entries)"),
            ("- Optional CPU accel plugins: " + $built.AccelPlugins),
            ("- SHA256: " + $built.Sha256),
            ("- Default test_host.ini selection: " + $built.SelectedTests)
        )
        if ($built.Platform -eq "Armv4i" -and $manualOnlyNumbers.Count -gt 0) {
            $releaseMetaLines += ("- Manual-only tests omitted from auto=1: " + $manualOnlyTests)
        }
    }
    $combinedReleaseNotes = $baseNotes + ($releaseMetaLines -join "`r`n")
    [IO.File]::WriteAllText($releaseNotesPath, $combinedReleaseNotes,
            (New-Object Text.UTF8Encoding($false)))

    if ($SkipUpload) {
        foreach ($built in $builtArchives) {
            Write-Host ("Nightly package created without upload: {0} ({1}/{2}, {3} entries)" -f
                    $built.ZipPath, $built.Platform, $built.Configuration, $built.EntryCount)
        }
        Write-Host ("Top-level checksums: " + $topSumsPath)
    } else {
        if ($null -eq (Get-Command gh -ErrorAction SilentlyContinue)) {
            throw "GitHub CLI (gh) was not found. Install it and authenticate before uploading."
        }
        $authResult = Invoke-GhCaptured @("auth", "status")
        if ($authResult.ExitCode -ne 0) {
            $details = ($authResult.Output | ForEach-Object { $_.ToString() }) -join "`n"
            throw ("GitHub CLI authentication is not ready. Run 'gh auth login -h github.com'.`n{0}" -f $details.Trim())
        }
        $repoArgs = @()
        if (![string]::IsNullOrEmpty($Repository)) {
            $repoArgs = @("--repo", $Repository)
        }
        $repoViewArgs = @("repo", "view")
        if (![string]::IsNullOrEmpty($Repository)) {
            $repoViewArgs += $Repository
        }
        $repoViewArgs += @("--json", "nameWithOwner", "--jq", ".nameWithOwner")
        $repoResult = Invoke-GhCaptured $repoViewArgs
        $repoDetails = ($repoResult.Output |
                ForEach-Object { $_.ToString() }) -join "`n"
        if ($repoResult.ExitCode -ne 0 -or
                [string]::IsNullOrEmpty($repoDetails.Trim())) {
            throw ("Could not determine the GitHub repository for nightly publishing.`n{0}" -f
                    $repoDetails.Trim())
        }
        $repositoryName = $repoDetails.Trim()
        $rollingNightly = ($Tag -eq "nightly")

        # A rolling nightly must represent the current source commit. Editing
        # an existing release leaves both its published_at timestamp and the
        # already-created tag unchanged, so inspect it before recreating it.
        $viewArgs = @("release", "view", $Tag) + $repoArgs +
                @("--json", "tagName,isImmutable")
        $viewResult = Invoke-GhCaptured $viewArgs
        $viewDetails = ($viewResult.Output |
                ForEach-Object { $_.ToString() }) -join "`n"
        $releaseExists = $false
        if ($viewResult.ExitCode -eq 0) {
            $releaseExists = $true
            try {
                $releaseInfo = $viewDetails | ConvertFrom-Json
            } catch {
                throw ("Could not parse the existing nightly pre-release metadata.`n{0}" -f
                        $viewDetails.Trim())
            }
            if ($releaseInfo.isImmutable -eq $true -and $rollingNightly) {
                throw ("The existing nightly pre-release is immutable; it cannot be refreshed. Tag={0}" -f $Tag)
            }
        } elseif ($viewDetails -notmatch "(?i)release\s+not\s+found|not\s+found") {
            throw ("Could not inspect the nightly pre-release.`n{0}" -f
                    $viewDetails.Trim())
        }

        if ($rollingNightly) {
            # Move an existing lightweight/annotated tag before creating the
            # release. Versioned product tags are never changed by this script.
            $tagRef = "repos/{0}/git/refs/tags/{1}" -f $repositoryName, $Tag
            $tagResult = Invoke-GhCaptured @("api", $tagRef)
            $tagDetails = ($tagResult.Output |
                    ForEach-Object { $_.ToString() }) -join "`n"
            if ($tagResult.ExitCode -eq 0) {
                $moveTagResult = Invoke-GhCaptured @("api", "--method", "PATCH",
                        $tagRef, "-f", ("sha=" + $commit), "-F", "force=true")
                if ($moveTagResult.ExitCode -ne 0) {
                    $details = ($moveTagResult.Output |
                            ForEach-Object { $_.ToString() }) -join "`n"
                    throw ("Could not move the nightly tag to source commit {0}.`n{1}" -f
                            $shortCommit, $details.Trim())
                }
            } elseif ($tagDetails -notmatch "(?i)not found|404") {
                throw ("Could not inspect the nightly tag.`n{0}" -f $tagDetails.Trim())
            }
        }

        if ($releaseExists -and $rollingNightly) {
            $deleteArgs = @("release", "delete", $Tag) + $repoArgs + @("--yes")
            $deleteResult = Invoke-GhCaptured $deleteArgs
            if ($deleteResult.ExitCode -ne 0) {
                $details = ($deleteResult.Output |
                        ForEach-Object { $_.ToString() }) -join "`n"
                throw ("Could not replace the existing nightly pre-release.`n{0}" -f
                        $details.Trim())
            }
        }

        if (!$releaseExists -or $rollingNightly) {
            $createArgs = @("release", "create", $Tag) + $repoArgs +
                    @("--title", "Positron nightly", "--notes-file",
                    $releaseNotesPath, "--prerelease", "--target", $commit)
            $createResult = Invoke-GhCaptured $createArgs
            if ($createResult.ExitCode -ne 0) {
                $details = ($createResult.Output |
                        ForEach-Object { $_.ToString() }) -join "`n"
                throw ("Could not create the nightly pre-release.`n{0}" -f
                        $details.Trim())
            }
        } elseif (!$rollingNightly) {
            $editArgs = @("release", "edit", $Tag) + $repoArgs +
                    @("--title", "Positron nightly", "--notes-file",
                    $releaseNotesPath, "--prerelease")
            $editResult = Invoke-GhCaptured $editArgs
            if ($editResult.ExitCode -ne 0) {
                $details = ($editResult.Output |
                        ForEach-Object { $_.ToString() }) -join "`n"
                throw ("Could not update the existing pre-release.`n{0}" -f
                        $details.Trim())
            }
        }

        # gh treats '#' inside an asset argument as the start of a display
        # label. The repository path itself contains "C#", so use a path
        # relative to the repository whenever an asset is under that root.
        $repoPrefix = $repoRoot.TrimEnd([IO.Path]::DirectorySeparatorChar,
                [IO.Path]::AltDirectorySeparatorChar) +
                [IO.Path]::DirectorySeparatorChar
        $uploadPaths = @()
        foreach ($built in $builtArchives) {
            $uploadPaths += $built.ZipPath
        }
        $uploadPaths += $topSumsPath
        $uploadAssets = @()
        foreach ($assetPath in $uploadPaths) {
            $relPath = $assetPath
            if ($assetPath.StartsWith($repoPrefix,
                    [StringComparison]::OrdinalIgnoreCase)) {
                $relPath = $assetPath.Substring($repoPrefix.Length)
            }
            if ($relPath.IndexOf("#", [StringComparison]::Ordinal) -ge 0) {
                throw "Upload asset path contains '#', which GitHub CLI reserves for asset labels. Choose an output directory without '#'."
            }
            $uploadAssets += $relPath
        }
        $uploadArgs = @("release", "upload", $Tag) + $uploadAssets + $repoArgs +
                @("--clobber")
        $uploadResult = Invoke-GhCaptured $uploadArgs
        if ($uploadResult.ExitCode -ne 0) {
            $details = ($uploadResult.Output |
                    ForEach-Object { $_.ToString() }) -join "`n"
            throw ("Could not upload nightly assets.`n{0}" -f $details.Trim())
        }
        $uploadedNames = (($builtArchives | ForEach-Object { $_.ArchiveName }) + @("SHA256SUMS.txt")) -join ", "
        Write-Host ("Uploaded nightly pre-release '{0}' with assets: {1}" -f $Tag, $uploadedNames)
    }
    Write-Host ("Source commit: " + $shortCommit)
} finally {
    Pop-Location -ErrorAction SilentlyContinue
    if (Test-Path -LiteralPath $workRoot) {
        Remove-Item -LiteralPath $workRoot -Recurse -Force
    }
}
