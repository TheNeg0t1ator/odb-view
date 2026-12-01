from PySide6.QtCore import QPointF

from odbview.odb import load_job
from odbview.synth import build_job
from odbview.ui.geometry import GeometryBuilder


def test_symbol_shapes(qapp, mm_job):
    job = load_job(mm_job.job_dir)
    gb = GeometryBuilder(job)
    top = job.step.layer("top")
    star = next(s for s in top.symbols if s.shape == "user")
    path = gb.symbol_path(star)
    assert path.contains(QPointF(0, 0))  # star centre
    assert path.contains(QPointF(0.75, 0))  # donut ring
    assert not path.contains(QPointF(0.0, 0.65))  # gap between star and ring
    donut = next(s for s in top.symbols if s.shape == "donut_r")
    dp = gb.symbol_path(donut)
    assert not dp.contains(QPointF(0, 0)) and dp.contains(QPointF(0.45, 0))

    # pads of one symbol share a WindingFill group path: holes must survive overlap
    from PySide6.QtCore import Qt
    from PySide6.QtGui import QPainterPath

    from odbview.ui.geometry import pad_transform

    g = QPainterPath()
    g.setFillRule(Qt.WindingFill)
    for x, angle in ((0.0, 0.0), (0.5, 30.0)):  # same mirror flag = same group (see layer_runs)
        g.addPath(pad_transform(x, 0.0, angle, False).map(dp))
    assert not g.contains(QPointF(-0.2, 0.0))  # hole of the first donut (outside the second)
    assert g.contains(QPointF(0.25, 0.4))  # ring area
    thermal = next(s for l in job.step.layers for s in l.symbols if s.shape == "thermal_r")
    tp = gb.symbol_path(thermal)
    assert not tp.contains(QPointF(0, 0)) and not tp.isEmpty()


def test_layer_geometry_is_chunked_and_culled(qapp, tmp_path):
    from PySide6.QtCore import QRectF

    from odbview.odb.model import Line, Pad, SymbolSpec
    from odbview.ui.geometry import Cell

    job = load_job(build_job(tmp_path, units="mm").job_dir)
    gb = GeometryBuilder(job)
    syms = [SymbolSpec("r100", "round", (0.1,), 0.05)]
    feats = [Pad(i * 0.01, 0.0, 0, False, 0.0, False) for i in range(1000)]  # dense: one cell
    feats += [Line(0, 1, 5, 1, 0, False)] + [Line(0, j * 0.01, 0.005, j * 0.01, 0, False) for j in range(500)]
    geom = gb.layer_geometry(feats, syms)
    cells = [c for r in geom.runs for c in [*r.cells.values(), r.large]]
    assert sum(len(c.fills) for c in cells) >= 1000 // Cell.FILL_CHUNK
    assert all(p.elementCount() <= Cell.FILL_CHUNK * 13 for c in cells for p in c.fills)
    assert all(p.elementCount() <= Cell.STROKE_CHUNK * 2 for c in cells for _k, p in c.strokes)
    run = geom.runs[0]
    far = QRectF(1000, 1000, 1, 1)
    assert not list(geom.visible_cells(run, far))
    assert len(list(geom.visible_cells(run, geom.rect))) == len(run.cells)


def test_misc_layers_parse_on_demand(mm_job):
    job = load_job(mm_job.job_dir)
    doc = job.step.layer("drawing")
    assert doc.pending and not doc.features
    job.ensure_features(doc)
    assert not doc.pending and doc.features


def test_window_search_flip_and_highlight(qapp, mm_job, tmp_path):
    from odbview.ui.main_window import MainWindow

    w = MainWindow()
    w.resize(1200, 800)
    w.show()
    assert w.open_path(str(mm_job.job_dir))
    qapp.processEvents()
    assert w.side == "top" and not w.view.mirrored
    assert w.visible["top"] and not w.visible["bottom"] and not w.visible["gnd"]

    # search a bottom-side part: view flips and bottom layers become visible
    w.search.edit.setText("U2")
    w.search.refresh()
    w.search._activate_current()
    qapp.processEvents()
    assert w.side == "bottom" and w.view.mirrored
    assert w.visible["bottom"] and w.visible["comp_+_bot"] and not w.visible["top"]
    assert w.highlight.active and "U2" in w.statusBar().currentMessage()

    # flip back keeps the same kind of layers
    w.toggle = None
    w.set_layer_visible("smb", True)
    w.flip()
    assert w.side == "top" and w.visible["smt"] and w.visible["top"] and not w.visible["smb"]

    # net highlight spans both sides without flipping
    w.search.edit.setText("n:DATA_R")
    w.search.refresh()
    w.search._activate_current()
    qapp.processEvents()
    assert w.side == "top"
    keys = {k for k, _p, _s in w.highlight.entries}
    assert {"top", "sig3", "bottom"} <= keys
    w.clear_highlight()
    assert not w.highlight.active

    # click query on a known trace segment of CLK_R (top layer, x 30.8..33, y 10)
    w.fit()
    w.query_at(32.0, 10.0)
    assert "CLK_R" in w.statusBar().currentMessage()
    w.select_at(32.0, 10.0)
    assert "Net CLK_R" in w.statusBar().currentMessage()

    # wheel-style zoom shows a scaled snapshot, then re-renders when settled
    w.view.begin_interaction()
    w.view.zoom(2.0)
    assert w.view._snap is not None
    w.view.viewport().grab()
    w.view.end_interaction()
    assert w.view._snap is None

    img = w.grab()
    assert not img.isNull()
    img.save(str(tmp_path / "shot.png"))
    w.close()
