#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$HERE"

bash .toolchain/setup.sh

echo "==================== Emulator ===================="
bash Emulator/build-cross.sh
echo "==================== Module ======================"
bash Module/build-cross.sh

echo "==================== dist ========================"
DIST="$HERE/dist"
rm -rf "$DIST"
mkdir -p "$DIST/module" "$DIST/emulator"
cp Module/build/Module.dll         "$DIST/module/Module.dll"
cp Emulator/build/RobloxPlayerBeta.dll "$DIST/emulator/RobloxPlayerBeta.dll"

echo "dist contents:"
find "$DIST" -type f -printf '  %p (%s bytes)\n'
echo "OK"
