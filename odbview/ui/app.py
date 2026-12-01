from __future__ import annotations

import argparse
import sys

from PySide6.QtCore import QTimer
from PySide6.QtWidgets import QApplication

from .main_window import MainWindow


def run(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(prog="odbview", description="ODB++ viewer")
    ap.add_argument("board", nargs="?", help=".tgz/.zip archive or ODB++ job folder")
    ap.add_argument("--step", help="step to load (default: pcb / first)")
    a = ap.parse_args(argv)
    app = QApplication.instance() or QApplication(sys.argv[:1])
    app.setApplicationName("ODB-view")
    app.setStyle("Fusion")
    w = MainWindow()
    w.resize(1500, 950)
    w.show()
    if a.board:
        QTimer.singleShot(0, lambda: w.open_path(a.board, a.step))
    return app.exec()
