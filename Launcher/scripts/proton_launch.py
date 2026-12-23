#!/usr/bin/env python3

import argparse
from dataclasses import dataclass
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

DEFAULT_PROTON_NAMES = (
    "experimental-wayland-proton",
)
WEBVIEW2_GUID = "{f3017226-fe2a-4295-8bdf-00c3a9a7e4c5}"
DISPLAY_RE = re.compile(r"^:\+?\d+$")
PROTOCOL_REG_KEY = "[software\\\\classes\\\\roblox-player\\\\shell\\\\open\\\\command]"
WEBVIEW2_REG_KEY = f"[software\\\\wow6432node\\\\microsoft\\\\edgeupdate\\\\clients\\\\{WEBVIEW2_GUID}]"

@dataclass(frozen=True)
class RuntimePaths:
    root: Path
    prefix: Path
    proton: Path
    client_dir: Path
    exe: Path

def _read_cmdline_args(proc_entry: Path) -> list[str]:
    raw = (proc_entry / "cmdline").read_bytes()
    if not raw:
        return []
    return [part.decode("utf-8", errors="replace") for part in raw.split(b"\0") if part]

def discover_xwayland_env(env=None, uid=None, proc_root=Path("/proc")):
    resolved = dict(os.environ if env is None else env)
    target_uid = os.getuid() if uid is None else uid

    have_xauth = bool(resolved.get("XAUTHORITY")) and Path(resolved["XAUTHORITY"]).exists()
    have_display = bool(resolved.get("DISPLAY"))

    if not (have_xauth and have_display) and proc_root.is_dir():
        for entry in sorted(proc_root.iterdir(), key=lambda p: p.name):
            if not entry.name.isdigit():
                continue
            try:
                if entry.stat().st_uid != target_uid:
                    continue
                args = _read_cmdline_args(entry)
            except OSError:
                continue
            if not args or not args[0].endswith("Xwayland"):
                continue

            if not have_xauth:
                for idx, arg in enumerate(args[:-1]):
                    if arg == "-auth" and args[idx + 1]:
                        resolved["XAUTHORITY"] = args[idx + 1]
                        have_xauth = True
                        break

            if not have_display:
                for arg in args[1:]:
                    if DISPLAY_RE.fullmatch(arg):
                        resolved["DISPLAY"] = arg
                        have_display = True
                        break

            if have_xauth and have_display:
                break

    if not resolved.get("DISPLAY"):
        raise RuntimeError("No X display: Xwayland is not running")
    return resolved

def resolve_proton(explicit=None, env=None, home=None):
    env = os.environ if env is None else env
    home_dir = Path.home() if home is None else Path(home)
    xdg_data = Path(env.get("XDG_DATA_HOME") or (home_dir / ".local/share"))

    candidates = []
    for raw in (explicit, env.get("CONTINUUM_PROTON"), env.get("PROTON_PATH")):
        if raw:
            candidates.append(Path(raw).expanduser())
    candidates.append(xdg_data / "continuum-launcher/runtime/continuum/current")
    for name in DEFAULT_PROTON_NAMES:
        candidates.append(home_dir / ".steam/root/compatibilitytools.d" / name)
        candidates.append(xdg_data / "Steam/compatibilitytools.d" / name)

    for base in candidates:
        proton_dir = base.parent if base.name == "proton" and base.is_file() else base
        script = proton_dir / "proton"
        if script.is_file() and os.access(script, os.X_OK):
            return proton_dir.resolve()

    raise FileNotFoundError(
        "No Proton build found. Set CONTINUUM_PROTON or install experimental-wayland-proton."
    )

def resolve_root(explicit=None, env=None, home=None):
    env = os.environ if env is None else env
    home_dir = Path.home() if home is None else Path(home)
    xdg_data = Path(env.get("XDG_DATA_HOME") or (home_dir / ".local/share"))

    for raw in (explicit, env.get("CONTINUUM_ROOT"), env.get("ROBLOX_DATA_DIR")):
        if raw:
            return Path(raw).expanduser().resolve()

    proton_default = xdg_data / "roblox-wayland-proton"
    if (proton_default / "pfx").is_dir():
        return proton_default
    legacy = home_dir / ".continuum"
    if (legacy / "pfx").is_dir():
        return legacy
    continuum_default = xdg_data / "continuum-launcher/prefix"
    if (continuum_default / "pfx").is_dir():
        return continuum_default
    return proton_default

