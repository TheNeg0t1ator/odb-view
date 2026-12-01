"""Turn model features into QPainterPaths.

Scene coordinates are model millimetres with Y negated (Qt is Y-down), so the
board is drawn the right way up with an unmirrored view transform.
"""

from __future__ import annotations

import math
import os

from PySide6.QtCore import QPointF, QRectF, Qt
from PySide6.QtGui import QFont, QFontMetricsF, QPainterPath, QPainterPathStroker, QPolygonF, QTransform

from ..odb.geom import arc_points
from ..odb.model import Job, Layer, SymbolSpec

FLIP_Y = QTransform(1, 0, 0, -1, 0, 0)


def pad_transform(x: float, y: float, angle: float, mirror: bool) -> QTransform:
    """local symbol coords (Y up) -> scene: mirror X, rotate clockwise, translate, flip Y."""
    a = math.radians(angle)
    c, s = math.cos(a), math.sin(a)
    mu = -1.0 if mirror else 1.0
    return QTransform(c * mu, s * mu, s, -c, x, -y)


def _poly(pts) -> QPainterPath:
    p = QPainterPath()
    p.addPolygon(QPolygonF([QPointF(x, y) for x, y in pts]))
    p.closeSubpath()
    return p


_UP = QTransform.fromScale(1000.0, 1000.0)
_DOWN = QTransform.fromScale(0.001, 0.001)


def _sub(a: QPainterPath, b: QPainterPath) -> QPainterPath:
    """Boolean ops in micron space: Qt flattens curves with an absolute tolerance."""
    return _DOWN.map(_UP.map(a).subtracted(_UP.map(b)))


def _uni(a: QPainterPath, b: QPainterPath) -> QPainterPath:
    return _DOWN.map(_UP.map(a).united(_UP.map(b)))


def _signed_area(poly: QPolygonF) -> float:
    s = 0.0
    n = poly.size()
    for i in range(n):
        p, q = poly.at(i), poly.at((i + 1) % n)
        s += p.x() * q.y() - q.x() * p.y()
    return s / 2


def winding_normalized(path: QPainterPath) -> QPainterPath:
    """Re-orient contours so the path renders the same with WindingFill.

    Qt boolean results rely on OddEvenFill. Pads that share one group path are
    filled with WindingFill (so overlapping pads union instead of XOR), which
    requires outer contours and holes to have opposite, consistent orientation.
    """
    polys = [p for p in _UP.map(path).simplified().toSubpathPolygons() if p.size() >= 3]
    out = QPainterPath()
    out.setFillRule(Qt.WindingFill)
    for i, poly in enumerate(polys):
        probe = poly.at(0)
        depth = sum(1 for j, other in enumerate(polys) if j != i and other.containsPoint(probe, Qt.OddEvenFill))
        area = _signed_area(poly)
        if (depth % 2 == 0) != (area > 0):
            poly = QPolygonF(list(reversed([poly.at(k) for k in range(poly.size())])))
        out.addPolygon(_DOWN.map(poly))
        out.closeSubpath()
    return out


def _flat_poly(flat: list[float], close=True) -> QPolygonF:
    pts = [QPointF(flat[i], -flat[i + 1]) for i in range(0, len(flat) - 1, 2)]
    if close and pts and pts[0] != pts[-1]:
        pts.append(pts[0])
    return QPolygonF(pts)


class Cell:
    """Draw groups for the features whose centre lies in one grid cell.

    Qt's anti-aliased rasterizer gets dramatically slower with path size (one
    path of 40k pads: 7 s; 2k paths of 20 pads: 0.1 s), so groups are kept small
    by splitting every layer into a spatial grid. The grid also lets paint()
    skip everything outside the exposed area.
    """

    __slots__ = ("fills", "strokes", "surfaces", "_open", "bounds")

    FILL_CHUNK = 24  # shapes per fill path
    STROKE_CHUNK = 64  # segments per stroke path

    def __init__(self):
        self.fills: list[QPainterPath] = []  # WindingFill, one symbol/mirror per path
        self.strokes: list[tuple[tuple, QPainterPath]] = []  # ((width, square), open polylines)
        self.surfaces: list[QPainterPath] = []  # OddEvenFill each
        self._open: dict = {}  # build-time: key -> [path, count]
        self.bounds = None  # optional (fills, strokes, surfaces) bounding rects for culling

    def fill_path(self, key) -> QPainterPath:
        slot = self._open.get(key)
        if slot is None or slot[1] >= self.FILL_CHUNK:
            p = QPainterPath()
            p.setFillRule(Qt.WindingFill)
            self.fills.append(p)
            slot = self._open[key] = [p, 0]
        slot[1] += 1
        return slot[0]

    def stroke_path(self, key) -> QPainterPath:
        k = ("s", key)
        slot = self._open.get(k)
        if slot is None or slot[1] >= self.STROKE_CHUNK:
            p = QPainterPath()
            self.strokes.append((key, p))
            slot = self._open[k] = [p, 0]
        slot[1] += 1
        return slot[0]

    def finish(self, with_bounds: bool = False) -> None:
        self._open = {}
        if with_bounds:
            self.bounds = (
                [p.boundingRect() for p in self.fills],
                [p.boundingRect().adjusted(-k[0], -k[0], k[0], k[0]) for k, p in self.strokes],
                [p.boundingRect() for p in self.surfaces],
            )


