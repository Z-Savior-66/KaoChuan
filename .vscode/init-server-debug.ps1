param(
    [string]$ServerDir = (Join-Path (Split-Path -Parent $PSScriptRoot) 'Apotheosis\server'),
    [string]$DebugRoot = 'D:\KFGJ\cache\KaoChuan\server-debug',
    [string]$Listen = '127.0.0.1:18443'
)

$ErrorActionPreference = 'Stop'

$goExe = 'D:\KFGJ\Go\bin\go.exe'
if (-not (Test-Path -LiteralPath $goExe)) {
    $goExe = 'go'
}

$tmpDir = 'D:\KFGJ\cache\KaoChuan\tmp'
New-Item -ItemType Directory -Force -Path $DebugRoot | Out-Null
New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null

$env:GOPATH = 'D:\KFGJ\cache\go\gopath'
$env:GOCACHE = 'D:\KFGJ\cache\go\build'
$env:GOMODCACHE = 'D:\KFGJ\cache\go\pkg\mod'
$env:TMP = $tmpDir
$env:TEMP = $tmpDir

$configPath = Join-Path $DebugRoot 'config.json'
$dataDir = Join-Path $DebugRoot 'data'

if (Test-Path -LiteralPath $configPath) {
    Write-Host "[server-debug] 已存在本地调试配置: $configPath"
    exit 0
}

Write-Host "[server-debug] 首次初始化本地调试配置: $configPath"
Push-Location $ServerDir
try {
    & $goExe run . -init -config $configPath
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }

    # 将监听地址、数据目录和公网主机名改到本地调试目录，避免污染源码或冲突端口
    $cfg = Get-Content -LiteralPath $configPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $cfg.listen = $Listen
    $cfg.public_host = $Listen
    $cfg.data_dir = $dataDir
    $json = $cfg | ConvertTo-Json -Depth 10
    [System.IO.File]::WriteAllText($configPath, $json + "`n", [System.Text.UTF8Encoding]::new($false))
    Write-Host "[server-debug] 调试配置已就绪，HTTPS 监听 $Listen，数据目录 $dataDir"
    Write-Host "[server-debug] 后台地址: https://$Listen/admin（管理员初始口令见上方输出，忘记可用 -reset-admin 重置）"
} finally {
    Pop-Location
}
