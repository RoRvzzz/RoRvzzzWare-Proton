from __future__ import annotations

import filecmp
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time
import urllib.request
import zipfile

LAUNCHER_DIR = Path(__file__).resolve().parent
PROJECT_DIR = LAUNCHER_DIR.parent
SCRIPTS_DIR = LAUNCHER_DIR / "scripts"
OFFSETS = PROJECT_DIR / "Module/src/core/roblox/offsets/client.hpp"
EMULATOR_DLL = PROJECT_DIR / "dist/emulator/RobloxPlayerBeta.dll"
MODULE_DLL = PROJECT_DIR / "dist/injector/Module.dll"
SOURCE_DIRS = ("Module/src", "Module/third_party", "Emulator/src", "Emulator/include",
               "Emulator/assets", "Emulator/res", "Injector/src")

CLIENT_ROOT = Path.home() / "RobloxClient"
DATA_HOME = Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share")
PROTON_DIR = Path(os.environ.get("CONTINUUM_PROTON")
                  or Path.home() / ".steam/root/compatibilitytools.d/experimental-wayland-proton")
PROTON_ROOT = DATA_HOME / "roblox-wayland-proton"
WINE_ROOT = DATA_HOME / "roblox-wayland"

CDN = "https://setup.rbxcdn.com"
PACKAGE_DIRS = {
    "RobloxApp.zip": "",
    "redist.zip": "",
    "shaders.zip": "shaders",
    "ssl.zip": "ssl",
    "WebView2.zip": "",
    "WebView2RuntimeInstaller.zip": "WebView2RuntimeInstaller",
    "content-avatar.zip": "content/avatar",
    "content-configs.zip": "content/configs",
    "content-fonts.zip": "content/fonts",
    "content-sky.zip": "content/sky",
    "content-sounds.zip": "content/sounds",
    "content-textures2.zip": "content/textures",
    "content-models.zip": "content/models",
    "content-platform-fonts.zip": "PlatformContent/pc/fonts",
    "content-platform-dictionaries.zip": "PlatformContent/pc/shared_compression_dictionaries",
    "content-terrain.zip": "PlatformContent/pc/terrain",
    "content-textures3.zip": "PlatformContent/pc/textures",
    "extracontent-luapackages.zip": "ExtraContent/LuaPackages",
    "extracontent-translations.zip": "ExtraContent/translations",
    "extracontent-models.zip": "ExtraContent/models",
    "extracontent-textures.zip": "ExtraContent/textures",
    "extracontent-places.zip": "ExtraContent/places",
}
APP_SETTINGS = (
    '<?xml version="1.0" encoding="UTF-8"?>\r\n'
    "<Settings>\r\n"
    "    <ContentFolder>content</ContentFolder>\r\n"
    "    <BaseUrl>http://www.roblox.com</BaseUrl>\r\n"
    "</Settings>\r\n"
)


class LaunchError(RuntimeError):
    pass


def required_version() -> str:
    match = re.search(r'\bVersion\s*=\s*"(version-[0-9a-f]{16})"', OFFSETS.read_text(encoding="utf-8-sig"))
    if not match:
        raise LaunchError(f"No Roblox version found in {OFFSETS}")
    return match[1]


def client_dir(version: str | None = None) -> Path:
    return CLIENT_ROOT / (version or required_version())


def is_installed(directory: Path) -> bool:
    return all((directory / name).is_file()
               for name in ("RobloxPlayerBeta.exe", "RobloxPlayerBeta.dll", "AppSettings.xml"))


def fetch(url: str) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": "Roblox/WinInet"})
    for attempt in range(3):
        try:
            with urllib.request.urlopen(request, timeout=60) as response:
                return response.read()
        except OSError as error:
            if attempt == 2:
                raise LaunchError(f"Download failed: {url} ({error})") from error
            time.sleep(1 + attempt)
    raise LaunchError(f"Download failed: {url}")


def parse_manifest(text: str) -> list[tuple[str, str]]:
    lines = text.split()
    if not lines or lines[0] != "v0" or len(lines) % 4 != 1:
        raise LaunchError("Unexpected Roblox package manifest")
    return [(lines[i], lines[i + 1]) for i in range(1, len(lines), 4)]


def extract(archive: Path, target: Path) -> None:
    root = target.resolve()
    with zipfile.ZipFile(archive) as package:
        for entry in package.infolist():
            name = entry.filename.replace("\\", "/")
            if name.endswith("/"):
                continue
            path = (root / name.lstrip("/")).resolve()
            if not path.is_relative_to(root):
                raise LaunchError(f"Unsafe path in {archive.name}: {name}")
            path.parent.mkdir(parents=True, exist_ok=True)
            with package.open(entry) as source, open(path, "wb") as output:
                shutil.copyfileobj(source, output)


