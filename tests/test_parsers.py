import math

import pytest

from odbview.odb import load_job
from odbview.odb.features import parse_features
from odbview.odb.model import Diagnostics
from odbview.odb.symbols import parse_symbol


def close(a, b, tol=1e-3):
    return abs(a - b) <= tol


@pytest.mark.parametrize("fixture", ["mm_job", "inch_job"])
def test_layers_and_sides(fixture, request):
    m = request.getfixturevalue(fixture)
    step = load_job(m.job_dir).step
    sides = {l.key: l.side for l in step.layers}
    assert sides["top"] == "top" and sides["bottom"] == "bottom"
    assert sides["gnd"] == "inner" and sides["sig3"] == "inner"
    assert sides["sst"] == "top" and sides["smb"] == "bottom"
    assert sides["comp_+_top"] == "top" and sides["comp_+_bot"] == "bottom"
    assert sides["drill"] == "both" and sides["drawing"] is None
    assert [l.key for l in step.layers] == m.layer_names


def test_units_give_same_geometry(mm_job, inch_job):
    a = load_job(mm_job.job_dir).step
    b = load_job(inch_job.job_dir).step
    for la, lb in zip(a.layers, b.layers):
        assert len(la.features) == len(lb.features)
        for fa, fb in zip(la.features, lb.features):
            assert fa.kind == fb.kind
            if fa.kind == "P":
                assert close(fa.x, fb.x) and close(fa.y, fb.y) and fa.angle == fb.angle
                sa, sb = la.symbols[fa.sym], lb.symbols[fb.sym]
                assert sa.shape == sb.shape
                assert all(close(x, y) for x, y in zip(sa.dims, sb.dims))


def test_compressed_layers_are_read(inch_job):
    step = load_job(inch_job.job_dir).step
    assert step.layer("top").compressed and step.layer("gnd").compressed
    assert len(step.layer("top").features) > 50


@pytest.mark.parametrize("ext", [".tgz", ".zip"])
def test_archives(mm_job, archive, ext):
    job = load_job(archive(mm_job, ext))
    assert len(job.step.components) == len(mm_job.comps)
    assert job.source_kind.startswith("tgz" if ext == ".tgz" else "zip")


def test_components_match_manifest(mm_job):
    step = load_job(mm_job.job_dir).step
    by_ref = {c.refdes: c for c in step.components}
    assert set(by_ref) == set(mm_job.comps)
    for ref, pl in mm_job.comps.items():
        c = by_ref[ref]
        assert c.side == pl.side
        assert close(c.x, pl.x) and close(c.y, pl.y)
        for pin, (name, x, y) in zip(c.pins, pl.pins):
            assert pin.name == name and close(pin.x, x) and close(pin.y, y)
        # chosen outline transform maps package pins onto real pins
        assert c.outlines and c.bbox[0] <= c.x <= c.bbox[2]
        assert c.xform == (pl.side == "bottom", True)


def test_nets_and_fids(mm_job):
    step = load_job(mm_job.job_dir).step
    assert step.fid_total > 0 and step.fid_unresolved == 0
    nets = {n.name: n for n in step.nets}
    for name, pins in mm_job.nets.items():
        got = sorted((c.refdes, c.pins[i].name) for c, i in nets[name].pins)
        assert got == sorted(pins), name
    # every pin pad FID resolves to a pad at the pin location
    for c in step.components:
        for pin in c.pins:
            assert pin.fids, (c.refdes, pin.name)
            for key, idx in pin.fids:
                f = step.layer(key).features[idx]
                assert f.kind == "P" and close(f.x, pin.x) and close(f.y, pin.y)
    # vias of a net are linked on top, inner and bottom copper
    data_r = nets["DATA_R"]
    via_layers = {k for s in data_r.subnets if s.kind == "VIA" for k, _i in s.fids}
    assert {"top", "sig3", "bottom", "drill"} <= via_layers
    assert any(s.kind == "PLN" for s in nets["GND"].subnets)


def test_surface_and_user_symbol(mm_job):
    job = load_job(mm_job.job_dir)
    gnd = job.step.layer("gnd")
    plane = next(f for f in gnd.features if f.kind == "S")
    holes = [c for c in plane.contours if c[0]]
    assert len(holes) == 4 and len(plane.contours) == 5
    assert "fid_star" in job.user_symbols
    top = job.step.layer("top")
    assert any(s.shape == "user" and s.extent > 0.5 for s in top.symbols)
    assert job.diag.warnings["unknown symbol (not standard, no user symbol)"] == 1


@pytest.mark.parametrize("name,shape,dims", [
    ("r10", "round", (0.254,)),
    ("rect20x10", "rect", (0.508, 0.254)),
    ("rect20x10xr2", "rrect", (0.508, 0.254, 0.0508)),
    ("oval20x10", "oval", (0.508, 0.254)),
    ("donut_r40x20", "donut_r", (1.016, 0.508)),
    ("thr40x30x45x4x8", "thermal_r", (1.016, 0.762, 45.0, 4.0, 0.2032)),
    ("hole10xpx1x1", "round", (0.254,)),
    ("weird_logo", "unknown", ()),
])
def test_symbol_names(name, shape, dims):
    s = parse_symbol(name, 0.0254)
    assert s.shape == shape
    assert all(close(a, b, 1e-6) for a, b in zip(s.dims, dims))


def test_feature_record_variants():
    text = """UNITS=MM
$0 r100
$1 rect200x100 M
P 1 2 0 P 0 1;.smd
P 3 4 1 N 0 9 30.5
P 5 6 -1 1 2.0 P 0 0
L 0 0 1 1 0 P 0
A 0 0 2 0 1 0 0 P 0 Y
T 1 1 standard P 8 45 1.0 1.2 1.0 'HELLO WORLD' 1
B 0 0 UPC39 fnt P 0 E 1 1 Y N N T 'x'
X something odd
S P 0
OB 0 0 I
OS 1 0
OC 1 1 1 0.5 N
OE
SE
"""
    d = Diagnostics()
    ff = parse_features(text, d)
    kinds = [f.kind for f in ff.features]
    assert kinds == ["P", "P", "P", "L", "A", "T", "X", "S"]
    p0, p1, p2 = ff.features[:3]
    assert p0.angle == 90 and not p0.mirror
    assert p1.neg and p1.mirror and p1.angle == 30.5
    assert p2.sym == 1
    t = ff.features[5]
    assert t.text == "HELLO WORLD" and t.angle == 45 and close(t.ysize, 1.2)
    assert ff.symbols[0].dims == (0.1,)
    assert d.unknown["features:X"] == 1
    assert ff.features[4].cw
    surf = ff.features[7]
    assert len(surf.contours[0][1]) > 6 and math.isclose(surf.contours[0][1][-1], 1.0)
