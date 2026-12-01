"""Qt-free geometry helpers (mm, Y up)."""

from __future__ import annotations

import math


def arc_points(xs, ys, xe, ye, xc, yc, cw, tol=0.005) -> list[float]:
    """Flatten an arc to points (flat list, excluding the start point)."""
    r = math.hypot(xs - xc, ys - yc)
    if r <= 1e-9:
        return [xe, ye]
    a0 = math.atan2(ys - yc, xs - xc)
    a1 = math.atan2(ye - yc, xe - xc)
    if abs(xs - xe) < 1e-9 and abs(ys - ye) < 1e-9:
        sweep = 2 * math.pi
    elif cw:
        sweep = (a0 - a1) % (2 * math.pi)
    else:
        sweep = (a1 - a0) % (2 * math.pi)
    if sweep <= 1e-12:
        sweep = 2 * math.pi
    step = 2 * math.acos(max(-1.0, 1 - tol / r)) if r > tol else math.pi / 4
    step = min(max(step, math.pi / 90), math.pi / 12)
    n = max(2, min(360, math.ceil(sweep / step)))
    sign = -1 if cw else 1
    pts: list[float] = []
    for i in range(1, n):
        a = a0 + sign * sweep * i / n
        pts += [xc + r * math.cos(a), yc + r * math.sin(a)]
    pts += [xe, ye]
    return pts


def rotate_point(u, v, angle_deg, mirror, cw=True):
    """ODB transform of a local point: mirror X, then rotate (clockwise by default)."""
    if mirror:
        u = -u
    a = math.radians(angle_deg)
    c, s = math.cos(a), math.sin(a)
    if cw:
        return u * c + v * s, -u * s + v * c
    return u * c - v * s, u * s + v * c


def feature_bbox(f, symbols) -> tuple[float, float, float, float] | None:
    k = f.kind
    if k == "P":
        e = symbols[f.sym].extent if 0 <= f.sym < len(symbols) else 0.0
        return (f.x - e, f.y - e, f.x + e, f.y + e)
    if k == "L":
        w = (symbols[f.sym].line_width if 0 <= f.sym < len(symbols) else 0.0) / 2
        return (min(f.xs, f.xe) - w, min(f.ys, f.ye) - w, max(f.xs, f.xe) + w, max(f.ys, f.ye) + w)
    if k == "A":
        w = (symbols[f.sym].line_width if 0 <= f.sym < len(symbols) else 0.0) / 2
        r = math.hypot(f.xs - f.xc, f.ys - f.yc) + w
        return (f.xc - r, f.yc - r, f.xc + r, f.yc + r)
    if k == "S":
        xs = [p for _h, pts in f.contours for p in pts[0::2]]
        ys = [p for _h, pts in f.contours for p in pts[1::2]]
        if not xs:
            return None
        return (min(xs), min(ys), max(xs), max(ys))
    if k == "T":
        L = max(f.xsize * max(1, len(f.text)), f.ysize)
        return (f.x - L, f.y - L, f.x + L, f.y + L)
    return None


def features_bbox(features, symbols):
    x0 = y0 = math.inf
    x1 = y1 = -math.inf
    for f in features:
        b = feature_bbox(f, symbols)
        if b is None:
            continue
        x0, y0 = min(x0, b[0]), min(y0, b[1])
        x1, y1 = max(x1, b[2]), max(y1, b[3])
    if x0 == math.inf:
        return None
    return (x0, y0, x1, y1)
