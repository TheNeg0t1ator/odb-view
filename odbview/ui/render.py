"""QGraphicsItems that draw layers, components, labels, profile and highlights."""

from __future__ import annotations

from PySide6.QtCore import QPointF, QRectF, Qt
from PySide6.QtGui import QBrush, QColor, QFont, QPainter, QPainterPath, QPen
from PySide6.QtWidgets import QGraphicsItem, QStyleOptionGraphicsItem

from .geometry import LayerGeom


class LayerItem(QGraphicsItem):
    """One ODB++ layer. Paths are grouped so a repaint is a handful of C++ calls.

    DeviceCoordinateCache gives every layer its own pixmap, so negative
    features (CompositionMode_Clear) only erase this layer.
    """

    def __init__(self, key: str, geom: LayerGeom, color: QColor):
        super().__init__()
        self.key = key
        self.geom = geom
        self.color = QColor(color)
        self._pens: dict = {}
        self.setCacheMode(QGraphicsItem.DeviceCoordinateCache)
        self.setFlag(QGraphicsItem.ItemUsesExtendedStyleOption, True)

    def set_color(self, color: QColor) -> None:
        self.color = QColor(color)
        self._pens.clear()
        self.update()

    def boundingRect(self) -> QRectF:
        return self.geom.rect

    def _pen(self, key) -> QPen:
        pen = self._pens.get(key)
        if pen is None:
            w, square = key
            pen = self._pens[key] = QPen(self.color, w, Qt.SolidLine, Qt.SquareCap if square else Qt.RoundCap,
                                         Qt.RoundJoin)
        return pen

    def paint(self, p: QPainter, option, widget=None) -> None:
        brush = QBrush(self.color)
        exposed = option.exposedRect if option is not None else self.geom.rect
        geom = self.geom
        clear, over = QPainter.CompositionMode_Clear, QPainter.CompositionMode_SourceOver
        for run in geom.runs:
            p.setCompositionMode(clear if run.neg else over)
            large = run.large
            fb, sb, ub = large.bounds
            for path, r in zip(large.surfaces, ub):
                if r.intersects(exposed):
                    p.fillPath(path, brush)
            for path, r in zip(large.fills, fb):
                if r.intersects(exposed):
                    p.fillPath(path, brush)
            for (key, path), r in zip(large.strokes, sb):
                if r.intersects(exposed):
                    p.strokePath(path, self._pen(key))
            for cell in geom.visible_cells(run, exposed):
                for path in cell.surfaces:
                    p.fillPath(path, brush)
                for path in cell.fills:
                    p.fillPath(path, brush)
                for key, path in cell.strokes:
                    p.strokePath(path, self._pen(key))
        p.setCompositionMode(over)


class ComponentItem(QGraphicsItem):
    """Package outlines + pin markers of one component layer."""

    def __init__(self, key: str, chunks: list, rect: QRectF, color: QColor):
        super().__init__()
        self.key = key
        self.chunks = chunks  # [(rect, outline path, pin path)]
        self._rect = rect.adjusted(-1, -1, 1, 1)
        self.color = QColor(color)
        self.setCacheMode(QGraphicsItem.DeviceCoordinateCache)
        self.setFlag(QGraphicsItem.ItemUsesExtendedStyleOption, True)

    def set_color(self, color: QColor) -> None:
        self.color = QColor(color)
        self.update()

    def boundingRect(self) -> QRectF:
        return self._rect

    def paint(self, p: QPainter, option, widget=None) -> None:
        exposed = option.exposedRect if option is not None else self._rect
        pen = QPen(self.color, 1.4)
        pen.setCosmetic(True)
        c = QColor(self.color)
        c.setAlpha(170)
        brush = QBrush(c)
        for rect, outline, pin_paths in self.chunks:
            if rect.intersects(exposed):
                p.strokePath(outline, pen)
                for pins in pin_paths:
                    p.fillPath(pins, brush)


