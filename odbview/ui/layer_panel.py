"""Layer list with visibility checkboxes, colours and top/bottom presets."""

from __future__ import annotations

from PySide6.QtCore import Qt, Signal
from PySide6.QtGui import QColor, QIcon, QPixmap
from PySide6.QtWidgets import (QColorDialog, QHBoxLayout, QPushButton, QTreeWidget, QTreeWidgetItem, QVBoxLayout,
                               QWidget)

SIDE_TAG = {"top": "T", "bottom": "B", "inner": "I", "both": "T+B", None: "-"}


def swatch(color: QColor) -> QIcon:
    pm = QPixmap(14, 14)
    pm.fill(color)
    return QIcon(pm)


class LayerPanel(QWidget):
    visibilityChanged = Signal(str, bool)
    colorChanged = Signal(str, QColor)
    presetRequested = Signal(str)

    def __init__(self, parent=None):
        super().__init__(parent)
        self.tree = QTreeWidget()
        self.tree.setHeaderLabels(["Layer", "Side", "Type"])
        self.tree.setRootIsDecorated(False)
        self.tree.setUniformRowHeights(True)
        self.tree.setColumnWidth(0, 150)
        self.tree.setColumnWidth(1, 40)
        self.tree.itemChanged.connect(self._changed)
        self.tree.itemDoubleClicked.connect(self._pick_color)
        self._items: dict[str, QTreeWidgetItem] = {}
        self._colors: dict[str, QColor] = {}
        self._updating = False

        row = QHBoxLayout()
        for label, name in (("Top", "top"), ("Bottom", "bottom"), ("All", "all"), ("None", "none")):
            b = QPushButton(label)
            b.setToolTip(f"Show the {label.lower()} layer set")
            b.clicked.connect(lambda _=False, n=name: self.presetRequested.emit(n))
            row.addWidget(b)
        lay = QVBoxLayout(self)
        lay.setContentsMargins(4, 4, 4, 4)
        lay.addLayout(row)
        lay.addWidget(self.tree)

    def set_layers(self, rows: list[tuple[str, str, str | None, str, QColor, bool]]) -> None:
        """rows: (key, display name, side, type, color, visible)"""
        self._updating = True
        self.tree.clear()
        self._items.clear()
        for key, name, side, typ, color, vis in rows:
            it = QTreeWidgetItem([name, SIDE_TAG.get(side, "?"), typ.lower().replace("_", " ")])
            it.setFlags(it.flags() | Qt.ItemIsUserCheckable)
            it.setCheckState(0, Qt.Checked if vis else Qt.Unchecked)
            it.setIcon(0, swatch(color))
            it.setData(0, Qt.UserRole, key)
            it.setToolTip(0, "Double-click to change colour")
            self.tree.addTopLevelItem(it)
            self._items[key] = it
            self._colors[key] = QColor(color)
        self._updating = False

    def set_visible(self, key: str, vis: bool) -> None:
        it = self._items.get(key)
        if it is None:
            return
        self._updating = True
        it.setCheckState(0, Qt.Checked if vis else Qt.Unchecked)
        self._updating = False

    def _changed(self, it: QTreeWidgetItem, col: int) -> None:
        if self._updating or col != 0:
            return
        self.visibilityChanged.emit(it.data(0, Qt.UserRole), it.checkState(0) == Qt.Checked)

    def _pick_color(self, it: QTreeWidgetItem, _col: int) -> None:
        key = it.data(0, Qt.UserRole)
        c = QColorDialog.getColor(self._colors.get(key, QColor("white")), self, "Layer colour")
        if c.isValid():
            self._colors[key] = c
            it.setIcon(0, swatch(c))
            self.colorChanged.emit(key, c)