def resolve_client_dir(prefix, explicit=None, env=None, home=None):
    env = os.environ if env is None else env
    home_dir = Path.home() if home is None else Path(home)

    for raw in (explicit, env.get("ROBLOX_CLIENT_DIR"), env.get("VOLT_PLAYER_DIR")):
        if raw:
            path = Path(raw).expanduser().resolve()
            if (path / "RobloxPlayerBeta.exe").is_file():
                return path
            raise FileNotFoundError(f"RobloxPlayerBeta.exe not found in {path}")

    in_prefix = prefix / "drive_c/Roblox/Player"
    if (in_prefix / "RobloxPlayerBeta.exe").is_file():
        return in_prefix

    bases = [home_dir / "RobloxClient"]
    users_dir = prefix / "drive_c/users"
    if users_dir.is_dir():
        for user_dir in users_dir.iterdir():
            versions = user_dir / "AppData/Local/Roblox/Versions"
            if versions.is_dir():
                bases.append(versions)

    candidates = []
    for base in bases:
        if not base.is_dir():
            continue
        for ver in base.glob("version-*"):
            if (ver / "RobloxPlayerBeta.exe").is_file():
                candidates.append(ver)
    if candidates:
        candidates.sort(key=lambda p: p.stat().st_mtime, reverse=True)
        return candidates[0].resolve()

    raise FileNotFoundError("RobloxPlayerBeta.exe not found. Set ROBLOX_CLIENT_DIR.")

def resolve_paths(proton=None, root=None, prefix=None, client_dir=None, env=None, home=None):
    env = os.environ if env is None else env
    proton_dir = resolve_proton(proton, env=env, home=home)
    root_dir = resolve_root(root, env=env, home=home)
    if prefix:
        prefix_dir = Path(prefix).expanduser().resolve()
    elif env.get("VOLT_PREFIX"):
        prefix_dir = Path(env["VOLT_PREFIX"]).expanduser().resolve()
    else:
        prefix_dir = root_dir / "pfx"
    resolved_client = resolve_client_dir(prefix_dir, explicit=client_dir, env=env, home=home)
    return RuntimePaths(
        root=root_dir,
        prefix=prefix_dir,
        proton=proton_dir,
        client_dir=resolved_client,
        exe=resolved_client / "RobloxPlayerBeta.exe",
    )

def _parse_version_tuple(text):
    parts = [int(p) for p in re.findall(r"\d+", text)]
    return tuple(parts)

def check_proton_version_guard(proton_dir: Path, root_dir: Path):
    vdf = proton_dir / "compatibilitytool.vdf"
    pfx_ver_file = root_dir / "version"
    if not (vdf.is_file() and pfx_ver_file.is_file()):
        return
    vdf_text = vdf.read_text(encoding="utf-8", errors="replace")
    match = re.search(r'VERSION="([^"]+)"', vdf_text)
    if not match:
        return
    proton_ver = _parse_version_tuple(match.group(1))
    prefix_ver = _parse_version_tuple(pfx_ver_file.read_text(encoding="utf-8", errors="replace"))
    if proton_ver and prefix_ver and proton_ver < prefix_ver:
        raise ValueError(
            f"Proton {match.group(1)} is older than prefix version "
            f"{pfx_ver_file.read_text().strip()}: Proton would delete the prefix."
        )

def to_windows_path(path: Path, prefix_dir: Path) -> str:
    resolved = path.resolve()
    drive_c = (prefix_dir / "drive_c").resolve()
    try:
        rel = resolved.relative_to(drive_c)
        return "C:\\" + str(rel).replace("/", "\\")
    except ValueError:
        return "Z:\\" + str(resolved).lstrip("/").replace("/", "\\")

def _base_proton_env(root_dir: Path, prefix_dir: Path, env: dict[str, str]) -> dict[str, str]:
    merged = dict(env)
    merged["WINEPREFIX"] = str(prefix_dir)
    merged["STEAM_COMPAT_DATA_PATH"] = str(root_dir)
    merged["STEAM_COMPAT_CLIENT_INSTALL_PATH"] = str(root_dir)
    merged["PROTON_LOG_DIR"] = str(root_dir / "logs")
    merged["DXVK_ASYNC"] = "1"
    merged.setdefault("PROTON_USE_XALIA", "0")
    return merged

def ensure_prefix_booted(paths: RuntimePaths, env: dict[str, str]):
    guard = paths.prefix / "creation_sync_guard"
    if guard.is_file():
        return False
    (paths.root / "logs").mkdir(parents=True, exist_ok=True)
    paths.prefix.mkdir(parents=True, exist_ok=True)
    boot_env = _base_proton_env(paths.root, paths.prefix, env)
    subprocess.run([str(paths.proton / "proton"), "run", "wineboot"], env=boot_env, check=True)
    guard.touch()
    return True

