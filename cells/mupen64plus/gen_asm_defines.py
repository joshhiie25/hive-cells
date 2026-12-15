"""Portable replacement for core/tools/gen_asm_script.sh: pulls the "@ASM_DEFINE name 0xvalue"
strings that asm_defines.c leaves in its object file and writes asm_defines_gas.h for the .S files.
usage: gen_asm_defines.py <output dir> <asm_defines object>"""
import re
import sys
from pathlib import Path

out, obj = Path(sys.argv[1]), Path(sys.argv[2])
found = sorted(set(re.findall(rb"@ASM_DEFINE (\S+) (0x[0-9a-fA-F]{8})", obj.read_bytes())))
if not found:
    sys.exit("no @ASM_DEFINE strings in " + str(obj))
out.mkdir(parents=True, exist_ok=True)
(out / "asm_defines_gas.h").write_text(
    "".join(f"#define {n.decode()} ({v.decode()})\n" for n, v in found), encoding="ascii")