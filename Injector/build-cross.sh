#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$HERE"
source "$HERE/../.toolchain/winsdk.env"

OBJ="build/obj"
EXE="build/Integ.exe"
mkdir -p "$OBJ"

CXXFLAGS="/std:c++20 /O2 /MT /W3 /WX- /DNDEBUG /D_CONSOLE /D_CRT_SECURE_NO_WARNINGS /Isrc"
LIBS="kernel32.lib user32.lib advapi32.lib"

SRCS=(main process memory shellcode thread_pool inject external)
objs=()
echo ">> compiling injector ($((${#SRCS[@]})) units)"
for name in "${SRCS[@]}"; do
    $CLANG_CL $WIN_CLFLAGS $CXXFLAGS $WIN_INCLUDES /c "src/$name.cpp" /Fo"$OBJ/$name.obj"
    objs+=("$OBJ/$name.obj")
done

echo ">> linking $EXE"
$LLD_LINK /nologo /subsystem:console /out:"$EXE" "${objs[@]}" $WIN_LIBS $LIBS

echo ">> done: $EXE"
file "$EXE"
