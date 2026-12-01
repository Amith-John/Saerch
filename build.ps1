# Builds build\Saerch.exe on Windows with MinGW-w64 (WinLibs, MSYS2 or any g++ on PATH).
# Install the compiler once with:  winget install BrechtSanders.WinLibs.POSIX.UCRT
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

$gxx = (Get-Command g++ -ErrorAction SilentlyContinue).Source
if (-not $gxx) {
    $pkg = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages" -Directory -Filter 'BrechtSanders.WinLibs*' -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($pkg) { $gxx = (Get-ChildItem $pkg.FullName -Recurse -Filter g++.exe | Select-Object -First 1).FullName }
}
if (-not $gxx) { throw 'g++ not found. Run: winget install BrechtSanders.WinLibs.POSIX.UCRT' }
$bin = Split-Path $gxx
# GCC's linker breaks on spaces in its own install path (e.g. a user name with a space); use the 8.3 short path.
if ($bin -match ' ') { $bin = (New-Object -ComObject Scripting.FileSystemObject).GetFolder($bin).ShortPath }
$gxx = "$bin\g++.exe"
$env:PATH = "$bin;$env:PATH"

New-Item -ItemType Directory -Force build | Out-Null
$ErrorActionPreference = 'Continue'  # compiler warnings go to stderr
& "$bin\windres.exe" src/app.rc -O coff -o build/app.res
if ($LASTEXITCODE) { throw 'windres failed' }
# GCC links a default-manifest.o by absolute path, which breaks when that path has a space.
# app.rc embeds our own manifest, so drop the default one with a custom specs file.
$specs = (& $gxx -dumpspecs) -join "`n" -replace 'default-manifest\.o%s', '' -replace 'default-manifest\.o', ''
[IO.File]::WriteAllText("$PSScriptRoot\build\gcc.specs", $specs)
& $gxx '-specs=build/gcc.specs' -std=c++17 -O2 -s -municode -mwindows -static -DNDEBUG `
    src/main.cpp build/app.res -o build/Saerch.exe `
    -ld2d1 -ldwrite -ldwmapi -lshell32 -lole32 -loleaut32 -luuid -lshlwapi -lpowrprof -lpropsys -ladvapi32 -lgdi32 -luser32 -lshcore -ld3d11 -ldxgi -ldcomp -lwindowscodecs -lwinhttp -lruntimeobject
if ($LASTEXITCODE) { throw 'compile failed' }
Get-Item build/Saerch.exe | Select-Object Name, Length, LastWriteTime
