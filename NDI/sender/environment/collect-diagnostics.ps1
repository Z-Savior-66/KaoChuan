param([string]$Root=(Split-Path $PSScriptRoot -Parent),[switch]$AllSessions)
$ErrorActionPreference='Stop'
try {
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $Root=[IO.Path]::GetFullPath($Root)
    $sessions=@(Get-ChildItem -LiteralPath (Join-Path $Root 'logs') -Directory | Where-Object {
        Test-Path -LiteralPath (Join-Path $_.FullName 'session.json')
    })
    if(!$sessions.Count) { throw 'No diagnostic sessions found. Start sending and finish a test first.' }
    if(!$AllSessions) { $sessions=@($sessions | Sort-Object Name -Descending | Select-Object -First 1) }
    $destination=Join-Path $Root ('NDI-diagnostics-'+(Get-Date -Format 'yyyyMMdd-HHmmss')+'.zip')
    $archive=[IO.Compression.ZipFile]::Open($destination,[IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach($session in $sessions) {
            foreach($file in Get-ChildItem -LiteralPath $session.FullName -File) {
                if($file.Name -notin @('session.json','events.jsonl','system.jsonl','performance.log','summary.json','analysis.json','live.json')) { continue }
                $entry='logs/'+$session.Name+'/'+$file.Name
                $null=[IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive,$file.FullName,$entry,[IO.Compression.CompressionLevel]::Optimal)
            }
        }
        $manifest=$archive.CreateEntry('package.txt')
        $writer=[IO.StreamWriter]::new($manifest.Open(),[Text.UTF8Encoding]::new($false))
        try {
            $writer.WriteLine('NDI-FIX-20261014-4; sender-only diagnostic; no screen images or encryption keys.')
            foreach($name in @('ndi_sender.exe','Processing.NDI.Lib.x64.dll')) {
                $path=Join-Path $Root $name
                if(Test-Path -LiteralPath $path) { $writer.WriteLine($name+' SHA256 '+(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash) }
            }
            $writer.WriteLine('Sessions: '+$sessions.Count)
            $writer.WriteLine('Default collects the newest session; -AllSessions includes prior sessions. Original logs are preserved.')
            foreach($session in $sessions) {
                if(!(Test-Path -LiteralPath (Join-Path $session.FullName 'summary.json'))) {
                    $writer.WriteLine('WARNING: incomplete or active session '+$session.Name)
                }
            }
        } finally { $writer.Dispose() }
    } finally { $archive.Dispose() }
    Write-Host ('Saved: '+$destination)
    Write-Host 'Send this ZIP to Codex. Existing logs were preserved.'
} catch { Write-Host ('ERROR: '+$_.Exception.Message); exit 1 }
