#!/usr/bin/env python3
import os
import re
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))
ROOTS = [
    "src",
    "third_party/luau/Common/include", "third_party/luau/Ast/src",
    "third_party/luau/VM/include", "third_party/luau/VM/src",
    "third_party/luau/Bytecode/include", "third_party/luau/Compiler/include",
    "third_party/luau", "third_party/cpr/include", "third_party/curl/include",
    "third_party/zstd/include", "third_party/imgui", "third_party/mbedtls/include",
    "third_party",
]
ROOTS = [os.path.join(ROOT, r) for r in ROOTS]
INC_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)
SRC_EXT = (".cpp", ".cc", ".cxx", ".c", ".hpp", ".hh", ".hxx", ".h", ".inl", ".ipp")

def build_index(root):
    index = {}
    for dirpath, _dirs, files in os.walk(root):
        for f in files:
            full = os.path.join(dirpath, f)
            rel = os.path.relpath(full, root)
            index[rel.lower().replace("\\", "/")] = rel.replace("\\", "/")
    return index

def link_for(base, inc, index):
    key = inc.lower()
    if os.path.exists(os.path.join(base, inc)):
        return 0
    real = index.get(key)
    if not real:
        return 0
    link = os.path.join(base, inc)
    if os.path.islink(link) or os.path.exists(link):
        return 0
    os.makedirs(os.path.dirname(link) or base, exist_ok=True)
    os.symlink(os.path.relpath(os.path.join(base, real), os.path.dirname(link)), link)
    return 1

def main():
    indexes = [(r, build_index(r)) for r in ROOTS if os.path.isdir(r)]
    dir_index_cache = {}
    created = 0

    for root, index in indexes:
        for dirpath, _dirs, files in os.walk(root):
            for f in files:
                if not f.lower().endswith(SRC_EXT):
                    continue
                path = os.path.join(dirpath, f)
                try:
                    text = open(path, encoding="utf-8-sig", errors="ignore").read()
                except OSError:
                    continue
                for raw in INC_RE.findall(text):
                    inc = raw.replace("\\", "/")
                    if dirpath not in dir_index_cache:
                        dir_index_cache[dirpath] = build_index(dirpath)
                    if any(os.path.exists(os.path.join(r, inc)) for r, _ in indexes) or \
                       os.path.exists(os.path.join(dirpath, inc)):
                        continue
                    made = link_for(dirpath, inc, dir_index_cache[dirpath])
                    if not made:
                        for r, idx in indexes:
                            made = link_for(r, inc, idx)
                            if made:
                                break
                    created += made

    print(f"created {created} case-correcting symlinks")

if __name__ == "__main__":
    sys.exit(main())
