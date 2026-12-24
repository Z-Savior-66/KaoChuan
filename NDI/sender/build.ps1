param([switch]$SkipPackage, [switch]$ConfigureOnly)
& (Join-Path $PSScriptRoot '..\build.ps1') -SkipPackage:$SkipPackage -ConfigureOnly:$ConfigureOnly
