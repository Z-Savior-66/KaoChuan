$ErrorActionPreference='Stop'
$taskRoot=Split-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) -Parent
$taskToolchain=Join-Path $taskRoot 'build\toolchain'
$taskSetup=Join-Path $taskToolchain 'msvc\setup_x64.bat'
$taskVariables=& $env:ComSpec /d /c "`"$taskSetup`" >nul && set"
foreach($taskLine in $taskVariables){$taskParts=$taskLine.Split('=',2);if($taskParts.Length -eq 2 -and $taskParts[0] -match '^(PATH|INCLUDE|LIB)$'){[Environment]::SetEnvironmentVariable($taskParts[0],$taskParts[1],'Process')}}
$taskBuild=Join-Path $taskRoot 'build\control-regression-organized'
New-Item -ItemType Directory -Force -Path "$taskBuild\temp"|Out-Null
$env:TEMP="$taskBuild\temp";$env:TMP=$env:TEMP
$taskCmake=Join-Path $taskToolchain 'python-tools\cmake\data\bin\cmake.exe'
& $taskCmake -S $PSScriptRoot -B $taskBuild -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$taskToolchain\qt\6.8.3\msvc2022_64" "-DCMAKE_MAKE_PROGRAM=$taskToolchain\python-tools\bin\ninja.exe"
if($LASTEXITCODE){throw 'Regression configuration failed'}
& $taskCmake --build $taskBuild --parallel 4
if($LASTEXITCODE){throw 'Regression build failed'}
$env:PATH="$taskRoot\build\Apotheosis;"+$env:PATH
$env:QT_QPA_PLATFORM='offscreen';$env:QT_PLUGIN_PATH="$taskToolchain\qt\6.8.3\msvc2022_64\plugins"
& "$taskBuild\control_regression.exe"
if($LASTEXITCODE){throw 'Control regression failed'}
& "$taskBuild\trigger_timing_regression.exe"
if($LASTEXITCODE){throw 'Trigger timing regression failed'}
& "$taskBuild\switch31_regression.exe"
if($LASTEXITCODE){throw 'Weapon switch regression failed'}
& "$taskBuild\auto_save_regression.exe"
if($LASTEXITCODE){throw 'Auto save regression failed'}
& "$taskBuild\win32_capture_regression.exe"
if($LASTEXITCODE){throw 'Win32 capture regression failed'}
& "$taskBuild\macro_ui_regression.exe" $taskRoot "$taskBuild\macro-ui.png"
if($LASTEXITCODE){throw 'Macro UI regression failed'}
& "$taskBuild\crosshair_ui_regression.exe" $taskRoot "$taskBuild\crosshair-ui.png"
if($LASTEXITCODE){throw 'Crosshair UI regression failed'}
