#Requires -Version 7.0
<#
.SYNOPSIS
    构建 PetitMeow 自包含 C++20 Native Agent（宿主机单测 + Android arm64-v8a 交叉编译）。
.DESCRIPTION
    1) 宿主机（WinLibs MinGW64 + Ninja）编译 petit_core 与 petit_agent_tests 并执行 ctest。
    2) Android NDK（arm64-v8a, ANDROID_STL=c++_shared, 16KB 页对齐）交叉编译产出
       agent-dist/arm64-v8a/jniLibs/libpetit_agent.so。
    若 .maa-cache/v5.16.1-sdk 未解压但存在 .maa-cache/MAA-android-aarch64-v5.16.1.zip，
    会自动解压头文件以支持干净复现。
#>
[CmdletBinding()]
param(
    [switch]$HostOnly,
    [switch]$AndroidOnly,
    [switch]$Clean,
    [ValidateSet("Release", "RelWithDebInfo", "Debug")]
    [string]$BuildType = "Release",
    [string]$NdkDir = "",
    [int]$ApiLevel = 28,
    [string]$MaaVersion = "v5.16.1"
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

if ($HostOnly -and $AndroidOnly) {
    throw "参数冲突：不能同时指定 -HostOnly 与 -AndroidOnly。"
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$AgentSrc = Join-Path $RepoRoot "agent"
$HostBuildDir = Join-Path $AgentSrc "build-host"
$AndroidBuildDir = Join-Path $AgentSrc "build-android-arm64"
$DistSoPath = Join-Path $RepoRoot "agent-dist" "arm64-v8a" "jniLibs" "libpetit_agent.so"

function Assert-Tool([string]$Name) {
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if (-not $cmd) {
        throw "未在 PATH 中找到所需工具：$Name"
    }
    return $cmd.Source
}

function Resolve-NdkPath([string]$Explicit) {
    if ($Explicit -and (Test-Path (Join-Path $Explicit "build" "cmake" "android.toolchain.cmake"))) {
        return (Resolve-Path $Explicit).Path
    }
    $sdkRoot = if ($env:ANDROID_HOME) { $env:ANDROID_HOME }
               elseif ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT }
               elseif ($IsWindows) { Join-Path $env:LOCALAPPDATA "Android" "Sdk" }
               else { Join-Path $HOME "Android" "Sdk" }
    # 优先使用 NDK 29+ (LLVM 20)：NDK 27 (LLVM 18) 的 llvm-strip 会破坏 patchelf 过的 libopencv_world4.so PT_LOAD 对齐
    $preferred = @(
        (Join-Path $sdkRoot "ndk" "29.0.13599879"),
        (Join-Path $sdkRoot "ndk" "29.0.13113456"),
        (Join-Path $sdkRoot "ndk" "27.0.12077973")
    )
    foreach ($p in $preferred) {
        if (Test-Path (Join-Path $p "build" "cmake" "android.toolchain.cmake")) {
            return $p
        }
    }
    $ndkParent = Join-Path $sdkRoot "ndk"
    if (Test-Path $ndkParent) {
        $found = Get-ChildItem $ndkParent -Directory | Sort-Object Name -Descending | Where-Object {
            Test-Path (Join-Path $_.FullName "build" "cmake" "android.toolchain.cmake")
        } | Select-Object -First 1
        if ($found) {
            return $found.FullName
        }
    }
    throw "未找到 Android NDK（请设置 ANDROID_HOME 或传入 -NdkDir）。"
}

function Ensure-MaaSdk([string]$Root, [string]$Version) {
    $cacheDir = Join-Path $Root ".maa-cache"
    $sdkDir = Join-Path $cacheDir "$Version-sdk"
    $incDir = Join-Path $sdkDir "include"
    $headerCheck = Join-Path $incDir "MaaAgentServer" "MaaAgentServerAPI.h"
    $zipPath = Join-Path $cacheDir "MAA-android-aarch64-$Version.zip"

    if (-not (Test-Path $headerCheck)) {
        if (-not (Test-Path $zipPath)) {
            throw "未找到 MaaFramework SDK 头文件（$headerCheck）或缓存 zip（$zipPath）。"
        }
        Write-Host "[petit-agent] 正在解压 $zipPath -> $sdkDir ..."
        New-Item -ItemType Directory -Force -Path $sdkDir | Out-Null
        if (Get-Command "unzip" -ErrorAction SilentlyContinue) {
            & unzip -oq $zipPath -d $sdkDir
        } else {
            & tar -xf $zipPath -C $sdkDir
        }
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $headerCheck)) {
            throw "解压 MaaFramework SDK 失败：$zipPath"
        }
    }

    $libCandidates = @(
        (Join-Path $Root "app" "src" "main" "jniLibs" "arm64-v8a"),
        (Join-Path $sdkDir "bin"),
        (Join-Path $sdkDir "lib")
    )
    $libDir = $null
    foreach ($c in $libCandidates) {
        if (Test-Path (Join-Path $c "libMaaAgentServer.so")) {
            $libDir = $c
            break
        }
    }
    if (-not $libDir) {
        throw "未找到 libMaaAgentServer.so（已搜索：$($libCandidates -join ', ')）。"
    }
    return @{
        IncludeDir = $incDir
        LibDir     = $libDir
    }
}

