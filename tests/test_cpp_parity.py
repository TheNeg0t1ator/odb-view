"""The C++ core must load boards exactly like the Python reference implementation.

Runs only when cpp/build/odbview-cli.exe has been built (cpp/build.ps1).
"""

import json
import re
import subprocess
from pathlib import Path

import pytest

from odbview.io.lzw import decompress
from odbview.odb import load_job
from odbview.synth import build_job, write_archive

CLI = Path(__file__).resolve().parents[1] / "cpp" / "build" / "odbview-cli.exe"
pytestmark = pytest.mark.skipif(not CLI.exists(), reason="C++ CLI not built (run cpp/build.ps1)")


def cpp_dump(path):
    out = subprocess.run([str(CLI), "dump", str(path)], capture_output=True, text=True, check=True).stdout
    return json.loads(out)


def close(a, b, tol=1e-6):
    return abs(a - b) <= tol


@pytest.mark.parametrize("units,compress,ext", [("mm", False, None), ("inch", True, None),
                                                ("mm", False, ".tgz"), ("inch", True, ".zip")])
def test_loader_parity(tmp_path, units, compress, ext):
    m = build_job(tmp_path / "j", units=units, compress_layers=("top", "gnd") if compress else ())
    target = write_archive(m.job_dir, tmp_path / f"b{ext}") if ext else m.job_dir
    py = load_job(target)
    for l in py.step.layers:
        py.ensure_features(l)
    cc = cpp_dump(target)

    assert [l["name"] for l in cc["layers"]] == [l.key for l in py.step.layers]
    for cl, pl in zip(cc["layers"], py.step.layers):
        kinds = {k: 0 for k in "PLASTX"}
        for f in pl.features:
            kinds[f.kind] += 1
        assert {k: cl[k] for k in "PLASTX"} == kinds, pl.key
        assert cl["side"] == (pl.side or "")
        assert close(cl["pad_xy_sum"], sum(f.x + f.y for f in pl.features if f.kind == "P"), 1e-5)

    assert len(cc["components"]) == len(py.step.components)
    for cc_c, pc in zip(cc["components"], py.step.components):
        assert cc_c["refdes"] == pc.refdes and cc_c["side"] == pc.side
        assert close(cc_c["x"], pc.x) and close(cc_c["y"], pc.y)
        assert cc_c["xf"] == list(pc.xform)
        for (name, x, y, net, nfid), pp in zip(cc_c["pins"], pc.pins):
            assert name == pp.name and close(x, pp.x) and close(y, pp.y) and net == pp.net
            assert nfid == len(pp.fids)

    assert [n["name"] for n in cc["nets"]] == [n.name for n in py.step.nets]
    for cn, pn in zip(cc["nets"], py.step.nets):
        assert cn["pins"] == pn.pin_count and cn["subnets"] == len(pn.subnets)
        assert cn["fids"] == sum(len(s.fids) for s in pn.subnets)
    assert cc["fid_total"] == py.step.fid_total and cc["fid_unresolved"] == py.step.fid_unresolved == 0


def trace(path, ref, pin, *opts):
    out = subprocess.run([str(CLI), "trace", str(path), ref, pin, *opts], capture_output=True, text=True, check=True).stdout
    t = json.loads(out)
    return t, {p["pin"]: p for p in t["pins"]}


@pytest.mark.parametrize("units", ["mm", "inch"])
def test_trace_routes(tmp_path, units):
    job = build_job(tmp_path / "j", units=units).job_dir
    # via, inner layer, via, bottom
    t, pins = trace(job, "R2", "2")
    assert t["net"] == "DATA_R" and pins["R4.1"]["layers"] == ["top", "sig3", "bottom"]
    vias = pins["R4.1"]["vias"]
    assert [[round(v, 3) for v in xy] for xy in vias] == [[28, 18], [14, 12]]
    # same net from the other end
    assert trace(job, "R4", "1")[1]["R2.2"]["layers"] == ["bottom", "sig3", "top"]
    # line + arc on one layer
    assert trace(job, "R3", "1")[1]["J1.3"]["layers"] == ["top"]
    # through the ground plane to the other side
    _, gnd = trace(job, "C1", "2")
    assert len(gnd) == 7 and all(p["reached"] for p in gnd.values())
    assert gnd["U2.4"]["layers"] == ["top", "gnd", "bottom"]
    # VCC pins are in one net but not routed together: must not be reported as reached
    _, vcc = trace(job, "U1", "8")
    assert [k for k, p in vcc.items() if p["reached"]] == ["U1.8"] and len(vcc) == 5
    # one layer only: stops at the via, lists no pins from elsewhere
    t, pins = trace(job, "R2", "2", "--layer")
    assert t["net"] == "DATA_R" and list(pins) == ["R2.2"] and t["features"] == 3  # pad, line, via pad
    assert set(trace(job, "U1", "1", "--layer")[1]) == {"U1.1", "R1.1"}
    # no net: plated pin crosses the plane through a clearance and must not join it
    t, pins = trace(job, "J1", "4")
    assert t["net"] is None and list(pins) == ["J1.4"] and t["features"] == 4


def test_cpp_lzw_matches_python(tmp_path):
    data = ("P 1.0 2.0 0 P 0 0;0\n" * 20000).encode() + bytes(range(256)) * 300
    src, dst = tmp_path / "in.bin", tmp_path / "out.Z"
    src.write_bytes(data)
    subprocess.run([str(CLI), "lzw", str(src), str(dst)], check=True)
    assert decompress(dst.read_bytes()) == data


def test_cpp_check_is_anonymous(tmp_path):
    m = build_job(tmp_path / "ZQXDIR", units="inch", prefix="ZQX", job_name="ZQXJOB", compress_layers=("top",))
    tgz = write_archive(m.job_dir, tmp_path / "ZQXCUSTOMER.tgz")
    for target in (m.job_dir, tgz):
        r = subprocess.run([str(CLI), "check", str(target), "--trace"], capture_output=True, text=True)
        assert r.returncode == 0, r.stdout
        out = r.stdout
        assert "RESULT: OK" in out and "ZQX" not in out.upper() and str(tmp_path) not in out
        for name in ("sst", "smt", "sig3", "comp_+_top", "fid_star"):
            assert name not in out.lower()
        assert not re.search(r"\d+\.\d{3,}", out)
        assert "components: top 12, bottom 8" in out and "0 unresolved" in out
        assert "12 nets followed, 11 with every pin reached" in out
    bad = tmp_path / "ZQXBROKEN.tgz"
    bad.write_bytes(b"not an archive ZQX")
    r = subprocess.run([str(CLI), "check", str(bad)], capture_output=True, text=True)
    assert r.returncode == 1 and "FAILED" in r.stdout and "ZQX" not in r.stdout