def is_webview2_installed(prefix_dir: Path) -> bool:
    system_reg = prefix_dir / "system.reg"
    if not system_reg.is_file():
        return False
    if WEBVIEW2_REG_KEY not in system_reg.read_text(encoding="utf-8", errors="replace").lower():
        return False
    app_dir = prefix_dir / "drive_c/Program Files (x86)/Microsoft/EdgeWebView/Application"
    if not app_dir.is_dir():
        return False
    return any((ver / "msedgewebview2.exe").is_file() for ver in app_dir.iterdir() if ver.is_dir())

def ensure_webview2(paths: RuntimePaths, env: dict[str, str]) -> bool:
    if is_webview2_installed(paths.prefix):
        return False
    installer = paths.client_dir / "WebView2RuntimeInstaller/MicrosoftEdgeWebview2Setup.exe"
    if not installer.is_file():
        return False
    run_env = _base_proton_env(paths.root, paths.prefix, env)
    subprocess.run(
        [
            str(paths.proton / "proton"),
            "runinprefix",
            to_windows_path(installer, paths.prefix),
            "/silent",
            "/install",
        ],
        env=run_env,
        check=True,
    )
    return True

def is_roblox_protocol_registered(prefix_dir: Path) -> bool:
    for reg_name in ("user.reg", "system.reg"):
        reg_file = prefix_dir / reg_name
        if reg_file.is_file():
            if PROTOCOL_REG_KEY in reg_file.read_text(encoding="utf-8", errors="replace").lower():
                return True
    return False

def build_protocol_reg(win_exe_path: str) -> str:
    escaped = win_exe_path.replace("\\", "\\\\")
    lines = ["Windows Registry Editor Version 5.00", ""]
    for scheme, title in (("roblox", "Roblox"), ("roblox-player", "Roblox Player")):
        lines.extend(
            [
                f"[HKEY_CURRENT_USER\\Software\\Classes\\{scheme}]",
                f'@="URL:{title} Protocol"',
                '"URL Protocol"=""',
                "",
                f"[HKEY_CURRENT_USER\\Software\\Classes\\{scheme}\\shell\\open\\command]",
                f'@="\\"{escaped}\\" %1"',
                "",
            ]
        )
    return "\r\n".join(lines)

def ensure_roblox_registry(paths: RuntimePaths, env: dict[str, str], channel: str | None = None) -> bool:
    changed = False
    run_env = _base_proton_env(paths.root, paths.prefix, env)
    if not is_roblox_protocol_registered(paths.prefix):
        temp_dir = paths.prefix / "drive_c/windows/temp"
        temp_dir.mkdir(parents=True, exist_ok=True)
        reg_path = temp_dir / "continuum-roblox.reg"
        reg_path.write_text(build_protocol_reg(to_windows_path(paths.exe, paths.prefix)), encoding="utf-8")
        subprocess.run(
            [
                str(paths.proton / "proton"),
                "runinprefix",
                "reg",
                "import",
                r"C:\windows\temp\continuum-roblox.reg",
            ],
            env=run_env,
            check=True,
        )
        changed = True

    if channel is not None:
        reg_key = r"HKCU\Software\ROBLOX Corporation\Environments\RobloxPlayer\Channel"
        if channel == "" or channel.upper() == "LIVE":
            subprocess.run(
                [str(paths.proton / "proton"), "runinprefix", "reg", "delete", reg_key, "/v", "www.roblox.com", "/f"],
                env=run_env,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                check=False,
            )
        else:
            subprocess.run(
                [
                    str(paths.proton / "proton"),
                    "runinprefix",
                    "reg",
                    "add",
                    reg_key,
                    "/v",
                    "www.roblox.com",
                    "/t",
                    "REG_SZ",
                    "/d",
                    channel,
                    "/f",
                ],
                env=run_env,
                check=True,
            )
        changed = True
    return changed

