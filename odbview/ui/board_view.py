"""Zoom/pan view with a view-only mirror for looking at the bottom side."""

from __future__ import annotations

from PySide6.QtCore import QPointF, QRectF, Qt, QTimer, Signal
from PySide6.QtGui import QColor, QPainter, QTransform
from PySide6.QtWidgets import QGraphicsView


class BoardView(QGraphicsView):
    cursorMoved = Signal(float, float)  # model mm (Y up)
    clicked = Signal(float, float)
    doubleClicked = Signal(float, float)

    def __init__(self, scene, parent=None):
        super().__init__(scene, parent)
        self.setRenderHints(QPainter.Antialiasing | QPainter.TextAntialiasing)
        self.setTransformationAnchor(QGraphicsView.AnchorUnderMouse)
        self.setResizeAnchor(QGraphicsView.AnchorViewCenter)
        self.setViewportUpdateMode(QGraphicsView.SmartViewportUpdate)
        self.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.setVerticalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        self.setBackgroundBrush(QColor("#0d1117"))
        self.setMouseTracking(True)
        self.setFocusPolicy(Qt.StrongFocus)
        self._mirrored = False
        self._press = None
        self._last = None
        self._panning = False
        # Fast interaction: while the wheel turns, a snapshot of the last full render
        # is scaled instead of re-rendering every layer; full quality after a pause.
        self._snap = None
        self._snap_vt = None
        self._settle = QTimer(self, singleShot=True, interval=220)
        self._settle.timeout.connect(self.end_interaction)

    # -------------------------------------------------------------- transform
    @property
    def mirrored(self) -> bool:
        return self._mirrored

    def scale_factor(self) -> float:
        return abs(self.transform().m22()) or 1.0

    def _apply(self, s: float) -> None:
        self.setTransform(QTransform(-s if self._mirrored else s, 0, 0, s, 0, 0))

    def set_mirrored(self, mirrored: bool) -> None:
        if mirrored == self._mirrored:
            return
        center = self.mapToScene(self.viewport().rect().center())
        self._mirrored = mirrored
        self._apply(self.scale_factor())
        self.centerOn(center)

    def fit_rect(self, rect: QRectF, margin: float = 0.08, min_size: float = 0.0) -> None:
        if rect.isNull() or rect.isEmpty():
            if rect.isNull():
                return
        r = QRectF(rect)
        if min_size:
            c = r.center()
            w, h = max(r.width(), min_size), max(r.height(), min_size)
            r = QRectF(c.x() - w / 2, c.y() - h / 2, w, h)
        vw, vh = self.viewport().width(), self.viewport().height()
        if r.width() <= 0 or r.height() <= 0 or vw <= 0 or vh <= 0:
            return
        s = min(vw / r.width(), vh / r.height()) * (1 - 2 * margin)
        self._apply(max(1e-3, min(s, 1e5)))
        self.centerOn(r.center())

    def zoom(self, factor: float) -> None:
        s = self.scale_factor() * factor
        if 1e-3 < s < 1e5:
            self.scale(factor, factor)

    # ----------------------------------------------------------------- events
    def model_pos(self, pos) -> tuple[float, float]:
        sp = self.mapToScene(pos)
        return sp.x(), -sp.y()

    def begin_interaction(self) -> None:
        if self._snap is None:
            self._snap = self.viewport().grab()
            self._snap_vt = self.viewportTransform()
        self._settle.start()

    def end_interaction(self) -> None:
        if self._snap is not None:
            self._snap = None
            self._snap_vt = None
            self.viewport().update()

    def paintEvent(self, e) -> None:
        if self._snap is None:
            super().paintEvent(e)
            return
        p = QPainter(self.viewport())
        p.fillRect(self.viewport().rect(), self.backgroundBrush())
        inv, _ok = self._snap_vt.inverted()
        p.setTransform(inv * self.viewportTransform())
        p.setRenderHint(QPainter.SmoothPixmapTransform)
        p.drawPixmap(0, 0, self._snap)
        p.end()

    def wheelEvent(self, e) -> None:
        delta = e.angleDelta().y() or e.angleDelta().x()
        self.begin_interaction()
        self.zoom(1.0015 ** delta)

    def mousePressEvent(self, e) -> None:
        if e.button() in (Qt.LeftButton, Qt.MiddleButton, Qt.RightButton):
            self._press = e.position()
            self._last = e.position()
            self._panning = e.button() != Qt.LeftButton
            if self._panning:
                self.setCursor(Qt.ClosedHandCursor)
            e.accept()
            return
        super().mousePressEvent(e)

    def mouseMoveEvent(self, e) -> None:
        pos = e.position()
        x, y = self.model_pos(pos.toPoint())
        self.cursorMoved.emit(x, y)
        if self._press is not None:
            if not self._panning and (pos - self._press).manhattanLength() > 4:
                self._panning = True
                self.setCursor(Qt.ClosedHandCursor)
            if self._panning:
                d = pos - self._last
                self.horizontalScrollBar().setValue(self.horizontalScrollBar().value() - int(round(d.x())))
                self.verticalScrollBar().setValue(self.verticalScrollBar().value() - int(round(d.y())))
            self._last = pos
            e.accept()
            return
        super().mouseMoveEvent(e)

    def mouseReleaseEvent(self, e) -> None:
        if self._press is not None:
            was_pan = self._panning
            self._press = None
            self._panning = False
            self.unsetCursor()
            if not was_pan and e.button() == Qt.LeftButton:
                x, y = self.model_pos(e.position().toPoint())
                self.clicked.emit(x, y)
            e.accept()
            return
        super().mouseReleaseEvent(e)

    def mouseDoubleClickEvent(self, e) -> None:
        if e.button() == Qt.LeftButton:
            x, y = self.model_pos(e.position().toPoint())
            self.doubleClicked.emit(x, y)
            e.accept()
            return
        super().mouseDoubleClickEvent(e)

    def scene_point(self, x: float, y: float) -> QPointF:
        return QPointF(x, -y)