class LabelItem(QGraphicsItem):
    """Refdes labels, drawn in screen space so they stay readable when mirrored."""

    def __init__(self, key: str, comps, rect: QRectF, color: QColor):
        super().__init__()
        self.key = key
        self.comps = comps
        self._rect = rect.adjusted(-2, -2, 2, 2)
        self.color = QColor(color)
        self.setFlag(QGraphicsItem.ItemUsesExtendedStyleOption, True)

    def boundingRect(self) -> QRectF:
        return self._rect

    def paint(self, p: QPainter, option: QStyleOptionGraphicsItem, widget=None) -> None:
        m = p.worldTransform()
        scale = abs(m.m22()) or 1.0  # px per mm
        exposed = option.exposedRect
        font = QFont()
        items = []
        for c in self.comps:
            x0, y0, x1, y1 = c.bbox
            w_px, h_px = (x1 - x0) * scale, (y1 - y0) * scale
            if max(w_px, h_px) < 18:
                continue
            r = QRectF(x0, -y1, x1 - x0, y1 - y0)
            if not exposed.intersects(r):
                continue
            size = max(8.0, min(16.0, min(w_px, h_px) * 0.45 + 4))
            items.append((m.map(r.center()), size, c.refdes))
        if not items:
            return
        p.save()
        p.resetTransform()
        p.setPen(self.color)
        for pt, size, text in items:
            font.setPixelSize(int(size))
            p.setFont(font)
            p.drawText(QRectF(pt.x() - 100, pt.y() - size, 200, size * 2), Qt.AlignCenter, text)
        p.restore()


class ProfileItem(QGraphicsItem):
    def __init__(self, path: QPainterPath, color: QColor):
        super().__init__()
        self.path = path
        self.color = QColor(color)

    def boundingRect(self) -> QRectF:
        return self.path.boundingRect().adjusted(-1, -1, 1, 1)

    def paint(self, p: QPainter, option, widget=None) -> None:
        pen = QPen(self.color, 1.5)
        pen.setCosmetic(True)
        p.strokePath(self.path, pen)


class HighlightItem(QGraphicsItem):
    """Search result overlay: filled on visible layers, dashed outline on hidden ones."""

    FILL = QColor(0, 255, 255, 210)

    def __init__(self, visible_fn):
        super().__init__()
        self.visible_fn = visible_fn
        self.entries: list[tuple[str | None, QPainterPath, str]] = []
        self.markers: list[QPointF] = []
        self._rect = QRectF()

    def set_entries(self, entries, markers, scene_rect: QRectF) -> None:
        self.prepareGeometryChange()
        self.entries = entries
        self.markers = markers
        self._rect = QRectF(scene_rect)
        self.update()

    def clear(self) -> None:
        self.set_entries([], [], QRectF())

    @property
    def active(self) -> bool:
        return bool(self.entries or self.markers)

    def boundingRect(self) -> QRectF:
        return self._rect

    def paint(self, p: QPainter, option, widget=None) -> None:
        outline = QPen(QColor(255, 255, 255), 1.0)
        outline.setCosmetic(True)
        hidden = QPen(QColor(0, 230, 255, 200), 1.2, Qt.DashLine)
        hidden.setCosmetic(True)
        body = QPen(QColor(255, 220, 0), 2.5)
        body.setCosmetic(True)
        for key, path, style in self.entries:
            if style == "body":
                p.strokePath(path, body)
            elif key is None or self.visible_fn(key):
                p.fillPath(path, self.FILL)
                p.strokePath(path, outline)
            else:
                p.strokePath(path, hidden)
        if self.markers:
            m = p.worldTransform()
            p.save()
            p.resetTransform()
            pen = QPen(QColor(255, 60, 60), 2.0)
            p.setPen(pen)
            p.setBrush(Qt.NoBrush)
            for pt in self.markers:
                d = m.map(pt)
                p.drawEllipse(d, 22, 22)
                p.drawLine(QPointF(d.x() - 34, d.y()), QPointF(d.x() - 12, d.y()))
                p.drawLine(QPointF(d.x() + 12, d.y()), QPointF(d.x() + 34, d.y()))
                p.drawLine(QPointF(d.x(), d.y() - 34), QPointF(d.x(), d.y() - 12))
                p.drawLine(QPointF(d.x(), d.y() + 12), QPointF(d.x(), d.y() + 34))
            p.restore()
