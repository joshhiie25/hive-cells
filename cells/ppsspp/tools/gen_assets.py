#!/usr/bin/env python3
"""Pack the PPSSPP runtime assets a cell needs into one zlib blob, for hive_ppsspp.cpp to .incbin and unpack at start-up.

    gen_assets.py <upstream/assets dir> <out file>

Blob = u32le raw size + zlib stream of records [u16le path length, path, u32le data size, data]. Paths use '/'.
Only what the core reads when it runs headless: the compatibility list, the PPGe atlas that draws on-screen dialogs,
the language table and the flash0 fonts the PSP firmware would otherwise provide (games that print text need them).
"""
import struct
import sys
import zlib
from pathlib import Path

FILES = ["compat.ini", "langregion.ini", "ppge_atlas.zim", "ppge_atlas.meta"]
TREES = ["flash0"]


def main(src: Path, out: Path) -> None:
    names = list(FILES)
    for t in TREES:
        names += sorted(p.relative_to(src).as_posix() for p in (src / t).rglob("*") if p.is_file())
    raw = bytearray()
    for n in names:
        data = (src / n).read_bytes()
        nb = n.encode()
        raw += struct.pack("<H", len(nb)) + nb + struct.pack("<I", len(data)) + data
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(struct.pack("<I", len(raw)) + zlib.compress(bytes(raw), 9))
    print(f"gen_assets: {len(names)} files, {len(raw)} -> {out.stat().st_size} bytes")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(Path(sys.argv[1]), Path(sys.argv[2]))