$cmake = Assert-Tool "cmake"
$ninja = Assert-Tool "ninja"

if (-not $AndroidOnly) {
    $null = Assert-Tool "g++"
    if ($Clean -and (Test-Path $HostBuildDir)) {
        Remove-Item -Recurse -Force $HostBuildDir
    }
    Write-Host "[petit-agent] 配置宿主机 C++20 构建 ($HostBuildDir) ..."
    & $cmake -S $AgentSrc -B $HostBuildDir -G Ninja `
        "-DCMAKE_MAKE_PROGRAM=$ninja" `
        "-DCMAKE_BUILD_TYPE=$BuildType" `
        "-DPETIT_BUILD_AGENT_BIN=OFF" `
        "-DPETIT_BUILD_TESTS=ON"
    if ($LASTEXITCODE -ne 0) { throw "宿主机 CMake 配置失败。" }

    Write-Host "[petit-agent] 编译宿主机核心库与离线单元测试 ..."
    & $cmake --build $HostBuildDir --parallel
    if ($LASTEXITCODE -ne 0) { throw "宿主机编译失败。" }

    Write-Host "[petit-agent] 运行 ctest 离线单元测试 ..."
    & ctest --test-dir $HostBuildDir --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "离线单元测试未全部通过。" }
}

if (-not $HostOnly) {
    $resolvedNdk = Resolve-NdkPath $NdkDir
    $toolchain = Join-Path $resolvedNdk "build" "cmake" "android.toolchain.cmake"
    $maa = Ensure-MaaSdk $RepoRoot $MaaVersion

    if ($Clean -and (Test-Path $AndroidBuildDir)) {
        Remove-Item -Recurse -Force $AndroidBuildDir
    }

    Write-Host "[petit-agent] 配置 Android arm64-v8a 交叉编译 (NDK=$resolvedNdk, API=$ApiLevel) ..."
    & $cmake -S $AgentSrc -B $AndroidBuildDir -G Ninja `
        "-DCMAKE_MAKE_PROGRAM=$ninja" `
        "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
        "-DANDROID_ABI=arm64-v8a" `
        "-DANDROID_PLATFORM=android-$ApiLevel" `
        "-DANDROID_STL=c++_shared" `
        "-DCMAKE_BUILD_TYPE=$BuildType" `
        "-DPETIT_BUILD_AGENT_BIN=ON" `
        "-DPETIT_BUILD_TESTS=OFF" `
        "-DMAA_SDK_INCLUDE_DIR=$($maa.IncludeDir)" `
        "-DMAA_SDK_LIB_DIR=$($maa.LibDir)"
    if ($LASTEXITCODE -ne 0) { throw "Android CMake 配置失败。" }

    Write-Host "[petit-agent] 编译 libpetit_agent.so (arm64-v8a) ..."
    & $cmake --build $AndroidBuildDir --target petit_agent --parallel
    if ($LASTEXITCODE -ne 0) { throw "Android 交叉编译失败。" }

    $builtSo = Join-Path $AndroidBuildDir "libpetit_agent.so"
    if (-not (Test-Path $builtSo)) {
        throw "未找到构建产物：$builtSo"
    }
    New-Item -ItemType Directory -Force -Path (Split-Path $DistSoPath) | Out-Null
    Copy-Item -Force $builtSo $DistSoPath

    $item = Get-Item $DistSoPath
    $hash = (Get-FileHash -Algorithm SHA256 $DistSoPath).Hash.ToLowerInvariant()
    Write-Host "[petit-agent] 已输出：$DistSoPath ($($item.Length) bytes, SHA-256=$hash)"

    # 校验 ELF 动态依赖与 16KB (0x4000) LOAD 页对齐（兼容 Windows / Linux / macOS NDK）。
    $readelfCandidates = @(
        (Join-Path $resolvedNdk "toolchains" "llvm" "prebuilt" "windows-x86_64" "bin" "llvm-readelf.exe"),
        (Join-Path $resolvedNdk "toolchains" "llvm" "prebuilt" "linux-x86_64" "bin" "llvm-readelf"),
        (Join-Path $resolvedNdk "toolchains" "llvm" "prebuilt" "darwin-x86_64" "bin" "llvm-readelf")
    )
    $readelf = $readelfCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if ($readelf) {
        Write-Host "[petit-agent] 检查 ELF NEEDED 与 16KB LOAD 页对齐："
        & $readelf -d $DistSoPath | Select-String "NEEDED|RUNPATH|RPATH" | ForEach-Object { Write-Host "  $_" }
        $loadLines = @(& $readelf -lW $DistSoPath | Select-String "^\s*LOAD\s+")
        if ($loadLines.Count -eq 0) {
            throw "ELF 校验失败：未检测到任何 LOAD 段 ($DistSoPath)"
        }
        foreach ($line in $loadLines) {
            Write-Host "  $line"
            if ($line.Line -notmatch '0x4000\s*$') {
                throw "ELF 16KB 页对齐校验失败（期望末尾 0x4000）：$($line.Line)"
            }
        }
    }
}

Write-Host "[petit-agent] 全部步骤完成。"
