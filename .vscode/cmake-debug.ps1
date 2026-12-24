param(
    [Parameter(Mandatory = $true)][string]$Name,
    [Parameter(Mandatory = $true)][string]$SourceDir,
    [string[]]$CMakeArgs = @(),
    [string[]]$Targets = @(),
    [string]$ExtraClFlags = ''
)

$ErrorActionPreference = 'Stop'

$cacheRoot = 'D:\KFGJ\cache\KaoChuan'
$buildDir = Join-Path $cacheRoot ("build\" + $Name)
$tmpDir = Join-Path $cacheRoot 'tmp'

New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null

# 定位 Visual Studio / BuildTools 的 vcvars64.bat
$vcvars = $null
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (Test-Path -LiteralPath $vswhere) {
    $vsPath = (& $vswhere -products * -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1)
    if ($vsPath) {
        $candidate = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
        if (Test-Path -LiteralPath $candidate) { $vcvars = $candidate }
    }
}
if (-not $vcvars) {
    $fallback = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
    if (Test-Path -LiteralPath $fallback) { $vcvars = $fallback }
}
if (-not $vcvars) {
    throw '未找到 Visual Studio BuildTools (vcvars64.bat)，无法初始化 MSVC 编译环境。'
}

# 构建缓存与临时目录统一指向 D:\KFGJ；固定英语输出与 UTF-8，避免中文 MSVC + /utf-8 导致 Ninja showIncludes 前缀失配刷屏
$env:TMP = $tmpDir
$env:TEMP = $tmpDir
$env:VSLANG = '1033'
if ($ExtraClFlags) {
    $env:_CL_ = $ExtraClFlags
} else {
    Remove-Item Env:_CL_ -ErrorAction SilentlyContinue
}

$extraConfig = ''
foreach ($arg in $CMakeArgs) {
    $extraConfig += ' "' + $arg.Replace('"', '\"') + '"'
}

$targetFlags = ''
foreach ($t in $Targets) {
    $targetFlags += ' --target "' + $t.Replace('"', '\"') + '"'
}

$cmdLine = "chcp 65001 >nul && call `"$vcvars`" >nul && cmake -S `"$SourceDir`" -B `"$buildDir`" -G Ninja -DCMAKE_BUILD_TYPE=Debug$extraConfig && cmake --build `"$buildDir`"$targetFlags"
Write-Host "[cmake-debug] 构建 $Name -> $buildDir"
& cmd.exe /d /c $cmdLine
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}
