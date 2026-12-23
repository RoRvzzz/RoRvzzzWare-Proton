#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VERSION="0.10.0"
SHA256="d870eb4b2f390878af6da1ccd3cf321d22fcb72720984853b4be732ae597fc88"
NAME="xwin-$VERSION-x86_64-unknown-linux-musl"
URL="https://github.com/Jake-Shadle/xwin/releases/download/$VERSION/$NAME.tar.gz"

[ -f "$HERE/winsdk/sdk/include/um/Windows.h" ] || [ -f "$HERE/winsdk/sdk/include/um/windows.h" ] && exit 0

for tool in clang-cl lld-link llvm-ml64 llvm-rc llvm-readobj curl python3; do
    command -v "$tool" >/dev/null || { echo "Missing build tool: $tool" >&2; exit 1; }
done

WORK="$(mktemp -d "$HERE/.setup.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
curl --fail --silent --show-error --location --proto '=https' --output "$WORK/xwin.tar.gz" "$URL"
echo "$SHA256  $WORK/xwin.tar.gz" | sha256sum --check --quiet
tar -xzf "$WORK/xwin.tar.gz" -C "$WORK" --strip-components=1 "$NAME/xwin"

echo "Downloading the Windows SDK from Microsoft. Continuing accepts its license:"
echo "https://go.microsoft.com/fwlink/?LinkId=2086102"
"$WORK/xwin" --accept-license --arch x86_64 --cache-dir "$WORK/cache" splat --output "$WORK/winsdk"
rm -rf "$HERE/winsdk"
mv "$WORK/winsdk" "$HERE/winsdk"
