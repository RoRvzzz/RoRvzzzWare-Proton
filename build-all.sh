#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$HERE"

bash .toolchain/setup.sh

echo "==================== Emulator ===================="
bash Emulator/build-cross.sh
echo "==================== Injector ===================="
bash Injector/build-cross.sh
echo "==================== Module ======================"
bash Module/build-cross.sh

echo "==================== dist ========================"
DIST="$HERE/dist"
rm -rf "$DIST"
mkdir -p "$DIST/injector" "$DIST/emulator"
cp Injector/build/Integ.exe        "$DIST/injector/Integ.exe"
cp Module/build/Module.dll         "$DIST/injector/Module.dll"
cp Emulator/build/RobloxPlayerBeta.dll "$DIST/emulator/RobloxPlayerBeta.dll"

echo "dist contents:"
find "$DIST" -type f -printf '  %p (%s bytes)\n'
echo "OK"
