param([string]$OutDir = '', [string]$Server = 'https://43.142.96.150:8443', [string]$Pin = '')
$ErrorActionPreference = 'Stop'
if ($Server -notmatch '^https://[a-zA-Z0-9.:-]+$') { throw 'Server must be an HTTPS origin.' }
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vsPath = if (Test-Path -LiteralPath $vswhere) {
        & $vswhere -products * -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    }
    if (-not $vsPath -and (Test-Path 'D:\Kaochuan\tool\msvc')) { $vsPath = 'D:\Kaochuan\tool\msvc' }
    if (-not $vsPath) { throw '未找到 Visual Studio / MSVC 工具链' }
    $vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
    if (Test-Path -LiteralPath $vcvars) {
        $dump = & cmd.exe /d /c "`"$vcvars`" >nul && set"
        foreach ($line in $dump) {
            if ($line -match '^([^=]+)=(.*)$') {
                [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process')
            }
        }
    }
}

$tmpRoot = 'D:\KFGJ\cache\KaoChuan\tmp'
$objDir = 'D:\KFGJ\cache\KaoChuan\build\modeltool'
New-Item -ItemType Directory -Force -Path $tmpRoot, $objDir | Out-Null
$env:TMP = $tmpRoot
$env:TEMP = $tmpRoot

Push-Location $here
try {
    New-Item -ItemType Directory -Force -Path 'build' | Out-Null
    $repoRoot = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $here))
    & (Join-Path $repoRoot 'shared\pinnedtls\build.ps1') -OutputDir (Join-Path $here 'build')
    if ($Pin -and $Pin -notmatch '^[0-9a-fA-F]{64}$') { throw 'Pin must be sha256 hex' }
    $cfg = '#define APOTH_SERVER "' + $Server + '"' + "`r`n" + '#define APOTH_PIN "' + $Pin + '"'
    $cfgHeader = Join-Path $objDir 'server_config.h'
    [IO.File]::WriteAllText($cfgHeader, $cfg, [Text.UTF8Encoding]::new($false))
    & cl /nologo /std:c++20 /EHsc /O2 /utf-8 /W3 /MT /DWIN32_LEAN_AND_MEAN /DUNICODE /D_UNICODE `
        /D_CRT_SECURE_NO_WARNINGS "/FI$cfgHeader" main.cpp "/Fo:$objDir\" /Fe:build\ApotheosisModelTool.exe `
        /link /SUBSYSTEM:WINDOWS gdiplus.lib dwmapi.lib bcrypt.lib winhttp.lib secur32.lib ws2_32.lib crypt32.lib comdlg32.lib `
        shell32.lib ole32.lib user32.lib gdi32.lib
    if ($LASTEXITCODE -ne 0) { throw 'compile failed' }
    $exe = Join-Path $here 'build\ApotheosisModelTool.exe'
    if ($OutDir) { Copy-Item $exe (Join-Path $OutDir 'ApotheosisModelTool.exe') -Force }
    Get-Item $exe | Select-Object Name, Length
} finally { Pop-Location }
