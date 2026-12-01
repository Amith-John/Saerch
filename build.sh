#!/bin/sh
# Cross-compiles Saerch.exe with MinGW-w64 (also works in MSYS2 on Windows).
set -e
cd "$(dirname "$0")"
CXX=${CXX:-x86_64-w64-mingw32-g++-posix}
WINDRES=${WINDRES:-x86_64-w64-mingw32-windres}
mkdir -p build
$WINDRES src/app.rc -O coff -o build/app.res
$CXX -std=c++17 -O2 -s -municode -mwindows -static -DNDEBUG \
  src/main.cpp build/app.res -o build/Saerch.exe \
  -ld2d1 -ldwrite -ldwmapi -lshell32 -lole32 -loleaut32 -luuid -lshlwapi -lpowrprof -lpropsys -ladvapi32 -lgdi32 -luser32 -lshcore -ld3d11 -ldxgi -ldcomp -lwindowscodecs -lwinhttp -lruntimeobject
ls -la build/Saerch.exe
