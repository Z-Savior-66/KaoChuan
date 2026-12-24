param([switch]$SkipGpu, [switch]$SkipBuild, [switch]$WithWgc)
$ErrorActionPreference = 'Stop'
$taskProject = Split-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) -Parent
$taskPortable = Join-Path $taskProject 'build\toolchain'
$taskSetup = Join-Path $taskPortable 'msvc\setup_x64.bat'
$taskVariables = & $env:ComSpec /d /c "`"$taskSetup`" >nul && set"
foreach ($taskLine in $taskVariables) {
    $taskParts = $taskLine.Split('=', 2)
    if ($taskParts.Length -eq 2 -and $taskParts[0] -match '^(PATH|INCLUDE|LIB|VCToolsInstallDir|VCToolsVersion|WindowsSDKVersion|WindowsSdkBinPath|VSCMD_ARG_HOST_ARCH|VSCMD_ARG_TGT_ARCH)$') {
        [Environment]::SetEnvironmentVariable($taskParts[0], $taskParts[1], 'Process')
    }
}
$taskBuild = Join-Path $taskProject 'build\world-model-tests-organized'
$taskTemporary = Join-Path $taskProject 'build\world-model-temp'
New-Item -ItemType Directory -Force -Path $taskTemporary | Out-Null
$env:TEMP = $taskTemporary
$env:TMP = $taskTemporary
$taskCmake = Join-Path $taskPortable 'python-tools\cmake\data\bin\cmake.exe'
if (!$SkipBuild) {
    & $taskCmake -S $PSScriptRoot -B $taskBuild -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TRY_COMPILE_CONFIGURATION=Release "-DCMAKE_MAKE_PROGRAM=$taskPortable\python-tools\bin\ninja.exe"
    if ($LASTEXITCODE) { throw 'Test configuration failed' }
    & $taskCmake --build $taskBuild --parallel 4
    if ($LASTEXITCODE) { throw 'Test build failed' }
}
$env:PATH = (Join-Path $taskProject 'build\Apotheosis') + ';' + $env:PATH
$env:QT_QPA_PLATFORM = 'offscreen'
$env:QT_PLUGIN_PATH = Join-Path $taskPortable 'qt\6.8.3\msvc2022_64\plugins'
& (Join-Path $taskBuild 'world_logic.exe')
if ($LASTEXITCODE) { throw 'World logic tests failed' }
& (Join-Path $taskBuild 'world_ui.exe') (Join-Path $taskProject 'shared\qt') $taskBuild
if ($LASTEXITCODE) { throw 'World/capture UI tests failed' }
& (Join-Path $taskBuild 'capture_regression.exe')
if ($LASTEXITCODE) { throw 'Image writer tests failed' }
if (!$SkipGpu) {
    $taskModel = Join-Path $taskProject 'build\Apotheosis\models\depth\depth_anything_v2_small_dynamic.onnx'
    & python (Join-Path $taskProject 'Apotheosis\tools\download_depth_model.py')
    if ($LASTEXITCODE) { throw 'Model verification failed' }
    & (Join-Path $taskBuild 'depth_probe.exe') $taskModel
    if ($LASTEXITCODE) { throw 'TensorRT depth tests failed' }
}
Write-Host 'World model, UI and automatic capture checks passed.'
if($WithWgc){
    $env:QT_QPA_PLATFORM='windows'
    & (Join-Path $taskBuild 'wgc_probe.exe')
    if($LASTEXITCODE){throw 'WGC actual-window validation failed; inspect the backend status above'}
}
