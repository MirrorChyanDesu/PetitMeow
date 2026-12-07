<#
.SYNOPSIS
    打包 PetitMeow 标准 MAA Project Interface V2 独立资源包（.zip 与 .sha256）。
.DESCRIPTION
    从仓库 resource/（PI 根）组装与 App 内置 assets/pi.zip 完全同构的离线资源包，
    并随包附带 LICENSE、THIRD_PARTY_NOTICES.md 与 licenses/ 下的第三方许可文件。
    所有 zip 条目强制使用正斜杠 '/'，严格排除 .git / overrides / __pycache__，
    并在打包前阻止 4 张 PC 键帽图与 1B 占位 empty.png 混入，同时校验模型 SHA-256。
.PARAMETER OutDir
    输出目录（默认 dist，相对仓库根目录；支持绝对路径）。
.PARAMETER IncludeModels
    是否包含 ONNX 模型文件（默认 $true）。
.PARAMETER NoModels
    生成精简版资源包（排除 resource/model/**/*.onnx，输出 *-lite.zip），优先级高于 -IncludeModels。
.PARAMETER VerifyOnly
    仅校验资产完整性、排除项与模型 SHA-256，不写出 zip 文件。
.EXAMPLE
    pwsh -NoProfile -File scripts/build-resource-pack.ps1
    pwsh -NoProfile -File scripts/build-resource-pack.ps1 -NoModels
    pwsh -NoProfile -File scripts/build-resource-pack.ps1 -OutDir dist -IncludeModels:$false
#>
[CmdletBinding()]
param(
    [string]$OutDir = "dist",
    [bool]$IncludeModels = $true,
    [switch]$NoModels,
    [switch]$VerifyOnly
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

# 禁止在 Windows PowerShell 5.1 下运行，避免无 BOM UTF-8 中文编码异常
if ($PSVersionTable.PSVersion.Major -lt 7) {
    throw "请使用 PowerShell 7+ (pwsh) 运行本脚本，当前版本为 $($PSVersionTable.PSVersion)。"
}

$withModels = $IncludeModels -and (-not $NoModels.IsPresent)
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$piRoot = Join-Path $repoRoot "resource"
$manifestPath = Join-Path $piRoot "manifest.json"
$interfacePath = Join-Path $piRoot "interface.json"

if (-not (Test-Path -LiteralPath $interfacePath -PathType Leaf)) {
    throw "缺少 interface.json：$interfacePath"
}
if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
    throw "缺少 manifest.json：$manifestPath"
}

$manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding utf8 | ConvertFrom-Json
$version = [string]$manifest.version
if ([string]::IsNullOrWhiteSpace($version)) {
    throw "manifest.json 缺少有效的 version 字段。"
}

# 1. 双重防线：禁止 PC 键帽图与无效 1B empty.png 混入资源包
$forbiddenImages = @(
    "resource/image/fishing/tool_tab.png",
    "resource/image/exploration/food_z_key.png",
    "resource/image/exploration/interact_f.png",
    "resource/image/exploration/cook_skip_esc.png",
    "resource/image/empty.png"
)
foreach ($rel in $forbiddenImages) {
    $full = Join-Path $piRoot ($rel -replace '/', [IO.Path]::DirectorySeparatorChar)
    if (Test-Path -LiteralPath $full) {
        throw "检测到禁止打包的 PC 键帽或无效占位图：$rel"
    }
}

# 2. 校验 interface.json 合法性及外链白名单红线（仅放行顶层 github 仓库地址与 telemetry.sentry.dsn，并强制零截图采样率）
$interfaceRaw = Get-Content -LiteralPath $interfacePath -Raw -Encoding utf8
$interfaceObj = $interfaceRaw | ConvertFrom-Json
if ([int]$interfaceObj.interface_version -ne 2) {
    throw "interface.json 的 interface_version 必须为 2。"
}
$githubUrlPattern = '^https://github\.com/[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$'
# 兼容 Sentry SaaS 与自建 GlitchTip HTTPS DSN
$sentryDsnPattern = '^https://[0-9a-fA-F]+@[A-Za-z0-9._-]+(?::\d+)?/\d+$'

