param([switch]$SkipPackage, [switch]$ConfigureOnly)
& (Join-Path $PSScriptRoot '..\tools\build.ps1') -Project Apotheosis -SkipPackage:$SkipPackage -ConfigureOnly:$ConfigureOnly
