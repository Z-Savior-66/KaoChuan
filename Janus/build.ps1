param([switch]$ConfigureOnly)
& (Join-Path $PSScriptRoot '..\tools\build.ps1') -Project Janus -ConfigureOnly:$ConfigureOnly
