#!/usr/bin/env python3
"""Builds the libraries EasyRPG Player needs (static, arm64-v8a, Android API 26) into one install prefix.

    python build_deps.py --ndk <ndk dir> --cmake-bin <dir with cmake and ninja> --out <build dir>

Sources are the pinned submodules in ../deps. Nothing is downloaded. zlib comes from the NDK sysroot.
shortcut: no ICU, so liblcf only decodes windows-1252 text (Western games); add ICU when Japanese/Cyrillic games matter.
"""
import argparse
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEPS = HERE.parent / "deps"

# (name, source dir relative to DEPS, extra cmake options). Order matters: later ones find earlier ones in the prefix.
LIBS = [
    ("expat", "expat/expat", ["-DEXPAT_BUILD_TOOLS=OFF", "-DEXPAT_BUILD_EXAMPLES=OFF", "-DEXPAT_BUILD_TESTS=OFF",
                              "-DEXPAT_BUILD_DOCS=OFF", "-DEXPAT_SHARED_LIBS=OFF"]),
    ("libpng", "libpng", ["-DPNG_SHARED=OFF", "-DPNG_STATIC=ON", "-DPNG_TESTS=OFF", "-DPNG_TOOLS=OFF", "-DPNG_FRAMEWORK=OFF"]),
    ("fmt", "fmt", ["-DFMT_TEST=OFF", "-DFMT_DOC=OFF", "-DFMT_INSTALL=ON"]),
    ("freetype", "freetype", ["-DFT_DISABLE_HARFBUZZ=ON", "-DFT_DISABLE_BZIP2=ON", "-DFT_DISABLE_BROTLI=ON",
                              "-DFT_DISABLE_PNG=ON", "-DFT_DISABLE_ZLIB=ON"]),
    ("libogg", "libogg", ["-DINSTALL_DOCS=OFF", "-DBUILD_TESTING=OFF"]),
    ("libvorbis", "libvorbis", ["-DBUILD_TESTING=OFF"]),
    ("pixman", None, []),  # own CMakeLists (pixman has no CMake)
    ("inih", None, []),    # own CMakeLists (inih has meson only)
    ("liblcf", "liblcf", ["-DLIBLCF_WITH_ICU=OFF", "-DLIBLCF_ENABLE_TOOLS=OFF", "-DLIBLCF_ENABLE_TESTS=OFF",
                          "-DLIBLCF_UPDATE_MIMEDB=OFF", "-DLIBLCF_ENABLE_INSTALL=ON"]),
]


def run(cmd):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run(cmd, check=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ndk", required=True)
    ap.add_argument("--cmake-bin", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--only", help="build just this library")
    a = ap.parse_args()
    out = Path(a.out).resolve()
    prefix = out / "prefix"
    prefix.mkdir(parents=True, exist_ok=True)
    cmake = str(Path(a.cmake_bin) / "cmake")
    os.environ["PATH"] = a.cmake_bin + os.pathsep + os.environ["PATH"]
    toolchain = Path(a.ndk) / "build/cmake/android.toolchain.cmake"
    common = [
        "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_TOOLCHAIN_FILE={toolchain}", "-DANDROID_ABI=arm64-v8a",
        "-DANDROID_PLATFORM=android-26", "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON", f"-DCMAKE_INSTALL_PREFIX={prefix}",
        f"-DCMAKE_PREFIX_PATH={prefix}", f"-DCMAKE_FIND_ROOT_PATH={prefix}", "-DBUILD_SHARED_LIBS=OFF",
        "-DCMAKE_POSITION_INDEPENDENT_CODE=ON", "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
    ]
    for name, src, extra in LIBS:
        if a.only and a.only != name:
            continue
        build = out / name
        source = HERE / name if name in ("pixman", "inih") else DEPS / src
        opts = list(extra)
        if name in ("pixman", "inih"):
            opts.append(f"-D{name.upper()}_SRC={DEPS / name}")
        run([cmake, "-S", str(source), "-B", str(build)] + common + opts)
        run([cmake, "--build", str(build)])
        run([cmake, "--install", str(build)])
    print("prefix:", prefix)


if __name__ == "__main__":
    sys.exit(main())
