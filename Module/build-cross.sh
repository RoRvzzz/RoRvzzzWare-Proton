#!/usr/bin/env bash
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$HERE"
source "$HERE/../.toolchain/winsdk.env"

TP="third_party"
OBJ="build/obj"
DLL="build/Module.dll"
JOBS="$(nproc)"
mkdir -p "$OBJ"

python3 "$HERE/fixcase.py"

LUAU_ANALYSIS="build/luau-analysis"
bash "$HERE/fetch-luau.sh" "$HERE/$LUAU_ANALYSIS" || { echo "### could not fetch the Luau Analysis sources"; exit 1; }

ORION_VERSION='"c1f"'

INCLUDES="-I src \
-I $LUAU_ANALYSIS -I $LUAU_ANALYSIS/Analysis/include -I $LUAU_ANALYSIS/Config/include \
-I $TP/luau/Common/include -I $TP/luau/Ast/src -I $TP/luau/VM/include -I $TP/luau/VM/src \
-I $TP/luau/Bytecode/include -I $TP/luau/Compiler/include -I $TP/luau \
-I $TP/cpr/include -I $TP/curl/include -I $TP/zstd/include -I $TP/imgui \
-I $TP/mbedtls/include -I $TP"

DEFS="/DNDEBUG /DYUBXMODULE_EXPORTS /D_WINDOWS /D_USRDLL /DWIN32_LEAN_AND_MEAN \
/D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /DORION_VERSION=$ORION_VERSION \
/DCURL_STATICLIB /DCPR_USE_SYSTEM_CURL"

CXXFLAGS="/std:c++20 /O2 /MD /W0 /WX- /GR /bigobj /wd4244 /wd4267"

module_srcs=$(grep -oE 'ClCompile Include="[^"]+"' Orion.vcxproj | sed 's/ClCompile Include=//;s/"//g' | tr '\\' '/')
srcs=()
for s in $module_srcs; do
    case "$s" in
        *'*'*) for f in $s; do [ -f "$f" ] && srcs+=("$f"); done ;;
        *) [ -f "$s" ] && srcs+=("$s") ;;
    esac
done
echo ">> ${#srcs[@]} translation units"

rm -f "$OBJ/.fail"
compile_one() {
    local src="$1"
    local obj="$OBJ/$(echo "$src" | tr '/.' '__').obj"
    if ! $CLANG_CL $WIN_CLFLAGS $CXXFLAGS $DEFS $INCLUDES $WIN_INCLUDES /c "$src" /Fo"$obj" \
         > "$obj.log" 2>&1; then
        echo "$src" >> "$OBJ/.fail"
        echo "FAIL $src"
    fi
    echo "$obj"
}
export -f compile_one
export CLANG_CL WIN_CLFLAGS CXXFLAGS DEFS INCLUDES WIN_INCLUDES OBJ
printf '%s\n' "${srcs[@]}" | xargs -P "$JOBS" -I{} bash -c 'compile_one "$@"' _ {} > "$OBJ/.objlist"

if [ -f "$OBJ/.fail" ]; then
    echo "### $(wc -l < "$OBJ/.fail") units failed to compile. First diagnostics:"
    while read -r f; do
        o="$OBJ/$(echo "$f" | tr '/.' '__').obj"
        echo "----- $f -----"; grep -E "error:|error C" "$o.log" | head -4
    done < "$OBJ/.fail" | head -60
    exit 1
fi

LIBSHIM="$PWD/build/libshim"
rm -rf "$LIBSHIM"; mkdir -p "$LIBSHIM"
SDK="$HERE/../.toolchain/winsdk"
LIBDIRS=("$SDK/crt/lib/x86_64" "$SDK/sdk/lib/ucrt/x86_64" "$SDK/sdk/lib/um/x86_64" \
         "$TP/curl/lib" "$TP/cpr/lib" "$TP/zstd/lib" "$TP/mbedtls/lib")
python3 - "$LIBSHIM" "$OBJ" "${LIBDIRS[@]}" <<'PY'
import os, re, subprocess, sys
shim, objdir = sys.argv[1], sys.argv[2]
libdirs = sys.argv[3:]
index = {}
for d in libdirs:
    if os.path.isdir(d):
        for f in os.listdir(d):
            if f.lower().endswith(".lib") and not os.path.islink(os.path.join(d, f)):
                index.setdefault(f.lower(), os.path.join(d, f))
            elif f.lower().endswith(".lib"):
                index.setdefault(f.lower(), os.path.realpath(os.path.join(d, f)))
wanted = set()
for root, _dirs, files in os.walk(objdir):
    for f in files:
        if not f.endswith(".obj"):
            continue
        try:
            out = subprocess.run(["llvm-readobj", "--coff-directives", os.path.join(root, f)],
                                 capture_output=True, text=True).stdout
        except OSError:
            continue
        for m in re.findall(r'[Dd][Ee][Ff][Aa][Uu][Ll][Tt][Ll][Ii][Bb]:"?([^"\s]+)', out):
            wanted.add(m if m.lower().endswith(".lib") else m + ".lib")
made = 0
for name in wanted:
    real = index.get(name.lower())
    link = os.path.join(shim, name)
    if real and not os.path.exists(link):
        os.symlink(real, link); made += 1
print(f"libshim: {made} symlinks for {len(wanted)} requested libs")
PY

mapfile -t objs < <(grep '\.obj$' "$OBJ/.objlist")
echo ">> linking $DLL (${#objs[@]} objects)"
LIBS="libcurl_release.lib zstd_static.lib \
mbedtls.lib mbedx509.lib mbedcrypto.lib \
ws2_32.lib wldap32.lib normaliz.lib crypt32.lib winhttp.lib bcrypt.lib \
d3d11.lib dxgi.lib d3dcompiler.lib comdlg32.lib \
kernel32.lib user32.lib gdi32.lib advapi32.lib shell32.lib ole32.lib"

$LLD_LINK /dll /nologo /out:"$DLL" \
    /libpath:"$LIBSHIM" \
    /libpath:"$TP/curl/lib" /libpath:"$TP/cpr/lib" /libpath:"$TP/zstd/lib" /libpath:"$TP/mbedtls/lib" \
    $WIN_LIBS "${objs[@]}" $LIBS \
    /nodefaultlib:libcmt /nodefaultlib:libcmtd /nodefaultlib:libucrt /nodefaultlib:libvcruntime \
    || { echo "### link failed: $DLL not updated"; exit 1; }
echo ">> done: $DLL"
file "$DLL"
