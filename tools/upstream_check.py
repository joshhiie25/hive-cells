#!/usr/bin/env python3
"""Prints one line per cell whose upstream has a newer stable tag than the one pinned in cell.json.

Exit code 0 means nothing to report. Nothing is changed: moving to a new tag is a human decision
(update the submodule, check the patches still apply, bump cell.json, run the CI).

shortcut: only plain numeric tags (1.2.3 or v1.2.3) count; projects with other tag schemes are
never reported, add a per-cell tag pattern to cell.json when the first one needs it.
"""
import json
import re
import subprocess
import sys
from pathlib import Path

CELLS = Path(__file__).resolve().parent.parent / "cells"


def key(tag):
    return tuple(int(n) for n in tag.lstrip("v").split("."))


def latest(repo):
    out = subprocess.run(["git", "ls-remote", "--tags", "--refs", repo], capture_output=True, text=True, check=True).stdout
    tags = [m.group(1) for line in out.splitlines() if (m := re.search(r"refs/tags/(v?\d+\.\d+\.\d+)$", line))]
    return max(tags, key=key) if tags else None


def main():
    for cell in sorted(CELLS.glob("*/cell.json")):
        up = json.loads(cell.read_text(encoding="utf-8"))["upstream"]
        if "commit" in up:  # pinned to a snapshot: there is no release to compare with
            continue
        new = latest(up["repo"])
        if new and key(new) > key(up["tag"]):
            print(f"{cell.parent.name}: pinned {up['tag']}, upstream has {new}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