function Assert-ValidTelemetryBlock {
    param(
        [System.Text.Json.JsonElement]$Element
    )
    if ($Element.ValueKind -ne [System.Text.Json.JsonValueKind]::Object) {
        throw "interface.json 顶层 telemetry 字段必须为 JSON 对象。"
    }
    foreach ($prop in $Element.EnumerateObject()) {
        if ($prop.Name -match 'https?://') {
            throw "interface.json 键名禁止包含 http(s):// 外链 URL（字段：telemetry.$($prop.Name)）。"
        }
        if ($prop.Name -ne "sentry") {
            throw "interface.json 顶层 telemetry 仅允许包含 sentry 子对象（发现未知字段：telemetry.$($prop.Name)）。"
        }
        if ($prop.Value.ValueKind -ne [System.Text.Json.JsonValueKind]::Object) {
            throw "interface.json 字段 telemetry.sentry 必须为 JSON 对象。"
        }
        foreach ($sProp in $prop.Value.EnumerateObject()) {
            $childPath = "telemetry.sentry.$($sProp.Name)"
            if ($sProp.Name -match 'https?://') {
                throw "interface.json 键名禁止包含 http(s):// 外链 URL（字段：$childPath）。"
            }
            if ($sProp.Name -eq "dsn") {
                if ($sProp.Value.ValueKind -ne [System.Text.Json.JsonValueKind]::String) {
                    throw "interface.json 字段 telemetry.sentry.dsn 必须为字符串。"
                }
                $dsnVal = $sProp.Value.GetString()
                if (-not [string]::IsNullOrEmpty($dsnVal) -and $dsnVal -notmatch $sentryDsnPattern) {
                    throw "interface.json 字段 telemetry.sentry.dsn 仅允许标准 HTTPS Sentry / GlitchTip DSN 格式。"
                }
                continue
            }
            if ($sProp.Name -eq "failure_attachments_sample_rate") {
                $rateText = switch ($sProp.Value.ValueKind) {
                    ([System.Text.Json.JsonValueKind]::String) { $sProp.Value.GetString() }
                    ([System.Text.Json.JsonValueKind]::Number) { $sProp.Value.GetRawText() }
                    default { throw "interface.json 字段 telemetry.sentry.failure_attachments_sample_rate 必须为 `"0.0`"。" }
                }
                [double]$parsedRate = 0.0
                if (-not [double]::TryParse($rateText, [System.Globalization.NumberStyles]::Float, [System.Globalization.CultureInfo]::InvariantCulture, [ref]$parsedRate) -or $parsedRate -ne 0.0) {
                    throw "interface.json 强制零截图策略：telemetry.sentry.failure_attachments_sample_rate 必须为 0.0（实测：$rateText）。"
                }
                continue
            }
            Assert-NoDisallowedUrl -Element $sProp.Value -Path $childPath
        }
    }
}

function Assert-NoDisallowedUrl {
    param(
        [System.Text.Json.JsonElement]$Element,
        [string]$Path,
        [bool]$IsRoot = $false
    )
    switch ($Element.ValueKind) {
        ([System.Text.Json.JsonValueKind]::Object) {
            foreach ($prop in $Element.EnumerateObject()) {
                $childPath = if ($Path) { "$Path.$($prop.Name)" } else { $prop.Name }
                if ($prop.Name -match 'https?://') {
                    throw "interface.json 键名禁止包含 http(s):// 外链 URL（字段：$childPath）。"
                }
                if ($IsRoot -and $prop.Name -eq "github") {
                    if ($prop.Value.ValueKind -ne [System.Text.Json.JsonValueKind]::String -or
                        $prop.Value.GetString() -notmatch $githubUrlPattern) {
                        throw "interface.json 顶层 github 字段仅允许 https://github.com/<owner>/<repo> 格式。"
                    }
                    continue
                }
                if ($IsRoot -and $prop.Name -eq "telemetry") {
                    Assert-ValidTelemetryBlock -Element $prop.Value
                    continue
                }
                Assert-NoDisallowedUrl -Element $prop.Value -Path $childPath
            }
        }
        ([System.Text.Json.JsonValueKind]::Array) {
            $idx = 0
            foreach ($item in $Element.EnumerateArray()) {
                Assert-NoDisallowedUrl -Element $item -Path "${Path}[$idx]"
                $idx++
            }
        }
        ([System.Text.Json.JsonValueKind]::String) {
            if ($Element.GetString() -match 'https?://') {
                throw "interface.json 除顶层 github 仓库地址与 telemetry.sentry.dsn 外禁止包含 http(s):// 外链 URL（字段：$Path）。"
            }
        }
    }
}
$interfaceDoc = [System.Text.Json.JsonDocument]::Parse($interfaceRaw)
try {
    Assert-NoDisallowedUrl -Element $interfaceDoc.RootElement -Path "" -IsRoot $true
} finally {
    $interfaceDoc.Dispose()
}

# 3. 校验 manifest.json 中记录的模型 SHA-256（含完整版必检与精简版字典校验）
foreach ($model in $manifest.models) {
    $rel = [string]$model.path
    $isOnnx = $rel.EndsWith(".onnx", [StringComparison]::OrdinalIgnoreCase)
    if ((-not $withModels) -and $isOnnx) {
        continue
    }
    $full = Join-Path $piRoot ($rel -replace '/', [IO.Path]::DirectorySeparatorChar)
    if (-not (Test-Path -LiteralPath $full -PathType Leaf)) {
        throw "缺少模型或字典文件：$full"
    }
    $actualHash = (Get-FileHash -LiteralPath $full -Algorithm SHA256).Hash.ToLowerInvariant()
    $expectedHash = ([string]$model.sha256).ToLowerInvariant()
    if ($actualHash -ne $expectedHash) {
        throw "模型 SHA-256 校验失败 [$rel]：期望 $expectedHash，实测 $actualHash"
    }
}

# 4. 收集待写入 zip 的 (条目名, 源文件路径) 列表，统一使用正斜杠 '/' 并排序保证可复现
$excludedSegments = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
foreach ($seg in @(".git", "overrides", "__pycache__", ".gradle", "node_modules", ".venv")) {
    [void]$excludedSegments.Add($seg)
}
$excludedNames = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
foreach ($name in @(".DS_Store", "Thumbs.db")) {
    [void]$excludedNames.Add($name)
}

$entries = [System.Collections.Generic.List[pscustomobject]]::new()

$piFiles = Get-ChildItem -LiteralPath $piRoot -Recurse -File
foreach ($file in $piFiles) {
    $relPath = [IO.Path]::GetRelativePath($piRoot, $file.FullName).Replace('\', '/')
    $segments = $relPath.Split('/')

    $skip = $false
    foreach ($seg in $segments) {
        if ($excludedSegments.Contains($seg)) {
            $skip = $true
            break
        }
    }
    if ($skip -or $excludedNames.Contains($file.Name)) {
        continue
    }

    # 精简版排除 resource/model/**/*.onnx，但保留 keys.txt 与全部模板/Pipeline/锚点
    if ((-not $withModels) -and ($relPath -like "resource/model/*.onnx" -or $relPath -like "resource/model/*/*.onnx" -or ($relPath.StartsWith("resource/model/") -and $relPath.EndsWith(".onnx", [StringComparison]::OrdinalIgnoreCase)))) {
        continue
    }

    $entries.Add([pscustomobject]@{
        EntryName  = $relPath
        SourcePath = $file.FullName
    })
}

# 随独立资源包附带完整开源许可与第三方声明（满足 AGPL/LGPL/Apache-2.0/MIT 独立分发要求），
# 并校验 resource/ 与 app/src/main/assets/legal/ 副本与仓库根文件逐字节一致，防止删减或漂移
$seenEntries = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
foreach ($existing in $entries) {
    [void]$seenEntries.Add($existing.EntryName)
}

$assetsLegalDir = Join-Path $repoRoot "app" "src" "main" "assets" "legal"
foreach ($rootDoc in @("LICENSE", "THIRD_PARTY_NOTICES.md")) {
    $docPath = Join-Path $repoRoot $rootDoc
    if (-not (Test-Path -LiteralPath $docPath -PathType Leaf)) {
        throw "缺少根目录许可文件：$docPath"
    }
    $rootHash = (Get-FileHash -LiteralPath $docPath -Algorithm SHA256).Hash.ToLowerInvariant()

    $piDocPath = Join-Path $piRoot $rootDoc
    if (-not (Test-Path -LiteralPath $piDocPath -PathType Leaf)) {
        throw "缺少 PI 目录许可副本（用于打包 pi.zip）：$piDocPath"
    }
    $piHash = (Get-FileHash -LiteralPath $piDocPath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($piHash -ne $rootHash) {
        throw "许可副本与根目录不一致 [$rootDoc]：期望 $rootHash，实测 $piHash ($piDocPath)"
    }

    $assetDocPath = Join-Path $assetsLegalDir $rootDoc
    if (Test-Path -LiteralPath $assetsLegalDir -PathType Container) {
        if (-not (Test-Path -LiteralPath $assetDocPath -PathType Leaf)) {
            throw "缺少 APK 兜底许可副本：$assetDocPath"
        }
        $assetHash = (Get-FileHash -LiteralPath $assetDocPath -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($assetHash -ne $rootHash) {
            throw "APK 兜底许可副本与根目录不一致 [$rootDoc]：期望 $rootHash，实测 $assetHash ($assetDocPath)"
        }
    }

    if ($seenEntries.Add($rootDoc)) {
        $entries.Add([pscustomobject]@{
            EntryName  = $rootDoc
            SourcePath = $docPath
        })
    }
}

$licensesDir = Join-Path $repoRoot "licenses"
if (Test-Path -LiteralPath $licensesDir -PathType Container) {
    foreach ($licFile in (Get-ChildItem -LiteralPath $licensesDir -Recurse -File)) {
        $relLic = "licenses/" + [IO.Path]::GetRelativePath($licensesDir, $licFile.FullName).Replace('\', '/')
        if ($seenEntries.Add($relLic)) {
            $entries.Add([pscustomobject]@{
                EntryName  = $relLic
                SourcePath = $licFile.FullName
            })
        }
    }
}

$sortedEntries = @($entries | Sort-Object -Property EntryName)
if ($sortedEntries.Count -eq 0) {
    throw "未收集到任何可打包的文件。"
}

if ($VerifyOnly.IsPresent) {
    Write-Host "[OK] 校验通过（模式：$(if ($withModels) { '完整版' } else { '精简版' })，共 $($sortedEntries.Count) 个条目）。"
    exit 0
}

$resolvedOutDir = if ([IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $repoRoot $OutDir }
New-Item -ItemType Directory -Path $resolvedOutDir -Force | Out-Null

$suffix = if ($withModels) { "" } else { "-lite" }
$zipName = "petitmeow-resource-v$version$suffix.zip"
$zipPath = Join-Path $resolvedOutDir $zipName
$shaPath = "$zipPath.sha256"

if (Test-Path -LiteralPath $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

# 使用 ZipArchive 显式写入正斜杠条目名，避免 Windows Compress-Archive 反斜杠兼容性问题
$zipArchive = [System.IO.Compression.ZipFile]::Open($zipPath, [System.IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($item in $sortedEntries) {
        $entryName = $item.EntryName.Replace('\', '/')
        if ($entryName.StartsWith("/") -or $entryName.Contains("..")) {
            throw "非法 zip 条目路径：$entryName"
        }
        $compression = if ($entryName.EndsWith(".png", [StringComparison]::OrdinalIgnoreCase)) {
            [System.IO.Compression.CompressionLevel]::NoCompression
        } else {
            [System.IO.Compression.CompressionLevel]::Optimal
        }
        [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $zipArchive,
            $item.SourcePath,
            $entryName,
            $compression
        )
    }
}
finally {
    $zipArchive.Dispose()
}

$zipInfo = Get-Item -LiteralPath $zipPath
$zipSha = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$utf8NoBom = [System.Text.UTF8Encoding]::new($false)
[IO.File]::WriteAllText($shaPath, "$zipSha  $zipName`n", $utf8NoBom)

$sizeMiB = [Math]::Round($zipInfo.Length / 1MB, 2)
Write-Host "[OK] 已生成：$zipPath ($sizeMiB MiB, $($sortedEntries.Count) 个条目)"
Write-Host "[OK] SHA-256：$zipSha -> $shaPath"
