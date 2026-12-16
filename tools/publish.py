#!/usr/bin/env python3
"""Builds the static release tree that Hive downloads from, and signs its index.

  key    create the ed25519 signing key if missing, print the public key (embed it in Hive)
  add    put one cell build into the tree: <out>/cells/<id>/<version>/{manifest.json, library}
  next   print the next free version of a cell (<upstream tag>+hive.<n>) for the CI
  index  write <out>/index.json and its detached signature <out>/index.json.sig

Trust chain: signature -> index.json -> manifest_sha256 -> manifest.json -> artifact sha256.
Versions are immutable: adding a version again with different bytes is refused.
"""
import argparse
import base64
import datetime
import hashlib
import json
import re
import sys
from pathlib import Path

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

ROOT = Path(__file__).resolve().parent.parent
SCHEMAS = ROOT.parent / "hive-core" / "abi" / "manifest"
DEFAULT_KEY = Path.home() / ".hive" / "dev-signing.pem"


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def validate(obj, schema_name):
    import jsonschema  # required: an unchecked release is not worth signing

    jsonschema.validate(obj, json.loads((SCHEMAS / schema_name).read_text(encoding="utf-8")))


def write_json(path: Path, obj):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(json.dumps(obj, indent=2).encode() + b"\n")  # these exact bytes get hashed/signed


def load_key(path) -> Ed25519PrivateKey:
    return serialization.load_pem_private_key(Path(path).expanduser().read_bytes(), password=None)


def cmd_key(a):
    path = Path(a.key).expanduser()
    if not path.exists():
        path.parent.mkdir(parents=True, exist_ok=True)
        pem = Ed25519PrivateKey.generate().private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()
        )
        path.write_bytes(pem)
        print(f"created {path}", file=sys.stderr)
    raw = load_key(path).public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
    print(base64.b64encode(raw).decode())


def check_options(manifest):
    """What the JSON schema cannot say: the default must be a legal value of its own option."""
    seen = set()
    for o in manifest.get("options", []):
        k, t, d = o["key"], o["type"], o["default"]
        if k in seen:
            sys.exit(f"option {k}: declared twice")
        seen.add(k)
        if t == "bool":
            ok = d in ("0", "1")
        elif t == "choice":
            ok = d in [c["value"] for c in o.get("choices", [])]
        else:
            ok = "min" in o and "max" in o and d.lstrip("-").isdigit() and o["min"] <= int(d) <= o["max"]
        if not ok:
            sys.exit(f"option {k}: default {d!r} is not a valid {t} value")


def cmd_add(a):
    meta = json.loads(Path(a.cell).read_text(encoding="utf-8"))
    artifact = meta.pop("artifact_file")
    meta.pop("source_dir", None)  # build-time only, not part of the manifest
    lib = Path(a.lib).read_bytes()
    manifest = {
        "schema_version": 1,
        **meta,
        "version": a.version,
        "artifacts": [{"platform": a.platform, "file": artifact, "sha256": sha256(lib), "size": len(lib)}],
    }
    validate(manifest, "cell-manifest.schema.json")
    check_options(manifest)
    dest = Path(a.out) / "cells" / meta["id"] / a.version
    if (dest / artifact).exists() and (dest / artifact).read_bytes() != lib:
        sys.exit(f"{meta['id']} {a.version} already published with different bytes; bump the version")
    dest.mkdir(parents=True, exist_ok=True)
    (dest / artifact).write_bytes(lib)
    write_json(dest / "manifest.json", manifest)
    print(f"added {meta['id']} {a.version} ({len(lib)} bytes)")


def cmd_next(a):
    meta = json.loads(Path(a.cell).read_text(encoding="utf-8"))
    tag = meta["upstream"]["tag"]
    published = (Path(a.out) / "cells" / meta["id"]).glob("*")
    revs = [int(m.group(1)) for d in published if (m := re.fullmatch(re.escape(tag) + r"\+hive\.(\d+)", d.name))]
    print(f"{tag}+hive.{max(revs, default=0) + 1}")


def order(version: str):
    return tuple(int(n) for n in re.findall(r"\d+", version))  # 0.10.5+hive.2 > 0.10.5+hive.1


def cmd_index(a):
    out = Path(a.out)
    pinned = dict(s.split("=", 1) for s in a.stable or [])
    cells = []
    for cell_dir in sorted((out / "cells").iterdir()):
        versions = [
            {
                "version": m.parent.name,
                "manifest_url": f"cells/{cell_dir.name}/{m.parent.name}/manifest.json",
                "manifest_sha256": sha256(m.read_bytes()),
            }
            for m in sorted(cell_dir.glob("*/manifest.json"))
        ]
        if not versions:
            continue
        names = [v["version"] for v in versions]
        stable = pinned.get(cell_dir.name, max(names, key=order))
        if stable not in names:
            sys.exit(f"--stable {cell_dir.name}={stable}: no such version in {names}")
        manifest = json.loads((cell_dir / stable / "manifest.json").read_text(encoding="utf-8"))
        cells.append({"id": cell_dir.name, "name": manifest["name"], "systems": manifest["systems"], "channels": {"stable": stable}, "versions": versions})

    index = {
        "schema_version": 1,
        "generated_at": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        **json.loads((ROOT / "catalog.json").read_text(encoding="utf-8")),
        "cells": cells,
    }
    validate(index, "index.schema.json")
    write_json(out / "index.json", index)
    (out / "index.json.sig").write_bytes(load_key(a.key).sign((out / "index.json").read_bytes()))
    print("index:", {c["id"]: c["channels"]["stable"] for c in cells})


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    k = sub.add_parser("key")
    k.add_argument("--key", default=DEFAULT_KEY)
    k.set_defaults(fn=cmd_key)

    ad = sub.add_parser("add")
    ad.add_argument("--out", default=ROOT / "out")
    ad.add_argument("--cell", required=True, help="cells/<id>/cell.json")
    ad.add_argument("--version", required=True)
    ad.add_argument("--lib", required=True, help="the built cell library")
    ad.add_argument("--platform", default="android-arm64-v8a")
    ad.set_defaults(fn=cmd_add)

    nx = sub.add_parser("next", help="print the next free <upstream tag>+hive.<n> for a cell")
    nx.add_argument("--out", default=ROOT / "out")
    nx.add_argument("--cell", required=True)
    nx.set_defaults(fn=cmd_next)

    ix = sub.add_parser("index")
    ix.add_argument("--out", default=ROOT / "out")
    ix.add_argument("--key", default=DEFAULT_KEY)
    ix.add_argument("--stable", action="append", metavar="CELL=VERSION", help="pin a cell's stable channel")
    ix.set_defaults(fn=cmd_index)

    a = p.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
