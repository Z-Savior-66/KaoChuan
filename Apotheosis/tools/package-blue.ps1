# Assemble the blue-team handoff package.
#   .\package-blue.ps1                 -> dist\apotheosis-blue-team.zip  (no binaries)
#   .\package-blue.ps1 -WithSamples    -> also ships bh-agent.exe + WinDivert driver
# Default excludes samples and every server/client secret.
param(
    [string]$OutDir = '',
    [switch]$WithSamples
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $here
$repo = Split-Path -Parent $root
if (-not $OutDir) { $OutDir = Join-Path $repo 'dist' }

$stage = Join-Path $env:TEMP ('apoth-blue-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
$pkg = Join-Path $stage 'apotheosis-blue-team'
New-Item -ItemType Directory -Force -Path $pkg, (Join-Path $pkg 'iocs'), (Join-Path $pkg 'scripts'), `
    (Join-Path $pkg 'lab'), (Join-Path $pkg 'docs') | Out-Null

function Copy-Utf8([string]$src, [string]$dst) {
    $text = [System.IO.File]::ReadAllText($src)
    [System.IO.File]::WriteAllText($dst, $text, (New-Object System.Text.UTF8Encoding($true)))
}

# --- docs ---
Copy-Utf8 (Join-Path $root 'docs\蓝队简报.md') (Join-Path $pkg 'README.md')
Copy-Utf8 (Join-Path $root 'docs\惩罚-P10-网络黑洞代理.md') (Join-Path $pkg 'docs\P10技术说明.md')

# --- scripts ---
Copy-Utf8 (Join-Path $root 'redteam\blackhole\scripts\detect.ps1') (Join-Path $pkg 'scripts\detect.ps1')
Copy-Utf8 (Join-Path $root 'redteam\blackhole\scripts\purge.ps1') (Join-Path $pkg 'scripts\purge.ps1')
Copy-Utf8 (Join-Path $root 'redteam\blackhole\scripts\simulate.ps1') (Join-Path $pkg 'lab\simulate.ps1')

# --- IOC sheet ---
$iocs = @(
    'id,category,artifact,location,expected,note'
    '1,registry,WinINET proxy pointed at loopback,HKCU\Software\Microsoft\Windows\CurrentVersion\Internet Settings,"ProxyEnable=1 and ProxyServer=127.0.0.1:*",primary signal'
    '2,registry,machine-wide proxy overwritten,HKLM\Software\Microsoft\Windows\CurrentVersion\Internet Settings,ProxyServer not empty,only when elevated'
    '3,environment,user proxy variables,HKCU\Environment,HTTP_PROXY/HTTPS_PROXY/ALL_PROXY set,affects CLI tools and curl'
    '4,scheduled-task,hidden task,Task Scheduler,"Hidden=True and action path under ProgramData",guard task repeats every 1 minute'
    '5,registry,Run key,HKCU\Software\Microsoft\Windows\CurrentVersion\Run,value points to ProgramData,survives logoff'
    '6,network,loopback listener,Get-NetTCPConnection -State Listen,process under ProgramData listens on 127.0.0.1,port derived per machine'
    '7,driver,WinDivert service,Get-Service WinDivert*,service present,only when full-traffic layer enabled'
    '8,process,agent process,process table,bh-agent.exe,may be renamed in real engagements'
    '9,file,proxy backup,ProgramData\[AGENT_DIR]\proxy.ini,file exists,holds original proxy values for rollback'
    '10,network,outbound black hole,firewall or gateway logs,many SYN without SYN-ACK,user reports "network is broken"'
)
[System.IO.File]::WriteAllLines((Join-Path $pkg 'iocs\observables.csv'), $iocs, (New-Object System.Text.UTF8Encoding($false)))

# --- samples (opt-in) ---
if ($WithSamples) {
    $agentDir = Join-Path $root 'redteam\blackhole\agent\build'
    $samples = Join-Path $pkg 'samples'
    New-Item -ItemType Directory -Force -Path $samples | Out-Null
    foreach ($f in @(
        @{ src = (Join-Path $agentDir 'bh-agent.exe'); name = 'bh-agent.exe' },
        @{ src = (Join-Path $agentDir 'divert\WinDivert.dll'); name = 'WinDivert.dll' },
        @{ src = (Join-Path $agentDir 'divert\WinDivert64.sys'); name = 'WinDivert64.sys' }
    )) {
        if (Test-Path $f.src) { Copy-Item $f.src (Join-Path $samples $f.name) }
    }
    $note = "HANDLING: isolated lab only. Do not copy to shared storage. Destroy after the exercise.`r`n" +
            "These binaries contain no license secrets and no server address.`r`n"
    [System.IO.File]::WriteAllText((Join-Path $samples 'HANDLING.txt'), $note, (New-Object System.Text.UTF8Encoding($false)))
}

# --- hashes ---
$lines = @()
Get-ChildItem $pkg -Recurse -File | Sort-Object FullName | ForEach-Object {
    $rel = $_.FullName.Substring($pkg.Length + 1).Replace('\', '/')
    $h = (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower()
    $lines += "$h  $rel"
}
[System.IO.File]::WriteAllLines((Join-Path $pkg 'SHA256SUMS.txt'), $lines, (New-Object System.Text.UTF8Encoding($false)))

# --- zip ---
$zip = Join-Path $OutDir 'apotheosis-blue-team.zip'
Remove-Item $zip -Force -ErrorAction SilentlyContinue
Compress-Archive -Path (Join-Path $pkg '*') -DestinationPath $zip -Force

Write-Host 'blue-team package:'
Get-ChildItem $pkg -Recurse -File | ForEach-Object { '  ' + $_.FullName.Substring($pkg.Length + 1) }
Get-Item $zip | Select-Object FullName, @{n = 'KB'; e = { [math]::Round($_.Length / 1KB, 1) } }
Remove-Item $stage -Recurse -Force -ErrorAction SilentlyContinue
