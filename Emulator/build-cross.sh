#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$HERE"
source "$HERE/../.toolchain/winsdk.env"

OBJ="build/obj"
DLL="build/RobloxPlayerBeta.dll"
mkdir -p "$OBJ"

CXXFLAGS="/std:c++20 /O2 /MT /W3 /WX- /Oy- /D_CRT_SECURE_NO_WARNINGS /Iinclude"
LIBS="kernel32.lib user32.lib advapi32.lib bcrypt.lib iphlpapi.lib ws2_32.lib"

CPP_SRCS=(zstd config detlog emu_control hooks hwid image init probes profile services state util violation dllmain)

echo ">> compiling C++ ($((${#CPP_SRCS[@]})) units)"
objs=()
for name in "${CPP_SRCS[@]}"; do
    obj="$OBJ/$name.obj"
    $CLANG_CL $WIN_CLFLAGS $CXXFLAGS $WIN_INCLUDES /c "src/$name.cpp" /Fo"$obj"
    objs+=("$obj")
done

echo ">> assembling probe_asm.asm"
$LLVM_ML -nologo -c -Fo "$OBJ/probe_asm.obj" src/probe_asm.asm
objs+=("$OBJ/probe_asm.obj")

echo ">> compiling resources"
$LLVM_RC $WIN_RCFLAGS /fo "$OBJ/resources.res" res/resources.rc
objs+=("$OBJ/resources.res")

echo ">> linking $DLL"
$LLD_LINK /dll /nologo /out:"$DLL" "${objs[@]}" $WIN_LIBS $LIBS

echo ">> done: $DLL"
file "$DLL"
