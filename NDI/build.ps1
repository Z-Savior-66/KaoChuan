param([switch]$SkipPackage, [switch]$ConfigureOnly)
& (Join-Path $PSScriptRoot '..\tools\build.ps1') -Project NDI -SkipPackage:$SkipPackage -ConfigureOnly:$ConfigureOnly
