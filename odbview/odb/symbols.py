"""Parse ODB++ standard symbol names (``r10``, ``rect20x30xr5``, ``thr40x30x45x4x8`` ...)."""

from __future__ import annotations

import math
import re

from .model import SymbolSpec

N = r"(\d+(?:\.\d+)?)"

# (regex, shape, indices of dims that are NOT lengths (angles / counts))
_RULES: list[tuple[re.Pattern, str, tuple[int, ...]]] = [
    (re.compile(rf"^r{N}$"), "round", ()),
    (re.compile(rf"^s{N}$"), "square", ()),
    (re.compile(rf"^rect{N}x{N}xr{N}(?:x\d+)?$"), "rrect", ()),
    (re.compile(rf"^rect{N}x{N}xc{N}(?:x\d+)?$"), "crect", ()),
    (re.compile(rf"^rect{N}x{N}$"), "rect", ()),
    (re.compile(rf"^oval_h{N}x{N}$"), "oval", ()),
    (re.compile(rf"^oval{N}x{N}$"), "oval", ()),
    (re.compile(rf"^di{N}x{N}$"), "diamond", ()),
    (re.compile(rf"^oct{N}x{N}x{N}$"), "oct", ()),
    (re.compile(rf"^donut_r{N}x{N}$"), "donut_r", ()),
    (re.compile(rf"^donut_s{N}x{N}$"), "donut_s", ()),
    (re.compile(rf"^hex_l{N}x{N}x{N}$"), "hex_l", ()),
    (re.compile(rf"^hex_s{N}x{N}x{N}$"), "hex_s", ()),
    (re.compile(rf"^bfr{N}$"), "bfr", ()),
    (re.compile(rf"^bfs{N}$"), "bfs", ()),
    (re.compile(rf"^tri{N}x{N}$"), "tri", ()),
    (re.compile(rf"^el{N}x{N}$"), "ellipse", ()),
    (re.compile(rf"^(?:thr|ths){N}x{N}x{N}x{N}x{N}$"), "thermal_r", (2, 3)),
    (re.compile(rf"^(?:s_ths|s_tho|s_thr|sr_ths){N}x{N}x{N}x{N}x{N}$"), "thermal_s", (2, 3)),
    (re.compile(rf"^hole{N}x[pnv]x{N}x{N}$"), "round", ()),
    (re.compile(rf"^null{N}$"), "null", ()),
]


def _extent(shape: str, d: tuple) -> float:
    if shape in ("round", "bfr", "donut_r", "thermal_r"):
        return d[0] / 2
    if shape in ("square", "bfs", "donut_s", "thermal_s"):
        return d[0] * math.sqrt(2) / 2
    if shape == "null":
        return 0.0
    if len(d) >= 2:
        return math.hypot(d[0], d[1]) / 2
    return 0.0


def parse_symbol(name: str, factor: float) -> SymbolSpec:
    """factor converts symbol units (mil or micron) to mm."""
    n = name.strip().lower()
    for rx, shape, raw_idx in _RULES:
        m = rx.match(n)
        if m:
            dims = tuple(float(g) * (1.0 if i in raw_idx else factor) for i, g in enumerate(m.groups()))
            if shape == "round" and n.startswith("hole"):
                dims = dims[:1]
            return SymbolSpec(name, shape, dims, _extent(shape, dims))
    return SymbolSpec(name, "unknown", (), 0.0)


def symbol_family(name: str) -> str:
    """Alphabetic prefix of a symbol name; safe to print (no dimensions/user names)."""
    m = re.match(r"[a-z_]+", name.lower())
    return m.group(0)[:12] if m else "?"
