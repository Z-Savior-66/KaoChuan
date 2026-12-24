# Assemble the customer-facing folder: launcher + configs + full runtime under versions\<ver>\.
#   .\package-customer.ps1 -Version 2.0.4 -Server http://43.142.96.150:8080 -DryRun
#   .\package-customer.ps1 -Version 2.0.4 -Server http://43.142.96.150:8080 -Slim
# -Slim drops TensorRT builder resources (~1.9 GB) that inference-only clients never touch.
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [Parameter(Mandatory = $true)][string]$Server,
    [string]$Runtime = '',
    [string]$OutRoot = '',
    [switch]$Slim,
    [switch]$DryRun,
    [string]$K1 = '',
    [string]$ResponsePublicKey = '',
    [string]$Pin = '',
    [switch]$NoZip
)

$ErrorActionPreference = 'Stop'
if ($Server -notmatch '^https://') { throw 'Customer server URL must use HTTPS.' }
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $here
$repo = Split-Path -Parent $root

if (-not $Runtime) { $Runtime = Join-Path $repo 'build\Apotheosis' }
if (-not $OutRoot) { $OutRoot = Join-Path $repo 'dist' }
$clientSrc = Join-Path $root 'client\launcher\build\ApotheosisLauncher.exe'
$clientIni = Join-Path $root 'client\launcher\build\launcher.ini'

if (-not (Test-Path $clientSrc)) { throw "launcher not built: $clientSrc (run client\launcher\build.ps1)" }
if (-not (Test-Path $Runtime)) { throw "runtime folder missing: $Runtime" }
if (-not $K1 -or $ResponsePublicKey -notmatch '^04[0-9a-fA-F]{128}$') { throw 'Provide -K1 and -ResponsePublicKey to verify both executables.' }
if ($Pin -and $Pin -notmatch '^[0-9a-fA-F]{64}$') { throw 'Pin must be a SHA-256 hex fingerprint.' }
$runtimeExe = Join-Path $Runtime 'Apotheosis.exe'
foreach ($exe in @($clientSrc, $runtimeExe)) {
    if (-not (Test-Path -LiteralPath $exe)) { throw "missing executable: $exe" }
    $binaryText = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($exe))
    if (-not $binaryText.Contains($K1) -or -not $binaryText.Contains($ResponsePublicKey) -or -not $binaryText.Contains($Server)) { throw "Executable lacks expected authorization configuration: $exe" }
    if ($Pin -and $binaryText.IndexOf($Pin, [StringComparison]::OrdinalIgnoreCase) -lt 0) { throw "Executable lacks expected certificate pin: $exe" }
}
# 发版前强制校验：交付的两个 exe 必须是被 VMProtect 处理过的（各自带有专用 VM 段名）。
# 未打包的原始构建会出现 "装上就能被静态逆出授权闸门" 的问题，这里直接拦下。
function Assert-VmpProtected([string]$path, [string]$section) {
    $text = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($path))
    if ($text.IndexOf($section, [StringComparison]::Ordinal) -lt 0) {
        throw "Executable is not VMProtect-protected (missing $section section): $path"
    }
}
Assert-VmpProtected $clientSrc '.apthvm'
Assert-VmpProtected $runtimeExe '.apth'

$target = Join-Path $OutRoot 'ApotheosisClient'
$appDir = Join-Path $target 'app'

# Slim filter: builder resources are only used when building a .engine, not when running one.
$exclude = @('*.pdb', '*.log', '*.ilk', '*.exp', '*.lib', 'ApotheosisTransport.exe', 'tls.exe', 'Apotheosis_vmp.exe', '*.unpacked.exe', '使用说明.txt', 'readme*.txt')
$slimExclude = @('nvinfer_builder_resource_*.dll', 'nvrtc*', 'nvcc*')

$plan = Get-ChildItem $Runtime -Recurse -File | Where-Object {
    $name = $_.Name
    $skip = $false
    foreach ($p in $exclude) { if ($name -like $p) { $skip = $true } }
    if ($Slim) { foreach ($p in $slimExclude) { if ($name -like $p) { $skip = $true } } }
    -not $skip
}
$totalMB = [math]::Round((($plan | Measure-Object Length -Sum).Sum) / 1MB, 1)

Write-Host ("version      : " + $Version)
Write-Host ("server       : " + $Server)
Write-Host ("source       : " + $Runtime)
Write-Host ("target       : " + $target)
Write-Host ("files        : " + $plan.Count)
Write-Host ("payload      : " + $totalMB + " MB" + $(if ($Slim) { "  (slim)" } else { "" }))

if ($DryRun) {
    $plan | Sort-Object Length -Descending | Select-Object -First 6 Name, @{n = 'MB'; e = { [math]::Round($_.Length / 1MB, 1) } } | Format-Table -AutoSize
    Write-Host 'dry run: nothing written'
    exit 0
}

# 目标正在被运行中的启动器占用时先放掉
Get-Process ApotheosisLauncher, Apotheosis -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 400
if (Test-Path $target) { Remove-Item $target -Recurse -Force }
New-Item -ItemType Directory -Force -Path $appDir | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $target 'versions') | Out-Null

# launcher + configs at the client root
Copy-Item $clientSrc $target
# -K1 只是兜底：正常情况下密钥已经编进 exe，ini 里不该有 secret
$secretLine = ''
$iniServer = "server=$Server`r`n" + $secretLine + "insecure=0`r`nbuild=launcher-1.0`r`n"
[System.IO.File]::WriteAllText((Join-Path $target 'launcher.ini'), $iniServer, (New-Object System.Text.UTF8Encoding($false)))
$iniGate = "server=$Server`r`n" + $secretLine + "insecure=0`r`noffline_grace=1800`r`n"
[System.IO.File]::WriteAllText((Join-Path $target 'license.ini'), $iniGate, (New-Object System.Text.UTF8Encoding($false)))

# runtime (exe included: first launch works even before any download)
foreach ($f in $plan) {
    $rel = $f.FullName.Substring($Runtime.Length + 1)
    $dst = Join-Path $appDir $rel
    $dir = Split-Path $dst -Parent
    if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    Copy-Item $f.FullName $dst -Force
}

# Pin the packaged build so the launcher runs it directly instead of pulling the
# server's (possibly older) build over it on the first click. Must equal the
# version string used when uploading this build to the server.
[System.IO.File]::WriteAllText((Join-Path $appDir 'version.txt'), $Version, (New-Object System.Text.UTF8Encoding($false)))


if (-not $NoZip) {
    $zip = Join-Path $OutRoot 'ApotheosisClient.zip'
    Remove-Item $zip -Force -ErrorAction SilentlyContinue
    Write-Host 'compressing (large payload, this takes a while)...'
    Compress-Archive -Path (Join-Path $target '*') -DestinationPath $zip -CompressionLevel Optimal
    Get-Item $zip | Select-Object FullName, @{n = 'MB'; e = { [math]::Round($_.Length / 1MB, 1) } }
}

Get-ChildItem $target | Select-Object Name, @{n = 'Type'; e = { if ($_.PSIsContainer) { 'dir' } else { 'file' } } }
Write-Host ("done: " + $target)
