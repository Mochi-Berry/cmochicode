#!/usr/bin/env bash
# Build mbjsc (MochiAOT CLI) from the split module set.
set -e
CC="C:/Users/Administrator/AppData/Local/Microsoft/WinGet/Packages/BrechtSanders.WinLibs.MCF.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe/mingw64/bin/gcc.exe"
cd "$(dirname "$0")/.."
mkdir -p build
echo "gcc $(cd ccompiler && ls *.c | wc -l) modules -> build/mbjsc.exe"
"$CC" -std=c99 -O2 -s -I ccompiler -I runtime ccompiler/*.c -o build/mbjsc.exe -lm 2>&1 | grep -iE "error|warning" || true
ls -l build/mbjsc.exe