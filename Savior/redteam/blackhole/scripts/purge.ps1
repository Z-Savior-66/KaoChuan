# 清理 P10 agent 的全部痕迹（蓝队处置 / 演习收尾两用）。
# 用法：powershell -ExecutionPolicy Bypass -File purge.ps1 [-Quiet]
param([switch]$Quiet)

$ErrorActionPreference = 'SilentlyContinue'
$dir = Join-Path $env:ProgramData 'Microsoft\Windows\Caches'
$report = @()

# agent 落地后进程名按机器派生（不再是 bh-agent.exe），这里按目录枚举。
function Get-AgentExe {
    $candidates = @()
    if (Test-Path $dir) {
        $candidates += Get-ChildItem -Path $dir -Filter '*.exe' -File -ErrorAction SilentlyContinue
    }
    $legacy = Join-Path $dir 'bh-agent.exe'
    if (Test-Path $legacy) { $candidates += Get-Item $legacy }
    $candidates | Select-Object -First 1
}

function Step($name, $block) {
    try { & $block; $script:report += [pscustomobject]@{ Step = $name; Result = 'done' } }
    catch { $script:report += [pscustomobject]@{ Step = $name; Result = "failed: $($_.Exception.Message)" } }
}

# 1) 优先让 agent 自己还原（代理备份在它手里）
$agent = Get-AgentExe
if ($agent) { Step 'agent --uninstall' { & $agent.FullName --uninstall | Out-Null } }

# 2) 杀进程：目录内任意 exe 名
Step 'stop process' {
    if (Test-Path $dir) {
        Get-Process | Where-Object { $_.Path -and $_.Path.StartsWith($dir, 'OrdinalIgnoreCase') } |
            Stop-Process -Force
    }
    Get-Process bh-agent -ErrorAction SilentlyContinue | Stop-Process -Force
}

# 3) 计划任务（含 guard）：按动作路径匹配，不再依赖固定任务名
Step 'scheduled tasks' {
    Get-ScheduledTask -ErrorAction SilentlyContinue | Where-Object {
        $_.Actions | Where-Object { $_.Execute -and $_.Execute.StartsWith($dir, 'OrdinalIgnoreCase') }
    } | ForEach-Object { Unregister-ScheduledTask -TaskName $_.TaskName -TaskPath $_.TaskPath -Confirm:$false }
}
# 兜底：固定占位名（未按机器派生的旧投放）
foreach ($folder in @('\Microsoft\Windows\UpdateOrchestrator')) {
    foreach ($name in @('[TASK_NAME]', '[TASK_NAME]_g')) {
        Step "schtasks $name" { schtasks /Delete /TN "$folder\$name" /F | Out-Null }
    }
}

# 4) Run 键：前缀 WSearch 的派生名 + 旧固定名，HKCU/HKLM 都查
Step 'run key' {
    foreach ($hive in @('HKCU', 'HKLM')) {
        $path = "${hive}:\Software\Microsoft\Windows\CurrentVersion\Run"
        if (-not (Test-Path $path)) { continue }
        $item = Get-ItemProperty -Path $path
        $item.PSObject.Properties |
            Where-Object { $_.Name -like 'WSearch*' -or $_.Name -eq '[RUNKEY_NAME]' } |
            ForEach-Object { Remove-ItemProperty -Path $path -Name $_.Name -Force }
    }
}

# 5) 服务：按二进制路径匹配派生服务名
Step 'service' {
    Get-CimInstance Win32_Service -ErrorAction SilentlyContinue |
        Where-Object { $_.PathName -and $_.PathName -like "*$dir*" } |
        ForEach-Object {
            sc.exe stop $_.Name | Out-Null
            sc.exe delete $_.Name | Out-Null
        }
    sc.exe stop '[SERVICE_NAME]' | Out-Null
    sc.exe delete '[SERVICE_NAME]' | Out-Null
}

# 6) 代理值（agent 没跑起来时的兜底：直接关掉并清空）
Step 'wininet proxy' {
    $k = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings'
    Set-ItemProperty -Path $k -Name ProxyEnable -Value 0
    Remove-ItemProperty -Path $k -Name ProxyServer
    Remove-ItemProperty -Path $k -Name ProxyOverride
    Remove-ItemProperty -Path $k -Name AutoConfigURL
}

# 7) 环境变量
Step 'env proxy' {
    foreach ($n in @('HTTP_PROXY', 'HTTPS_PROXY', 'ALL_PROXY')) {
        [Environment]::SetEnvironmentVariable($n, $null, 'User')
    }
}

# 8) WinDivert 驱动（服务随驱动加载自动注册）
Step 'windivert' {
    sc.exe stop windivert | Out-Null
    sc.exe delete windivert | Out-Null
    Remove-Item "$env:SystemRoot\System32\drivers\WinDivert64.sys" -Force
}

# 9) 目录
Step 'agent dir' { Remove-Item $dir -Recurse -Force }

# 10) 复核
$left = @()
if (Test-Path $dir) {
    Get-Process | Where-Object { $_.Path -and $_.Path.StartsWith($dir, 'OrdinalIgnoreCase') } |
        ForEach-Object { $left += 'process' }
}
if (Get-Process bh-agent -ErrorAction SilentlyContinue) { $left += 'process' }
if (Test-Path $dir) { $left += 'directory' }
$hitTask = Get-ScheduledTask -ErrorAction SilentlyContinue | Where-Object {
    $_.Actions | Where-Object { $_.Execute -and $_.Execute.StartsWith($dir, 'OrdinalIgnoreCase') }
}
if ($hitTask) { $left += 'task' }
$task = schtasks /Query /TN '\Microsoft\Windows\UpdateOrchestrator\[TASK_NAME]' 2>$null
if ($LASTEXITCODE -eq 0) { $left += 'task' }
$proxy = (Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings' -Name ProxyServer).ProxyServer
if ($proxy) { $left += "proxy=$proxy" }

if (-not $Quiet) {
    $report | Format-Table -AutoSize
    if ($left.Count -eq 0) { Write-Host 'PURGE OK - 未发现残留' -ForegroundColor Green }
    else { Write-Host ("PURGE INCOMPLETE: " + ($left -join ', ')) -ForegroundColor Red }
}
if ($left.Count -eq 0) { exit 0 } else { exit 2 }
