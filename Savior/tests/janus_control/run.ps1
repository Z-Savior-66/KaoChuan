param([string]$BuildDirectory = '')
$ErrorActionPreference='Stop'
$taskRoot=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..'))
if(!$BuildDirectory){$BuildDirectory=Join-Path $taskRoot 'build\janus-control-headless'}
& (Join-Path $taskRoot 'Janus\build.ps1') -ConfigureOnly
$taskPortable=Join-Path $taskRoot 'build\toolchain'
$taskCmake=Join-Path $taskPortable 'python-tools\cmake\data\bin\cmake.exe'
$taskQt=Join-Path $taskPortable 'qt\6.8.3\msvc2022_64'
$env:PATH="$taskQt\bin;$env:PATH"
& $taskCmake -S $PSScriptRoot -B $BuildDirectory -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$taskQt" "-DCMAKE_MAKE_PROGRAM=$taskPortable\python-tools\bin\ninja.exe"
if($LASTEXITCODE){throw 'Janus control regression configure failed'}
& $taskCmake --build $BuildDirectory --target janus_control_regression janus_baud_ui --parallel 4
if($LASTEXITCODE){throw 'Janus control regression build failed'}
& (Join-Path $BuildDirectory 'janus_control_regression.exe')
if($LASTEXITCODE){throw 'Janus control regressions failed'}
& (Join-Path $BuildDirectory 'janus_baud_ui.exe')
if($LASTEXITCODE){throw 'Janus baud UI regressions failed'}
