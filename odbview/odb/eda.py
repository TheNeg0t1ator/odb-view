"""Parse ``steps/<step>/eda/data``: layer list, nets (with feature IDs) and packages."""

from __future__ import annotations

import math
from dataclasses import dataclass, field

from .features import units_from_line
from .geom import arc_points
from .model import INCH_MM, Diagnostics, Net, Package, SubNet


@dataclass
class EdaData:
    layers: list[str] = field(default_factory=list)
    nets: list[Net] = field(default_factory=list)
    packages: list[Package] = field(default_factory=list)
    # raw fids per subnet: list parallel to net.subnets, entries (type, layer_idx, feature_idx)
    raw_fids: dict[int, list[tuple[str, int, int]]] = field(default_factory=dict)


def _circle(xc, yc, r) -> list[float]:
    pts = [xc + r, yc]
    pts += arc_points(xc + r, yc, xc + r, yc, xc, yc, False, tol=max(r * 0.01, 0.002))
    return pts


def parse_eda(text: str, diag: Diagnostics) -> EdaData:
    scale = INCH_MM
    d = EdaData()
    net: Net | None = None
    sub: SubNet | None = None
    pkg: Package | None = None
    in_pin = False
    contour: list[float] | None = None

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
            if kw == "LYR":
                d.layers += [n.lower() for n in t[1:]]
            elif kw == "NET":
                net = Net(len(d.nets), t[1] if len(t) > 1 else f"#{len(d.nets)}")
                d.nets.append(net)
                sub = None
                pkg = None
            elif kw == "SNT" and net is not None:
                kind = t[1].upper() if len(t) > 1 else "?"
                sub = SubNet(kind)
                if kind == "TOP" and len(t) >= 5:
                    sub.side = "top" if t[2].upper() == "T" else "bottom"
                    sub.comp = int(t[3])
                    sub.pin = int(t[4])
                elif kind == "TOE" and len(t) >= 3:  # toeprint subnet (older writers)
                    sub.kind = "TOE"
                net.subnets.append(sub)
                d.raw_fids[id(sub)] = []
            elif kw == "FID" and sub is not None:
                d.raw_fids[id(sub)].append((t[1].upper(), int(t[2]), int(t[3])))
            elif kw == "PKG":
                pkg = Package(len(d.packages), t[1] if len(t) > 1 else f"#{len(d.packages)}")
                d.packages.append(pkg)
                net = None
                sub = None
                in_pin = False
            elif kw == "PIN" and pkg is not None:
                in_pin = True
                pkg.pins.append((t[1], float(t[3]) * scale, float(t[4]) * scale))
            elif kw in ("RC", "CR", "SQ", "CT", "OB", "OS", "OC", "OE", "CE") and pkg is not None:
                if kw == "RC":
                    x, y, w, h = (float(v) * scale for v in t[1:5])
                    poly = [x, y, x + w, y, x + w, y + h, x, y + h, x, y]
                elif kw == "CR":
                    poly = _circle(float(t[1]) * scale, float(t[2]) * scale, float(t[3]) * scale)
                elif kw == "SQ":
                    xc, yc, hs = (float(v) * scale for v in t[1:4])
                    poly = [xc - hs, yc - hs, xc + hs, yc - hs, xc + hs, yc + hs, xc - hs, yc + hs, xc - hs, yc - hs]
                elif kw == "OB":
                    contour = [float(t[1]) * scale, float(t[2]) * scale]
                    continue
                elif kw == "OS" and contour is not None:
                    contour += [float(t[1]) * scale, float(t[2]) * scale]
                    continue
                elif kw == "OC" and contour is not None:
                    contour += arc_points(contour[-2], contour[-1], float(t[1]) * scale, float(t[2]) * scale,
                                          float(t[3]) * scale, float(t[4]) * scale,
                                          len(t) > 5 and t[5].upper() == "Y")
                    continue
                elif kw == "OE" and contour is not None:
                    poly, contour = contour, None
                else:
                    continue
                if not in_pin:  # pin outlines are not needed for display
                    pkg.outlines.append(poly)
            elif kw in ("HDR", "PRP", "FGR", "SNT", "FID", "PIN", "CT", "CE", "OB", "OS", "OC", "OE", "RC",
                        "CR", "SQ"):
                continue
            elif "=" in kw or kw.upper() == "U":
                u = units_from_line(line)
                if u:
                    scale = 1.0 if u == "mm" else INCH_MM
            else:
                diag.unknown_record("eda", kw)
        except (ValueError, IndexError):
            diag.warn("eda: malformed record")
    return d


def outline_is_degenerate(poly: list[float]) -> bool:
    return len(poly) < 6 or all(math.isclose(poly[0], v) for v in poly[0::2])
