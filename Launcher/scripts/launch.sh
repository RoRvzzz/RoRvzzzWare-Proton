#!/usr/bin/env bash
set -euo pipefail
umask 077

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
DATA_DIR="${ROBLOX_DATA_DIR:-${XDG_DATA_HOME:-$HOME/.local/share}/roblox-wayland}"
export WINEPREFIX="$DATA_DIR/prefix"
export WINEDEBUG="${WINEDEBUG:--all}"
export DXVK_LOG_LEVEL="${DXVK_LOG_LEVEL:-none}"
export WINEDLLOVERRIDES="d3d11,dxgi=n;winebus.sys="

: "${WAYLAND_DISPLAY:?Start from a Wayland session}"
unset DISPLAY

if [[ ! -f "$WINEPREFIX/user.reg" ]]; then
    echo "Prefix not initialized at $WINEPREFIX. Run scripts/setup.sh first." >&2
    exit 1
fi

RUNTIME="$DATA_DIR/wine-11.23"
LOADER="wine"
if [[ "${ROBLOX_STOCK_WINE:-0}" != "1" ]]; then
    if [[ -x "$RUNTIME/bin/wine" && -x "$RUNTIME/bin/wineserver" &&
          "$(wine --version 2>/dev/null || true)" == "wine-11.23" ]]; then
        export WINELOADER="$RUNTIME/bin/wine"
        export WINESERVER="$RUNTIME/bin/wineserver"
        LOADER="$WINELOADER"
    else
        echo "Patched Wine 11.23 runtime unavailable or version mismatch; using system Wine." >&2
    fi
fi

find_client_dir() {
    if [[ -n "${ROBLOX_CLIENT_DIR:-}" && -f "$ROBLOX_CLIENT_DIR/RobloxPlayerBeta.exe" ]]; then
        printf '%s\n' "$ROBLOX_CLIENT_DIR"
        return 0
    fi
    local dir
    for base in \
        "$HOME/RobloxClient" \
        "$WINEPREFIX/drive_c/users/$USER/AppData/Local/Roblox/Versions"; do
        if [[ -d "$base" ]]; then
            while IFS= read -r dir; do
                if [[ -f "$dir/RobloxPlayerBeta.exe" ]]; then
                    printf '%s\n' "$dir"
                    return 0
                fi
            done < <(ls -dt "$base"/version-* 2>/dev/null || true)
        fi
    done
    return 1
}

CLIENT_DIR="$(find_client_dir || true)"
if [[ -z "$CLIENT_DIR" ]]; then
    echo "RobloxPlayerBeta.exe not found. Set ROBLOX_CLIENT_DIR to your version directory." >&2
    exit 1
fi

if [[ -f "$CLIENT_DIR/dxvk.conf" ]]; then
    export DXVK_CONFIG_FILE="${DXVK_CONFIG_FILE:-$CLIENT_DIR/dxvk.conf}"
elif [[ -f "$REPO_DIR/dxvk.conf" ]]; then
    export DXVK_CONFIG_FILE="${DXVK_CONFIG_FILE:-$REPO_DIR/dxvk.conf}"
fi

SETTINGS_XML="$WINEPREFIX/drive_c/users/$USER/AppData/Local/Roblox/GlobalBasicSettings_13.xml"
WINDOWED="${ROBLOX_WINDOWED:-0}"
python3 - "$SETTINGS_XML" "$WINDOWED" <<'PY'
import json, re, subprocess, sys
import xml.etree.ElementTree as ET
from pathlib import Path


def detect_monitor():
    try:
        monitors = json.loads(subprocess.check_output(["hyprctl", "-j", "monitors"], timeout=2))
        m = next((x for x in monitors if x.get("focused")), monitors[0])
        w, h = int(m["width"]), int(m["height"])
        if int(m.get("transform", 0)) % 2:
            w, h = h, w
        return int(m["x"]), int(m["y"]), w, h
    except Exception:
        pass
    try:
        outputs = json.loads(subprocess.check_output(["swaymsg", "-t", "get_outputs"], timeout=2))
        m = next((x for x in outputs if x.get("focused")), outputs[0])
        r = m["rect"]
        return int(r["x"]), int(r["y"]), int(r["width"]), int(r["height"])
    except Exception:
        pass
    try:
        outputs = json.loads(subprocess.check_output(["wlr-randr", "--json"], timeout=2))
        m = next((x for x in outputs if x.get("enabled")), outputs[0])
        mode = next((md for md in m["modes"] if md.get("current")), m["modes"][0])
        pos = m.get("position", {})
        return int(pos.get("x", 0)), int(pos.get("y", 0)), int(mode["width"]), int(mode["height"])
    except Exception:
        pass
    return 0, 0, 1920, 1080


path = Path(sys.argv[1])
windowed = sys.argv[2] == "1"
x, y, w, h = detect_monitor()
if not (0 < w <= 16384 and 0 < h <= 16384):
    x, y, w, h = 0, 0, 1920, 1080

if windowed:
    fs_val = "false"
    px, py = x + w // 8, y + h // 8
    sw, sh = w * 3 // 4, h * 3 // 4
else:
    fs_val = "true"
    px, py = x, y
    sw, sh = w, h

if not path.exists():
    root = ET.Element("roblox", version="4")
    item = ET.SubElement(root, "Item", {"class": "UserGameSettings"})
    props = ET.SubElement(item, "Properties")
    ET.SubElement(props, "bool", name="Fullscreen").text = fs_val
    ET.SubElement(props, "bool", name="StartMaximized").text = "false"
    for name, a, b in (("StartScreenPosition", px, py), ("StartScreenSize", sw, sh)):
        vec = ET.SubElement(props, "Vector2", name=name)
        ET.SubElement(vec, "X").text = str(a)
        ET.SubElement(vec, "Y").text = str(b)
    path.parent.mkdir(parents=True, exist_ok=True)
    ET.indent(root)
    path.write_bytes(ET.tostring(root, encoding="utf-8"))
else:
    text = path.read_text(encoding="utf-8", errors="replace")
    updated = re.sub(r'<bool name="Fullscreen">.*?</bool>', f'<bool name="Fullscreen">{fs_val}</bool>', text)
    updated = re.sub(r'<bool name="StartMaximized">.*?</bool>', '<bool name="StartMaximized">false</bool>', updated)
    updated = re.sub(
        r'<Vector2 name="StartScreenPosition">\s*<X>.*?</X>\s*<Y>.*?</Y>\s*</Vector2>',
        f'<Vector2 name="StartScreenPosition">\n\t\t\t\t<X>{px}</X>\n\t\t\t\t<Y>{py}</Y>\n\t\t\t</Vector2>',
        updated,
    )
    updated = re.sub(
        r'<Vector2 name="StartScreenSize">\s*<X>.*?</X>\s*<Y>.*?</Y>\s*</Vector2>',
        f'<Vector2 name="StartScreenSize">\n\t\t\t\t<X>{sw}</X>\n\t\t\t\t<Y>{sh}</Y>\n\t\t\t</Vector2>',
        updated,
    )
    if updated != text:
        path.write_text(updated, encoding="utf-8")
PY

cd "$CLIENT_DIR"
if (( $# == 0 )); then
    set -- --app
fi
exec "$LOADER" "$CLIENT_DIR/RobloxPlayerBeta.exe" "$@"
