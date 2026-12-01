"""Main window: board view, search dock, layer dock, flip/side handling."""

from __future__ import annotations

import traceback
from pathlib import Path

from PySide6.QtCore import QPointF, QRectF, QSettings, Qt
from PySide6.QtGui import QAction, QColor, QKeySequence, QPainterPath
from PySide6.QtWidgets import (QApplication, QComboBox, QDockWidget, QFileDialog, QGraphicsScene, QLabel,
                               QMainWindow, QMessageBox)

from .. import __version__
from ..odb.geom import feature_bbox
from ..odb.loader import load_job
from ..odb.model import Component, Job, Layer, Net
from ..search import Hit, SearchIndex
from .board_view import BoardView
from .geometry import GeometryBuilder, _flat_poly as flat_poly
from .layer_panel import LayerPanel
from .render import ComponentItem, HighlightItem, LabelItem, LayerItem, ProfileItem
from .search_panel import SearchPanel

INNER_COLORS = ["#c75450", "#4fa86b", "#a272c9", "#3fb3b3", "#c98a3f", "#7f8fc9"]
OPACITY = {"copper": 0.85, "SOLDER_MASK": 0.35, "SOLDER_PASTE": 0.5, "SILK_SCREEN": 0.95, "COMPONENT": 1.0,
           "drill": 1.0}
DEFAULT_TYPES = {"copper", "SILK_SCREEN", "COMPONENT"}


def type_key(layer: Layer) -> str:
    if layer.is_copper:
        return "copper"
    if layer.is_drill:
        return "drill"
    return layer.type


def default_color(layer: Layer, inner_i: int) -> QColor:
    t = type_key(layer)
    bottom = layer.side == "bottom"
    if t == "copper":
        if layer.side == "top":
            return QColor("#d9a441")
        if bottom:
            return QColor("#4f9be0")
        return QColor(INNER_COLORS[inner_i % len(INNER_COLORS)])
    return QColor({
        "SILK_SCREEN": "#f0f0f0" if not bottom else "#d8e6ff",
        "SOLDER_MASK": "#2ea043" if not bottom else "#2e7ea0",
        "SOLDER_PASTE": "#9da5b0",
        "COMPONENT": "#e6e6e6" if not bottom else "#a8c8ff",
        "drill": "#05070a",
    }.get(t, "#8b949e"))


