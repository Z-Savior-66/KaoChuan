param(
    [ValidateSet('Apotheosis', 'Janus', 'NDI', 'Launcher', 'ModelTool', 'Server', 'All')]
    [string]$Project = 'Apotheosis',
    [ValidateSet('Release', 'Debug', 'RelWithDebInfo')]
    [string]$Config = 'Release',
    [switch]$SkipPackage,
    [switch]$ConfigureOnly,
    [switch]$LocalTest,
    [switch]$SkipTests,
    [string]$OutputDir = '',
    [string]$QtPrefix = '',
    [string]$CudaRoot = '',
    [string]$CudnnRoot = ''
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$cacheRoot = 'D:\KFGJ\cache\KaoChuan'
$tmpDir = Join-Path $cacheRoot 'tmp'
$outRoot = Join-Path $repoRoot 'build'

New-Item -ItemType Directory -Force -Path $cacheRoot, $tmpDir, $outRoot | Out-Null
$env:TMP = $tmpDir
$env:TEMP = $tmpDir
$env:VSLANG = '1033'
$env:GOPATH = 'D:\KFGJ\cache\go\gopath'
$env:GOCACHE = 'D:\KFGJ\cache\go\build'
$env:GOMODCACHE = 'D:\KFGJ\cache\go\pkg\mod'

function Find-VsPath {
    # 优先使用 D:\KFGJ\AI\MSVC 下的 MSVC 14.44 (v143)，与 CUDA 12.9 及 Qt 6.8.3 msvc2022_64 原生兼容
    foreach ($vcvars in @(
        'D:\KFGJ\AI\MSVC\vcvars64.bat',
        'D:\KFGJ\AI\MSVC\VC\Auxiliary\Build\vcvars64.bat'
    )) {
        if (Test-Path -LiteralPath $vcvars) {
            return 'D:\KFGJ\AI\MSVC'
        }
    }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $p = & $vswhere -products * -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
        if ($p) { return $p }
    }
    foreach ($cand in @(
        'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools',
        'C:\Program Files\Microsoft Visual Studio\18\Community',
        'C:\Program Files\Microsoft Visual Studio\2022\Community',
        'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools'
    )) {
        if (Test-Path -LiteralPath $cand) { return $cand }
    }
    throw '未找到 Visual Studio / BuildTools（MSVC x64 工具链）。'
}

