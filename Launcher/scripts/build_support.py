import os
from pathlib import Path
import re
import subprocess
import sys

def memory_budget(available, per_job, cap, cpus):
    if per_job < 1 or not 1 <= cap <= 32:
        raise ValueError("BUILD_MIB_PER_JOB must be positive and BUILD_MAX_JOBS must be 1..32")
    reserve = max(2048, available // 4)
    budget = available - reserve
    if budget < per_job:
        raise ValueError(f"{available} MiB available: cannot reserve {reserve} MiB and fit a {per_job} MiB job")
    return min(budget // per_job, cap, cpus), budget

def build_limits():
    meminfo = Path("/proc/meminfo").read_text()
    match = re.search(r"^MemAvailable:\s+(\d+) kB$", meminfo, re.M)
    if not match:
        raise ValueError("Missing MemAvailable in /proc/meminfo")
    available = int(match[1]) // 1024
    root = Path("/sys/fs/cgroup")
    for line in Path("/proc/self/cgroup").read_text().splitlines():
        if line.startswith("0::"):
            group = root / line[3:].lstrip("/")
            while group.is_relative_to(root):
                current = group / "memory.current"
                if current.is_file():
                    used = int(current.read_text())
                    for name in ("memory.high", "memory.max"):
                        limit = (group / name).read_text().strip()
                        if limit != "max":
                            available = min(available, max(0, int(limit) - used) // 2**20)
                group = group.parent
    per_job = int(os.environ.get("BUILD_MIB_PER_JOB", "2048"))
    cap = int(os.environ.get("BUILD_MAX_JOBS", "8"))
    jobs, budget = memory_budget(available, per_job, cap, len(os.sched_getaffinity(0)))
    print(f"Available {available} MiB, reserve {available - budget} MiB, "
          f"budget {budget} MiB, {per_job} MiB/job, cap {cap}, jobs {jobs}", file=sys.stderr)
    return jobs, budget

def patch_series(directory, source, version, prepare_target=None):
    rows = (directory / "series").read_text().splitlines()
    if not rows:
        raise ValueError(f"Empty patch series: {directory} ({version})")
    listed = set()
    for number, row in enumerate(rows, 1):
        match = re.fullmatch(r"(\.|[\w-]+) (\d{4}-[\w.-]+\.patch)", row)
        if not match or not match[2].startswith(f"{number:04d}-"):
            raise ValueError(f"Invalid patch #{number:04d} in {directory}/series: {row!r} ({version})")
        target, filename = match.groups()
        tree = source / target
        label = f"patch #{number:04d} {filename} against {version}"
        try:
            if target != ".":
                label += f", {target}"
                revision = subprocess.check_output(["git", "-C", source, "rev-parse", f"HEAD:{target}"],
                                                   text=True).strip()
                label += f"@{revision}"
                if prepare_target:
                    prepare_target(target, revision)
            print(f"Applying {label}", file=sys.stderr, flush=True)
            env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(tree.resolve().parent))
            subprocess.run(["git", "-c", "apply.ignoreWhitespace=no", "apply", "-p1",
                            str((directory / filename).resolve())], cwd=tree, env=env, check=True)
        except (OSError, ValueError, subprocess.CalledProcessError) as error:
            raise ValueError(f"Failed {label}: {error}") from error
        listed.add(filename)
    extra = {path.name for path in directory.glob("*.patch")} - listed
    if extra:
        raise ValueError(f"Unlisted patches in {directory} ({version}): {sorted(extra)}")

if __name__ == "__main__":
    try:
        if sys.argv[1:] == ["jobs"]:
            print(build_limits()[0])
        elif len(sys.argv) == 5 and sys.argv[1] == "apply":
            patch_series(Path(sys.argv[2]), Path(sys.argv[3]), sys.argv[4])
        else:
            sys.exit("Usage: build_support.py jobs | apply SERIES_DIR SOURCE_DIR VERSION")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
