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
$probeExe = Join-Path $objDir 'pin_probe.exe'
$probeObj = Join-Path $objDir 'pin_probe.obj'
& cl /nologo /std:c++20 /EHsc /O2 /utf-8 /MT /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS pin_probe.cpp "/Fo:$probeObj" "/Fe:$probeExe" /link bcrypt.lib winhttp.lib secur32.lib ws2_32.lib advapi32.lib shell32.lib ole32.lib user32.lib crypt32.lib
if ($LASTEXITCODE -ne 0) { throw 'probe build failed' }
$taskOldProbe=$env:APOTH_PIN_PROBE
$env:APOTH_PIN_PROBE=$probeExe
Push-Location (Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))) 'shared\pinnedtls')
try {
    & $goExe test -v -count=1 ./...
    if ($LASTEXITCODE -ne 0) { throw 'pin integration test failed' }
} finally { $env:APOTH_PIN_PROBE=$taskOldProbe; Pop-Location }