function Import-MsvcEnv([string]$VsPath) {
    $vcvars = Join-Path $VsPath 'vcvars64.bat'
    if (-not (Test-Path -LiteralPath $vcvars)) {
        $vcvars = Join-Path $VsPath 'VC\Auxiliary\Build\vcvars64.bat'
    }
    if (-not (Test-Path -LiteralPath $vcvars)) { throw "未找到 $vcvars" }
    $dump = & cmd.exe /d /c "chcp 65001 >nul && `"$vcvars`" >nul && set"
    if ($LASTEXITCODE -ne 0) { throw '初始化 MSVC 编译环境失败' }
    foreach ($line in $dump) {
        if ($line -match '^([^=]+)=(.*)$') {
            $k = $matches[1]
            if ($k -notin @('TMP', 'TEMP', 'VSLANG')) {
                [Environment]::SetEnvironmentVariable($k, $matches[2], 'Process')
            }
        }
    }
}

function Find-MsvcRedist([string]$VsPath) {
    $redistRoot = Join-Path $VsPath 'VC\Redist\MSVC'
    if (-not (Test-Path -LiteralPath $redistRoot)) { return '' }
    $crtDirs = Get-ChildItem -Path $redistRoot -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '^\d+\.' } |
        Sort-Object Name -Descending |
        ForEach-Object {
            Get-ChildItem -Path (Join-Path $_.FullName 'x64') -Directory -Filter 'Microsoft.VC*.CRT' -ErrorAction SilentlyContinue
        } |
        Where-Object { Test-Path (Join-Path $_.FullName 'vcruntime140.dll') }
    $best = $crtDirs | Select-Object -First 1
    if ($best) { return ($best.FullName -replace '\\', '/') }
    return ''
}

function Resolve-QtPrefix([string]$Hint) {
    foreach ($cand in @($Hint, 'D:\KFGJ\Qt\6.8.3\msvc2022_64', 'C:\Qt\6.8.3\msvc2022_64')) {
        if ($cand -and (Test-Path (Join-Path $cand 'lib\cmake\Qt6\Qt6Config.cmake'))) {
            return ($cand -replace '\\', '/')
        }
    }
    return ''
}

function Resolve-CudaRoot([string]$Hint) {
    foreach ($cand in @($Hint, 'D:\KFGJ\AI\CUDA\v12.9', 'D:\KFGJ\CUDA\v12.9', "$env:ProgramFiles\NVIDIA GPU Computing Toolkit\CUDA\v12.9")) {
        if ($cand -and (Test-Path (Join-Path $cand 'bin\nvcc.exe'))) {
            return ($cand -replace '\\', '/')
        }
    }
    return ''
}

function Resolve-CudnnRoot([string]$Hint) {
    foreach ($cand in @($Hint, 'D:\KFGJ\AI\CUDNN\v9.17', 'D:\KFGJ\CUDNN\v9.17', "$env:ProgramFiles\NVIDIA\CUDNN\v9.17")) {
        if ($cand -and ((Test-Path (Join-Path $cand 'include\12.9\cudnn.h')) -or (Test-Path (Join-Path $cand 'include\cudnn.h')))) {
            return ($cand -replace '\\', '/')
        }
    }
    return ''
}

$vsPath = Find-VsPath
Import-MsvcEnv $vsPath
$msvcRedist = Find-MsvcRedist $vsPath
$resolvedQt = Resolve-QtPrefix $QtPrefix
$resolvedCuda = Resolve-CudaRoot $CudaRoot
$resolvedCudnn = Resolve-CudnnRoot $CudnnRoot

function Resolve-BuildTool([string]$Name, [string[]]$Dirs) {
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    foreach ($dir in $Dirs) {
        $candidate = Join-Path $dir $Name
        if (Test-Path -LiteralPath $candidate) { return $candidate }
    }
    return ''
}

# MSVC 独立安装不带 CMake/Ninja，复用本机 Visual Studio 自带工具
$vsCmakeDirs = @(
    (Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'),
    'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin',
    'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin',
    'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin',
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
)
$vsNinjaDirs = @(
    (Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'),
    'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja',
    'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja',
    'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja',
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
)
$cmakeExe = Resolve-BuildTool 'cmake.exe' $vsCmakeDirs
if (-not $cmakeExe) { throw '未找到 cmake.exe（PATH 或 Visual Studio 自带 CMake）。' }
$ctestExe = Resolve-BuildTool 'ctest.exe' $vsCmakeDirs
if (-not $ctestExe) { throw '未找到 ctest.exe（PATH 或 Visual Studio 自带 CTest）。' }
$ninjaExe = Resolve-BuildTool 'ninja.exe' $vsNinjaDirs

function Invoke-CMakeBuild([string]$Name, [string]$SourceDir, [string[]]$ExtraArgs, [switch]$RunCTest) {
    $buildDir = Join-Path $cacheRoot ("build\workspace-" + $Name.ToLowerInvariant() + "-" + $Config.ToLowerInvariant())
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null

    $cfgArgs = @('-S', $SourceDir, '-B', $buildDir, "-DCMAKE_BUILD_TYPE=$Config")
    if ($ninjaExe) {
        $cfgArgs += @('-G', 'Ninja', "-DCMAKE_MAKE_PROGRAM=$($ninjaExe -replace '\\','/')")
    }
    if ($ExtraArgs) { $cfgArgs += $ExtraArgs }

    Write-Host "=== Configure $Name ($Config) -> $buildDir ==="
    & $cmakeExe @cfgArgs
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed for $Name" }
    if ($ConfigureOnly) { return }

    Write-Host "=== Build $Name ($Config) ==="
    & $cmakeExe --build $buildDir
    if ($LASTEXITCODE -ne 0) { throw "CMake build failed for $Name" }

    if ($RunCTest -and -not $SkipTests) {
        Write-Host "=== CTest $Name ==="
        & $ctestExe --test-dir $buildDir --output-on-failure
        if ($LASTEXITCODE -ne 0) { throw "CTest failed for $Name" }
    }
}

$targets = if ($Project -eq 'All') {
    @('Server', 'Launcher', 'ModelTool', 'Janus', 'NDI', 'Apotheosis')
} else {
    @($Project)
}

foreach ($t in $targets) {
    switch ($t) {
        'Server' {
            $goExe = if (Test-Path 'D:\KFGJ\Go\bin\go.exe') { 'D:\KFGJ\Go\bin\go.exe' } else { (Get-Command go.exe -ErrorAction Stop).Source }
            Push-Location (Join-Path $repoRoot 'Apotheosis\server')
            try {
                if (-not $SkipTests) {
                    Write-Host '=== Go Test Apotheosis/server ==='
                    & $goExe test ./...
                    if ($LASTEXITCODE -ne 0) { throw 'Go server tests failed' }
                }
                if (-not $ConfigureOnly) {
                    New-Item -ItemType Directory -Force -Path 'dist' | Out-Null
                    Write-Host '=== Go Build Apotheosis/server ==='
                    & $goExe build -trimpath -o 'dist\server.exe' .
                    if ($LASTEXITCODE -ne 0) { throw 'Go server build failed' }
                }
            } finally { Pop-Location }
        }
        'Launcher' {
            if (-not $ConfigureOnly) {
                & (Join-Path $repoRoot 'Apotheosis\client\launcher\build.ps1')
                if ($LASTEXITCODE -ne 0) { throw 'Launcher build failed' }
            }
        }
        'ModelTool' {
            if (-not $ConfigureOnly) {
                & (Join-Path $repoRoot 'Apotheosis\client\modeltool\build.ps1')
                if ($LASTEXITCODE -ne 0) { throw 'ModelTool build failed' }
            }
        }
        'Janus' {
            $argsList = @('-DBUILD_JANUS_TESTS=ON')
            if ($resolvedQt) { $argsList += "-DCMAKE_PREFIX_PATH=$resolvedQt" }
            Invoke-CMakeBuild -Name 'Janus' -SourceDir (Join-Path $repoRoot 'Janus') -ExtraArgs $argsList -RunCTest
        }
        'NDI' {
            if (-not $resolvedQt) { throw '未找到 Qt 6.8.3，请安装到 D:\KFGJ\Qt\6.8.3\msvc2022_64 或通过 -QtPrefix 指定。' }
            $ndiOut = $(if ($OutputDir) { $OutputDir } else { Join-Path $outRoot 'NDI发射端' }) -replace '\\', '/'
            $argsList = @(
                '-DBUILD_NDI_SENDER=ON',
                "-DCMAKE_PREFIX_PATH=$resolvedQt",
                "-DNDI_SENDER_OUTPUT_DIR=$ndiOut"
            )
            if ($msvcRedist) { $argsList += "-DMSVC_REDIST_DIR=$msvcRedist" }
            Invoke-CMakeBuild -Name 'NDI' -SourceDir (Join-Path $repoRoot 'NDI') -ExtraArgs $argsList
        }
        'Apotheosis' {
            if (-not $resolvedQt) { throw '未找到 Qt 6.8.3，请安装到 D:\KFGJ\Qt\6.8.3\msvc2022_64 或通过 -QtPrefix 指定。' }
            if (-not $resolvedCuda) { throw '未找到 CUDA 12.9，请安装到 D:\KFGJ\AI\CUDA\v12.9 或通过 -CudaRoot 指定。' }
            $apothOut = $(if ($OutputDir) { $OutputDir } else { Join-Path $outRoot 'Apotheosis' }) -replace '\\', '/'
            $nvcc = "$resolvedCuda/bin/nvcc.exe"
            $env:CUDA_PATH = ($resolvedCuda -replace '/', '\')
            $env:PATH = (($resolvedCuda -replace '/', '\') + '\bin;' + $env:PATH)
            $argsList = @(
                "-DCMAKE_PREFIX_PATH=$resolvedQt",
                "-DCUDAToolkit_ROOT=$resolvedCuda",
                "-DCMAKE_CUDA_COMPILER=$nvcc",
                "-DAPOTHEOSIS_OUTPUT_DIR=$apothOut"
            )
            if ($resolvedCudnn) { $argsList += "-DCUDNN_ROOT=$resolvedCudnn" }
            if ($msvcRedist) { $argsList += "-DMSVC_REDIST_DIR=$msvcRedist" }
            if ($LocalTest) { $argsList += '-DAPOTH_LOCAL_TEST=ON' }
            $buildName = if ($LocalTest) { 'Apotheosis-Local' } else { 'Apotheosis' }
            Invoke-CMakeBuild -Name $buildName -SourceDir (Join-Path $repoRoot 'Apotheosis') -ExtraArgs $argsList
        }
    }
}