def install(version: str, report) -> Path:
    final = client_dir(version)
    if is_installed(final):
        return final
    if final.exists():
        raise LaunchError(f"{final} exists but is incomplete. Move or delete it, then launch again.")
    manifest = parse_manifest(fetch(f"{CDN}/{version}-rbxPkgManifest.txt").decode("ascii"))
    unknown = [name for name, _ in manifest if name.endswith(".zip") and name not in PACKAGE_DIRS]
    if unknown:
        raise LaunchError(f"Unknown Roblox packages: {', '.join(unknown)}")
    packages = [(name, digest) for name, digest in manifest if name in PACKAGE_DIRS]
    CLIENT_ROOT.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".install-", dir=CLIENT_ROOT) as work:
        staged = Path(work) / version
        archive = Path(work) / "package.zip"
        for index, (name, digest) in enumerate(packages):
            report(f"Installing Roblox: {name}", index / len(packages))
            data = fetch(f"{CDN}/{version}-{name}")
            if hashlib.md5(data).hexdigest() != digest.lower():
                raise LaunchError(f"Checksum mismatch for {name}")
            archive.write_bytes(data)
            extract(archive, staged / PACKAGE_DIRS[name])
        (staged / "AppSettings.xml").write_text(APP_SETTINGS, encoding="utf-8", newline="")
        if not is_installed(staged):
            raise LaunchError("The Roblox download is missing required files")
        staged.rename(final)
    report("Roblox installed", 1.0)
    return final


def replace_file(source: Path, target: Path) -> bool:
    if target.is_file() and filecmp.cmp(source, target, shallow=False):
        return False
    temporary = target.with_name(target.name + ".tmp")
    shutil.copyfile(source, temporary)
    os.replace(temporary, target)
    return True


def replace_dlls(directory: Path, report) -> None:
    original = directory / "RobloxPlayerBeta.dll"
    backup = directory / "RobloxPlayerBeta.dll.orig"
    if not backup.exists():
        temporary = backup.with_name(backup.name + ".tmp")
        shutil.copyfile(original, temporary)
        os.replace(temporary, backup)
    if replace_file(EMULATOR_DLL, original):
        report("Replaced RobloxPlayerBeta.dll", None)
    if replace_file(MODULE_DLL, directory / "module.dll"):
        report("Updated module.dll", None)


def needs_build() -> bool:
    if not (EMULATOR_DLL.is_file() and MODULE_DLL.is_file()):
        return True
    built = min(EMULATOR_DLL.stat().st_mtime, MODULE_DLL.stat().st_mtime)
    return any(path.is_file() and not path.is_symlink() and path.stat().st_mtime > built
               for folder in SOURCE_DIRS for path in (PROJECT_DIR / folder).rglob("*"))


def run(command, report, env=None) -> None:
    process = subprocess.Popen([str(part) for part in command], cwd=PROJECT_DIR, env=env,
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               text=True, errors="replace")
    for line in process.stdout:
        report(line.rstrip(), None)
    if process.wait() != 0:
        raise LaunchError(f"{Path(str(command[1])).name} failed with exit code {process.returncode}")


def runtime_env(runtime: str, directory: Path) -> dict[str, str]:
    env = dict(os.environ, ROBLOX_CLIENT_DIR=str(directory))
    if runtime == "proton":
        env["CONTINUUM_PROTON"] = str(PROTON_DIR)
        env["CONTINUUM_ROOT"] = str(PROTON_ROOT)
        return env
    env["ROBLOX_DATA_DIR"] = str(WINE_ROOT)
    dxvk = PROTON_DIR / "files/lib/wine/dxvk/x86_64-windows"
    if "DXVK_DIR" not in env and (dxvk / "d3d11.dll").is_file():
        env["DXVK_DIR"] = str(dxvk)
    return env


def check_runtime(runtime: str) -> None:
    if runtime == "proton" and not os.access(PROTON_DIR / "proton", os.X_OK):
        raise LaunchError(f"Proton is not installed in {PROTON_DIR}. "
                          "Build it with Launcher/scripts/build-proton.py or set CONTINUUM_PROTON.")
    if runtime == "wine" and not shutil.which("wine"):
        raise LaunchError("Wine is not installed")


def prepare(runtime: str, report) -> tuple[list[str], dict[str, str]]:
    check_runtime(runtime)
    version = required_version()
    if needs_build():
        report("Building the DLLs", None)
        run(["bash", PROJECT_DIR / "build-all.sh"], report)
    directory = install(version, report)
    replace_dlls(directory, report)
    env = runtime_env(runtime, directory)
    if runtime == "proton":
        return ["python3", str(SCRIPTS_DIR / "proton_launch.py")], env
    if not (WINE_ROOT / "prefix/user.reg").is_file():
        report("Setting up Wine", None)
        run(["bash", SCRIPTS_DIR / "setup.sh"], report, env)
    return ["bash", str(SCRIPTS_DIR / "launch.sh")], env


def stop(runtime: str) -> None:
    if runtime == "proton":
        prefix, server = PROTON_ROOT / "pfx", PROTON_DIR / "files/bin/wineserver"
    else:
        prefix, server = WINE_ROOT / "prefix", WINE_ROOT / "wine-11.23/bin/wineserver"
    if not server.is_file():
        server = Path(shutil.which("wineserver") or "wineserver")
    subprocess.run([str(server), "-k"], env=dict(os.environ, WINEPREFIX=str(prefix)),
                   capture_output=True, timeout=15, check=False)
