# Build and package: license server (win/linux) + client launcher.
#   .\package-auth.ps1 -K1 <app_secret_k1> [-SkipClient]
# ASCII-only on purpose: avoids codepage issues on Windows PowerShell 5.1.
param(
    [string]$OutDir = '',
    [string]$K1 = '',
    [string]$ResponsePublicKey = '',
    [string]$Pin = '',
    [string]$Server = 'https://43.142.96.150:8443',
    [switch]$SkipClient
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)   # Apotheosis\
$repo = Split-Path -Parent $root
if (-not $OutDir) { $OutDir = Join-Path $repo 'dist' }
if (-not $SkipClient -and ((-not $K1) -or $ResponsePublicKey -notmatch '^04[0-9a-fA-F]{128}$')) { throw 'Client build requires -K1 and -ResponsePublicKey from the server config.' }

$go   = 'D:\Kaochuan\tool\go\bin\go.exe'
$msvc = 'D:\Kaochuan\tool\msvc'

if (-not (Test-Path $go)) { throw "go not found: $go" }

$stage    = Join-Path $env:TEMP ('apoth-pkg-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
$srvStage = Join-Path $stage 'server'
$linStage = Join-Path $stage 'server-linux'
$cliStage = Join-Path $stage 'client'
New-Item -ItemType Directory -Force -Path $srvStage, $linStage, $cliStage, $OutDir | Out-Null

function Write-Utf8NoBom([string]$path, [string]$text) {
    [System.IO.File]::WriteAllText($path, $text, (New-Object System.Text.UTF8Encoding($false)))
}

# ---------------------------------------------------------------- server ----
Write-Host '[1/4] build server (windows + linux)'
$env:GOPATH = 'D:\Kaochuan\tool\gopath'
$env:GOCACHE = 'D:\Kaochuan\tool\gocache'
Push-Location (Join-Path $root 'server')
try {
    & $go test ./... | Out-Host
    if ($LASTEXITCODE -ne 0) { throw 'server tests failed' }
    & $go build -trimpath -ldflags '-s -w' -o (Join-Path $srvStage 'server.exe') .
    if ($LASTEXITCODE -ne 0) { throw 'server build failed' }
    $env:GOOS = 'linux'; $env:GOARCH = 'amd64'
    & $go build -trimpath -ldflags '-s -w' -o (Join-Path $linStage 'server') .
    Remove-Item Env:GOOS, Env:GOARCH
    if ($LASTEXITCODE -ne 0) { throw 'server linux build failed' }
} finally {
    Pop-Location
}
foreach ($doc in @('server\README.md', 'server\上线说明-HTTPS.md', 'docs\部署手册.md', 'docs\授权与卡密系统方案.md', 'docs\惩罚-P10-网络黑洞代理.md')) {
    $p = Join-Path $root $doc
    if (Test-Path $p) { Copy-Item $p $srvStage }
}
foreach ($md in (Get-ChildItem $srvStage -Filter *.md)) { Copy-Item $md.FullName $linStage }

# ---------------------------------------------------------------- client ----
if (-not $SkipClient) {
    Write-Host '[2/4] build launcher'
    if (-not (Test-Path (Join-Path $msvc 'VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\cl.exe'))) { throw 'MSVC not found' }
    Push-Location (Join-Path $root 'client\launcher')
    try {
        & .\build.ps1 -K1 $K1 -ResponsePublicKey $ResponsePublicKey -Server $Server -Pin $Pin | Out-Null
        Copy-Item 'build\ApotheosisLauncher.exe' $cliStage
        Copy-Item 'build\ApotheosisPinnedTLS.exe' $cliStage
        Copy-Item 'README.md' $cliStage
    } finally {
        Pop-Location
    }
    Write-Utf8NoBom (Join-Path $cliStage 'launcher.ini') "build=launcher-1.0`r`n"
    Write-Utf8NoBom (Join-Path $cliStage 'license.ini') ""
    if (-not $K1) {
        Write-Warning 'no -K1: launcher has no embedded app_secret_k1 and cannot log in. Rebuild with the server config value.'
    }
    New-Item -ItemType Directory -Force -Path (Join-Path $cliStage 'versions') | Out-Null
    Write-Utf8NoBom (Join-Path $cliStage 'versions\README.txt') "Main program is downloaded here: versions\<version>\Apotheosis.exe`r`n"
}

# ---------------------------------------------------------------- zip -------
Write-Host '[3/4] pack'
$winZip = Join-Path $OutDir 'apotheosis-server-win.zip'
$linZip = Join-Path $OutDir 'apotheosis-server-linux.zip'
$cliZip = Join-Path $OutDir 'apotheosis-client.zip'
Remove-Item $winZip, $linZip, $cliZip -Force -ErrorAction SilentlyContinue

Remove-Item (Join-Path $srvStage 'server') -Force -ErrorAction SilentlyContinue
Compress-Archive -Path (Join-Path $linStage '*') -DestinationPath $linZip -Force
Compress-Archive -Path (Join-Path $srvStage '*') -DestinationPath $winZip -Force
if (-not $SkipClient) { Compress-Archive -Path (Join-Path $cliStage '*') -DestinationPath $cliZip -Force }

Write-Host '[4/4] done'
Get-ChildItem $OutDir -Filter '*.zip' | Select-Object Name, @{n = 'MB'; e = { [math]::Round($_.Length / 1MB, 2) } }
Remove-Item $stage -Recurse -Force -ErrorAction SilentlyContinue
