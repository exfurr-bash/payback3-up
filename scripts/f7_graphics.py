#!/usr/bin/env python3
"""Build an optional indirect-lighting overlay for UP from the user's own installed assets."""
import argparse
import hashlib
import json
import lzma
import os
from pathlib import Path
import struct
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
INDEX = struct.Struct("<III")
VERSION = "3.0.6"


def modules(data):
    magic, version, count = struct.unpack_from("<4sII", data)
    if magic != b"PBSL" or version != 1 or 12 + count * INDEX.size > len(data):
        raise ValueError("Invalid shader table")
    for i in range(count):
        row = 12 + i * INDEX.size
        key, start, size = INDEX.unpack_from(data, row)
        name = data[key:data.index(b"\0", key)].decode()
        if start % 16 or size % 4 or start + size > len(data):
            raise ValueError("Invalid shader range")
        yield row, name, data[start:start + size]


def build(source, profile, compile_module):
    spec = json.loads((ROOT / "targets/f7-shaders.json").read_text())[VERSION]
    if hashlib.sha256(source).hexdigest() != spec["sha256"]:
        raise ValueError("The installed shader pack does not match version " + VERSION)
    raw = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(source)
    items = list(modules(raw))
    first = INDEX.unpack_from(raw, 12)[1]
    out = bytearray(raw[:first])
    changed = set()
    for row, name, blob in items:
        if name in spec["modules"]:
            blob = compile_module(name, blob, profile)
            changed.add(name)
        out.extend(bytes(-len(out) % 16))
        struct.pack_into("<II", out, row + 4, len(out), len(blob))
        out.extend(blob)
    if changed != set(spec["modules"]):
        raise ValueError("Expected indirect-lighting modules not found")
    packed = bytearray(lzma.compress(out, format=lzma.FORMAT_ALONE))
    struct.pack_into("<Q", packed, 5, len(out))
    decoded = lzma.decompress(packed, format=lzma.FORMAT_ALONE)
    if decoded != out:
        raise ValueError("Shader archive round-trip failed")
    for (_, name, before), (_, new_name, after) in zip(items, modules(decoded), strict=True):
        if name != new_name or (name in changed) != (before != after):
            raise ValueError("Unexpected module change: " + name)
    print(f"F7 {profile}: {len(changed)} indirect-lighting modules, {len(items)-len(changed)} unchanged", flush=True)
    return packed


def overlay(assets, output, packed):
    # Only the new pack is stored here. Every other asset stays in the installation.
    for subdir in ("", "Shaders_SPIRV"):
        base = output / subdir
        if base.is_symlink():
            raise ValueError(f"Unexpected link at {base}")
        base.mkdir(parents=True, exist_ok=True)
        for item in (assets / subdir).iterdir():
            if item.name == ("Shaders.pack" if subdir else "Shaders_SPIRV"):
                continue
            link = base / item.name
            if not link.is_symlink():
                link.symlink_to(item, target_is_directory=item.is_dir())
            if link.resolve() != item.resolve():
                raise ValueError(f"Unexpected asset path at {link}")
    folder = output / "Shaders_SPIRV"
    with tempfile.NamedTemporaryFile(dir=folder, delete=False) as tmp:
        tmp.write(packed)
    os.replace(tmp.name, folder / "Shaders.pack")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--f7", type=Path, default=ROOT.parent / "payback3-f7", help="Trusted F7 source checkout")
    parser.add_argument("--profile", choices=["Realistic", "Realistic+"], default="Realistic")
    parser.add_argument("--play", action="store_true")
    args = parser.parse_args()
    if not (args.f7 / "Graphics/generate.py").is_file():
        parser.error("Specify the payback3-f7 source folder with --f7")
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(args.f7.resolve()))
    from Graphics.generate import compile_module
    data = Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share").resolve()
    assets = data / "payback3/juego" / VERSION / "assets"
    dest = ROOT / "build-f7-shaders" / args.profile
    if not assets.is_dir():
        parser.error("Prepare Payback 3 UP from your APKs first")
    packed = build((assets / "Shaders_SPIRV/Shaders.pack").read_bytes(), args.profile, compile_module)
    overlay(assets, dest, packed)
    if args.play:
        os.environ["PB3_F7_ASSETS"] = str(dest)
        os.execv(ROOT / "payback3-up", ["payback3-up"])


if __name__ == "__main__":
    main()