def select_gpu_env(gpu_spec: str, drm_root: Path = Path("/sys/class/drm")) -> dict[str, str]:
    spec = gpu_spec.strip()
    if not spec:
        return {}
    driver = "nvidia" if "nvidia" in spec.lower() else "mesa"
    card_id = spec
    if ":" in spec and drm_root.is_dir():
        for card in sorted(drm_root.glob("card[0-9]*")):
            uevent = card / "device/uevent"
            if not uevent.is_file():
                continue
            text = uevent.read_text(encoding="utf-8", errors="replace")
            if spec.lower() in text.lower():
                card_id = f"pci-{spec}"
                vendor_file = card / "device/vendor"
                if vendor_file.is_file() and vendor_file.read_text().strip().lower() == "0x10de":
                    driver = "nvidia"
                break

    if driver == "nvidia":
        egl = "/usr/share/glvnd/egl_vendor.d/10_nvidia.json"
        glx = "nvidia"
        offload = "1"
    else:
        egl = "/usr/share/glvnd/egl_vendor.d/50_mesa.json"
        glx = "mesa"
        offload = "0"

    return {
        "DRI_PRIME": card_id,
        "__VK_LAYER_NV_optimus": "",
        "VK_LOADER_DRIVERS_SELECT": "",
        "__EGL_VENDOR_LIBRARY_FILENAMES": egl,
        "__GLX_VENDOR_LIBRARY_NAME": glx,
        "__NV_PRIME_RENDER_OFFLOAD": offload,
    }

def _append_semicolon(existing: str | None, addition: str) -> str:
    if existing:
        return f"{existing};{addition}"
    return addition

def build_launch_env(
    paths: RuntimePaths,
    base_env: dict[str, str],
    *,
    graphics: str = "dxvk",
    dxvk_hud: bool = False,
    mangohud: bool = False,
    debug: bool = False,
    gpu: str | None = None,
    streamproof_settings: Path | None = None,
    no_xalia: bool = True,
) -> dict[str, str]:
    env = _base_proton_env(paths.root, paths.prefix, base_env)
    env["PULSE_LATENCY_MSEC"] = "60"
    env["CONTINUUM_WM_CLASS"] = "continuum-roblox"
    env["WINE_HEAP_QUARANTINE"] = "1"
    env["WINEDLLOVERRIDES"] = _append_semicolon(env.get("WINEDLLOVERRIDES"), "oneauth=;winemenubuilder.exe=d")
    if no_xalia:
        env.setdefault("PROTON_USE_XALIA", "0")

    mode = graphics.lower()
    if mode == "dxvk":
        if dxvk_hud and not env.get("DXVK_HUD"):
            existing_cfg = env.get("DXVK_CONFIG", "")
            env["DXVK_CONFIG"] = f"dxvk.hud=fps,frametimes;{existing_cfg};[msedgewebview2.exe];dxvk.hud="
    elif mode == "wined3d":
        env["PROTON_USE_WINED3D"] = "1"
    elif mode == "software":
        env["PROTON_USE_WINED3D"] = "1"
        env["LIBGL_ALWAYS_SOFTWARE"] = "1"
        env["GALLIUM_DRIVER"] = "llvmpipe"
    else:
        raise ValueError(f"Unsupported graphics mode: {graphics!r} (expected dxvk, wined3d, software)")

    if mangohud:
        existing_mh = env.get("MANGOHUD_CONFIG", "")
        if "msedgewebview2.exe" not in existing_mh:
            env["MANGOHUD_CONFIG"] = f"{existing_mh},blacklist=msedgewebview2.exe"

    if streamproof_settings:
        win_settings = str(streamproof_settings.resolve()).replace("/", "\\")
        env["DXVK_STREAMPROOF_SETTINGS"] = f"\\\\?\\unix{win_settings}"

    if gpu:
        env.update(select_gpu_env(gpu))

    if debug:
        existing_debug = env.get("WINEDEBUG", "")
        env["WINEDEBUG"] = f"{existing_debug},+timestamp,+service" if existing_debug else "+timestamp,+service"
        env["DXVK_LOG_LEVEL"] = "info"
        env["DXVK_NVAPI_LOG_LEVEL"] = "info"
        env["VKD3D_DEBUG"] = "warn"
        env["VKD3D_SHADER_DEBUG"] = "fixme"
        env["WINE_MONO_TRACE"] = "E:System.NotImplementedException"

    return env

def build_launch_cmd(
    paths: RuntimePaths,
    roblox_args: list[str],
    *,
    mangohud: bool = False,
    gamemode: bool = False,
    virtual_desktop: str | None = None,
) -> list[str]:
    cmd: list[str] = []
    if mangohud:
        mh = shutil.which("mangohud")
        if mh:
            cmd.append(mh)
    if gamemode:
        gm = shutil.which("gamemoderun")
        if gm:
            cmd.append(gm)

    cmd.extend([str(paths.proton / "proton"), "run"])
    if virtual_desktop:
        desktop_id = f"{os.getpid()}_{time.time_ns()}"
        cmd.extend(["explorer", f"/desktop={desktop_id},{virtual_desktop}"])
    cmd.append(to_windows_path(paths.exe, paths.prefix))
    cmd.extend(roblox_args or ["--app"])
    return cmd

