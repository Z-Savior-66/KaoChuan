param()
$ErrorActionPreference = 'Stop'
$taskRoot = Split-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) -Parent
$taskToolchain = Join-Path $taskRoot 'build\toolchain'
$taskSetup = Join-Path $taskToolchain 'msvc\setup_x64.bat'
$taskVariables = & $env:ComSpec /d /c "`"$taskSetup`" >nul && set"
if ($LASTEXITCODE) { throw 'Compiler environment setup failed' }
foreach ($taskLine in $taskVariables) {
    $taskParts = $taskLine.Split('=', 2)
    if ($taskParts.Length -eq 2 -and $taskParts[0] -match '^(PATH|INCLUDE|LIB|VCToolsInstallDir|VCToolsVersion|WindowsSDKVersion|WindowsSdkBinPath|VSCMD_ARG_HOST_ARCH|VSCMD_ARG_TGT_ARCH)$') {
        [Environment]::SetEnvironmentVariable($taskParts[0], $taskParts[1], 'Process')
    }
}
$taskBuild = Join-Path $taskRoot 'build\controller-dynamics'
$taskTemporary = Join-Path $taskBuild 'temp'
New-Item -ItemType Directory -Force -Path $taskTemporary | Out-Null
$env:TEMP = $taskTemporary
$env:TMP = $taskTemporary
$taskCmake = Join-Path $taskToolchain 'python-tools\cmake\data\bin\cmake.exe'
& $taskCmake -S $PSScriptRoot -B $taskBuild -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TRY_COMPILE_CONFIGURATION=Release "-DCMAKE_MAKE_PROGRAM=$taskToolchain\python-tools\bin\ninja.exe"
if ($LASTEXITCODE) { throw 'Controller test configuration failed' }
& $taskCmake --build $taskBuild --parallel 4
if ($LASTEXITCODE) { throw 'Controller test build failed' }
& (Join-Path (Split-Path $taskCmake -Parent) 'ctest.exe') --test-dir $taskBuild --output-on-failure -V
if ($LASTEXITCODE) { throw 'Controller dynamics regression failed' }
