"""Type-ahead search over components (both sides) and nets."""

from __future__ import annotations

from PySide6.QtCore import QEvent, Qt, QTimer, Signal
from PySide6.QtGui import QBrush, QColor
from PySide6.QtWidgets import QLabel, QLineEdit, QTreeWidget, QTreeWidgetItem, QVBoxLayout, QWidget

from ..search import Hit, SearchIndex

SIDE_COLORS = {"TOP": QColor("#e3b341"), "BOT": QColor("#58a6ff")}


class SearchPanel(QWidget):
    activated = Signal(object)  # Hit

    def __init__(self, parent=None):
        super().__init__(parent)
        self.index: SearchIndex | None = None
        self.edit = QLineEdit()
        self.edit.setPlaceholderText("Refdes or net  (U12, R1*, n:GND, p:10K)")
        self.edit.setClearButtonEnabled(True)
        self.edit.installEventFilter(self)
        self.results = QTreeWidget()
        self.results.setHeaderLabels(["Name", "Side", "Info"])
        self.results.setRootIsDecorated(False)
        self.results.setUniformRowHeights(True)
        self.results.setColumnWidth(0, 120)
        self.results.setColumnWidth(1, 40)
        self.results.itemActivated.connect(self._item_activated)
        self.results.itemClicked.connect(self._item_activated)
        self.info = QLabel("Open a board to search")
        self.info.setStyleSheet("color: gray")
        self._timer = QTimer(self, singleShot=True, interval=150)
        self._timer.timeout.connect(self.refresh)
        self.edit.textChanged.connect(lambda _t: self._timer.start())
        self.edit.returnPressed.connect(self._activate_current)

        lay = QVBoxLayout(self)
        lay.setContentsMargins(4, 4, 4, 4)
        lay.addWidget(self.edit)
        lay.addWidget(self.info)
        lay.addWidget(self.results)
        self._hits: list[Hit] = []

    def set_index(self, index: SearchIndex | None) -> None:
        self.index = index
        self.refresh()

    def focus_search(self) -> None:
        self.edit.setFocus(Qt.ShortcutFocusReason)
        self.edit.selectAll()

    def refresh(self) -> None:
        self.results.clear()
        self._hits = []
        if self.index is None:
            self.info.setText("Open a board to search")
            return
        q = self.edit.text()
        if not q.strip():
            self.info.setText(f"{len(self.index.comps)} components, {len(self.index.nets)} nets")
            return
        self._hits = self.index.search(q)
        for h in self._hits:
            it = QTreeWidgetItem([h.name, h.side or "net", h.detail])
            if h.side in SIDE_COLORS:
                it.setForeground(1, QBrush(SIDE_COLORS[h.side]))
            self.results.addTopLevelItem(it)
        n = len(self._hits)
        self.info.setText("no matches" if n == 0 else f"{n}{'+' if n >= 500 else ''} matches - Enter to go to first")
        if n:
            self.results.setCurrentItem(self.results.topLevelItem(0))

    def _hit_for(self, it: QTreeWidgetItem) -> Hit | None:
        i = self.results.indexOfTopLevelItem(it)
        return self._hits[i] if 0 <= i < len(self._hits) else None

    def _item_activated(self, it: QTreeWidgetItem, _col: int = 0) -> None:
        h = self._hit_for(it)
        if h:
            self.activated.emit(h)

    def _activate_current(self) -> None:
        if self._timer.isActive():
            self._timer.stop()
            self.refresh()
        it = self.results.currentItem() or self.results.topLevelItem(0)
        if it is not None:
            self._item_activated(it)

    def eventFilter(self, obj, ev) -> bool:
        if obj is self.edit and ev.type() == QEvent.KeyPress and ev.key() in (Qt.Key_Down, Qt.Key_Up):
            n = self.results.topLevelItemCount()
            if n:
                cur = self.results.indexOfTopLevelItem(self.results.currentItem()) if self.results.currentItem() else -1
                cur = min(n - 1, cur + 1) if ev.key() == Qt.Key_Down else max(0, cur - 1)
                self.results.setCurrentItem(self.results.topLevelItem(cur))
            return True
        return super().eventFilter(obj, ev)
