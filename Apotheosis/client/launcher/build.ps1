# 构建启动器（Win32 + GDI+，不依赖 Qt）。
param(
    [switch]$WithVmp,
    [switch]$DebugBuild,
    [string]$OutExe = '',
    [string]$VmpSdk = 'D:\Kaochuan\VMProtectSDK',
    [string]$K1 = '',
    [string]$K3 = '',
    [string]$ResponsePublicKey = '',
    [string]$Pin = '',
    [string]$Server = 'https://43.142.96.150:8443'
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

# 优先使用已初始化的 MSVC 环境，否则通过 vswhere 自动定位本机 BuildTools/VS。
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
    } else {
        $vc = Get-ChildItem (Join-Path $vsPath 'VC\Tools\MSVC') -Directory | Sort-Object Name -Descending | Select-Object -First 1
        $sdk = Join-Path $vsPath 'Windows Kits\10'
        $sdkv = (Get-ChildItem (Join-Path $sdk 'Include') -Directory | Sort-Object Name -Descending | Select-Object -First 1).Name
        $env:PATH = (Join-Path $vc.FullName 'bin\Hostx64\x64') + ';' + (Join-Path $sdk "bin\$sdkv\x64") + ';' + $env:PATH
        $env:INCLUDE = @((Join-Path $vc.FullName 'include'), (Join-Path $sdk "Include\$sdkv\ucrt"), (Join-Path $sdk "Include\$sdkv\um"), (Join-Path $sdk "Include\$sdkv\shared")) -join ';'
        $env:LIB = @((Join-Path $vc.FullName 'lib\x64'), (Join-Path $sdk "Lib\$sdkv\ucrt\x64"), (Join-Path $sdk "Lib\$sdkv\um\x64")) -join ';'
    }
}

$tmpRoot = 'D:\KFGJ\cache\KaoChuan\tmp'
$objDir = 'D:\KFGJ\cache\KaoChuan\build\launcher'
New-Item -ItemType Directory -Force -Path $tmpRoot, $objDir | Out-Null
$env:TMP = $tmpRoot
$env:TEMP = $tmpRoot

$keyHeader = $null
Push-Location $here
try {
    New-Item -ItemType Directory -Force -Path 'build' | Out-Null
    $repoRoot = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $here))
    # 证书固定用系统原生 Schannel 实现在启动器内部完成，
    # 不再需要单独构建/随包投放 ApotheosisPinnedTLS.exe。
    $defs = @('/DWIN32_LEAN_AND_MEAN', '/DUNICODE', '/D_UNICODE', '/D_CRT_SECURE_NO_WARNINGS')
    $inc = @('/I.')
    $libExtra = @()
    if ($Server -notmatch '^https://[a-zA-Z0-9.:-]+$') { throw 'Server must be an HTTPS origin' }
    if ($K1 -or $K3 -or $ResponsePublicKey -or $Server -or $Pin) {
        # 密钥编进二进制：客户端配置文件里不出现明文
        $keyHeader = Join-Path $tmpRoot ('apoth-launcher-key-' + [guid]::NewGuid().ToString('N') + '.h')
        $lines = @()
        $lines += ('#define APOTH_SERVER "' + $Server + '"')
        if ($K1) {
            if ($K1.Contains("`r") -or $K1.Contains("`n")) { throw 'K1 must be a single line' }
            $lines += ('#define APOTH_K1 "' + $K1.Replace('\', '\\').Replace('"', '\"') + '"')
        }
        if ($K3) {
            if ($K3.Contains("`r") -or $K3.Contains("`n")) { throw 'K3 must be a single line' }
            $lines += ('#define APOTH_K3 "' + $K3.Replace('\', '\\').Replace('"', '\"') + '"')
        }
        if ($ResponsePublicKey) {
            if ($ResponsePublicKey -notmatch '^04[0-9a-fA-F]{128}$') { throw 'ResponsePublicKey must be an uncompressed P-256 public key in hex' }
            $lines += ('#define APOTH_RESP_PUB "' + $ResponsePublicKey + '"')
        }
        if ($Pin) {
            if ($Pin -notmatch '^[0-9a-fA-F]{64}$') { throw 'Pin must be sha256 hex' }
            $lines += ('#define APOTH_PIN "' + $Pin + '"')
        }
        [IO.File]::WriteAllText($keyHeader, ($lines -join "`r`n"), [Text.UTF8Encoding]::new($false))
        $inc += ('/FI' + $keyHeader)
    }
    if ($WithVmp) {
        if (-not (Test-Path -LiteralPath $VmpSdk) -and (Test-Path 'D:\KFGJ\VMProtect')) { $VmpSdk = 'D:\KFGJ\VMProtect' }
        $defs += '/DBH_WITH_VMP'
        $inc += "/I$VmpSdk\Include\C"
        $env:LIB += ";$VmpSdk\Lib\Windows"
        $libExtra += 'VMProtectSDK64.lib'
    }
    $resObj = Join-Path $objDir 'launcher.res'
    & rc /nologo /fo $resObj launcher.rc
    if ($LASTEXITCODE -ne 0) { throw 'resource compile failed' }
    $targetExe = if ($OutExe) { $OutExe } else { 'build\ApotheosisLauncher.exe' }
    $targetDir = Split-Path -Parent $targetExe
    if ($targetDir) { New-Item -ItemType Directory -Force -Path $targetDir | Out-Null }
    $optFlags = if ($DebugBuild) { @('/Od', '/Zi', '/MTd', "/Fd:$objDir\launcher.pdb") } else { @('/O2', '/MT') }
    $linkFlags = @('/SUBSYSTEM:WINDOWS', '/MANIFEST:EMBED')
    if ($DebugBuild) {
        $linkFlags += '/DEBUG'
    } else {
        $linkFlags += '/MANIFESTUAC:level=''requireAdministrator'' uiAccess=''false'''
    }
    & cl /nologo /std:c++20 /EHsc /utf-8 /W3 @optFlags @defs @inc launcher.cpp Api.cpp SavedLogin.cpp `
        "/Fo:$objDir\" "/Fe:$targetExe" $resObj /link @linkFlags @libExtra `
        gdiplus.lib dwmapi.lib winhttp.lib bcrypt.lib secur32.lib ws2_32.lib crypt32.lib advapi32.lib user32.lib gdi32.lib shell32.lib ole32.lib
    if ($LASTEXITCODE -ne 0) { throw 'compile failed' }
    Get-Item $targetExe | Select-Object Name, Length, LastWriteTime
} finally {
    if ($keyHeader -and (Test-Path -LiteralPath $keyHeader)) { Remove-Item -LiteralPath $keyHeader -Force }
    Pop-Location
}
