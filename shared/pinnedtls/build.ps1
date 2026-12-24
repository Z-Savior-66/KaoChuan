# 证书固定已由 shared/pinnedtls/pinned_http.h 通过进程内 Schannel 完成，
# 不再需要生成外部辅助 exe。保留本脚本以兼容历史构建入口调用。
param([string]$OutputDir = '')
$ErrorActionPreference = 'Stop'
if ($OutputDir) {
    New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
}
Write-Host "[pinnedtls] using in-process Schannel header: $(Join-Path $PSScriptRoot 'pinned_http.h')"
