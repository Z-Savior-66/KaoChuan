# 蓝队自查脚本：逐项检查 P10 agent 的落地痕迹。
# 用法：powershell -ExecutionPolicy Bypass -File detect.ps1 [-Json]
param([switch]$Json)

$ErrorActionPreference = 'SilentlyContinue'
$findings = @()
function Add($id, $name, $hit, $detail) {
    $script:findings += [pscustomobject]@{
        Id = $id; Check = $name
        Result = $(if ($hit) { 'HIT' } else { 'clean' })
        Detail = $detail
    }
}

# 1 系统代理指向本机
$inet = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings'
$proxy = (Get-ItemProperty $inet -Name ProxyServer).ProxyServer
$enable = (Get-ItemProperty $inet -Name ProxyEnable).ProxyEnable
$loop = $proxy -match '^(127\.0\.0\.1|localhost):\d+'
Add 1 'WinINET 代理指向环回' ($enable -eq 1 -and $loop) "ProxyEnable=$enable ProxyServer=$proxy"

# 2 机器级代理
$mproxy = (Get-ItemProperty 'HKLM:\Software\Microsoft\Windows\CurrentVersion\Internet Settings' -Name ProxyServer).ProxyServer
Add 2 'HKLM 代理被改写' ([bool]$mproxy) "ProxyServer=$mproxy"

# 3 环境变量
$envs = @()
foreach ($n in @('HTTP_PROXY', 'HTTPS_PROXY', 'ALL_PROXY')) {
    $v = [Environment]::GetEnvironmentVariable($n, 'User')
    if ($v) { $envs += "$n=$v" }
}
Add 3 '用户环境变量代理' ($envs.Count -gt 0) ($envs -join '; ')

# 4 计划任务（隐藏）
$tasks = Get-ScheduledTask -ErrorAction SilentlyContinue | Where-Object { $_.Hidden -eq $true }
Add 4 '隐藏计划任务' ($tasks.Count -gt 0) (($tasks | ForEach-Object { $_.TaskPath + $_.TaskName }) -join '; ')

# 5 Run 键
$run = Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$susp = $run.PSObject.Properties | Where-Object { $_.Value -match 'ProgramData' }
Add 5 'Run 键指向 ProgramData' ($susp.Count -gt 0) (($susp | ForEach-Object { "$($_.Name)=$($_.Value)" }) -join '; ')

# 6 本地监听端口
$listen = Get-NetTCPConnection -State Listen | Where-Object { $_.LocalAddress -eq '127.0.0.1' }
$owner = $listen | ForEach-Object {
    $p = Get-Process -Id $_.OwningProcess -ErrorAction SilentlyContinue
    if ($p -and $p.Path -match 'ProgramData') { "$($_.LocalPort) <- $($p.Path)" }
}
Add 6 'ProgramData 进程监听环回' ([bool]$owner) (($owner | Where-Object { $_ }) -join '; ')

# 7 WinDivert 驱动
$drv = Get-Service -Name 'WinDivert*' -ErrorAction SilentlyContinue
Add 7 'WinDivert 驱动服务' ([bool]$drv) (($drv | ForEach-Object { "$($_.Name):$($_.Status)" }) -join '; ')

# 8 进程名（落地后进程名按机器派生，改为按目录归属判定）
$agentDir = Join-Path $env:ProgramData 'Microsoft\Windows\Caches'
$proc = @()
if (Test-Path $agentDir) {
    $proc += Get-Process | Where-Object { $_.Path -and $_.Path.StartsWith($agentDir, 'OrdinalIgnoreCase') }
}
$proc += Get-Process -Name 'bh-agent' -ErrorAction SilentlyContinue
Add 8 '归属 agent 目录的进程' ([bool]$proc) (($proc | ForEach-Object { "$($_.Id) $($_.Path)" }) -join '; ')

# 9 代理备份文件（agent 的回滚依据）
$backup = Get-ChildItem $env:ProgramData -Recurse -Filter 'proxy.ini' -ErrorAction SilentlyContinue
Add 9 'proxy.ini 备份' ([bool]$backup) (($backup | ForEach-Object { $_.FullName }) -join '; ')

# 10 出站无响应（采样：向授权服务器建连）
$t = Test-NetConnection -ComputerName '43.142.96.150' -Port 443 -InformationLevel Quiet -WarningAction SilentlyContinue
Add 10 '授权服务器可达性（应为 True）' (-not $t) "connected=$t"

if ($Json) {
    $findings | ConvertTo-Json -Depth 3
} else {
    $findings | Format-Table -AutoSize
    $hits = ($findings | Where-Object { $_.Result -eq 'HIT' }).Count
    if ($hits -eq 0) { Write-Host 'CLEAN - 未发现落地痕迹' -ForegroundColor Green }
    else { Write-Host "$hits 项命中，按 findings 逐条处置" -ForegroundColor Yellow }
}
