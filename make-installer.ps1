# Builds Saerch, then the installer (build\installer\Saerch-Setup.exe) and a portable zip
# (build\Saerch.zip). Needs Inno Setup 6:  winget install JRSoftware.InnoSetup
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
& .\build.ps1
$iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe") |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup 6 not found. Run: winget install JRSoftware.InnoSetup' }
& $iscc /Q installer\Saerch.iss
if ($LASTEXITCODE) { throw 'installer build failed' }
Compress-Archive -Force -Path build\Saerch.exe, LICENSE, README.md -DestinationPath build\Saerch.zip
Get-Item build\installer\Saerch-Setup.exe, build\Saerch.zip | Select-Object Name, Length, LastWriteTime
