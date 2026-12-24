param(
    [ValidateRange(3,60)][int]$Seconds=25,
    [ValidateRange(0,60)][int]$DelaySeconds=0,
    [switch]$AllowIdle,
    [string]$Destination=''
)
$ErrorActionPreference='Stop'
$senderProcesses=@(Get-CimInstance Win32_Process -Filter "Name='ndi_sender.exe'")
$gameProcesses=@(Get-CimInstance Win32_Process -Filter "Name='DeltaForceClient-Win64-Shipping.exe'")
if(!$AllowIdle -and ($senderProcesses.Count -ne 1 -or $gameProcesses.Count -ne 1)) {
    throw 'Run one NDI sender and the game first. No programs were started or stopped.'
}
$recordingStatus=(& wpr -status 2>&1 | Out-String)
if($recordingStatus -notmatch 'not recording|未.*录制|未.*记录|没有.*记录') {
    throw ('Another WPR recording may be active; preserve it. Status: '+$recordingStatus)
}
if(!$Destination) {
    $captureRoot=if($senderProcesses.Count -eq 1) {Split-Path -Parent $senderProcesses[0].ExecutablePath} else {Split-Path -Parent $PSScriptRoot}
    $Destination=Join-Path $captureRoot ('root-traces\'+(Get-Date -Format 'yyyyMMdd-HHmmss'))
}
$null=New-Item -ItemType Directory -Path $Destination -Force
$Destination=(Resolve-Path -LiteralPath $Destination).Path
$metadata=[ordered]@{
    sender=$senderProcesses | Select-Object Name,ProcessId,ExecutablePath
    game=$gameProcesses | Select-Object Name,ProcessId,ExecutablePath
    capture_processes=@(Get-CimInstance Win32_Process | Where-Object {$_.Name -match 'ndi_sender|DeltaForce|FNSender|obs64|ToDesk|NVIDIA.*Overlay'} | Select-Object Name,ProcessId)
    seconds=$Seconds
    started_local=(Get-Date).ToString('o')
    stage_logs=@()
}
if($senderProcesses.Count -eq 1) {
    $senderDirectory=Split-Path -Parent $senderProcesses[0].ExecutablePath
    $sessions=@(Get-ChildItem -LiteralPath (Join-Path $senderDirectory 'logs') -Directory | Sort-Object Name -Descending)
    foreach($session in $sessions) {
        $configPath=Join-Path $session.FullName 'session.json'
        if(!(Test-Path -LiteralPath $configPath)) {continue}
        $config=Get-Content -LiteralPath $configPath -Raw -Encoding UTF8 | ConvertFrom-Json
        if($config.pid -eq $senderProcesses[0].ProcessId) {$metadata.stage_logs+= $session.FullName; break}
    }
}
$metadata | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $Destination 'manifest.json') -Encoding UTF8
if($DelaySeconds) {Start-Sleep -Seconds $DelaySeconds}
$profile=Join-Path $PSScriptRoot 'ndi-root-trace.wprp'
$etl=Join-Path $Destination 'root.etl'
$startLog=Join-Path $Destination 'wpr-start.txt'
$stopLog=Join-Path $Destination 'wpr-stop.txt'
$ownsRecording=$false
try {
    & wpr -start ($profile+'!NdiRoot') -filemode *> $startLog
    if($LASTEXITCODE) {throw ('WPR start failed: '+(Get-Content -LiteralPath $startLog -Raw))}
    $ownsRecording=$true
    Write-Output ('Recording '+$Seconds+' seconds: '+$Destination)
    Start-Sleep -Seconds $Seconds
} finally {
    if($ownsRecording) {
        & wpr -stop $etl *> $stopLog
        if($LASTEXITCODE) {throw ('WPR stop failed; preserve this recording. '+(Get-Content -LiteralPath $stopLog -Raw))}
        $ownsRecording=$false
    }
}
Write-Output ('Saved ETL and sender log references: '+$Destination)