def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--proton", help="Path to Proton directory (default: CONTINUUM_PROTON or installed)")
    parser.add_argument("--root", help="Compatdata root directory (default: CONTINUUM_ROOT)")
    parser.add_argument("--prefix", help="Wine prefix path (default: <root>/pfx)")
    parser.add_argument("--client-dir", help="Roblox version directory containing RobloxPlayerBeta.exe")
    parser.add_argument("--graphics", default=os.environ.get("ROBLOX_GRAPHICS", "dxvk"),
                        choices=["dxvk", "wined3d", "software"], help="Graphics backend")
    parser.add_argument("--virtual-desktop", default=os.environ.get("ROBLOX_VIRTUAL_DESKTOP") or None,
                        help="Optional WxH virtual desktop resolution (e.g. 1920x1080)")
    parser.add_argument("--gpu", default=os.environ.get("ROBLOX_GPU") or None,
                        help="Optional GPU selector (nvidia, mesa, or PCI address)")
    parser.add_argument("--channel", default=os.environ.get("ROBLOX_CHANNEL") or None,
                        help="Optional Roblox channel (LIVE resets/deletes override)")
    parser.add_argument("--dxvk-hud", action="store_true",
                        default=os.environ.get("ROBLOX_DXVK_HUD") == "1")
    parser.add_argument("--mangohud", action="store_true",
                        default=os.environ.get("ROBLOX_MANGOHUD") == "1")
    parser.add_argument("--gamemode", action="store_true",
                        default=os.environ.get("ROBLOX_GAMEMODE") == "1")
    parser.add_argument("--debug", action="store_true",
                        default=os.environ.get("ROBLOX_DEBUG") == "1")
    parser.add_argument("--setup-only", action="store_true",
                        help="Initialize prefix, WebView2, and registry, then exit")
    parser.add_argument("--check", action="store_true",
                        help="Print resolved Xwayland, Proton, prefix, WebView2, and command without running")
    parser.add_argument("--exec", dest="exec_path",
                        help="Run an arbitrary Windows exe in the same prefix instead of Roblox "
                             "(e.g. the injector). Its cwd is the exe's own directory.")
    parser.add_argument("roblox_args", nargs=argparse.REMAINDER,
                        help="Arguments passed to RobloxPlayerBeta.exe (default: --app)")
    args = parser.parse_args(argv)

    env = discover_xwayland_env()
    paths = resolve_paths(proton=args.proton, root=args.root, prefix=args.prefix, client_dir=args.client_dir, env=env)
    check_proton_version_guard(paths.proton, paths.root)

    roblox_args = list(args.roblox_args)
    if roblox_args[:1] == ["--"]:
        roblox_args = roblox_args[1:]

    launch_env = build_launch_env(
        paths,
        env,
        graphics=args.graphics,
        dxvk_hud=args.dxvk_hud,
        mangohud=args.mangohud,
        debug=args.debug,
        gpu=args.gpu,
    )
    launch_cmd = build_launch_cmd(
        paths,
        roblox_args,
        mangohud=args.mangohud,
        gamemode=args.gamemode,
        virtual_desktop=args.virtual_desktop,
    )

    if args.check:
        print(f"DISPLAY={launch_env.get('DISPLAY', '')}")
        print(f"XAUTHORITY={launch_env.get('XAUTHORITY', '')}")
        print(f"PROTON={paths.proton}")
        print(f"ROOT={paths.root}")
        print(f"PREFIX={paths.prefix}")
        print(f"CLIENT_DIR={paths.client_dir}")
        print(f"WEBVIEW2={'ok' if is_webview2_installed(paths.prefix) else 'missing'}")
        print(f"PROTOCOL_REG={'ok' if is_roblox_protocol_registered(paths.prefix) else 'missing'}")
        print(f"CMD={' '.join(launch_cmd)}")
        return 0

    ensure_prefix_booted(paths, launch_env)

    if args.exec_path:
        exe = Path(args.exec_path).resolve()
        if not exe.is_file():
            raise FileNotFoundError(f"--exec target not found: {exe}")
        win_exe = to_windows_path(exe, paths.prefix)
        cmd = [str(paths.proton / "proton"), "run", win_exe, *roblox_args]
        os.chdir(exe.parent)
        os.execvpe(cmd[0], cmd, launch_env)

    ensure_webview2(paths, launch_env)
    ensure_roblox_registry(paths, launch_env, channel=args.channel)

    if args.setup_only:
        return 0

    os.execvpe(launch_cmd[0], launch_cmd, launch_env)

if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
