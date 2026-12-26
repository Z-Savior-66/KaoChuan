# Build the P10 agent (plain Win32, no Qt).
# Uses the portable MSVC toolchain in the workspace.
param(
    [switch]$WithDivert,
    [string]$DivertSdk = '',
    [switch]$WithVmp,
    [string]$VmpSdk = 'D:\Kaochuan\VMProtectSDK'
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

$msvc = 'D:\Kaochuan\tool\msvc'
$vc   = Join-Path $msvc 'VC\Tools\MSVC\14.44.35207'
$sdk  = Join-Path $msvc 'Windows Kits\10'
$sdkv = '10.0.26100.0'

if (-not (Test-Path (Join-Path $vc 'bin\Hostx64\x64\cl.exe'))) {
    throw "portable MSVC not found at $vc"
}
$env:PATH = (Join-Path $vc 'bin\Hostx64\x64') + ';' + $env:PATH
$env:INCLUDE = @(
    (Join-Path $vc 'include'),
    (Join-Path $sdk "Include\$sdkv\ucrt"),
    (Join-Path $sdk "Include\$sdkv\um"),
    (Join-Path $sdk "Include\$sdkv\shared"),
    (Join-Path $sdk "Include\$sdkv\winrt")
) -join ';'
$env:LIB = @(
    (Join-Path $vc 'lib\x64'),
    (Join-Path $sdk "Lib\$sdkv\ucrt\x64"),
    (Join-Path $sdk "Lib\$sdkv\um\x64")
) -join ';'

Push-Location $here
try {
    New-Item -ItemType Directory -Force -Path 'build' | Out-Null
    $sources = @(
        'main.cpp', 'Common.cpp', 'SinkProxy.cpp', 'SystemProxy.cpp',
        'Persist.cpp', 'Watchdog.cpp', 'Divert.cpp', 'Wire.cpp', 'State.cpp'
    )
    $defs = @('/DWIN32_LEAN_AND_MEAN', '/DUNICODE', '/D_UNICODE', '/D_CRT_SECURE_NO_WARNINGS')
    $inc = @('/I.')
    $libExtra = @()
    if ($WithVmp) {
        if (-not (Test-Path (Join-Path $VmpSdk 'Include\C\VMProtectSDK.h'))) {
            throw "VMProtect SDK not found: $VmpSdk"
        }
        $defs += '/DAGENT_WITH_VMP'
        $inc += "/I$VmpSdk\Include\C"
        $env:LIB += ";$VmpSdk\Lib\Windows"
        $libExtra += 'VMProtectSDK64.lib'
    }
    if ($WithDivert) {
        if (-not $DivertSdk) { throw '-DivertSdk <path to WinDivert SDK root>' }
        $defs += '/DBH_WITH_DIVERT'
        $inc += "/I$DivertSdk\include"
        $env:LIB += ";$DivertSdk\x64"
        $libExtra += 'WinDivert.lib'
    }
    # CONSOLE subsystem: --status / --install stdout must be readable by the
    # deploy/purge scripts. Scheduled tasks start non-interactively, so no
    # console window appears.
    $clArgs = @('/nologo', '/std:c++20', '/EHsc', '/O2', '/utf-8', '/W3', '/MT') +
        $defs + $inc + $sources +
        @('/Fo:build\', '/Fe:build\bh-agent.exe', '/link', '/SUBSYSTEM:CONSOLE') +
        $libExtra +
        @('ws2_32.lib', 'bcrypt.lib', 'winhttp.lib', 'wininet.lib', 'advapi32.lib',
          'ole32.lib', 'oleaut32.lib', 'taskschd.lib', 'crypt32.lib', 'shell32.lib')
    & cl $clArgs
    if ($LASTEXITCODE -ne 0) { throw 'compile failed' }
    Get-Item build\bh-agent.exe | Select-Object Name, Length, LastWriteTime
} finally {
    Pop-Location
}
