[CmdletBinding()]
param(
    [string]$Repository,
    [ValidateRange(0, 99)]
    [int]$BuildNumber = 0,
    [string]$OutputDirectory,
    [switch]$SkipUpload,
    [switch]$SkipSourceBuild,
    [switch]$SkipCabBuild
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version 2.0

$root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$solution = Join-Path $root "Positron.sln"
$buildScript = Join-Path $root "scripts\build.bat"
$cegccBuildScript = Join-Path $root "scripts\build_accel_cegcc.bat"
$cabProject = Join-Path $root "positron_cab"
$cabProjectFile = Join-Path $cabProject "positron_cab.vddproj"
$cabRelease = Join-Path $cabProject "Release"
$cabSource = Join-Path $cabProject "cab-source"
$cabBuildLog = Join-Path $root "vs2008-cab-build.log"
$defaultOutput = Join-Path $root "tmp\nightly-cab"
if ([string]::IsNullOrEmpty($OutputDirectory)) {
    $OutputDirectory = $defaultOutput
}
$output = [IO.Path]::GetFullPath($OutputDirectory)
$finalName = "positron-nightly-wm-ce5-armv4i.cab"
$finalCab = Join-Path $output $finalName
$legacyReadme = Join-Path $output "NIGHTLY-CAB-README.md"
$finalSums = Join-Path $output "SHA256SUMS.txt"
$tag = "nightly-cab"

function Fail([string]$message) {
    throw $message
}

function Require-Command([string]$name) {
    $command = Get-Command $name -ErrorAction SilentlyContinue
    if ($null -eq $command) {
        Fail "未找到命令：$name"
    }
    return $command.Source
}

function Assert-InfContains([string]$text, [string]$pattern, [string]$description) {
    if (-not [regex]::IsMatch($text, $pattern, [Text.RegularExpressions.RegexOptions]::IgnoreCase)) {
        Fail "CAB INF 缺少或不匹配：$description"
    }
}

function Assert-InfFile([string]$infPath, [string]$version, [string]$buildDate) {
    $text = [IO.File]::ReadAllText($infPath)
    $processorMatches = [regex]::Matches($text, "(?im)^\s*ProcessorType\s*=\s*(\S+)\s*$")
    if ($processorMatches.Count -gt 0 -and $processorMatches[0].Groups[1].Value -notmatch "^(?:2577|ARMV4I)$") {
        Fail "CAB INF 的 ProcessorType 不是 ARMV4I / 2577"
    }
    Assert-InfContains $text "(?m)^\s*VersionMin\s*=\s*5\.00\s*$" "VersionMin=5.00"
    Assert-InfContains $text "(?m)^\s*VersionMax\s*=\s*6\.99\s*$" "VersionMax=6.99（VS2008 合法上限）"
    Assert-InfContains $text "%InstallDir%" "应用安装目录"
    Assert-InfContains $text "%CE2%" "Windows 目录"
    Assert-InfContains $text "%CE2%\\fonts" "Windows Fonts 目录"
    Assert-InfContains $text "%CE11%" "Start Menu Programs 目录"
    Assert-InfContains $text "licenses" "许可证目录"
    Assert-InfContains $text "positron\.exe" "positron.exe"

    foreach ($name in @(
        "positron_tls\.dll", "positron_json\.dll", "positron_db\.dll", "positron_http\.dll",
        "positron_archive\.dll", "positron_runtime\.dll",
        "positron_core\.dll", "positron_image\.dll", "positron_media\.dll",
        "positron_script\.dll",
        "positron_browser\.dll", "positron_setup\.dll", "positron_accel_armv5te\.dll",
        "positron_accel_armv6\.dll", "positron_accel_armv6_vfp\.dll", "positron_accel_armv7\.dll",
        "PositronSymbolsBasic\.ttf",
        "PositronSymbols\.ttf", "PositronEmoji\.ttf", "LICENSE",
        "THIRD_PARTY\.md", "COPYING\.LGPLv2\.1", "OFL-NotoSymbols\.txt", "OFL-NotoSymbols2\.txt",
        "OFL-NotoEmoji\.txt"
    )) {
        Assert-InfContains $text $name $name
    }

    Assert-InfContains $text '(?m)^\s*CESetupDLL\s*=\s*"?positron_setup\.dll"?\s*$' "CESetupDLL=positron_setup.dll"
    Assert-InfContains $text "(?m)^\s*\[Shortcuts\]\s*$" "CEShortcuts 快捷方式段"
    Assert-InfContains $text '(?m)^\s*"Positron",0,"positron\.exe","%CE11%"\s*$' "Positron 快捷方式"
    Assert-InfContains $text '(?m)^\s*"HKLM","Software\\Positron"' 'HKLM\Software\Positron'
    Assert-InfContains $text "Software\\Positron" "Software\Positron"
    Assert-InfContains $text "Version.*$([regex]::Escape($version))" "Version=$version"
    Assert-InfContains $text "BuildDate.*$([regex]::Escape($buildDate))" "BuildDate=$buildDate"
    Assert-InfContains $text "Channel.*nightly-cab" "Channel=nightly-cab"
    Assert-InfContains $text 'InstallDir.*%InstallDir%' "InstallDir=%InstallDir%"

    foreach ($forbidden in @("test_host", "fixtures", "\.pdb", "\.lib")) {
        if ([regex]::IsMatch($text, $forbidden, [Text.RegularExpressions.RegexOptions]::IgnoreCase)) {
            Fail "CAB INF 包含禁止内容：$forbidden"
        }
    }
    return $text
}

function Assert-CabPayload([string]$cab, [string]$evidenceRoot) {
    # Keep extracted evidence; never reuse a previous extraction directory.
    $directory = Join-Path $evidenceRoot ("payload-" + [Guid]::NewGuid().ToString("N"))
    [void][IO.Directory]::CreateDirectory($directory)
    $expand = Join-Path $env:SystemRoot "System32\expand.exe"
    & $expand '-F:*' $cab $directory | Out-Null
    if ($LASTEXITCODE -ne 0) { Fail "CAB payload extraction failed" }
    [xml]$setup = [IO.File]::ReadAllText((Join-Path $directory '_setup.xml'))
    $setupDllParm = $setup.SelectSingleNode('/wap-provisioningdoc/characteristic[@type="Install"]/parm[@name="SetupDLL"]')
    if ($null -eq $setupDllParm -or $setupDllParm.GetAttribute('value') -cne '1') {
        Fail "CAB _setup.xml missing SetupDLL=1"
    }
    $installDirParm = $setup.SelectSingleNode('/wap-provisioningdoc/characteristic[@type="Registry"]/characteristic[@type="HKLM\Software\Positron"]/parm[@name="InstallDir"]')
    if ($null -eq $installDirParm -or $installDirParm.GetAttribute('value') -cne '%InstallDir%' -or
        $installDirParm.GetAttribute('translation') -cne 'install') {
        Fail "CAB HKLM\\Software\\Positron\\InstallDir must use %InstallDir% with translation=install"
    }
    $setup999 = @(Get-ChildItem -LiteralPath $directory -Filter "*.999" -File)
    if ($setup999.Count -ne 1) {
        Fail "Expected exactly 1 Setup DLL (.999) inside CAB (got $($setup999.Count))"
    }
    $setupInputPath = Join-Path $root 'positron_cab\bin\Release\positron_setup.dll'
    if ((Get-Sha256Hex $setupInputPath) -cne (Get-Sha256Hex $setup999[0].FullName)) {
        Fail "CAB Setup DLL (.999) does not match Release positron_setup.dll"
    }
    $extension = $setup.SelectSingleNode('/wap-provisioningdoc/characteristic[@type="Registry"]/characteristic[@type="HKCR\.pxi"]/parm[@name=""]')
    $command = $setup.SelectSingleNode('/wap-provisioningdoc/characteristic[@type="Registry"]/characteristic[@type="HKCR\Positron.PXI\shell\open\command"]/parm[@name=""]')
    if ($null -eq $extension -or $extension.GetAttribute('value') -cne 'Positron.PXI' -or
        $null -eq $command -or $command.GetAttribute('value') -cne '"%InstallDir%\positron.exe" --install "%1"' -or
        $command.GetAttribute('translation') -cne 'install' -or $command.GetAttribute('datatype') -cne 'string') {
        Fail "CAB PXI association command or install-directory translation mismatch"
    }
    $files = @{}
    foreach ($folder in $setup.SelectNodes('/wap-provisioningdoc/characteristic[@type="FileOperation"]/characteristic')) {
        foreach ($file in $folder.SelectNodes('characteristic[characteristic[@type="Extract"]]')) {
            $name = $file.GetAttribute('type')
            $source = $file.SelectSingleNode('characteristic[@type="Extract"]/parm[@name="Source"]').GetAttribute('value')
            if ($files.ContainsKey($name) -or [IO.Path]::GetFileName($source) -ne $source) {
                Fail "Duplicate or invalid CAB payload: $name"
            }
            $files[$name] = @($folder.GetAttribute('type'), (Join-Path $directory $source))
        }
    }
    if ($files.Count -ne 26) { Fail "Expected exactly 26 CAB payload files (got $($files.Count))" }
    $expected = @{
        'positron.exe' = @('%InstallDir%', 'positron_app\bin\Release\positron.exe')
        'positron_setup.dll' = @('%InstallDir%', 'positron_cab\bin\Release\positron_setup.dll')
        'positron_accel_armv5te.dll' = @('%InstallDir%', 'positron_accel\bin\Release\positron_accel_armv5te.dll')
        'positron_accel_armv6.dll' = @('%InstallDir%', 'positron_accel\bin\Release\positron_accel_armv6.dll')
        'positron_accel_armv6_vfp.dll' = @('%InstallDir%', 'positron_accel\bin\Release\positron_accel_armv6_vfp.dll')
        'positron_accel_armv7.dll' = @('%InstallDir%', 'positron_accel\bin\Release\positron_accel_armv7.dll')
        'COPYING.LGPLv2.1' = @('%InstallDir%\licenses', 'third_party\ffmpeg-3.4.14\COPYING.LGPLv2.1')
    }
    foreach ($component in @('archive','runtime','browser','core','db','http','image','json','media','script','tls')) {
        $name = 'positron_' + $component
        $expected[$name + '.dll'] = @('%CE2%', ($name + '\bin\Release\' + $name + '.dll'))
    }
    foreach ($name in $expected.Keys) {
        if (!$files.ContainsKey($name) -or $files[$name][0] -cne $expected[$name][0]) {
            Fail "CAB missing or misplaced runtime binary: $name"
        }
        $inputPath = Join-Path $root $expected[$name][1]
        if ((Get-Sha256Hex $inputPath) -cne (Get-Sha256Hex $files[$name][1])) {
            Fail "CAB payload does not match Release output: $name"
        }
    }
    Write-Host "CAB payload verified: EXE, Setup DLL (.999 + payload), 11 public DLLs (incl. positron_media.dll), LGPLv2.1 license, and 4 ARM accel DLLs match Release outputs."
}

function Get-Sha256Hex([string]$path) {
    $algorithm = [Security.Cryptography.SHA256]::Create()
    $stream = [IO.File]::OpenRead($path)
    try {
        return ([BitConverter]::ToString($algorithm.ComputeHash($stream))).Replace("-", "").ToLowerInvariant()
    }
    finally {
        $stream.Dispose()
        $algorithm.Dispose()
    }
}

function Find-Devenv {
    $candidates = @()
    if (-not [string]::IsNullOrEmpty($env:VS90COMNTOOLS)) {
        $candidates += (Join-Path $env:VS90COMNTOOLS "..\IDE\devenv.com")
    }
    $candidates += (Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio 9.0\Common7\IDE\devenv.com")
    $candidates += (Join-Path $env:ProgramFiles "Microsoft Visual Studio 9.0\Common7\IDE\devenv.com")
    $devenv = $candidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if ([string]::IsNullOrEmpty($devenv)) {
        Fail "未找到 VS2008 devenv.com"
    }
    return $devenv
}

function Assert-CabInputs {
    $required = @(
        (Join-Path $root "LICENSE"),
        (Join-Path $root "THIRD_PARTY.md"),
        (Join-Path $root "third_party\ffmpeg-3.4.14\COPYING.LGPLv2.1"),
        (Join-Path $cabSource "OFL-NotoSymbols.txt"),
        (Join-Path $cabSource "OFL-NotoSymbols2.txt"),
        (Join-Path $cabSource "OFL-NotoEmoji.txt"),
        (Join-Path $root "assets\fonts\PositronSymbolsBasic.ttf"),
        (Join-Path $root "assets\fonts\PositronSymbols.ttf"),
        (Join-Path $root "assets\fonts\PositronEmoji.ttf"),
        (Join-Path $root "positron_app\bin\Release\positron.exe"),
        (Join-Path $root "positron_cab\bin\Release\positron_setup.dll"),
        (Join-Path $root "positron_tls\bin\Release\positron_tls.dll"),
        (Join-Path $root "positron_json\bin\Release\positron_json.dll"),
        (Join-Path $root "positron_db\bin\Release\positron_db.dll"),
        (Join-Path $root "positron_archive\bin\Release\positron_archive.dll"),
        (Join-Path $root "positron_runtime\bin\Release\positron_runtime.dll"),
        (Join-Path $root "positron_http\bin\Release\positron_http.dll"),
        (Join-Path $root "positron_core\bin\Release\positron_core.dll"),
        (Join-Path $root "positron_image\bin\Release\positron_image.dll"),
        (Join-Path $root "positron_media\bin\Release\positron_media.dll"),
        (Join-Path $root "positron_script\bin\Release\positron_script.dll"),
        (Join-Path $root "positron_browser\bin\Release\positron_browser.dll"),
        (Join-Path $root "positron_accel\bin\Release\positron_accel_armv5te.dll"),
        (Join-Path $root "positron_accel\bin\Release\positron_accel_armv6.dll"),
        (Join-Path $root "positron_accel\bin\Release\positron_accel_armv6_vfp.dll"),
        (Join-Path $root "positron_accel\bin\Release\positron_accel_armv7.dll")
    )
    foreach ($path in $required) {
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
            Fail "CAB 输入文件不存在；请先完成 Release 增量构建：$path"
        }
    }
}

function Invalidate-CabReleaseOutputs {
    $names = @(
        $finalName,
        [IO.Path]::ChangeExtension($finalName, ".inf"),
        "positron-nightly-cab-wm6-armv4i.cab",
        "positron-nightly-cab-wm6-armv4i.inf",
        "CabWiz.log"
    )
    foreach ($name in $names) {
        $path = Join-Path $cabRelease $name
        if (Test-Path -LiteralPath $path) {
            Remove-Item -LiteralPath $path -Force
        }
    }
}

function Invoke-WithCabVersion([string]$version, [string]$buildDate, [scriptblock]$action) {
    $originalBytes = [IO.File]::ReadAllBytes($cabProjectFile)
    $projectText = [Text.Encoding]::ASCII.GetString($originalBytes)
    if ([regex]::Matches($projectText, [regex]::Escape("__POSITRON_CAB_VERSION__")).Count -ne 1) {
        Fail "VDD 项目中的 Version 占位符数量不是 1：$cabProjectFile"
    }
    if ([regex]::Matches($projectText, [regex]::Escape("__POSITRON_CAB_BUILD_DATE__")).Count -ne 1) {
        Fail "VDD 项目中的 BuildDate 占位符数量不是 1：$cabProjectFile"
    }
    $projectText = $projectText.Replace("__POSITRON_CAB_VERSION__", $version)
    $projectText = $projectText.Replace("__POSITRON_CAB_BUILD_DATE__", $buildDate)
    [IO.File]::WriteAllBytes($cabProjectFile, [Text.Encoding]::ASCII.GetBytes($projectText))
    try {
        & $action
    }
    finally {
        [IO.File]::WriteAllBytes($cabProjectFile, $originalBytes)
    }
}

function Invoke-VsSolutionBuild([string]$version, [string]$buildDate) {
    $recoveryBuildLimit = 4
    $sourceBuildExitCode = 0
    for ($attempt = 0; $attempt -le $recoveryBuildLimit; $attempt++) {
        if ($attempt -eq 0) {
            Write-Host "运行 Release|Windows Mobile 6 Professional SDK (ARMV4I) 全解决方案增量构建（包含 positron_cab）..."
        }
        else {
            Write-Host "全解决方案增量构建未成功；执行第 $attempt/$recoveryBuildLimit 次普通 Build..."
        }
        $script:CabBuildExitCode = 0
        Invalidate-CabReleaseOutputs
        Invoke-WithCabVersion $version $buildDate {
            & $buildScript Release build
            $script:CabBuildExitCode = $LASTEXITCODE
        }
        $sourceBuildExitCode = $script:CabBuildExitCode
        if ($sourceBuildExitCode -eq 0) {
            break
        }
    }
    if ($sourceBuildExitCode -ne 0) {
        Fail "全解决方案 Release 增量构建重试失败（已执行 $recoveryBuildLimit 次普通 Build），退出码：$sourceBuildExitCode"
    }
}

function Invoke-VsCabProject([string]$version, [string]$buildDate) {
    $script:CabBuildExitCode = 0
    Invalidate-CabReleaseOutputs
    Invoke-WithCabVersion $version $buildDate {
        $devenv = Find-Devenv
        Write-Host "使用 VS2008 增量构建 positron_cab 项目（由 VS 内部调用 CabWiz）..."
        & $devenv $solution /Build "Release|Windows Mobile 6 Professional SDK (ARMV4I)" /Project "positron_cab\positron_cab.vddproj" /Out $cabBuildLog
        $script:CabBuildExitCode = $LASTEXITCODE
    }
    if ($script:CabBuildExitCode -ne 0) {
        Fail "VS2008 positron_cab 项目构建失败，退出码：$script:CabBuildExitCode；详见 $cabBuildLog"
    }
}

if (-not (Test-Path -LiteralPath $output)) {
    New-Item -ItemType Directory -Path $output -Force | Out-Null
}

function Resolve-NextBuildNumber([string]$datePrefix, [string[]]$infPaths, [string]$releaseTag, [string]$repo) {
    $maxBuild = 0
    $infPattern = '(?i)"Version"\s*,\s*"?0x[0-9a-f]+"?\s*,\s*"' + [regex]::Escape($datePrefix) + '(\d{1,2})\s*"'
    foreach ($infPath in $infPaths) {
        if (-not [string]::IsNullOrEmpty($infPath) -and (Test-Path -LiteralPath $infPath -PathType Leaf)) {
            $infText = [IO.File]::ReadAllText($infPath)
            foreach ($m in [regex]::Matches($infText, $infPattern)) {
                $num = [int]$m.Groups[1].Value
                if ($num -gt $maxBuild) { $maxBuild = $num }
            }
        }
    }
    $ghCmd = Get-Command "gh" -ErrorAction SilentlyContinue
    if ($null -ne $ghCmd) {
        $prevPref = $ErrorActionPreference
        try {
            $ErrorActionPreference = "Continue"
            $repoArgs = @()
            if (-not [string]::IsNullOrEmpty($repo)) {
                $repoArgs = @("--repo", $repo)
            }
            $bodyLines = @(& $ghCmd.Source release view $releaseTag @repoArgs --json body --jq ".body" 2>$null)
            if ($LASTEXITCODE -eq 0 -and $bodyLines.Count -gt 0) {
                $bodyText = $bodyLines -join [Environment]::NewLine
                $bodyPattern = '(?m)^\s*-\s*Version:\s*' + [regex]::Escape($datePrefix) + '(\d{1,2})\s*$'
                foreach ($m in [regex]::Matches($bodyText, $bodyPattern)) {
                    $num = [int]$m.Groups[1].Value
                    if ($num -gt $maxBuild) { $maxBuild = $num }
                }
            }
        }
        finally {
            $ErrorActionPreference = $prevPref
        }
    }
    $nextBuild = $maxBuild + 1
    if ($nextBuild -gt 99) {
        Fail "当日构建序号已超过 99（${datePrefix}*）；请明日再试或检查已有发布版本号。"
    }
    return $nextBuild
}

$today = Get-Date
$buildDate = $today.ToString("yyyy-MM-dd", [Globalization.CultureInfo]::InvariantCulture)
$datePrefix = "{0}.{1}.{2}." -f $today.ToString("yyyy"), $today.ToString("MM"), $today.ToString("dd")
$stagedInf = Join-Path $output "positron-nightly-wm-ce5-armv4i.inf"
$releaseInf = Join-Path $cabRelease "positron-nightly-wm-ce5-armv4i.inf"
if (-not $PSBoundParameters.ContainsKey("BuildNumber")) {
    $BuildNumber = Resolve-NextBuildNumber $datePrefix @($stagedInf, $releaseInf) $tag $Repository
    $version = "{0}{1:D2}" -f $datePrefix, $BuildNumber
    Write-Host "自动递增当日构建序号：$version（如需覆盖请显式传 -BuildNumber）"
}
else {
    $version = "{0}{1:D2}" -f $datePrefix, $BuildNumber
}
if (-not $SkipSourceBuild) {
    Write-Host "先构建 CeGCC ARMv6 / ARMv7 加速插件（Release）..."
    & cmd /c "`"$cegccBuildScript`" Release"
    if ($LASTEXITCODE -ne 0) {
        Fail "CeGCC 加速插件构建失败（scripts\build_accel_cegcc.bat Release），退出码：$LASTEXITCODE"
    }
    Invoke-VsSolutionBuild $version $buildDate
}
Assert-CabInputs
if ($SkipCabBuild -and -not $SkipSourceBuild) {
    Fail "当前 Release 全解决方案包含 positron_cab；-SkipCabBuild 只能与 -SkipSourceBuild 一起使用。"
}
if ($SkipSourceBuild -and -not $SkipCabBuild) {
    Invoke-VsCabProject $version $buildDate
}

$infCandidates = @(Get-ChildItem -LiteralPath $cabRelease -Filter "*.inf" -File -ErrorAction SilentlyContinue)
if ($infCandidates.Count -eq 0) {
    Fail "未找到 $cabRelease 中的 INF。请使用 VS2008 的 positron_cab 项目执行 Release Build，或不要使用 -SkipCabBuild。"
}
$inf = $infCandidates | Sort-Object LastWriteTimeUtc -Descending | Select-Object -First 1

$stagedInf = Join-Path $output "positron-nightly-wm-ce5-armv4i.inf"
Copy-Item -LiteralPath $inf.FullName -Destination $stagedInf -Force
Assert-InfFile $stagedInf $version $buildDate | Out-Null

$generatedCab = $finalCab
$cabCandidates = @(Get-ChildItem -LiteralPath $cabRelease -Filter "*.cab" -File -ErrorAction SilentlyContinue | Where-Object { $_.Name -ieq $finalName })
if ($cabCandidates.Count -ne 1) {
    Fail "VS2008 positron_cab 项目未生成唯一的 $finalName；详见 $cabBuildLog"
}
$sourceCab = $cabCandidates[0]
Copy-Item -LiteralPath $sourceCab.FullName -Destination $generatedCab -Force
if (-not (Test-Path -LiteralPath $generatedCab -PathType Leaf)) {
    Fail "无法复制 VS2008 生成的 CAB：$($sourceCab.FullName)"
}
$magic = [IO.File]::ReadAllBytes($generatedCab)[0..3] -join ","
if ($magic -ne "77,83,67,70") {
    Fail "生成文件不是 MSCF CAB：$generatedCab"
}

$expand = Join-Path $env:SystemRoot "System32\expand.exe"
if (Test-Path -LiteralPath $expand) {
    $listing = @(& $expand -D $generatedCab 2>&1)
    if ($LASTEXITCODE -ne 0) {
        Fail "expand.exe 无法读取 CAB 内容"
    }
    foreach ($forbidden in @("test_host", "fixtures", "\.pdb", "\.lib")) {
        if ([regex]::IsMatch(($listing -join [Environment]::NewLine), $forbidden, [Text.RegularExpressions.RegexOptions]::IgnoreCase)) {
            Fail "CAB 内容包含禁止文件：$forbidden"
        }
    }
}

Assert-CabPayload $generatedCab $output

$commitLines = @(& git -C $root rev-parse HEAD)
if ($LASTEXITCODE -ne 0 -or $commitLines.Count -eq 0) {
    Fail "无法读取当前 Git commit：$root"
}
$commit = ($commitLines -join "").Trim()
$dirtyLines = @(& git -C $root status --porcelain)
if ($LASTEXITCODE -ne 0) {
    Fail "无法读取工作区状态：$root"
}
$dirty = ($dirtyLines -join [Environment]::NewLine).Trim()
if ([string]::IsNullOrEmpty($dirty)) {
    $state = "clean"
}
else {
    $state = "dirty (pre-existing changes may be present)"
}
$hash = Get-Sha256Hex $generatedCab
[IO.File]::WriteAllText($finalSums, ($hash + "  " + $finalName + [Environment]::NewLine), (New-Object Text.UTF8Encoding($false)))
if (Test-Path -LiteralPath $legacyReadme) {
    Remove-Item -LiteralPath $legacyReadme -Force
}
$releaseNotes = @(
    '面向 Windows Mobile 6（主线平台，单一 ARMV4I 二进制向下兼容 Windows Mobile 5.0 Pocket PC / Standard 与 Windows CE 5.0）的标准 Smart Device CAB 安装包。',
    '',
    "- Asset: $finalName",
    "- Channel/tag: $tag",
    '- OS version range: VersionMin=5.00, VersionMax=6.99 (ARMV4I)',
    "- Commit: $commit",
    "- Version: $version",
    "- BuildDate: $buildDate",
    "- Worktree at packaging time: $state",
    "- SHA256: $hash",
    '',
    '### 平台兼容性与交互摘要',
    '- 单一 ARMV4I 二进制（`/subsystem:windowsce,5.00`）：WM6 主线零性能/功能退化，动态加载 `aygshell.dll`/`wininet.dll`/`toolhelp.dll` 与高版本 `coredll` 序号，纯 CE 5.0 自动回退标准顶部 `CommandBar`，无 `commdlg.dll` 的 ROM 或 Smartphone 自动使用内置文件选择器。',
    '- 多 ISA 可选加速插件（同包内置）：随包安装 `positron_accel_armv5te.dll`、`positron_accel_armv6.dll`、`positron_accel_armv6_vfp.dll`、`positron_accel_armv7.dll` 至应用目录，启动时由 Win32 SEH 实测探针自动匹配当前设备最高可用指令集（ARMv7-A + NEON d0–d15 / ARMv6 SIMD + VFP11 / ARMv6 严格对齐整数 SIMD / ARMv5TE；ARMv4I 零泄漏回退内置基线），加速 TLS、图片预乘/混合、ZIP 校验与 FFmpeg 音视频解码；支持 `--accel=<auto|none|armv7|armv6_vfp|armv6|armv5te>` 覆盖，状态见 `positron://about#system`。',
    '- 硬件 Back 键（非编辑文字时）：用于在方向键「焦点模式 / 四向滚动模式」间切换（不触发历史后退），快速连按 3 次退出程序；编辑文字时保留删字/取消行为。',
    '',
    '### 安装布局',
    '- 应用、Setup DLL 与加速插件：`%InstallDir%\positron.exe`、`positron_setup.dll`、`positron_accel_{armv5te,armv6,armv6_vfp,armv7}.dll`（默认 `\Program Files\Positron`，支持存储卡安装并自动同步 `HKLM\Software\Positron\InstallDir`；许可证含 `COPYING.LGPLv2.1` 位于 `%InstallDir%\licenses`）',
    '- 原生安装钩子（`positron_setup.dll`）：安装/升级/卸载前自动优雅关闭运行中的 Positron 浏览器、独立应用与播放器实例；安装前预检 `\Windows` 与目标卷可用空间；安装后即时注册回退 TTF 字体免重启（卸载前先注销防锁死）；文件释放失败自动回滚防混版本；仅在手动交互式卸载时提示是否清理用户数据与已安装 PXI 应用（默认保留，覆盖升级不弹窗）。',
    '- 公共 DLL（11 个，含按需懒加载、常态 0 B Slot-0 开销的 `positron_media.dll`）：`\Windows\positron_*.dll`',
    '- 回退字体（3 个）：`\Windows\fonts\Positron*.ttf`',
    '- 快捷方式与关联：`\Windows\Start Menu\Programs\Positron.lnk` 及 `.pxi` 文件关联',
    '',
    '### 边界与配套包',
    '- 音视频软解基于 FFmpeg 3.4.14 LGPLv2.1-or-later 子集（`CONFIG_GPL=0`、`CONFIG_NONFREE=0`、无编码器）及 P4 ARMv6/ARMv7 NEON 汇编加速，支持本地/HTTP Range 媒体直链、`--play`、Runtime v4 `media.playback` 与有界 HTML5 `<audio>`/`<video>`；H.264/MPEG-4/AAC 专利条款由分发方按适用法域自行评估。',
    '- CAB 不包含 `test_host.exe`、fixtures、PDB、LIB 或源码。如需包含 `test_host.exe` 的 ARMV4I 绿色 ZIP，或桌面 Windows 便携版（`positron-nightly-win32-x86.zip`），请见 `nightly` 预发布通道。',
    '- 安装、升级和卸载仍需在干净的 WM6 ARMV4I 设备上完成验收，WM5 / 纯 CE 5.0 实体交互按人工矩阵复核。'
) -join [Environment]::NewLine

if (-not $SkipUpload) {
    $gh = Require-Command "gh"
    $repoArgs = @()
    if (-not [string]::IsNullOrEmpty($Repository)) {
        $repoArgs = @("--repo", $Repository)
    }
    & git -C $root tag -f $tag $commit
    if ($LASTEXITCODE -ne 0) { Fail "更新本地 $tag tag 失败" }
    & git -C $root push origin "+refs/tags/${tag}:refs/tags/${tag}"
    if ($LASTEXITCODE -ne 0) { Fail "推送 $tag 失败" }
    $releaseViewErrorAction = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & $gh release view $tag @repoArgs *> $null
    $releaseViewExitCode = $LASTEXITCODE
    $ErrorActionPreference = $releaseViewErrorAction
    $releaseAssetNames = @(
        [IO.Path]::GetFileName($generatedCab),
        [IO.Path]::GetFileName($finalSums)
    )
    $releaseWorkDirectory = Split-Path -Parent $generatedCab
    if ($releaseViewExitCode -ne 0) {
        Push-Location -LiteralPath $releaseWorkDirectory
        try {
            & $gh release create $tag @releaseAssetNames @repoArgs --title "Positron nightly CAB" --notes $releaseNotes --prerelease
            $releaseExitCode = $LASTEXITCODE
        }
        finally {
            Pop-Location
        }
    }
    else {
        # GitHub does not refresh published_at when an existing release is edited.
        # Recreate the rolling release so the web page shows the current publish time.
        & $gh release delete $tag @repoArgs --yes
        $releaseExitCode = $LASTEXITCODE
        if ($releaseExitCode -eq 0) {
            Push-Location -LiteralPath $releaseWorkDirectory
            try {
                & $gh release create $tag @releaseAssetNames @repoArgs --title "Positron nightly CAB" --notes $releaseNotes --prerelease
                $releaseExitCode = $LASTEXITCODE
            }
            finally {
                Pop-Location
            }
        }
    }
    if ($releaseExitCode -ne 0) { Fail "nightly-cab release 上传失败" }
    $releaseAssetNames = @(& $gh release view $tag @repoArgs --json assets --jq ".assets[].name")
    if ($LASTEXITCODE -ne 0) { Fail "无法读取 nightly-cab release 资产" }
    if ($releaseAssetNames -contains "NIGHTLY-CAB-README.md") {
        & $gh release delete-asset $tag "NIGHTLY-CAB-README.md" @repoArgs --yes *> $null
        if ($LASTEXITCODE -ne 0) { Fail "删除旧版 NIGHTLY-CAB-README.md 资产失败" }
    }
}

Write-Host "CAB 完成：$generatedCab"
Write-Host "SHA256：$finalSums"
