"""Cross-check the merged target, launcher metadata and F7 bindings without a game."""
from collections import Counter
from pathlib import Path
import re
import sys
import tomllib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/py"))
import meta  # noqa: E402


def require(condition, message):
    if not condition:
        raise SystemExit(f"F7 target check failed: {message}")


def compare(label, expected, actual):
    changed = sorted(k for k in expected.keys() | actual.keys() if expected.get(k) != actual.get(k))
    require(not changed, f"{label} differ for {', '.join(changed)}")


def check(target_path, meta_path):
    with target_path.open("rb") as source:
        doc = tomllib.load(source)
    header, sections = meta.leer(meta_path)
    target = doc["target"]
    require(header["version"] == target["version"] and header["so_sha256"] == target["sha256"]
            and int(header["so_bytes"]) == target["size"], "TOML and metadata describe different game builds")
    for line in meta_path.read_text().splitlines():
        if line.startswith("["):
            name, count = line.split()
            require(len(sections[name[1:-1]]) == int(count), f"stale count in {name}")

    # The launcher reads .meta, while the runtime headers are generated from TOML.
    # Exported names are resolved dynamically and intentionally absent from .meta.
    values = {n: int(addr, 0) for n, addr, _ in sections["valores"]}
    require(len(values) == len(sections["valores"]), "duplicate metadata value")
    cached = {}
    for section in ("functions", "datos", "campos", "puntos", "enganches", "frases"):
        for name, spec in doc[section].items():
            if "export" not in spec:
                cached[name] = next(spec[key] for key in ("addr", "valor", "id") if key in spec)
    compare("cached values", cached, values)

    expected = {}
    occupied = {}
    for name, spec in doc["enganches"].items():
        addr = spec["addr"]
        require(addr not in occupied, f"{name} shares a hook site with {occupied.get(addr)}")
        occupied[addr] = name
        dest = spec["destino"]
        if dest not in ("-", "ret"):
            require(dest in doc["puntos"], f"unknown destination {dest} for {name}")
            dest = hex(doc["puntos"][dest]["addr"])
        expected[name] = (addr, dest)
    hooks = {name: (int(addr, 0), dest) for addr, name, dest in sections["enganches"]}
    require(len(hooks) == len(sections["enganches"]), "duplicate metadata hook")
    compare("hook addresses or destinations", expected, hooks)

    bindings = (ROOT / "tools/run/f7_bindings.inc").read_text()
    registered = Counter(re.findall(r"^\s*F7_HOOK\(\s*(\w+)\s*,", bindings, re.M))
    require(registered, "no F7 bindings found")
    compare("F7 registrations", Counter(k for k in expected if k.startswith("f7_")), registered)
    print(f"F7 target {target['version']}: {len(registered)} F7 bindings, {len(hooks)} hooks, {len(values)} cached values OK")


if __name__ == "__main__":
    check(Path(sys.argv[1]), Path(sys.argv[2]))
