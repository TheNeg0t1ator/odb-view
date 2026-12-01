"""``odbview check <board>``: an anonymised load report that is safe to share.

The report only contains counts, timings, fixed warning codes, record keywords
and code locations. It never prints file paths, job/step/layer names,
reference designators, net names, part numbers, attribute values or
coordinates.
"""

from __future__ import annotations

import argparse
import platform
import sys
import time
import traceback
from collections import Counter
from pathlib import Path

from . import __version__
from .odb.symbols import symbol_family

# families of standard ODB++ symbols; anything else is reported as "<other>"
_STD_FAMILIES = {
    "r", "s", "rect", "oval", "oval_h", "di", "oct", "donut_r", "donut_s", "donut_rc", "donut_sr", "donut_o",
    "hex_l", "hex_s", "bfr", "bfs", "tri", "el", "moire", "thr", "ths", "s_ths", "s_tho", "s_thr", "sr_ths",
    "rc_ths", "rc_tho", "o_ths", "oblong_ths", "hole", "null", "home_plate", "inverted_home_plate",
    "flat_home_plate", "radiused_inv_home_plate", "radiused_home_plate", "cross", "dogbone", "dpack",
    "rr_ths", "ring",
}


def _sanitised_traceback(exc: BaseException) -> list[str]:
    lines = []
    for fr in traceback.extract_tb(exc.__traceback__):
        p = Path(fr.filename)
        parts = p.parts
        if "odbview" in parts:
            rel = "/".join(parts[parts.index("odbview"):])
        else:
            rel = p.name
        lines.append(f"  {rel}:{fr.lineno} in {fr.name}")
    lines.append(f"  {type(exc).__module__}.{type(exc).__name__}")
    return lines


def _fmt_counter(c: Counter, indent: str = "    ") -> list[str]:
    if not c:
        return [f"{indent}(none)"]
    return [f"{indent}{k}: {v}" for k, v in sorted(c.items(), key=lambda kv: (-kv[1], kv[0]))]


def build_report(path: str, step: str | None = None) -> tuple[str, bool]:
    from .odb.loader import load_job

    out = ["ODB-view check report (anonymised - contains no names, values or coordinates)",
           f"odbview {__version__} | python {platform.python_version()} | {platform.system()} {platform.release()}"]
    t0 = time.perf_counter()
    try:
        job = load_job(path, step)
    except Exception as exc:  # report, never re-raise with data
        out += ["", f"RESULT: FAILED after {time.perf_counter() - t0:.2f} s",
                "traceback (code locations only):"] + _sanitised_traceback(exc)
        return "\n".join(out) + "\n", False

    s = job.step
    out.append(f"source: {job.source_kind}, {job.source_size / 1e6:.1f} MB")
    out.append(f"steps: {len(job.step_names)} (loaded step #{[n.lower() for n in job.step_names].index(s.name.lower()) + 1})")
    out.append("")
    out.append("timings (s): " + ", ".join(f"{k} {v:.2f}" for k, v in job.timings.items()))

    out.append("")
    types = Counter(f"{l.type or '?'}/{l.context}" for l in s.layers)
    sides = Counter(l.side or "none" for l in s.layers)
    out.append(f"layers: {len(s.layers)} in matrix, {sum(l.present for l in s.layers)} with data, "
               f"{sum(l.compressed for l in s.layers)} compressed")
    out += ["  by type/context:"] + _fmt_counter(types)
    out += ["  by side:"] + _fmt_counter(sides)

    t = time.perf_counter()
    for l in s.layers:
        job.ensure_features(l)
    out.append(f"on-demand layers parsed in {time.perf_counter() - t:.2f} s")
    feats = Counter()
    holes = islands = 0
    for l in s.layers:
        for f in l.features:
            feats[f.kind] += 1
            if f.kind == "S":
                for h, _pts in f.contours:
                    holes += h
                    islands += not h
    names = {"P": "pads", "L": "lines", "A": "arcs", "S": "surfaces", "T": "texts", "X": "barcode/unparsed"}
    out.append("")
    out.append("features: " + ", ".join(f"{names.get(k, k)} {v}" for k, v in sorted(feats.items())))
    out.append(f"  surface contours: islands {islands}, holes {holes}")

    shapes = Counter()
    fams = Counter()
    for l in s.layers:
        for sp in l.symbols:
            shapes[sp.shape] += 1
            if sp.shape == "unknown" and sp.name:
                fam = symbol_family(sp.name)
                fams[fam if fam in _STD_FAMILIES else "<other>"] += 1
    out += ["symbols by shape (per-layer tables):"] + _fmt_counter(shapes)
    if fams:
        out += ["  unrecognised symbol families:"] + _fmt_counter(fams)
    out.append(f"  user symbols loaded: {len(job.user_symbols)}")

    top = sum(c.side == "top" for c in s.components)
    bot = len(s.components) - top
    pins = sum(len(c.pins) for c in s.components)
    with_pkg = sum(c.package is not None for c in s.components)
    with_outline = sum(bool(c.outlines) for c in s.components)
    xf = Counter(f"mirror={'Y' if m else 'N'} {'cw' if cw else 'ccw'} (file mirror={'M' if c.mirror else 'N'})"
                 for c in s.components for m, cw in [c.xform])
    out.append("")
    out.append(f"components: top {top}, bottom {bot}, pins {pins}, with package {with_pkg}, with outline {with_outline}")
    out += ["  outline transform chosen:"] + _fmt_counter(xf)
    pins_no_net = sum(1 for c in s.components for p in c.pins if p.net < 0)
    pins_no_fid = sum(1 for c in s.components for p in c.pins if not p.fids)
    out.append(f"  pins without net: {pins_no_net}, pins without pad link (FID): {pins_no_fid}")

    sub_kinds = Counter(sub.kind for n in s.nets for sub in n.subnets)
    out.append("")
    out.append(f"nets: {len(s.nets)}, packages: {len(s.packages)}, eda layers: {len(s.eda_layer_names)}")
    out += ["  subnets:"] + _fmt_counter(sub_kinds)
    out.append(f"  feature IDs: {s.fid_total} total, {s.fid_unresolved} unresolved")
    if s.step_repeat_count:
        out.append(f"step-and-repeat entries: {s.step_repeat_count} (not rendered)")

    out += ["", "unknown records (file:keyword):"] + _fmt_counter(job.diag.unknown)
    out += ["warnings:"] + _fmt_counter(job.diag.warnings)

    # render check (geometry build) - needs Qt but no window
    out.append("")
    try:
        t = time.perf_counter()
        from .ui.geometry import build_all_geometry

        stats = build_all_geometry(job)
        out.append(f"geometry build: OK in {time.perf_counter() - t:.2f} s ({stats})")
    except Exception as exc:
        out += ["geometry build: FAILED", "traceback (code locations only):"] + _sanitised_traceback(exc)
        return "\n".join(out) + "\n", False

    out += ["", "RESULT: OK"]
    return "\n".join(out) + "\n", True


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="odbview check", description=__doc__.split("\n\n")[0])
    ap.add_argument("board", help=".tgz/.zip archive or ODB++ job folder")
    ap.add_argument("--step", help="step name to load (default: pcb / first)")
    a = ap.parse_args(argv)
    report, ok = build_report(a.board, a.step)
    sys.stdout.write(report)
    return 0 if ok else 1
