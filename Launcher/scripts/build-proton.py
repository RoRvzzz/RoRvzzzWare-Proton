#!/usr/bin/env python3

import argparse
import fcntl
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from build_support import build_limits, patch_series

ROOT = Path(__file__).resolve().parents[1]
PROTON = "e78e12322b45bb31e95420a98d41e9aa13c2c07f"
SDK = ("registry.gitlab.steamos.cloud/proton/steamrt4/sdk/x86_64"
       "@sha256:6c1789cad862fd8ed9d46d71bbf8752bb7cb2336ab5e9680c0f0e3e7c88d77f1")

def checkout(upstream, dest, revision):
    if not (upstream / ".git").exists():
        raise ValueError(f"Missing upstream checkout {upstream} at {revision}. Initialize its submodule.")
    subprocess.run(["git", "clone", "--quiet", "--no-checkout", "--dissociate", "--", upstream, dest], check=True)
    subprocess.run(["git", "-C", dest, "checkout", "--quiet", "--detach", revision], check=True)

def populate_submodules(upstream, dest):
    tree = subprocess.check_output(["git", "-C", dest, "ls-tree", "-rz", "HEAD"])
    for entry in tree.split(b"\0"):
        if not entry.startswith(b"160000 "):
            continue
        metadata, name = entry.split(b"\t", 1)
        path = os.fsdecode(name)
        subprocess.run(["git", "-C", dest, "submodule", "init", "--", path], check=True)
        if not (dest / path / ".git").exists():
            checkout(upstream / path, dest / path, metadata.split()[2].decode())
        populate_submodules(upstream / path, dest / path)

def prepare(upstream, source):
    checkout(upstream, source, PROTON)

    def prepare_target(target, revision):
        if not (source / target / ".git").exists():
            checkout(upstream / target, source / target, revision)

    patch_series(ROOT / "patches/proton", source, f"Proton@{PROTON}", prepare_target)

def compile_proton(source, obj, host, engine, image, jobs, budget):
    name = "experimental-wayland-proton"
    if host:
        epoch = subprocess.check_output(["git", "-C", source, "show", "-s", "--format=%ct", "HEAD"],
                                        text=True).strip()
        cmd = ["systemd-run", "--user", "--scope", "-p", f"MemoryHigh={budget * 9 // 10}M",
               "-p", f"MemoryMax={budget}M", "-p", "MemorySwapMax=0",
               "make", "-f", source / "Makefile.in", f"SRCDIR={source}", "CONTAINER=1",
               f"BASE_SOURCE_DATE_EPOCH={epoch}", f"BUILD_NAME={name}", f"INTERNAL_TOOL_NAME={name}"]
    else:
        opts = f"--memory {budget}m --memory-swap {budget}m"
        configure = [source / "configure.sh", f"--build-name={name}", f"--container-engine={engine}",
                     f"--proton-sdk-image={image}", f"--docker-opts={opts}"]
        subprocess.run(configure, cwd=obj, check=True)
        cmd = ["make", "ENABLE_CCACHE=0"]
    subprocess.run([*cmd, f"-j{jobs}", f"J={jobs}", "redist"], cwd=obj, check=True)
    return obj / "redist"

def verify_redist(redist):
    lib = redist / "files/lib/wine"
    for arch in ("i386", "x86_64"):
        required = (
            lib / "dxvk" / f"{arch}-windows" / "d3d11.dll",
            lib / "dxvk" / f"{arch}-windows" / "dxgi.dll",
            lib / "vkd3d-proton" / f"{arch}-windows" / "d3d12.dll",
            lib / f"{arch}-windows" / "wined3d.dll",
            lib / f"{arch}-windows" / "winewayland.drv",
            lib / f"{arch}-unix" / "winewayland.so",
        )
        for path in required:
            if not path.is_file():
                raise ValueError(f"Incomplete Proton distribution: missing {path}")

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--upstream", type=Path, default=ROOT / "build/upstream",
                        help="local recursive Proton checkout (default: build/upstream)")
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--check", action="store_true", help="replay patches only; needs Proton and Wine")
    modes.add_argument("--host", action="store_true", help="use a host with the Proton SDK toolchain")
    args = parser.parse_args()
    if args.check:
        with tempfile.TemporaryDirectory(prefix="proton-patch-check-") as temp:
            source = Path(temp) / "Proton"
            prepare(args.upstream.resolve(), source)
        return

    output = ROOT / "build/proton"
    if not re.fullmatch(r"[\w/.-]+", str(output)):
        raise ValueError(f"Proton's make recipes require a shell-safe build path: {output}")
    output.mkdir(parents=True, exist_ok=True)
    with (output / ".lock").open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            sys.exit(f"A build is already running in {output}")
        image = os.environ.get("STEAMRT_IMAGE", SDK)
        engine = os.environ.get("CONTAINER_ENGINE") or shutil.which("podman") or "docker"
        if not args.host:
            if not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9._:/-]*@sha256:[a-f0-9]{64}", image):
                sys.exit("STEAMRT_IMAGE must be a fully qualified SDK image pinned by @sha256 digest")
            if not shutil.which(engine):
                sys.exit(f"Cannot run SteamRT SDK {image}: missing container engine {engine}")
            if subprocess.run([engine, "image", "inspect", image], stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL).returncode:
                if subprocess.run([engine, "pull", image]).returncode:
                    sys.exit(f"Cannot pull SteamRT SDK {image} with {engine}")
        workspace = Path(tempfile.mkdtemp(prefix="run-", dir=output))
        print(f"Build tree: {workspace}", file=sys.stderr, flush=True)
        source = workspace / "Proton"
        upstream = args.upstream.resolve()
        prepare(upstream, source)
        populate_submodules(upstream, source)
        obj = workspace / "obj"
        obj.mkdir()
        jobs, budget = build_limits()
        redist = compile_proton(source, obj, args.host, engine, image, jobs, budget)
        verify_redist(redist)
        print(f"Built {redist}")

if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
