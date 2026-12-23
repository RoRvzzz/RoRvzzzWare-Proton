#!/usr/bin/env bash
set -euo pipefail

VERSION="0.748"
SHA256="810b13d1480a7a2efa66fe356d7e551d2ba3548823a69a4df5a6597f2beb35e5"
URL="https://github.com/luau-lang/luau/archive/refs/tags/$VERSION.tar.gz"
TYPES_COMMIT="a45442ae19fadbd1e64dd2de6ab1d3cdfbecf9df"
TYPES_SHA256="9d96801d46f3b8e92c93e1eb99d73d5998560cd9854375de9d71ee9d17cfd347"
TYPES_URL="https://raw.githubusercontent.com/JohnnyMorganz/luau-lsp/$TYPES_COMMIT/scripts/globalTypes.RobloxScriptSecurity.d.luau"

OUT="${1:?usage: fetch-luau.sh <output directory>}"
STAMP="$OUT/.fetched-$(sha256sum "${BASH_SOURCE[0]}" | cut -d" " -f1)"
[ -f "$STAMP" ] && exit 0

mkdir -p "$OUT"
WORK="$(mktemp -d "$OUT/.fetch.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

curl --fail --silent --show-error --location --proto '=https' --output "$WORK/luau.tar.gz" "$URL"
echo "$SHA256  $WORK/luau.tar.gz" | sha256sum --check --quiet
tar -xzf "$WORK/luau.tar.gz" -C "$WORK" --strip-components=1 \
    "luau-$VERSION/Analysis" "luau-$VERSION/Config" "luau-$VERSION/LICENSE.txt"

curl --fail --silent --show-error --location --proto '=https' --output "$WORK/roblox.d.luau" "$TYPES_URL"
echo "$TYPES_SHA256  $WORK/roblox.d.luau" | sha256sum --check --quiet
python3 -I - "$WORK/roblox.d.luau" "$WORK/roblox_types.inc" <<'PY'
import json, sys

prefix = "--#METADATA#"
lines = open(sys.argv[1], encoding="utf-8").read().splitlines()
assert lines[0].startswith(prefix)
services = json.loads(lines[0][len(prefix):])["SERVICES"]
chunks, size = [[]], 0
for line in lines[1:]:
    assert ')LUAU"' not in line and len(line) < 8000
    if size + len(line) + 1 > 12000:
        chunks.append([])
        size = 0
    chunks[-1].append(line)
    size += len(line) + 1
out = ["inline constexpr std::string_view kRobloxTypes[] = {"]
out += ['R"LUAU(' + "\n".join(chunk) + '\n)LUAU",' for chunk in chunks]
out += ["};", "inline constexpr std::string_view kRobloxServices[] = {"]
out += [f'"{name}",' for name in services]
out += ["};", ""]
open(sys.argv[2], "w", encoding="utf-8", newline="\n").write("\n".join(out))
PY

rm "$WORK/Config/src/LuauConfig.cpp"
sed -i 's/lua_setthreaddata(L, this);/lua_setthreaddata(L, reinterpret_cast<RobloxExtraSpace*>(this));/' \
    "$WORK/Analysis/src/TypeFunctionRuntime.cpp"
grep -q 'reinterpret_cast<RobloxExtraSpace\*>(this)' "$WORK/Analysis/src/TypeFunctionRuntime.cpp"

rm -rf "$OUT/Analysis" "$OUT/Config" "$OUT/LICENSE.txt" "$OUT/roblox_types.inc"
rm -f "$OUT"/.fetched-*
mv "$WORK/Analysis" "$WORK/Config" "$WORK/LICENSE.txt" "$WORK/roblox_types.inc" "$OUT/"
touch "$STAMP"