class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("ODB-view")
        self.settings = QSettings("odbview", "odbview")
        self.job: Job | None = None
        self.path: str | None = None
        self.geo: GeometryBuilder | None = None
        self.side = "top"
        self.items: dict[str, object] = {}  # layer key -> LayerItem/ComponentItem
        self.labels: dict[str, LabelItem] = {}
        self.visible: dict[str, bool] = {}
        self.colors: dict[str, QColor] = {}
        self.layer_by_key: dict[str, Layer] = {}
        self._bboxes: dict[str, list] = {}
        self.units = self.settings.value("units", "mm")

        self.scene = QGraphicsScene(self)
        self.view = BoardView(self.scene)
        self.setCentralWidget(self.view)
        self.highlight = HighlightItem(lambda k: self.visible.get(k, False))
        self.highlight.setZValue(10000)

        self.search = SearchPanel()
        self.search.activated.connect(self.activate_hit)
        d = QDockWidget("Search", self)
        d.setObjectName("search")
        d.setWidget(self.search)
        self.addDockWidget(Qt.LeftDockWidgetArea, d)

        self.layers_panel = LayerPanel()
        self.layers_panel.visibilityChanged.connect(self.set_layer_visible)
        self.layers_panel.colorChanged.connect(self.set_layer_color)
        self.layers_panel.presetRequested.connect(self.apply_preset)
        d2 = QDockWidget("Layers", self)
        d2.setObjectName("layers")
        d2.setWidget(self.layers_panel)
        self.addDockWidget(Qt.RightDockWidgetArea, d2)

        self._build_actions()
        self.side_label = QLabel()
        self.coord_label = QLabel()
        self.coord_label.setMinimumWidth(230)
        self.statusBar().addPermanentWidget(self.coord_label)
        self.statusBar().addPermanentWidget(self.side_label)
        self._update_side_label()
        self.view.cursorMoved.connect(self._show_coords)
        self.view.clicked.connect(self.query_at)
        self.view.doubleClicked.connect(self.select_at)
        self.setAcceptDrops(True)
        self.statusBar().showMessage("Open an ODB++ board (Ctrl+O), or drop a .tgz/.zip/folder here")

    # ---------------------------------------------------------------- actions
    def _build_actions(self) -> None:
        tb = self.addToolBar("Main")
        tb.setObjectName("main")
        tb.setMovable(False)

        def act(text, shortcut, slot, tip="", checkable=False):
            a = QAction(text, self)
            if shortcut:
                a.setShortcut(QKeySequence(shortcut))
            a.setToolTip(f"{tip or text} ({shortcut})" if shortcut else (tip or text))
            a.setCheckable(checkable)
            a.triggered.connect(slot)
            self.addAction(a)
            return a

        self.act_open = act("Open…", "Ctrl+O", self.open_dialog, "Open .tgz/.zip archive")
        self.act_open_dir = act("Open folder…", "Ctrl+Shift+O", self.open_folder_dialog, "Open extracted ODB++ folder")
        self.act_fit = act("Fit", "Home", self.fit, "Zoom to the whole board")
        self.act_flip = act("Flip board", "F", self.flip, "Mirror view and switch to the other side's layers")
        self.act_top = act("Top", "T", lambda: self.set_side("top"), "View from top")
        self.act_bot = act("Bottom", "B", lambda: self.set_side("bottom"), "View from bottom (mirrored)")
        self.act_clear = act("Clear", "Esc", self.clear_highlight, "Clear search highlight")
        self.act_find = act("Find", "Ctrl+F", self.search.focus_search, "Focus the search box")
        self.act_units = act("mm/inch", "U", self.toggle_units, "Toggle coordinate units")
        act("Zoom in", "+", lambda: self.view.zoom(1.4))
        act("Zoom in", "=", lambda: self.view.zoom(1.4))
        act("Zoom out", "-", lambda: self.view.zoom(1 / 1.4))
        for a in (self.act_open, self.act_open_dir, None, self.act_fit, self.act_flip, self.act_top, self.act_bot,
                  None, self.act_clear, self.act_units):
            if a is None:
                tb.addSeparator()
            else:
                tb.addAction(a)
        tb.addSeparator()
        self.step_combo = QComboBox()
        self.step_combo.setToolTip("Step")
        self.step_combo.activated.connect(self._step_changed)
        self.step_action = tb.addWidget(self.step_combo)
        self.step_action.setVisible(False)
        about = QAction("About", self)
        about.triggered.connect(lambda: QMessageBox.about(
            self, "ODB-view", f"ODB-view {__version__}\n\nF flip · T/B top/bottom · Home fit · Ctrl+F search\n"
                              "Click: query · Double-click: highlight net/part · Esc: clear"))
        tb.addAction(about)

    # ------------------------------------------------------------------ open
    def open_dialog(self) -> None:
        start = self.settings.value("last_dir", "")
        path, _ = QFileDialog.getOpenFileName(self, "Open ODB++ archive", start,
                                              "ODB++ archives (*.tgz *.tar *.gz *.zip);;All files (*)")
        if path:
            self.open_path(path)

    def open_folder_dialog(self) -> None:
        start = self.settings.value("last_dir", "")
        path = QFileDialog.getExistingDirectory(self, "Open ODB++ job folder", start)
        if path:
            self.open_path(path)

    def dragEnterEvent(self, e) -> None:
        if e.mimeData().hasUrls():
            e.acceptProposedAction()

    def dropEvent(self, e) -> None:
        urls = e.mimeData().urls()
        if urls:
            self.open_path(urls[0].toLocalFile())

    def _step_changed(self, i: int) -> None:
        name = self.step_combo.itemText(i)
        if self.path and self.job and name != self.job.step.name:
            self.open_path(self.path, name)

    def open_path(self, path: str, step: str | None = None) -> bool:
        self.statusBar().showMessage("Loading…")
        QApplication.setOverrideCursor(Qt.WaitCursor)
        QApplication.processEvents()
        try:
            job = load_job(path, step)
            self.path = str(path)
            self.settings.setValue("last_dir", str(Path(path).parent))
            self.set_job(job)
        except Exception as exc:
            QApplication.restoreOverrideCursor()
            traceback.print_exc()
            QMessageBox.critical(self, "Could not open board", f"{type(exc).__name__}: {exc}")
            self.statusBar().showMessage("Load failed")
            return False
        QApplication.restoreOverrideCursor()
        s = job.step
        self.statusBar().showMessage(
            f"Loaded step {s.name}: {len(s.components)} components, {len(s.nets)} nets, "
            f"{sum(len(l.features) for l in s.layers)} features in {job.timings.get('total', 0):.1f}s", 8000)
        return True

    def set_job(self, job: Job) -> None:
        self.job = job
        self.setWindowTitle(f"ODB-view - {job.name} / {job.step.name}")
        self.scene.removeItem(self.highlight)
        self.scene.clear()
        self.highlight.clear()
        self.scene.addItem(self.highlight)
        self.items.clear()
        self.labels.clear()
        self.visible.clear()
        self.colors.clear()
        self._bboxes.clear()
        step = job.step
        self.layer_by_key = {l.key: l for l in step.layers}
        self.geo = GeometryBuilder(job)

        inner_i = 0
        for layer in step.layers:
            self.colors[layer.key] = default_color(layer, inner_i)
            if layer.is_copper and layer.side == "inner":
                inner_i += 1
        # layer graphics are built lazily, the first time a layer is shown

        prof = self.geo.profile_path()
        if not prof.isEmpty():
            pi = ProfileItem(prof, QColor("#ffd33d"))
            pi.setZValue(5000)
            self.scene.addItem(pi)

        x0, y0, x1, y1 = step.bbox
        board = QRectF(x0, -y1, x1 - x0, y1 - y0)
        m = max(board.width(), board.height())
        self.scene.setSceneRect(board.adjusted(-m, -m, m, m))
        self.board_rect = board

        self.step_combo.clear()
        self.step_combo.addItems(job.step_names)
        self.step_combo.setCurrentText(step.name)
        self.step_action.setVisible(len(job.step_names) > 1)

        for layer in step.layers:
            self.set_layer_visible(layer.key, False)
        self.side = "top"
        self.view.set_mirrored(False)
        self._apply_side_preset("top", DEFAULT_TYPES)
        self._refresh_layer_panel()
        self.search.set_index(SearchIndex(step))
        self.fit()

    # ------------------------------------------------------------- layers
    def _refresh_layer_panel(self) -> None:
        rows = [(l.key, l.name, l.side, l.type, self.colors[l.key], self.visible.get(l.key, False))
                for l in (self.job.step.layers if self.job else [])]
        self.layers_panel.set_layers(rows)

    def _ensure_item(self, key: str) -> None:
        """Build a layer's graphics the first time it becomes visible."""
        if key in self.items or self.job is None:
            return
        layer = self.layer_by_key.get(key)
        if layer is None:
            return
        QApplication.setOverrideCursor(Qt.WaitCursor)
        try:
            self.job.ensure_features(layer)
            color = self.colors[key]
            if layer.is_component:
                comps = [c for c in self.job.step.components if c.layer_key == key]
                chunks, rect = self.geo.component_chunks(comps)
                if layer.features:  # some writers also put graphics in component layers
                    li = LayerItem(key + "#gfx", self.geo.layer_geometry(layer.features, layer.symbols), color)
                    self.scene.addItem(li)
                    self.items[key + "#gfx"] = li
                item = ComponentItem(key, chunks, rect, color)
                lab = LabelItem(key, comps, rect, color.lighter(115))
                self.scene.addItem(lab)
                self.labels[key] = lab
            else:
                item = LayerItem(key, self.geo.layer_geometry(layer.features, layer.symbols), color)
            item.setOpacity(OPACITY.get(type_key(layer), 0.7) * (0.3 if self.highlight.active else 1.0))
            self.scene.addItem(item)
            self.items[key] = item
            self._update_z()
        finally:
            QApplication.restoreOverrideCursor()

    def set_layer_visible(self, key: str, vis: bool) -> None:
        if vis:
            self._ensure_item(key)
        self.visible[key] = vis
        for k in (key, key + "#gfx"):
            if k in self.items:
                self.items[k].setVisible(vis)
        if key in self.labels:
            self.labels[key].setVisible(vis)
        self.layers_panel.set_visible(key, vis)
        self.highlight.update()

    def set_layer_color(self, key: str, color: QColor) -> None:
        self.colors[key] = color
        for k in (key, key + "#gfx"):
            if k in self.items:
                self.items[k].set_color(color)

    def _visible_types(self, side: str) -> set[str]:
        return {type_key(l) for l in self.job.step.layers if l.side == side and self.visible.get(l.key)}

    def _apply_side_preset(self, side: str, types: set[str]) -> None:
        for l in self.job.step.layers:
            if l.side in ("top", "bottom"):
                self.set_layer_visible(l.key, l.side == side and type_key(l) in types)
            elif l.side == "both":
                self.set_layer_visible(l.key, "drill" in types or not types - {"drill"})
        self._update_z()

    def apply_preset(self, name: str) -> None:
        if not self.job:
            return
        if name in ("top", "bottom"):
            for l in self.job.step.layers:
                if l.side in ("inner", None):
                    self.set_layer_visible(l.key, False)
            self.set_side(name, types=DEFAULT_TYPES | {"drill"})
        else:
            for l in self.job.step.layers:
                self.set_layer_visible(l.key, name == "all" and l.context == "BOARD")
        self._update_z()

    def _update_z(self) -> None:
        if not self.job:
            return
        layers = self.job.step.layers
        n = len(layers)
        for i, l in enumerate(layers):
            # the side we look at is drawn on top
            z = (n - i) if self.side == "top" else i
            if l.is_drill:
                z = 3 * n
            elif l.is_component:
                z += 2 * n
            for k in (l.key, l.key + "#gfx"):
                if k in self.items:
                    self.items[k].setZValue(z)
            if l.key in self.labels:
                self.labels[l.key].setZValue(4 * n + z)

    # ---------------------------------------------------------------- sides
    def flip(self) -> None:
        self.set_side("bottom" if self.side == "top" else "top")

    def set_side(self, side: str, types: set[str] | None = None) -> None:
        if not self.job:
            return
        if types is None:
            types = self._visible_types(self.side) or set(DEFAULT_TYPES)
            if any(self.visible.get(l.key) for l in self.job.step.layers if l.side == "both"):
                types = types | {"drill"}
        self.side = side
        self._apply_side_preset(side, types)
        self.view.set_mirrored(side == "bottom")
        self._update_side_label()

    def _update_side_label(self) -> None:
        if self.side == "top":
            self.side_label.setText("  VIEW: TOP  ")
            self.side_label.setStyleSheet("background:#5a4a1a; color:#ffe9a8; font-weight:bold; padding:2px;")
        else:
            self.side_label.setText("  VIEW: BOTTOM (mirrored)  ")
            self.side_label.setStyleSheet("background:#1a3a5a; color:#bfe0ff; font-weight:bold; padding:2px;")

    def fit(self) -> None:
        if self.job:
            self.view.fit_rect(self.board_rect, margin=0.04)

    # --------------------------------------------------------------- units
    def toggle_units(self) -> None:
        self.units = "inch" if self.units == "mm" else "mm"
        self.settings.setValue("units", self.units)
        self.coord_label.setText(f"units: {self.units}")

    def fmt(self, v: float) -> str:
        return f"{v / 25.4:.4f}\"" if self.units == "inch" else f"{v:.3f}"

    def _show_coords(self, x: float, y: float) -> None:
        self.coord_label.setText(f"X {self.fmt(x)}  Y {self.fmt(y)} {'mm' if self.units == 'mm' else ''}")

    # ---------------------------------------------------------- highlight
    def clear_highlight(self) -> None:
        self.highlight.clear()
        self._dim(False)
        self.statusBar().clearMessage()

    def _dim(self, on: bool) -> None:
        if not self.job:
            return
        for l in self.job.step.layers:
            base = OPACITY.get(type_key(l), 0.7)
            for k in (l.key, l.key + "#gfx"):
                if k in self.items:
                    self.items[k].setOpacity(base * (0.3 if on else 1.0))

    def _feature_entries(self, fids) -> list:
        entries = []
        for key, idx in fids:
            layer = self.layer_by_key.get(key)
            if layer is None or not 0 <= idx < len(layer.features):
                continue
            path = self.geo.feature_path(layer.symbols, layer.features[idx])
            if not path.isEmpty():
                entries.append((key, path, "fill"))
        return entries

    def _pin_marker(self, comp: Component, pin) -> tuple:
        p = QPainterPath()
        p.addEllipse(QPointF(pin.x, -pin.y), 0.35, 0.35)
        return (comp.layer_key, p, "fill")

    def _comp_body(self, comp: Component) -> QPainterPath:
        path = QPainterPath()
        for poly in comp.outlines:
            path.addPolygon(flat_poly(poly))
        if not comp.outlines:
            x0, y0, x1, y1 = comp.bbox
            path.addRect(QRectF(x0, -y1, x1 - x0, y1 - y0))
        return path

    def activate_hit(self, hit: Hit) -> None:
        if hit.kind == "comp":
            self.show_component(hit.obj)
        else:
            self.show_net(hit.obj)

    def show_component(self, comp: Component) -> None:
        if comp.side != self.side:
            self.set_side(comp.side)
        entries = [(comp.layer_key, self._comp_body(comp), "body")]
        for pin in comp.pins:
            pads = self._feature_entries(pin.fids)
            entries += pads if pads else [self._pin_marker(comp, pin)]
        x0, y0, x1, y1 = comp.bbox
        rect = QRectF(x0, -y1, x1 - x0, y1 - y0)
        self.highlight.set_entries(entries, [rect.center()], self.scene.sceneRect())
        self._dim(True)
        self.view.fit_rect(rect, margin=0.3, min_size=4.0)
        self.statusBar().showMessage(
            f"{comp.refdes} ({comp.side_tag})  part {comp.part or '-'}  at X {self.fmt(comp.x)} Y {self.fmt(comp.y)}  "
            f"rot {comp.rot:g}°  {len(comp.pins)} pins")

    def show_net(self, net: Net) -> None:
        entries = []
        fids = [fid for sub in net.subnets for fid in sub.fids]
        entries += self._feature_entries(fids)
        for comp, i in net.pins:
            pin = comp.pins[i]
            if not pin.fids:
                entries.append(self._pin_marker(comp, pin))
        rect = QRectF()
        for _k, path, _s in entries:
            rect = rect.united(path.boundingRect())
        markers = [rect.center()] if not rect.isNull() and max(rect.width(), rect.height()) < 3 else []
        self.highlight.set_entries(entries, markers, self.scene.sceneRect())
        self._dim(True)
        if not rect.isNull():
            self.view.fit_rect(rect, margin=0.12, min_size=4.0)
        sides = sorted({c.side_tag for c, _i in net.pins})
        refs = ", ".join(sorted({f"{c.refdes}.{c.pins[i].name}" for c, i in net.pins})[:12])
        more = "…" if len(net.pins) > 12 else ""
        self.statusBar().showMessage(f"Net {net.name}: {net.pin_count} pins ({'/'.join(sides) or '-'})  {refs}{more}")

    # -------------------------------------------------------------- query
    def _layer_bboxes(self, layer: Layer) -> list:
        b = self._bboxes.get(layer.key)
        if b is None:
            b = [feature_bbox(f, layer.symbols) for f in layer.features]
            self._bboxes[layer.key] = b
        return b

    def hit_test(self, x: float, y: float):
        """Return ('comp', comp) or ('feature', layer, idx) under model point, top-most first."""
        if not self.job:
            return None
        tol = 3.0 / self.view.scale_factor()
        pt = QPointF(x, -y)
        # components on visible component layers
        comps = [c for c in self.job.step.components if self.visible.get(c.layer_key)
                 and c.bbox[0] - tol <= x <= c.bbox[2] + tol and c.bbox[1] - tol <= y <= c.bbox[3] + tol]
        layers = sorted((l for l in self.job.step.layers if self.visible.get(l.key) and not l.is_component
                         and l.features), key=lambda l: -self.items[l.key].zValue())
        for layer in layers:
            boxes = self._layer_bboxes(layer)
            checked = 0
            for idx in range(len(boxes) - 1, -1, -1):
                b = boxes[idx]
                if b is None or not (b[0] - tol <= x <= b[2] + tol and b[1] - tol <= y <= b[3] + tol):
                    continue
                f = layer.features[idx]
                if f.neg:
                    continue
                checked += 1
                path = self.geo.feature_path(layer.symbols, f)
                if path.contains(pt) or path.intersects(QRectF(pt.x() - tol, pt.y() - tol, 2 * tol, 2 * tol)):
                    return ("feature", layer, idx)
                if checked > 200:
                    break
        if comps:
            comps.sort(key=lambda c: (c.bbox[2] - c.bbox[0]) * (c.bbox[3] - c.bbox[1]))
            return ("comp", comps[0])
        return None

    def query_at(self, x: float, y: float) -> None:
        hit = self.hit_test(x, y)
        if hit is None:
            self.statusBar().showMessage(f"X {self.fmt(x)}  Y {self.fmt(y)}: nothing here")
            return
        if hit[0] == "comp":
            c = hit[1]
            self.statusBar().showMessage(f"Component {c.refdes} ({c.side_tag}) part {c.part or '-'}  "
                                         "- double-click to highlight")
            return
        _, layer, idx = hit
        f = layer.features[idx]
        parts = [f"Layer {layer.name}", {"P": "pad", "L": "line", "A": "arc", "S": "surface", "T": "text"}.get(f.kind, "?")]
        if f.kind in "PLA" and 0 <= f.sym < len(layer.symbols):
            parts[-1] += f" {layer.symbols[f.sym].name}"
        ni = layer.feature_net.get(idx)
        if ni is not None:
            parts.append(f"net {self.job.step.nets[ni].name}")
        pp = self.job.step.pad_pin.get((layer.key, idx))
        if pp:
            comp, pin_index = pp
            pin = next((p for p in comp.pins if p.index == pin_index), None)
            parts.append(f"{comp.refdes}.{pin.name if pin else pin_index}")
        self.statusBar().showMessage("  ·  ".join(parts) + ("  - double-click to highlight net" if ni is not None else ""))

    def select_at(self, x: float, y: float) -> None:
        hit = self.hit_test(x, y)
        if hit is None:
            return
        if hit[0] == "comp":
            self.show_component(hit[1])
            return
        _, layer, idx = hit
        pp = self.job.step.pad_pin.get((layer.key, idx))
        ni = layer.feature_net.get(idx)
        if ni is not None and self.job.step.nets[ni].name.upper() != "$NONE$":
            self.show_net(self.job.step.nets[ni])
        elif pp:
            self.show_component(pp[0])
