"""Parse ``comp_+_top/components`` style files and place package outlines."""

from __future__ import annotations

import math

from .features import units_from_line
from .geom import rotate_point
from .model import INCH_MM, Component, Diagnostics, Package, Pin

_BOM_KEYWORDS = {"CPN", "PKG", "IPN", "DSC", "VPL", "VND", "MPN", "VPN", "QLF", "BOM", "EXT", "FID", "TOE"}


def parse_components(text: str, side: str, layer_key: str, diag: Diagnostics) -> list[Component]:
    scale = INCH_MM
    comps: list[Component] = []
    cur: Component | None = None
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line[0] in "#@&":
            continue
        head = line.split(";", 1)[0]
        t = head.split()
        if not t:
            continue
        kw = t[0]
        try:
            if kw == "CMP":
                cur = Component(
                    side=side, index=len(comps),
                    refdes=t[6] if len(t) > 6 else f"#{len(comps)}",
                    part=" ".join(t[7:]) if len(t) > 7 else "",
                    pkg_ref=int(t[1]), x=float(t[2]) * scale, y=float(t[3]) * scale,
                    rot=float(t[4]), mirror=t[5].upper() == "M", layer_key=layer_key,
                )
                comps.append(cur)
            elif kw == "TOP":
                if cur is None:
                    continue
                idx = int(t[1])
                cur.pins.append(Pin(
                    index=idx,
                    name=t[8] if len(t) > 8 else str(idx),
                    x=float(t[2]) * scale, y=float(t[3]) * scale,
                    net=int(t[6]) if len(t) > 6 else -1,
                    subnet=int(t[7]) if len(t) > 7 else -1,
                ))
            elif kw == "PRP":
                if cur is not None and len(t) > 1:
                    q1, q2 = line.find("'"), line.rfind("'")
                    cur.props[t[1]] = line[q1 + 1:q2] if q2 > q1 else " ".join(t[2:])
            elif "=" in kw or kw.upper() == "U":
                u = units_from_line(line)
                if u:
                    scale = 1.0 if u == "mm" else INCH_MM
            elif kw.upper() in _BOM_KEYWORDS:
                continue
            else:
                diag.unknown_record("components", kw)
        except (ValueError, IndexError):
            diag.warn("components: malformed record")
    return comps


def comp_point(comp: Component, u: float, v: float, xform=None) -> tuple[float, float]:
    mirror, cw = xform if xform is not None else comp.xform
    x, y = rotate_point(u, v, comp.rot, mirror, cw)
    return comp.x + x, comp.y + y


def place_component(comp: Component, pkg: Package | None, diag: Diagnostics) -> None:
    """Choose the outline transform that best maps package pins onto the real pins.

    ODB++ writers disagree on rotation direction for bottom-side parts, so
    instead of trusting one convention we test the four candidates against the
    absolute pin coordinates stored in the components file.
    """
    comp.package = pkg
    default = (comp.mirror, True)
    best = default
    if pkg and pkg.pins and comp.pins:
        best_err = math.inf
        for cand in (default, (comp.mirror, False), (not comp.mirror, True), (not comp.mirror, False)):
            err = 0.0
            n = 0
            for p in comp.pins:
                if 0 <= p.index < len(pkg.pins):
                    _n, u, v = pkg.pins[p.index]
                    x, y = comp_point(comp, u, v, cand)
                    err += (x - p.x) ** 2 + (y - p.y) ** 2
                    n += 1
            if n and err < best_err - 1e-9:
                best_err, best = err, cand
        if best != default:
            diag.warn("component outline orientation corrected from pin positions")
    comp.xform = best

    xs: list[float] = [p.x for p in comp.pins]
    ys: list[float] = [p.y for p in comp.pins]
    comp.outlines = []
    if pkg:
        for poly in pkg.outlines:
            w: list[float] = []
            for i in range(0, len(poly), 2):
                x, y = comp_point(comp, poly[i], poly[i + 1])
                w += [x, y]
            comp.outlines.append(w)
            xs += w[0::2]
            ys += w[1::2]
    if not xs:
        xs, ys = [comp.x], [comp.y]
    pad = 0.25
    comp.bbox = (min(xs) - pad, min(ys) - pad, max(xs) + pad, max(ys) + pad)
