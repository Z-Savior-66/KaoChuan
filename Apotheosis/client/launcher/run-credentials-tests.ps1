$ErrorActionPreference='Stop'
$env:TMP='D:\KFGJ\cache\KaoChuan\tmp'
$env:TEMP='D:\KFGJ\cache\KaoChuan\tmp'
$objDir='D:\KFGJ\cache\KaoChuan\build\launcher-tests'
New-Item -ItemType Directory -Force -Path $objDir, $env:TMP | Out-Null
& .\build.ps1 | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'launcher build failed' }
$exe = Join-Path $objDir 'credentials_test.exe'
& cl /nologo /std:c++20 /EHsc /O2 /utf-8 /MT credentials_test.cpp SavedLogin.cpp "/Fo:$objDir\" "/Fe:$exe" /link advapi32.lib
if ($LASTEXITCODE -ne 0) { throw 'test build failed' }
& $exe
if ($LASTEXITCODE -ne 0) { throw 'credentials test failed' }
