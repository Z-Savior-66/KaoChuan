$ErrorActionPreference='Stop'
$taskRoot=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..'))
$taskToolchain=Join-Path $taskRoot 'build\toolchain'
$taskSetup=Join-Path $taskToolchain 'msvc\setup_x64.bat'
$taskVariables=& $env:ComSpec /d /c "`"$taskSetup`" >nul && set"
foreach($taskLine in $taskVariables){$taskParts=$taskLine.Split('=',2);if($taskParts.Length -eq 2 -and $taskParts[0] -match '^(PATH|INCLUDE|LIB)$'){[Environment]::SetEnvironmentVariable($taskParts[0],$taskParts[1],'Process')}}
$taskBuild=Join-Path $taskRoot 'build\input-routing'
New-Item -ItemType Directory -Force -Path "$taskBuild\temp"|Out-Null
$env:TEMP="$taskBuild\temp";$env:TMP=$env:TEMP
$taskCmake=Join-Path $taskToolchain 'python-tools\cmake\data\bin\cmake.exe'
& $taskCmake -S $PSScriptRoot -B $taskBuild -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TRY_COMPILE_CONFIGURATION=Release "-DCMAKE_MAKE_PROGRAM=$taskToolchain\python-tools\bin\ninja.exe"
if($LASTEXITCODE){throw 'Input regression configuration failed'}
& $taskCmake --build $taskBuild --parallel 4
if($LASTEXITCODE){throw 'Input regression build failed'}
& "$taskBuild\input_routing.exe"
if($LASTEXITCODE){throw 'Input routing regression failed'}
