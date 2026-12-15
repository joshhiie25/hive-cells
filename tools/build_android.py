#!/usr/bin/env python3
"""Builds one cell for android-arm64-v8a with the NDK and prints the path of the library.

  build_android.py --cell cells/mgba/cell.json --version 0.10.5+hive.2 --build build/android-mgba

Refuses to build when the version does not belong to the upstream tag in cell.json, or when the
upstream submodule is not checked out at that tag, so a release can never carry the wrong source.
"""
import argparse
import json
import os
import subprocess
import sys
from pathlib import Path


def find_ndk(given):
    for c in [given, os.environ.get("ANDROID_NDK_HOME"), os.environ.get("ANDROID_NDK_LATEST_HOME")]:
        if c and Path(c).is_dir():
            return Path(c)
    sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT") or str(Path.home() / "AppData/Local/Android/Sdk")
    found = sorted((Path(sdk) / "ndk").glob("*"))
    if not found:
        sys.exit("no NDK found: pass --ndk or set ANDROID_NDK_HOME")
    return found[-1]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cell", required=True, help="cells/<id>/cell.json")
    p.add_argument("--version", required=True)
    p.add_argument("--build", required=True, help="build directory")
    p.add_argument("--ndk")
    p.add_argument("--define", action="append", default=[], help="extra CMake -D, e.g. HIVE_TEST_CRASH=ON")
    a = p.parse_args()

    cell = Path(a.cell).resolve()
    meta = json.loads(cell.read_text(encoding="utf-8"))
    tag = meta["upstream"]["tag"]
    if not a.version.startswith(tag + "+hive."):
        sys.exit(f"version {a.version} must start with the upstream tag: {tag}+hive.<n>")
    upstream = cell.parent / meta.get("source_dir", "upstream")  # cells made of several repos name the main one
    commit = meta["upstream"].get("commit")  # snapshot-pinned projects (no release tags) name the exact commit
    git = ["git", "-C", str(upstream)]
    if commit:
        pinned = subprocess.run(git + ["rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
        wanted = commit
    else:
        pinned = subprocess.run(git + ["describe", "--tags", "--exact-match"], capture_output=True, text=True).stdout.strip()
        wanted = tag
    if pinned != wanted:
        sys.exit(f"{upstream} is at '{pinned or 'no tag'}' but cell.json says {wanted}")

    ndk = find_ndk(a.ndk)
    cmake = ["cmake", "-S", str(cell.parent), "-B", a.build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             f"-DCMAKE_TOOLCHAIN_FILE={ndk / 'build/cmake/android.toolchain.cmake'}",
             "-DANDROID_ABI=arm64-v8a", "-DANDROID_PLATFORM=android-26",
             "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON",  # 16 KB aligned .so, required from Android 15
             f"-DHIVE_CELL_VERSION={a.version}"] + [f"-D{d}" for d in a.define]
    subprocess.run(cmake, check=True)
    subprocess.run(["cmake", "--build", a.build, "--target", Path(meta["artifact_file"]).stem.removeprefix("lib")], check=True)
    lib = Path(a.build).resolve() / meta["artifact_file"]
    # symbols are dead weight in a shipped cell (Nestopia: 22 MB -> 2.3 MB); the exported entry point stays
    strip = next((ndk / "toolchains/llvm/prebuilt").glob("*/bin/llvm-strip*"), None)
    if strip is None:
        sys.exit("llvm-strip not found in the NDK")
    subprocess.run([str(strip), "--strip-unneeded", str(lib)], check=True)
    print(lib)


if __name__ == "__main__":
    main()
