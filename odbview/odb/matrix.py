"""Parse ``matrix/matrix`` and work out which side each layer belongs to."""

from __future__ import annotations

from .model import COPPER_TYPES, Layer


def parse_matrix(text: str) -> tuple[list[str], list[Layer]]:
    steps: list[tuple[int, str]] = []
    layers: list[Layer] = []
    block: str | None = None
    vals: dict[str, str] = {}
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.endswith("{"):
            block = line[:-1].strip().upper()
            vals = {}
            continue
        if line == "}":
            if block == "STEP" and "name" in vals:
                steps.append((int(vals.get("col", "0") or 0), vals["name"]))
            elif block == "LAYER" and "name" in vals:
                layers.append(Layer(
                    name=vals["name"],
                    type=vals.get("type", "").upper(),
                    context=vals.get("context", "BOARD").upper(),
                    polarity=vals.get("polarity", "POSITIVE").upper(),
                    row=int(vals.get("row", "0") or 0),
                    start_name=vals.get("start_name", ""),
                    end_name=vals.get("end_name", ""),
                    side=_side_value(vals.get("side", "")),
                ))
            block = None
            continue
        if "=" in line and block:
            k, v = line.split("=", 1)
            vals[k.strip().lower()] = v.strip()
    layers.sort(key=lambda l: l.row)
    assign_sides(layers)
    return [n for _c, n in sorted(steps)], layers


def _side_value(v: str) -> str | None:
    v = v.strip().upper()
    if v == "TOP":
        return "top"
    if v in ("BOTTOM", "BOT"):
        return "bottom"
    if v == "INNER":
        return "inner"
    return None


def assign_sides(layers: list[Layer]) -> None:
    board = [l for l in layers if l.context == "BOARD"]
    copper_rows = [l.row for l in board if l.type in COPPER_TYPES]
    first = min(copper_rows) if copper_rows else None
    last = max(copper_rows) if copper_rows else None
    for l in layers:
        if l.side:  # explicit SIDE= in matrix (ODB++ v8)
            continue
        if l.context != "BOARD":
            l.side = None
            continue
        name = l.key
        if l.type in COPPER_TYPES:
            if l.row == first:
                l.side = "top"
            elif l.row == last:
                l.side = "bottom"
            else:
                l.side = "inner"
        elif l.type in ("DRILL", "ROUT"):
            l.side = "both"
        elif l.type == "COMPONENT" and ("bot" in name or "top" in name):
            l.side = "bottom" if "bot" in name else "top"
        elif first is None:
            l.side = None
        elif l.row < first:
            l.side = "top"
        elif l.row > last:
            l.side = "bottom"
        else:
            l.side = "inner"
