param([switch]$SkipPackage, [switch]$ConfigureOnly)
& (Join-Path $PSScriptRoot '..\tools\build.ps1') -Project Savior -SkipPackage:$SkipPackage -ConfigureOnly:$ConfigureOnly
