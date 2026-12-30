[CmdletBinding()]
param(
    [string] $Repository = "",
    [string] $Tag = "pxi",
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

$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
if ([string]::IsNullOrEmpty($OutputDirectory)) {
    $outputRoot = Join-Path $repoRoot "tmp\pxi-release"
} elseif ([IO.Path]::IsPathRooted($OutputDirectory)) {
    $outputRoot = [IO.Path]::GetFullPath($OutputDirectory)
} else {
    $outputRoot = [IO.Path]::GetFullPath((Join-Path $repoRoot $OutputDirectory))
}

if ($Tag -notmatch "^[A-Za-z][A-Za-z0-9._-]*$") {
    throw "Tag must start with a letter and contain only letters, digits, dot, underscore or dash."
}

$python = Get-Command python -ErrorAction SilentlyContinue
if ($null -eq $python) {
    throw "Python 3 was not found; it is required to run scripts/package_app.py."
}

$packageAppScript = Join-Path $PSScriptRoot "package_app.py"
if (!(Test-Path -LiteralPath $packageAppScript -PathType Leaf)) {
    throw ("Required packaging helper is missing: {0}" -f $packageAppScript)
}

$appSpecs = @(
    @{
        SourceRelative = "positron_app\examples\chatbox"
        AssetName = "positron-chatbox.pxi"
        Summary = "多供应商流式 AI 对话与多会话管理纯资源独立窗口应用（v3 standalone：独立进程、自定义图标、原生标题栏实时状态/Toast、原生左右软键菜单，支持 OpenAI Chat Completions / OpenAI Responses / Anthropic / Gemini，点击消息卡片复制与时间戳）"
    },
    @{
        SourceRelative = "positron_app\examples\game2048"
        AssetName = "positron-2048.pxi"
        Summary = "经典 2048 离线小游戏纯资源独立窗口应用（v3 standalone：独立进程、自定义图标、原生左右软键「撤回/菜单」、顶栏汉堡卷帘菜单兜底、页面级方向键与棋盘划屏手势覆写、默认隐藏可切换虚拟方向键、多分辨率零溢出响应式布局与 SQLite 残局/最高分存档）"
    }
)

foreach ($spec in $appSpecs) {
    $sourceDir = Join-Path $repoRoot $spec.SourceRelative
    $manifestPath = Join-Path $sourceDir "manifest.json"
    if (!(Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
        throw ("Required PXI app manifest is missing: {0}" -f $manifestPath)
    }
}

New-Item -ItemType Directory -Path $outputRoot -Force | Out-Null
$workRoot = Join-Path $outputRoot ("build-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $workRoot -Force | Out-Null
$topSumsPath = Join-Path $outputRoot "SHA256SUMS.txt"
$releaseNotesPath = Join-Path $workRoot "RELEASE-NOTES.md"

try {
    Push-Location $repoRoot

    $commit = Invoke-CheckedText "git" @("rev-parse", "HEAD")
    $shortCommit = Invoke-CheckedText "git" @("rev-parse", "--short", "HEAD")
    $dirtyText = Invoke-CheckedText "git" @("status", "--porcelain")
    $worktreeState = "clean"
    if (![string]::IsNullOrEmpty($dirtyText)) {
        $worktreeState = "dirty (pre-existing changes may be present)"
    }
    $generatedUtc = [DateTime]::UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ")

    $builtApps = @()
    foreach ($spec in $appSpecs) {
        $sourceDir = Join-Path $repoRoot $spec.SourceRelative
        $manifestPath = Join-Path $sourceDir "manifest.json"
        $manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
        $stagedPxi = Join-Path $workRoot $spec.AssetName
        $finalPxi = Join-Path $outputRoot $spec.AssetName

        $packOut = & $python.Source $packageAppScript $sourceDir $stagedPxi 2>&1
        if ($LASTEXITCODE -ne 0) {
            $details = ($packOut | ForEach-Object { $_.ToString() }) -join "`n"
            throw ("package_app.py failed for {0}.`n{1}" -f $spec.AssetName, $details.Trim())
        }
        $packLine = ($packOut | ForEach-Object { $_.ToString() }) -join " "
        $fileCount = ""
        $resourceBytes = ""
        if ($packLine -match "\((\d+)\s+files,\s+(\d+)\s+resource bytes\)") {
            $fileCount = $Matches[1]
            $resourceBytes = $Matches[2]
        }

        # Verify packaged archive integrity and exact manifest.json bytes.
        $verifyCode = "import sys, zipfile, pathlib; z=zipfile.ZipFile(sys.argv[1],'r'); bad=z.testzip(); assert bad is None, bad; assert z.read('manifest.json')==pathlib.Path(sys.argv[2]).read_bytes(), 'manifest mismatch'; print(len(z.namelist()))"
        $verifyOut = & $python.Source -c $verifyCode $stagedPxi $manifestPath 2>&1
        if ($LASTEXITCODE -ne 0) {
            $details = ($verifyOut | ForEach-Object { $_.ToString() }) -join "`n"
            throw ("PXI archive verification failed for {0}.`n{1}" -f $spec.AssetName, $details.Trim())
        }

        Copy-Item -LiteralPath $stagedPxi -Destination $finalPxi -Force
        $sha256 = Get-Sha256 $finalPxi
        $archiveBytes = (Get-Item -LiteralPath $finalPxi).Length
        $permissionsText = "none"
        if ($null -ne $manifest.permissions -and $manifest.permissions.Count -gt 0) {
            $permissionsText = ($manifest.permissions -join ", ")
        }

        $builtApps += [pscustomobject]@{
            AssetName = $spec.AssetName
            Path = $finalPxi
            SourceRelative = $spec.SourceRelative.Replace("\", "/")
            Summary = $spec.Summary
            AppId = [string] $manifest.id
            AppName = [string] $manifest.name
            AppVersion = [string] $manifest.version
            RuntimeApiVersion = [string] $manifest.runtimeApiVersion
            Permissions = $permissionsText
            FileCount = $fileCount
            ResourceBytes = $resourceBytes
            ArchiveBytes = $archiveBytes
            Sha256 = $sha256
        }
    }

    $sumLines = @()
    foreach ($app in $builtApps) {
        $sumLines += ($app.Sha256 + "  " + $app.AssetName)
    }
    [IO.File]::WriteAllText($topSumsPath, (($sumLines -join "`r`n") + "`r`n"),
            (New-Object Text.UTF8Encoding($false)))

    $bt = [char]96
    $codeFence = ($bt + $bt + $bt)
    $notesLines = @(
        '# Positron PXI Apps (Pre-release)',
        '',
        '此滚动预发布通道（`pxi`）提供官方纯资源 `.pxi` 示例安装包，不携带原生二进制代码。需要配合对应版本的 Positron 运行时使用（请从 `nightly` 或 `nightly-cab` 通道获取最新构建）。',
        '',
        '## 安装与使用',
        '- **Windows Mobile / WinCE（已安装 CAB）**：将 `.pxi` 复制到设备，在文件管理器中直接点击打开（已关联 `positron.exe --install`），按原生权限确认框授权后即可安装并运行；后续可在 `positron://apps` 启动或卸载。',
        '- **命令行 / 桌面 Win32 便携版**：',
        ('  ' + $codeFence + 'powershell'),
        '  positron.exe --install "<绝对路径>\positron-chatbox.pxi"',
        '  positron.exe --app org.positron.chatbox',
        '  positron.exe --install "<绝对路径>\positron-2048.pxi"',
        '  positron.exe --app org.positron.game2048',
        ('  ' + $codeFence),
        '',
        '## 包含的 PXI 包'
    )
    foreach ($app in $builtApps) {
        $notesLines += @(
            '',
            ('### ' + $app.AssetName),
            ('- 简介: ' + $app.Summary),
            ('- 应用 ID / 名称: ' + $bt + $app.AppId + $bt + ' / ' + $app.AppName),
            ('- 应用版本 / Runtime API: v' + $app.AppVersion + ' / ' + $bt + 'runtimeApiVersion: ' + $app.RuntimeApiVersion + $bt),
            ('- 声明权限: ' + $bt + $app.Permissions + $bt),
            ('- 源码目录: ' + $bt + $app.SourceRelative + $bt),
            ('- 体积 / 条目: ' + $app.ArchiveBytes + ' bytes (' + $app.FileCount + ' files, ' + $app.ResourceBytes + ' raw bytes)'),
            ('- SHA256: ' + $bt + $app.Sha256 + $bt)
        )
    }
    $notesLines += @(
        '',
        '## 已知边界',
        '- `positron-chatbox.pxi` 与 `positron-2048.pxi` 均需 Runtime API v3（`launchMode: "standalone"`，含 `ui.softkeys` 等权限；2048 另依赖页面级键盘/棋盘划屏事件覆写与 WM6 软键命令分发修复），请在最新 `nightly` / `nightly-cab` 中安装运行。',
        '- ChatBox 的 API 密钥明文保存在该应用隔离的本地 SQLite 数据库中，不提供系统级安全密钥库；HTTPS 最高支持 TLS 1.2。',
        '- Win32 端到端回归、2048 在 PA690（WM 6.5.3）上的独立安装/布局/软键/卷帘菜单/手势交互与 ChatBox PA690 安装已实机验证；ChatBox 远端 HTTPS 对话与 CE 5.0 专项门仍按设备人工矩阵复核。',
        '',
        '---',
        '',
        '## Release metadata',
        ('- Channel/tag: ' + $Tag),
        ('- Source commit: ' + $commit),
        ('- Generated (UTC): ' + $generatedUtc),
        ('- Worktree at packaging time: ' + $worktreeState)
    )
    [IO.File]::WriteAllText($releaseNotesPath, (($notesLines -join "`r`n") + "`r`n"),
            (New-Object Text.UTF8Encoding($false)))

    if ($SkipUpload) {
        foreach ($app in $builtApps) {
            Write-Host ("PXI package created without upload: {0} ({1}, {2} bytes, SHA256={3})" -f
                    $app.Path, $app.AppId, $app.ArchiveBytes, $app.Sha256)
        }
        Write-Host ("Checksums: " + $topSumsPath)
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
        $repoDetails = ($repoResult.Output | ForEach-Object { $_.ToString() }) -join "`n"
        if ($repoResult.ExitCode -ne 0 -or [string]::IsNullOrEmpty($repoDetails.Trim())) {
            throw ("Could not determine the GitHub repository for PXI publishing.`n{0}" -f $repoDetails.Trim())
        }
        $repositoryName = $repoDetails.Trim()
        $rollingTag = ($Tag -eq "pxi")

        $viewArgs = @("release", "view", $Tag) + $repoArgs + @("--json", "tagName,isImmutable")
        $viewResult = Invoke-GhCaptured $viewArgs
        $viewDetails = ($viewResult.Output | ForEach-Object { $_.ToString() }) -join "`n"
        $releaseExists = $false
        if ($viewResult.ExitCode -eq 0) {
            $releaseExists = $true
            try {
                $releaseInfo = $viewDetails | ConvertFrom-Json
            } catch {
                throw ("Could not parse the existing PXI pre-release metadata.`n{0}" -f $viewDetails.Trim())
            }
            if ($releaseInfo.isImmutable -eq $true -and $rollingTag) {
                throw ("The existing PXI pre-release is immutable; it cannot be refreshed. Tag={0}" -f $Tag)
            }
        } elseif ($viewDetails -notmatch "(?i)release\s+not\s+found|not\s+found") {
            throw ("Could not inspect the PXI pre-release.`n{0}" -f $viewDetails.Trim())
        }

        if ($rollingTag) {
            & git -C $repoRoot tag -f $Tag $commit
            if ($LASTEXITCODE -ne 0) { throw ("Failed to update local tag {0}." -f $Tag) }
            & git -C $repoRoot push origin ("+refs/tags/{0}:refs/tags/{0}" -f $Tag)
            if ($LASTEXITCODE -ne 0) { throw ("Failed to push tag {0}." -f $Tag) }
        }

        if ($releaseExists -and $rollingTag) {
            $deleteArgs = @("release", "delete", $Tag) + $repoArgs + @("--yes")
            $deleteResult = Invoke-GhCaptured $deleteArgs
            if ($deleteResult.ExitCode -ne 0) {
                $details = ($deleteResult.Output | ForEach-Object { $_.ToString() }) -join "`n"
                throw ("Could not replace the existing PXI pre-release.`n{0}" -f $details.Trim())
            }
        }

        if (!$releaseExists -or $rollingTag) {
            $createArgs = @("release", "create", $Tag) + $repoArgs +
                    @("--title", "Positron PXI apps", "--notes-file",
                    $releaseNotesPath, "--prerelease", "--target", $commit)
            $createResult = Invoke-GhCaptured $createArgs
            if ($createResult.ExitCode -ne 0) {
                $details = ($createResult.Output | ForEach-Object { $_.ToString() }) -join "`n"
                throw ("Could not create the PXI pre-release.`n{0}" -f $details.Trim())
            }
        } else {
            $editArgs = @("release", "edit", $Tag) + $repoArgs +
                    @("--title", "Positron PXI apps", "--notes-file",
                    $releaseNotesPath, "--prerelease")
            $editResult = Invoke-GhCaptured $editArgs
            if ($editResult.ExitCode -ne 0) {
                $details = ($editResult.Output | ForEach-Object { $_.ToString() }) -join "`n"
                throw ("Could not update the existing PXI pre-release.`n{0}" -f $details.Trim())
            }
        }

        # Use paths relative to repoRoot because gh treats '#' (in "C#") as an asset label separator.
        $repoPrefix = $repoRoot.TrimEnd([IO.Path]::DirectorySeparatorChar,
                [IO.Path]::AltDirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
        $uploadPaths = @()
        foreach ($app in $builtApps) {
            $uploadPaths += $app.Path
        }
        $uploadPaths += $topSumsPath
        $uploadAssets = @()
        foreach ($assetPath in $uploadPaths) {
            $relPath = $assetPath
            if ($assetPath.StartsWith($repoPrefix, [StringComparison]::OrdinalIgnoreCase)) {
                $relPath = $assetPath.Substring($repoPrefix.Length)
            }
            if ($relPath.IndexOf("#", [StringComparison]::Ordinal) -ge 0) {
                throw "Upload asset path contains '#', which GitHub CLI reserves for asset labels. Choose an output directory without '#'."
            }
            $uploadAssets += $relPath
        }
        $uploadArgs = @("release", "upload", $Tag) + $uploadAssets + $repoArgs + @("--clobber")
        $uploadResult = Invoke-GhCaptured $uploadArgs
        if ($uploadResult.ExitCode -ne 0) {
            $details = ($uploadResult.Output | ForEach-Object { $_.ToString() }) -join "`n"
            throw ("Could not upload PXI assets.`n{0}" -f $details.Trim())
        }
        $uploadedNames = (($builtApps | ForEach-Object { $_.AssetName }) + @("SHA256SUMS.txt")) -join ", "
        Write-Host ("Uploaded PXI pre-release '{0}' with assets: {1}" -f $Tag, $uploadedNames)
    }
    Write-Host ("Source commit: " + $shortCommit)
} finally {
    Pop-Location -ErrorAction SilentlyContinue
    if (Test-Path -LiteralPath $workRoot) {
        Remove-Item -LiteralPath $workRoot -Recurse -Force
    }
}
