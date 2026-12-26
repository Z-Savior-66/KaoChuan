# 构建单文件授权服务端。优先用工作区便携 Go（D:\Kaochuan\tool\go），否则退回 PATH。
param([switch]$SkipTest)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$go = 'D:\Kaochuan\tool\go\bin\go.exe'
if (-not (Test-Path $go)) { $go = 'go' }
$env:GOPATH = 'D:\Kaochuan\tool\gopath'
$env:GOCACHE = 'D:\Kaochuan\tool\gocache'

Push-Location $here
try {
    if (-not $SkipTest) {
        & $go test ./...
        if ($LASTEXITCODE -ne 0) { throw 'tests failed' }
    }
    New-Item -ItemType Directory -Force -Path (Join-Path $here 'dist') | Out-Null
    & $go build -trimpath -ldflags '-s -w' -o (Join-Path $here 'dist\server.exe') .
    if ($LASTEXITCODE -ne 0) { throw 'build failed' }
    Get-Item (Join-Path $here 'dist\server.exe') | Select-Object Name, Length, LastWriteTime
} finally {
    Pop-Location
}
