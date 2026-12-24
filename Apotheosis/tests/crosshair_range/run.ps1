param([switch]$Audit,[switch]$Optimized,[string]$Report='range.csv')
$ErrorActionPreference='Stop'
$taskRoot=Split-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) -Parent
$taskToolchain=Join-Path $taskRoot 'build\toolchain'
$taskSetup=Join-Path $taskToolchain 'msvc\setup_x64.bat'
$taskVariables=& $env:ComSpec /d /c "`"$taskSetup`" >nul && set"
foreach($taskLine in $taskVariables){$taskParts=$taskLine.Split('=',2);if($taskParts.Length -eq 2 -and $taskParts[0] -match '^(PATH|INCLUDE|LIB|VCToolsInstallDir|VCToolsVersion|WindowsSDKVersion|WindowsSdkBinPath|VSCMD_ARG_HOST_ARCH|VSCMD_ARG_TGT_ARCH)$'){[Environment]::SetEnvironmentVariable($taskParts[0],$taskParts[1],'Process')}}
$taskBuild=Join-Path $taskRoot 'build\crosshair-range-tests'
New-Item -ItemType Directory -Force -Path "$taskBuild\temp"|Out-Null
$env:TEMP="$taskBuild\temp";$env:TMP=$env:TEMP
$taskCmake=Join-Path $taskToolchain 'python-tools\cmake\data\bin\cmake.exe'
& $taskCmake -S $PSScriptRoot -B $taskBuild -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CUDA_ARCHITECTURES=86 "-DCMAKE_CUDA_COMPILER=$taskToolchain\cuda\bin\nvcc.exe" "-DCMAKE_MAKE_PROGRAM=$taskToolchain\python-tools\bin\ninja.exe"
if($LASTEXITCODE){throw 'Crosshair range configuration failed'}
& $taskCmake --build $taskBuild --parallel 4
if($LASTEXITCODE){throw 'Crosshair range build failed'}
$env:PATH="$taskRoot\build\Apotheosis;"+$env:PATH
& "$taskBuild\crosshair_range.exe" $(if($Audit){'--audit'}elseif($Optimized){'--optimized'}else{'--strict'}) (Join-Path $taskBuild $Report)
if($LASTEXITCODE){throw 'Crosshair range validation failed'}
& "$taskBuild\crosshair_runtime_tests.exe"
if($LASTEXITCODE){throw 'Crosshair runtime validation failed'}
& "$taskBuild\crosshair_gpu_tests.exe"
if($LASTEXITCODE){throw 'Original crosshair GPU validation failed'}
