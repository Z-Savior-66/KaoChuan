$ErrorActionPreference='Stop'
$env:GOPATH='D:\KFGJ\cache\go\gopath'
$env:GOCACHE='D:\KFGJ\cache\go\build'
$env:GOMODCACHE='D:\KFGJ\cache\go\pkg\mod'
$env:TMP='D:\KFGJ\cache\KaoChuan\tmp'
$env:TEMP='D:\KFGJ\cache\KaoChuan\tmp'
$objDir='D:\KFGJ\cache\KaoChuan\build\launcher-tests'
New-Item -ItemType Directory -Force -Path $objDir, $env:TMP | Out-Null

$goExe = if (Test-Path 'D:\KFGJ\Go\bin\go.exe') { 'D:\KFGJ\Go\bin\go.exe' } else { (Get-Command go.exe -ErrorAction Stop).Source }
& .\build.ps1 | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'launcher build failed' }
$fixture = Join-Path $env:TMP ('apoth-fixture-' + [guid]::NewGuid().ToString('N') + '.txt')
try {
    & $goExe run security_fixture.go | Set-Content -Encoding ascii $fixture
    if ($LASTEXITCODE -ne 0) { throw 'fixture generation failed' }
    $testExe = Join-Path $objDir 'security_test.exe'
    $testObj = Join-Path $objDir 'security_test.obj'
    & cl /nologo /std:c++20 /EHsc /O2 /utf-8 /MT /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS security_test.cpp "/Fo:$testObj" "/Fe:$testExe" /link bcrypt.lib winhttp.lib secur32.lib ws2_32.lib crypt32.lib advapi32.lib shell32.lib ole32.lib user32.lib
    if ($LASTEXITCODE -ne 0) { throw 'test build failed' }
    & $testExe $fixture
    if ($LASTEXITCODE -ne 0) { throw 'verifier test failed' }

    $dbgExe = Join-Path $objDir 'debug_telemetry_test.exe'
    $dbgObj = Join-Path $objDir 'debug_telemetry_test.obj'
    & cl /nologo /std:c++20 /EHsc /O2 /utf-8 /MT /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS debug_telemetry_test.cpp "/Fo:$dbgObj" "/Fe:$dbgExe" /link advapi32.lib
    if ($LASTEXITCODE -ne 0) { throw 'debug telemetry test build failed' }
    & $dbgExe
    if ($LASTEXITCODE -ne 0) { throw 'debug telemetry test failed' }
} finally { Remove-Item -LiteralPath $fixture -ErrorAction SilentlyContinue }
