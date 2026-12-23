#!/usr/bin/env bash
set -euo pipefail
umask 077

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
DATA_DIR="${ROBLOX_DATA_DIR:-${XDG_DATA_HOME:-$HOME/.local/share}/roblox-wayland}"
PREFIX="$DATA_DIR/prefix"
RUNTIME="$DATA_DIR/wine-11.23"
SERIES="$REPO_DIR/patches/wine"
WINE_VER="11.23"
WINE_URL="https://dl.winehq.org/wine/source/11.x/wine-${WINE_VER}.tar.xz"
WINE_SHA256="b3eeee8837383b3eefb65e5b95851a2568d1dc54702cb100207dd0082b1a227f"

REBUILD=0
SKIP_WINE_BUILD=0
for arg in "$@"; do
    case "$arg" in
        --rebuild) REBUILD=1 ;;
        --skip-wine-build) SKIP_WINE_BUILD=1 ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 1
            ;;
    esac
done

mkdir -p "$DATA_DIR"

export WINEPREFIX="$PREFIX"
export WINEDEBUG="-all"
unset DISPLAY

if [[ ! -f "$PREFIX/user.reg" ]]; then
    wineboot --init
    wineserver -w
fi

wine reg add 'HKCU\Software\Wine\X11 Driver' /v EmulateModeset /t REG_SZ /d Y /f >/dev/null
wine reg add 'HKCU\Software\Wine\X11 Driver' /v GrabFullscreen /t REG_SZ /d N /f >/dev/null
wine reg add 'HKCU\Software\Wine\AppDefaults\msedgewebview2.exe' /v Version /t REG_SZ /d win8 /f >/dev/null
wine reg add 'HKCU\Software\Wine\Fonts\Replacements' /v Arial /t REG_SZ /d Sans /f >/dev/null
wineserver -w

install_dxvk() {
    local sys32="$PREFIX/drive_c/windows/system32"
    local candidate
    for candidate in \
        "${DXVK_DIR:-}" \
        "/usr/share/dxvk/x64" \
        "/usr/lib/dxvk/x64" \
        "/usr/share/wine/dxvk/x64" \
        "/usr/lib64/dxvk/x64"; do
        if [[ -n "$candidate" && -f "$candidate/d3d11.dll" && -f "$candidate/dxgi.dll" ]]; then
            cp -f "$candidate/d3d11.dll" "$candidate/dxgi.dll" "$sys32/"
            return 0
        fi
    done
    if command -v setup_dxvk >/dev/null 2>&1; then
        setup_dxvk install --symlink
        return 0
    fi
    if command -v winetricks >/dev/null 2>&1; then
        winetricks -q dxvk
        return 0
    fi
    echo "DXVK not found. Install dxvk or set DXVK_DIR to the directory containing x64 d3d11.dll and dxgi.dll." >&2
    return 1
}

install_dxvk

build_wayland_driver() (
    if [[ "$SKIP_WINE_BUILD" == "1" ]]; then
        return 0
    fi
    if [[ "$(wine --version 2>/dev/null || true)" != "wine-${WINE_VER}" ]]; then
        echo "System Wine is not wine-${WINE_VER}; skipping isolated winewayland.so build." >&2
        return 0
    fi
    exec 9>"$DATA_DIR/.wine-build.lock"
    flock -x 9
    local stamp jobs tmpdir
    stamp=$(cd "$SERIES" && shopt -s nullglob && sha256sum series ./*.patch | sha256sum)
    stamp="$WINE_SHA256 $stamp"
    if [[ "$REBUILD" == "0" && -x "$RUNTIME/bin/wine" && -f "$RUNTIME/lib/wine/x86_64-unix/winewayland.so" &&
          -f "$RUNTIME/.patch-series" && "$(<"$RUNTIME/.patch-series")" == "$stamp" ]]; then
        return 0
    fi

    jobs=$(python3 "$SCRIPT_DIR/build_support.py" jobs)
    tmpdir=$(mktemp -d "$DATA_DIR/.wine-build.XXXXXXXX")
    local next="$tmpdir/runtime"
    trap '
        if [[ -d "$tmpdir/previous" && ! -e "$RUNTIME" ]]; then
            mv -T "$tmpdir/previous" "$RUNTIME" || exit 1
        fi
        rm -rf "$tmpdir"
    ' EXIT
    curl -fsSL "$WINE_URL" -o "$tmpdir/wine.tar.xz"
    echo "${WINE_SHA256}  $tmpdir/wine.tar.xz" | sha256sum -c -
    mkdir -p "$tmpdir/source" "$tmpdir/build"
    tar -xf "$tmpdir/wine.tar.xz" --strip-components=1 -C "$tmpdir/source"
    python3 "$SCRIPT_DIR/build_support.py" apply "$SERIES" "$tmpdir/source" "Wine $WINE_VER ($WINE_SHA256)"
    (
        cd "$tmpdir/build"
        ../source/configure --enable-archs=i386,x86_64 --disable-tests --without-x --with-wayland
        make -j"$jobs" dlls/winewayland.drv/winewayland.so
    )

    local wine_bin
    wine_bin="$(command -v wine)"
    local sys_prefix
    sys_prefix="$(cd "$(dirname "$wine_bin")/.." && pwd)"

    mkdir -p "$next/bin" "$next/lib/wine" "$next/share"
    cp -a "$sys_prefix/bin/wine" "$sys_prefix/bin/wineserver" "$next/bin/"
    if [[ -e "$sys_prefix/bin/wine64" ]]; then
        cp -a "$sys_prefix/bin/wine64" "$next/bin/"
    fi
    cp -a "$sys_prefix/lib/wine/x86_64-unix" "$next/lib/wine/x86_64-unix"
    for item in "$sys_prefix/lib/wine/"*; do
        local name
        name="$(basename "$item")"
        if [[ "$name" == "x86_64-unix" ]]; then
            continue
        fi
        ln -s "$item" "$next/lib/wine/$name"
    done
    ln -s "$sys_prefix/share/wine" "$next/share/wine"

    install -m755 "$tmpdir/build/dlls/winewayland.drv/winewayland.so" "$next/lib/wine/x86_64-unix/"
    printf '%s\n' "$stamp" > "$next/.patch-series"
    if [[ -e "$RUNTIME" ]]; then mv -T "$RUNTIME" "$tmpdir/previous"; fi
    mv -T "$next" "$RUNTIME"
)

build_wayland_driver

echo "Setup complete in $DATA_DIR"
