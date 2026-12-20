#!/bin/sh
# Builds the listening test: build.sh <llvm-mingw bin folder> <out.exe>
cd "$(dirname "$0")" || exit 1
"$1/x86_64-w64-mingw32-windres.exe" -O coff compare.rc "$2.res" &&
"$1/x86_64-w64-mingw32-clang++.exe" -O2 -std=c++20 -static -municode -mwindows -Wall -Wno-unused-function compare.cpp "$2.res" -o "$2" -s -lgdiplus -lgdi32 -luser32 -lwinmm -lole32 &&
rm -f "$2.res"
