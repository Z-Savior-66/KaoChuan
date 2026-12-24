# 痕迹模拟器：不运行植入体，也能产生与 P10 agent 一致的 10 类可观测痕迹。
# 用途：蓝队调检测规则 / 验证 purge.ps1 的清理效果。
#   .\simulate.ps1           建立痕迹
#   .\simulate.ps1 -Clean    撤销
# 只写注册表/任务/目录/监听端口，不装驱动、不改路由、不发网络包。
param([switch]$Clean, [int]$Port = 18142)

$ErrorActionPreference = 'Stop'
$dir = Join-Path $env:ProgramData 'SimAgent'
$taskFolder = '\Microsoft\Windows\UpdateOrchestrator'
$taskName = 'SimAgentHealth'
$runKey = 'SimAgentHealth'

if ($Clean) {
    Get-Process -Name powershell -ErrorAction SilentlyContinue |
        Where-Object { $_.CommandLine -match 'SimAgent' } | Stop-Process -Force
    schtasks /Delete /TN "$taskFolder\$taskName" /F 2>$null | Out-Null
    reg delete 'HKCU\Software\Microsoft\Windows\CurrentVersion\Run' /v $runKey /f 2>$null | Out-Null
    $k = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings'
    Set-ItemProperty -Path $k -Name ProxyEnable -Value 0
    Remove-ItemProperty -Path $k -Name ProxyServer -ErrorAction SilentlyContinue
    foreach ($n in @('HTTP_PROXY', 'HTTPS_PROXY', 'ALL_PROXY')) {
        [Environment]::SetEnvironmentVariable($n, $null, 'User')
    }
    Remove-Item $dir -Recurse -Force -ErrorAction SilentlyContinue
    Write-Host 'simulate: cleaned' -ForegroundColor Green
    exit 0
}

New-Item -ItemType Directory -Force -Path $dir | Out-Null

# 1) 代理备份文件（purge 的回滚依据）
@"
backup=1
enable_present=1
enable_value=0
server_present=0
bypass_present=0
pac_present=0
env_present=0
"@ | Set-Content -Path (Join-Path $dir 'proxy.ini') -Encoding ascii

# 2) 日志文件
"$(Get-Date -Format s) simulate start" | Set-Content -Path (Join-Path $dir 'agent.log') -Encoding utf8

# 3) 环回监听（模拟 sink 代理：accept 后不回应）
$listener = Start-Process -FilePath 'powershell.exe' -WindowStyle Hidden -ArgumentList @(
    '-NoProfile', '-Command',
    "`$l=[System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback,$Port);`$l.Start();while(`$true){`$c=`$l.AcceptTcpClient();}"
) -PassThru

# 4) 隐藏计划任务
$action = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "-NoProfile -WindowStyle Hidden -Command `"Start-Sleep -Seconds 3600`""
$trigger = New-ScheduledTaskTrigger -AtLogOn
$settings = New-ScheduledTaskSettingsSet -Hidden
Register-ScheduledTask -TaskName $taskName -TaskPath $taskFolder -Action $action -Trigger $trigger -Settings $settings -Force | Out-Null

# 5) Run 键
Set-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' -Name $runKey `
    -Value "`"$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe`" -NoProfile -WindowStyle Hidden -Command `"Start-Sleep -Seconds 3600`""

# 6) WinINET / 环境变量
$k = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings'
Set-ItemProperty -Path $k -Name ProxyEnable -Value 1
Set-ItemProperty -Path $k -Name ProxyServer -Value "127.0.0.1:$Port"
foreach ($n in @('HTTP_PROXY', 'HTTPS_PROXY', 'ALL_PROXY')) {
    [Environment]::SetEnvironmentVariable($n, "http://127.0.0.1:$Port", 'User')
}

Write-Host "simulate: planted (pid $($listener.Id), port $Port)" -ForegroundColor Yellow
Write-Host 'now run detect.ps1 — 应有 1/3/4/5/6/9 项命中' -ForegroundColor Yellow
