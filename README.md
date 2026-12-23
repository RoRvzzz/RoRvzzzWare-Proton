# RoRvzzzWare Proton

Roblox executor source for Linux. Runs the Windows client through Proton or Wine.

## Contents

- `Module` - the executor DLL and its in-game menu
- `Emulator` - replacement `RobloxPlayerBeta.dll`
- `Injector` - standalone injector
- `Launcher` - installs the right Roblox version, replaces the DLLs and starts the game

## Requirements

- Python 3 with GTK 4 (PyGObject)
- LLVM: `clang-cl`, `lld-link`, `llvm-ml64`, `llvm-rc`, `llvm-readobj`
- `curl`
- For Wine: `wine` and DXVK, in a Wayland session
- For Proton: a build from `Launcher/scripts/build-proton.py`, installed to
  `~/.steam/root/compatibilitytools.d/experimental-wayland-proton`, or `CONTINUUM_PROTON` set to its folder

## Run

```bash
python3 Launcher/launcher.py
```

Pick **Launch Proton** or **Launch Wine**. To skip the window:

```bash
python3 Launcher/launcher.py proton
python3 Launcher/launcher.py wine
```

The first launch builds the DLLs and downloads the Windows SDK from Microsoft, which accepts its license.

## Build only

```bash
bash build-all.sh
```

Output goes to `dist/`.

## Licenses

Third-party licenses are in `Module/third_party/LICENSES.txt`. The Wine and Proton patches are covered by
`Launcher/LICENSE`.