class Run:
    """Consecutive features of one polarity, bucketed into grid cells."""

    __slots__ = ("neg", "cells", "large")

    def __init__(self, neg: bool):
        self.neg = neg
        self.cells: dict[tuple[int, int], Cell] = {}
        self.large = Cell()  # features bigger than a cell, always drawn

    def cell(self, key) -> Cell:
        c = self.cells.get(key)
        if c is None:
            c = self.cells[key] = Cell()
        return c


class LayerGeom:
    __slots__ = ("runs", "rect", "x0", "y0", "cs", "nx", "ny")

    def __init__(self, runs, rect, x0, y0, cs, nx, ny):
        self.runs, self.rect = runs, rect
        self.x0, self.y0, self.cs, self.nx, self.ny = x0, y0, cs, nx, ny

    def visible_cells(self, run: Run, r: QRectF):
        """Cells of ``run`` that can touch scene rect ``r``.

        Features in cells are at most one cell in size, so they overhang their
        cell by at most half a cell.
        """
        cs = self.cs
        m = cs / 2
        i0 = max(0, int((r.left() - m - self.x0) // cs))
        i1 = min(self.nx - 1, int((r.right() + m - self.x0) // cs))
        j0 = max(0, int((r.top() - m - self.y0) // cs))
        j1 = min(self.ny - 1, int((r.bottom() + m - self.y0) // cs))
        if i1 < i0 or j1 < j0:
            return ()
        if (i1 - i0 + 1) * (j1 - j0 + 1) >= len(run.cells):
            return run.cells.values()
        get = run.cells.get
        return [c for i in range(i0, i1 + 1) for j in range(j0, j1 + 1) if (c := get((i, j))) is not None]


def _center_size(f, symbols) -> tuple[float, float, float]:
    """Feature centre in scene coords and its size (mm)."""
    k = f.kind
    if k == "P":
        e = symbols[f.sym].extent if 0 <= f.sym < len(symbols) else 0.0
        return f.x, -f.y, 2 * e
    if k == "L":
        return (f.xs + f.xe) / 2, -(f.ys + f.ye) / 2, abs(f.xe - f.xs) + abs(f.ye - f.ys)
    if k == "A":
        r = math.hypot(f.xs - f.xc, f.ys - f.yc)
        return f.xc, -f.yc, 2 * r
    if k == "S":
        xs = [v for _h, pts in f.contours for v in pts[0::2]]
        ys = [v for _h, pts in f.contours for v in pts[1::2]]
        if not xs:
            return 0.0, 0.0, 0.0
        return (min(xs) + max(xs)) / 2, -(min(ys) + max(ys)) / 2, max(max(xs) - min(xs), max(ys) - min(ys))
    if k == "T":
        return f.x, -f.y, f.xsize * max(1, len(f.text)) + f.ysize
    return 0.0, 0.0, 0.0


class GeometryBuilder:
    def __init__(self, job: Job):
        self.job = job
        self._sym_cache: dict[tuple, QPainterPath] = {}
        self._user_stack: set[str] = set()
        self._font = QFont("Arial")
        self._font.setPixelSize(100)
        fm = QFontMetricsF(self._font)
        self._cap = fm.capHeight() or fm.ascent() * 0.7
        self._adv = fm.horizontalAdvance("M") * 0.8 or 60.0

    # ---------------------------------------------------------------- symbols
    def symbol_path(self, spec: SymbolSpec) -> QPainterPath:
        key = (spec.shape, spec.dims, spec.name.lower() if spec.shape == "user" else "")
        p = self._sym_cache.get(key)
        if p is None:
            p = self._make_symbol(spec)
            self._sym_cache[key] = p
        return p

    def _make_symbol(self, spec: SymbolSpec) -> QPainterPath:
        d = spec.dims
        sh = spec.shape
        p = QPainterPath()
        if sh == "round":
            p.addEllipse(QPointF(0, 0), d[0] / 2, d[0] / 2)
        elif sh == "square":
            p.addRect(QRectF(-d[0] / 2, -d[0] / 2, d[0], d[0]))
        elif sh == "rect":
            p.addRect(QRectF(-d[0] / 2, -d[1] / 2, d[0], d[1]))
        elif sh == "rrect":
            r = min(d[2], d[0] / 2, d[1] / 2)
            p.addRoundedRect(QRectF(-d[0] / 2, -d[1] / 2, d[0], d[1]), r, r)
        elif sh in ("crect", "oct"):
            w, h, r = d[0] / 2, d[1] / 2, min(d[2], d[0] / 2, d[1] / 2)
            p = _poly([(-w + r, -h), (w - r, -h), (w, -h + r), (w, h - r), (w - r, h), (-w + r, h), (-w, h - r),
                       (-w, -h + r)])
        elif sh == "oval":
            r = min(d[0], d[1]) / 2
            p.addRoundedRect(QRectF(-d[0] / 2, -d[1] / 2, d[0], d[1]), r, r)
        elif sh == "ellipse":
            p.addEllipse(QPointF(0, 0), d[0] / 2, d[1] / 2)
        elif sh == "diamond":
            p = _poly([(0, -d[1] / 2), (d[0] / 2, 0), (0, d[1] / 2), (-d[0] / 2, 0)])
        elif sh == "donut_r":
            outer, inner = QPainterPath(), QPainterPath()
            outer.addEllipse(QPointF(0, 0), d[0] / 2, d[0] / 2)
            inner.addEllipse(QPointF(0, 0), d[1] / 2, d[1] / 2)
            p = winding_normalized(_sub(outer, inner))
        elif sh == "donut_s":
            outer, inner = QPainterPath(), QPainterPath()
            outer.addRect(QRectF(-d[0] / 2, -d[0] / 2, d[0], d[0]))
            inner.addRect(QRectF(-d[1] / 2, -d[1] / 2, d[1], d[1]))
            p = winding_normalized(_sub(outer, inner))
        elif sh == "hex_l":
            w, h, r = d[0] / 2, d[1] / 2, d[2]
            p = _poly([(-w, 0), (-w + r, h), (w - r, h), (w, 0), (w - r, -h), (-w + r, -h)])
        elif sh == "hex_s":
            w, h, r = d[0] / 2, d[1] / 2, d[2]
            p = _poly([(0, -h), (w, -h + r), (w, h - r), (0, h), (-w, h - r), (-w, -h + r)])
        elif sh == "tri":
            p = _poly([(-d[0] / 2, -d[1] / 2), (d[0] / 2, -d[1] / 2), (0, d[1] / 2)])
        elif sh == "bfr":
            r = d[0] / 2
            p = _poly([(0, 0)] + [(r * math.cos(a), r * math.sin(a)) for a in
                                  [i * math.pi / 32 for i in range(17)]])
            p.addPath(_poly([(0, 0)] + [(r * math.cos(a), r * math.sin(a)) for a in
                                        [math.pi + i * math.pi / 32 for i in range(17)]]))
        elif sh == "bfs":
            h = d[0] / 2
            p.addRect(QRectF(0, 0, h, h))
            p.addRect(QRectF(-h, -h, h, h))
        elif sh in ("thermal_r", "thermal_s"):
            od, idd, ang, num, gap = d
            outer, inner = QPainterPath(), QPainterPath()
            if sh == "thermal_r":
                outer.addEllipse(QPointF(0, 0), od / 2, od / 2)
                inner.addEllipse(QPointF(0, 0), idd / 2, idd / 2)
            else:
                outer.addRect(QRectF(-od / 2, -od / 2, od, od))
                inner.addRect(QRectF(-idd / 2, -idd / 2, idd, idd))
            spokes = QPainterPath()
            n = max(1, int(num))
            for k in range(n):
                a = math.radians(ang + k * 360.0 / n)
                dx, dy = math.cos(a), math.sin(a)
                nx, ny = -dy * gap / 2, dx * gap / 2
                L = od
                spokes.addPath(_poly([(nx, ny), (nx + dx * L, ny + dy * L), (-nx + dx * L, -ny + dy * L),
                                      (-nx, -ny)]))
            p = winding_normalized(_sub(_sub(outer, inner), spokes))
        elif sh == "user":
            p = self._user_symbol(spec.name)
        # null / unknown -> empty path
        p.setFillRule(Qt.WindingFill)
        return p

    def _user_symbol(self, name: str) -> QPainterPath:
        key = name.lower()
        ff = self.job.user_symbols.get(key)
        if ff is None or key in self._user_stack:
            return QPainterPath()
        self._user_stack.add(key)
        try:
            res = QPainterPath()
            for i, f in enumerate(ff.features):
                fp = self.feature_path(ff.symbols, f)
                if fp.isEmpty():
                    continue
                if i > 400:  # very large user symbol: skip boolean ops
                    res.addPath(fp)
                elif f.neg:
                    res = _sub(res, fp)
                else:
                    res = _uni(res, fp)
            return winding_normalized(FLIP_Y.map(res))  # scene -> local (Y up)
        finally:
            self._user_stack.discard(key)

    # --------------------------------------------------------------- features
    def text_path(self, t) -> QPainterPath:
        gp = QPainterPath()
        gp.addText(0, 0, self._font, t.text)
        sx = t.xsize / self._adv
        sy = t.ysize / self._cap
        local = QTransform(sx, 0, 0, -sy, 0, 0)  # glyph (Y down) -> local (Y up)
        return (local * pad_transform(t.x, t.y, t.angle, t.mirror)).map(gp)

    def _stroke(self, path: QPainterPath, width: float, square: bool) -> QPainterPath:
        st = QPainterPathStroker()
        st.setWidth(max(width, 1e-4))
        st.setCapStyle(Qt.SquareCap if square else Qt.RoundCap)
        st.setJoinStyle(Qt.RoundJoin)
        return st.createStroke(path)

    def feature_path(self, symbols: list[SymbolSpec], f) -> QPainterPath:
        """Filled area of a single feature in scene coordinates (for highlight / hit tests)."""
        k = f.kind
        spec = symbols[f.sym] if k in "PLA" and 0 <= f.sym < len(symbols) else None
        if k == "P":
            if spec is None:
                return QPainterPath()
            return pad_transform(f.x, f.y, f.angle, f.mirror).map(self.symbol_path(spec))
        if k in "LA":
            w = spec.line_width if spec else 0.0
            sq = spec is not None and spec.shape == "square"
            path = QPainterPath(QPointF(f.xs, -f.ys))
            if k == "L":
                if f.xs == f.xe and f.ys == f.ye:
                    path.lineTo(QPointF(f.xe + 1e-6, -f.ye))
                else:
                    path.lineTo(QPointF(f.xe, -f.ye))
            else:
                pts = arc_points(f.xs, f.ys, f.xe, f.ye, f.xc, f.yc, f.cw)
                for i in range(0, len(pts), 2):
                    path.lineTo(QPointF(pts[i], -pts[i + 1]))
            return self._stroke(path, w, sq)
        if k == "S":
            return self.surface_path(f)
        if k == "T":
            return self.text_path(f)
        return QPainterPath()

    @staticmethod
    def surface_path(f) -> QPainterPath:
        p = QPainterPath()
        p.setFillRule(Qt.OddEvenFill)
        for _hole, pts in f.contours:
            p.addPolygon(_flat_poly(pts))
            p.closeSubpath()
        return p

    # ------------------------------------------------------------------ layer
    def layer_geometry(self, features, symbols: list[SymbolSpec], per_cell: int = 25) -> LayerGeom:
        cs_info = [_center_size(f, symbols) if f.kind != "X" else None for f in features]
        pts = [c for c in cs_info if c is not None]
        if not pts:
            return LayerGeom([], QRectF(), 0.0, 0.0, 1.0, 1, 1)
        x0 = min(c[0] for c in pts)
        x1 = max(c[0] for c in pts)
        y0 = min(c[1] for c in pts)
        y1 = max(c[1] for c in pts)
        w, h = max(x1 - x0, 1e-3), max(y1 - y0, 1e-3)
        ncells = max(1, len(pts) // per_cell)
        cs = max(math.sqrt(w * h / ncells), max(w, h) / 256, 0.05)
        nx, ny = int(w // cs) + 1, int(h // cs) + 1
        big = cs  # anything larger goes to the run's "large" bucket (culled by its own bounds)
        maxsize = 0.0

        runs: list[Run] = []
        run: Run | None = None
        sym_paths: dict[int, QPainterPath] = {}
        for f, info in zip(features, cs_info):
            if info is None:
                continue
            k = f.kind
            if run is None or run.neg != f.neg:
                run = Run(f.neg)
                runs.append(run)
            cx, cy, size = info
            if size > big:
                cell = run.large
                maxsize = max(maxsize, size)
            else:
                cell = run.cell((int((cx - x0) // cs), int((cy - y0) // cs)))
            if k == "P":
                sp = sym_paths.get(f.sym)
                if sp is None:
                    sp = self.symbol_path(symbols[f.sym]) if 0 <= f.sym < len(symbols) else QPainterPath()
                    sym_paths[f.sym] = sp
                if sp.isEmpty():
                    continue
                cell.fill_path((f.sym, f.mirror)).addPath(pad_transform(f.x, f.y, f.angle, f.mirror).map(sp))
            elif k == "L" or k == "A":
                spec = symbols[f.sym] if 0 <= f.sym < len(symbols) else None
                lw = spec.line_width if spec else 0.0
                g = cell.stroke_path((round(lw, 6), spec is not None and spec.shape == "square"))
                if k == "L":
                    if f.xs == f.xe and f.ys == f.ye:  # dot
                        g.moveTo(f.xs, -f.ys)
                        g.lineTo(f.xs + max(lw, 1e-3) * 1e-3, -f.ys)
                    else:
                        g.moveTo(f.xs, -f.ys)
                        g.lineTo(f.xe, -f.ye)
                else:
                    apts = arc_points(f.xs, f.ys, f.xe, f.ye, f.xc, f.yc, f.cw)
                    g.moveTo(f.xs, -f.ys)
                    for i in range(0, len(apts), 2):
                        g.lineTo(apts[i], -apts[i + 1])
            elif k == "S":
                cell.surfaces.append(self.surface_path(f))
            elif k == "T":
                cell.fill_path(("text", f.mirror)).addPath(self.text_path(f))
        for r in runs:
            for c in r.cells.values():
                c.finish()
            r.large.finish(with_bounds=True)
        m = max(cs * 2, maxsize)
        rect = QRectF(x0 - m, y0 - m, w + 2 * m, h + 2 * m)
        return LayerGeom(runs, rect, x0, y0, cs, nx, ny)

    def component_chunks(self, comps, per_chunk: int = 25) -> tuple[list, QRectF]:
        """Spatially grouped [(rect, outline path, pin path)] for a component layer."""
        if not comps:
            return [], QRectF()
        xs = [(c.bbox[0] + c.bbox[2]) / 2 for c in comps]
        ys = [-(c.bbox[1] + c.bbox[3]) / 2 for c in comps]
        x0, y0 = min(xs), min(ys)
        w, h = max(max(xs) - x0, 1e-3), max(max(ys) - y0, 1e-3)
        cs = max(math.sqrt(w * h / max(1, len(comps) // per_chunk)), 0.5)
        buckets: dict[tuple[int, int], list] = {}
        for c, cx, cy in zip(comps, xs, ys):
            buckets.setdefault((int((cx - x0) // cs), int((cy - y0) // cs)), []).append(c)
        chunks = []
        total = QRectF()
        for group in buckets.values():
            outline = QPainterPath()
            pin_cell = Cell()  # keeps pin paths small (see Cell docstring)
            rect = QRectF()
            for c in group:
                for poly in c.outlines:
                    outline.addPolygon(_flat_poly(poly))
                bx0, by0, bx1, by1 = c.bbox
                br = QRectF(bx0, -by1, bx1 - bx0, by1 - by0)
                if not c.outlines:
                    outline.addRect(br)
                for p in c.pins:
                    pin_cell.fill_path("pin").addEllipse(QPointF(p.x, -p.y), 0.15, 0.15)
                rect = rect.united(br)
            chunks.append((rect, outline, pin_cell.fills))
            total = total.united(rect)
        return chunks, total

    def profile_path(self) -> QPainterPath:
        step = self.job.step
        p = QPainterPath()
        if not step.profile:
            return p
        for f in step.profile.features:
            if f.kind == "S":
                for _h, pts in f.contours:
                    p.addPolygon(_flat_poly(pts))
            elif f.kind in "LA":
                p.addPath(self.feature_path(step.profile.symbols, f))
        return p


def ensure_gui_app():
    """Text glyph paths need a QGuiApplication; create a headless one if needed."""
    from PySide6.QtGui import QGuiApplication

    app = QGuiApplication.instance()
    if app is None:
        os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
        app = QGuiApplication([])
    return app


def build_all_geometry(job: Job) -> str:
    """Build every layer's paths once (used by ``odbview check``)."""
    ensure_gui_app()
    gb = GeometryBuilder(job)
    groups = 0
    for layer in job.step.layers:
        job.ensure_features(layer)
        if layer.features:
            geom = gb.layer_geometry(layer.features, layer.symbols)
            for r in geom.runs:
                for c in [*r.cells.values(), r.large]:
                    groups += len(c.fills) + len(c.strokes) + len(c.surfaces)
    gb.component_chunks(job.step.components)
    gb.profile_path()
    return f"{groups} draw groups, {len(gb._sym_cache)} symbol shapes"
