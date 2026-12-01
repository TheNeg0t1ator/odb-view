"""Generate synthetic ODB++ jobs for tests and demos (no customer data involved).

    python -m odbview.synth demo\\demo.tgz          # mm job as .tgz
    python -m odbview.synth demo\\demo_inch --units inch --compress

The board is 60 x 40 mm with 4 copper layers, parts on both sides (rotated and
mirrored), vias, an inner trace, a GND plane with holes/clearances, thermal
pads, text, arcs, a user symbol and a sampler of standard symbols.
"""

from __future__ import annotations

import argparse
import io
import math
import tarfile
import zipfile
from dataclasses import dataclass, field
from pathlib import Path

from .io.lzw import compress as lzw_compress

INCH = 25.4

# ----------------------------------------------------------------- packages
# name -> (pins [(name, u, v)], pad symbol (shape, dims mm), outline rect (x, y, w, h), through-hole)
PACKAGES = {
    "SOIC8": ([("1", -2.7, 1.905), ("2", -2.7, 0.635), ("3", -2.7, -0.635), ("4", -2.7, -1.905),
               ("5", 2.7, -1.905), ("6", 2.7, -0.635), ("7", 2.7, 0.635), ("8", 2.7, 1.905)],
              ("rect", 1.5, 0.6), (-2.0, -2.5, 4.0, 5.0), False),
    "R0603": ([("1", -0.8, 0.0), ("2", 0.8, 0.0)], ("rect", 0.9, 0.9), (-1.3, -0.65, 2.6, 1.3), False),
    "C0603": ([("1", -0.8, 0.0), ("2", 0.8, 0.0)], ("oval", 0.9, 0.95), (-1.3, -0.65, 2.6, 1.3), False),
    "CONN4": ([("1", -3.81, 0.0), ("2", -1.27, 0.0), ("3", 1.27, 0.0), ("4", 3.81, 0.0)],
              ("round", 1.6), (-5.0, -1.5, 10.0, 3.0), True),
}
PKG_ORDER = list(PACKAGES)


def place(x, y, rot, mirror, u, v):
    """Writer convention: mirror X, then rotate clockwise."""
    if mirror:
        u = -u
    a = math.radians(rot)
    c, s = math.cos(a), math.sin(a)
    return x + u * c + v * s, y - u * s + v * c


# ----------------------------------------------------------- feature writer
class LayerW:
    def __init__(self):
        self.syms: dict[tuple, int] = {}
        self.records: list[tuple] = []

    def sym(self, shape, *dims) -> int:
        key = (shape,) + tuple(round(d, 6) for d in dims)
        if key not in self.syms:
            self.syms[key] = len(self.syms)
        return self.syms[key]

    def _add(self, rec) -> int:
        self.records.append(rec)
        return len(self.records) - 1

    def pad(self, x, y, sym, neg=False, angle=0.0, mirror=False):
        return self._add(("P", x, y, sym, neg, angle, mirror))

    def line(self, xs, ys, xe, ye, sym, neg=False):
        return self._add(("L", xs, ys, xe, ye, sym, neg))

    def arc(self, xs, ys, xe, ye, xc, yc, sym, cw, neg=False):
        return self._add(("A", xs, ys, xe, ye, xc, yc, sym, neg, cw))

    def surface(self, contours, neg=False):
        """contours: list of (is_hole, [("S", x, y) | ("C", xe, ye, xc, yc, cw), ...])"""
        return self._add(("S", contours, neg))

    def text(self, x, y, s, size, angle=0.0, mirror=False):
        return self._add(("T", x, y, s, size, angle, mirror))

    # -- output
    def render(self, units: str) -> str:
        k = 1 / INCH if units == "inch" else 1.0
        f = lambda v: f"{v * k:.6f}"
        out = [f"UNITS={'INCH' if units == 'inch' else 'MM'}", "#", "#Num Features", "#",
               f"F {len(self.records)}", "#", "#Feature symbol names", "#"]
        for key, idx in sorted(self.syms.items(), key=lambda kv: kv[1]):
            out.append(f"${idx} {symbol_name(key, units)}")
        out += ["#", "#Feature attribute names", "#", "@0 .smd", "#", "#Layer features", "#"]
        for r in self.records:
            kind = r[0]
            if kind == "P":
                _, x, y, sym, neg, angle, mirror = r
                pol = "N" if neg else "P"
                if angle % 90 == 0 and not (mirror and angle):
                    orient = f"{int(angle // 90) % 4 + (4 if mirror else 0)}"
                else:
                    orient = f"{9 if mirror else 8} {angle:g}"
                out.append(f"P {f(x)} {f(y)} {sym} {pol} 0 {orient};0")
            elif kind == "L":
                _, xs, ys, xe, ye, sym, neg = r
                out.append(f"L {f(xs)} {f(ys)} {f(xe)} {f(ye)} {sym} {'N' if neg else 'P'} 0")
            elif kind == "A":
                _, xs, ys, xe, ye, xc, yc, sym, neg, cw = r
                out.append(f"A {f(xs)} {f(ys)} {f(xe)} {f(ye)} {f(xc)} {f(yc)} {sym} "
                           f"{'N' if neg else 'P'} 0 {'Y' if cw else 'N'}")
            elif kind == "S":
                _, contours, neg = r
                out.append(f"S {'N' if neg else 'P'} 0")
                for hole, segs in contours:
                    _, x0, y0 = segs[0]
                    out.append(f"OB {f(x0)} {f(y0)} {'H' if hole else 'I'}")
                    for seg in segs[1:]:
                        if seg[0] == "S":
                            out.append(f"OS {f(seg[1])} {f(seg[2])}")
                        else:
                            _, xe, ye, xc, yc, cw = seg
                            out.append(f"OC {f(xe)} {f(ye)} {f(xc)} {f(yc)} {'Y' if cw else 'N'}")
                    out.append(f"OS {f(x0)} {f(y0)}")
                    out.append("OE")
                out.append("SE")
            elif kind == "T":
                _, x, y, s, size, angle, mirror = r
                orient = f"{int(angle // 90) % 4 + (4 if mirror else 0)}"
                out.append(f"T {f(x)} {f(y)} standard P {orient} {f(size * 0.8)} {f(size)} 1.00000 '{s}' 1")
        return "\n".join(out) + "\n"


def symbol_name(key: tuple, units: str) -> str:
    shape, *dims = key
    if shape == "raw":  # literal name (user symbols / unknown symbols)
        return dims[0]
    k = 1000.0 / INCH if units == "inch" else 1000.0  # mm -> mil / micron
    d = [f"{v * k:.4f}".rstrip("0").rstrip(".") for v in dims]
    raw = [f"{v:g}" for v in dims]
    if shape == "round":
        return f"r{d[0]}"
    if shape == "square":
        return f"s{d[0]}"
    if shape == "rect":
        return f"rect{d[0]}x{d[1]}"
    if shape == "rrect":
        return f"rect{d[0]}x{d[1]}xr{d[2]}"
    if shape == "oval":
        return f"oval{d[0]}x{d[1]}"
    if shape == "di":
        return f"di{d[0]}x{d[1]}"
    if shape == "oct":
        return f"oct{d[0]}x{d[1]}x{d[2]}"
    if shape == "donut_r":
        return f"donut_r{d[0]}x{d[1]}"
    if shape == "hex_l":
        return f"hex_l{d[0]}x{d[1]}x{d[2]}"
    if shape == "tri":
        return f"tri{d[0]}x{d[1]}"
    if shape == "el":
        return f"el{d[0]}x{d[1]}"
    if shape == "bfr":
        return f"bfr{d[0]}"
    if shape == "thr":  # od id angle(raw) spokes(raw) gap
        return f"thr{d[0]}x{d[1]}x{raw[2]}x{raw[3]}x{d[4]}"
    raise ValueError(shape)


def _sym_raw(layer: LayerW, name: str) -> int:
    key = ("raw", name)
    if key not in layer.syms:
        layer.syms[key] = len(layer.syms)
    return layer.syms[key]


# ---------------------------------------------------------------- the board
@dataclass
class Placement:
    refdes: str
    pkg: str
    x: float
    y: float
    rot: float
    side: str
    part: str
    pins: list = field(default_factory=list)  # [(name, x, y)]


@dataclass
class Manifest:
    """What the generator wrote, so tests can compare the loader against it (mm)."""

    job_dir: Path
    units: str
    comps: dict[str, Placement]
    nets: dict[str, list[tuple[str, str]]]  # net -> [(refdes, pin)]
    via_positions: list[tuple[float, float, str]]  # (x, y, net)
    layer_names: list[str]
    secret_tokens: list[str]


LAYERS = [  # name, type, context
    ("comp_+_top", "COMPONENT", "BOARD"),
    ("sst", "SILK_SCREEN", "BOARD"),
    ("smt", "SOLDER_MASK", "BOARD"),
    ("top", "SIGNAL", "BOARD"),
    ("gnd", "POWER_GROUND", "BOARD"),
    ("sig3", "SIGNAL", "BOARD"),
    ("bottom", "SIGNAL", "BOARD"),
    ("smb", "SOLDER_MASK", "BOARD"),
    ("ssb", "SILK_SCREEN", "BOARD"),
    ("comp_+_bot", "COMPONENT", "BOARD"),
    ("drill", "DRILL", "BOARD"),
    ("drawing", "DOCUMENT", "MISC"),
]
EDA_LAYERS = ["top", "gnd", "sig3", "bottom", "drill", "sst", "smt", "smb", "ssb"]


def build_job(out_dir: str | Path, units: str = "mm", prefix: str = "", job_name: str = "synthjob",
              compress_layers: tuple[str, ...] = ()) -> Manifest:
    P = prefix
    out_dir = Path(out_dir)
    job = out_dir / job_name
    L = {name: LayerW() for name, _t, _c in LAYERS if name not in ("comp_+_top", "comp_+_bot")}

    placements = [
        Placement(f"{P}U1", "SOIC8", 15, 20, 0, "top", f"{P}MCU-A"),
        Placement(f"{P}R1", "R0603", 30, 10, 0, "top", f"{P}RES-10K"),
        Placement(f"{P}R2", "R0603", 30, 15, 90, "top", f"{P}RES-10K"),
        Placement(f"{P}R3", "R0603", 35, 12, 45, "top", f"{P}RES-1K"),
        Placement(f"{P}C1", "C0603", 10, 30, 0, "top", f"{P}CAP-100N"),
        Placement(f"{P}C2", "C0603", 20, 31, 270, "top", f"{P}CAP-100N"),
        Placement(f"{P}J1", "CONN4", 48, 32, 0, "top", f"{P}HDR-4"),
        Placement(f"{P}U2", "SOIC8", 40, 20, 90, "bottom", f"{P}MCU-B"),
        Placement(f"{P}R4", "R0603", 12, 8, 0, "bottom", f"{P}RES-10K"),
        Placement(f"{P}R5", "R0603", 25, 27, 180, "bottom", f"{P}RES-10K"),
        Placement(f"{P}C3", "C0603", 46, 8, 0, "bottom", f"{P}CAP-1U"),
        Placement(f"{P}C4", "C0603", 53, 15, 30, "bottom", f"{P}CAP-1U"),
    ]
    for k in range(5):
        placements.append(Placement(f"{P}R{10 + k}", "R0603", 5 + 3.2 * k, 36, 0, "top", f"{P}RES-330"))
    for k in range(3):
        placements.append(Placement(f"{P}C{10 + k}", "C0603", 8 + 4 * k, 4, 90, "bottom", f"{P}CAP-10N"))
    comps = {p.refdes: p for p in placements}

    # ------------------------------------------------------------ pads
    pad_fids: dict[tuple[str, str], list[tuple[str, int]]] = {}
    for p in placements:
        pins, (shape, *dims), (ox, oy, ow, oh), th = PACKAGES[p.pkg]
        mirror = p.side == "bottom"
        copper = "top" if p.side == "top" else "bottom"
        mask = "smt" if p.side == "top" else "smb"
        silk = "sst" if p.side == "top" else "ssb"
        for name, u, v in pins:
            x, y = place(p.x, p.y, p.rot, mirror, u, v)
            p.pins.append((name, x, y))
            fids = []
            layers_for_pad = ["top", "sig3", "bottom"] if th else [copper]
            for ln in layers_for_pad:
                idx = L[ln].pad(x, y, L[ln].sym(shape, *dims), angle=p.rot, mirror=mirror)
                fids.append((ln, idx))
            if th:
                fids.append(("drill", L["drill"].pad(x, y, L["drill"].sym("round", 0.9))))
                gidx = L["gnd"].pad(x, y, L["gnd"].sym("round", 2.2), neg=True)  # clearance
                for m in ("smt", "smb"):
                    L[m].pad(x, y, L[m].sym(shape, *[d + 0.15 for d in dims]))
            else:
                L[mask].pad(x, y, L[mask].sym(shape, *[d + 0.1 for d in dims]), angle=p.rot, mirror=mirror)
            pad_fids[(p.refdes, name)] = fids
        # silkscreen body outline + refdes text
        corners = [place(p.x, p.y, p.rot, mirror, u, v)
                   for u, v in ((ox, oy), (ox + ow, oy), (ox + ow, oy + oh), (ox, oy + oh))]
        s = L[silk].sym("round", 0.15)
        for i in range(4):
            (x0, y0), (x1, y1) = corners[i], corners[(i + 1) % 4]
            L[silk].line(x0, y0, x1, y1, s)
        tx, ty = place(p.x, p.y, 0, mirror, -ow / 2, oh / 2 + 0.4)
        L[silk].text(tx, ty, p.refdes, 1.0, mirror=mirror)

    # -------------------------------------------------- routing helpers
    net_trc: dict[str, list[tuple[str, int]]] = {}
    net_vias: dict[str, list[list[tuple[str, int]]]] = {}
    net_pln: dict[str, list[tuple[str, int]]] = {}
    vias: list[tuple[float, float, str]] = []

    def trace(net, layer, pts, w=0.25):
        s = L[layer].sym("round", w)
        for (x0, y0), (x1, y1) in zip(pts, pts[1:]):
            net_trc.setdefault(net, []).append((layer, L[layer].line(x0, y0, x1, y1, s)))

    def via(net, x, y):
        fids = []
        for ln in ("top", "sig3", "bottom"):
            fids.append((ln, L[ln].pad(x, y, L[ln].sym("round", 0.8))))
        fids.append(("drill", L["drill"].pad(x, y, L["drill"].sym("round", 0.4))))
        if net.endswith("GND"):
            fids.append(("gnd", L["gnd"].pad(x, y, L["gnd"].sym("thr", 1.4, 0.9, 45, 4, 0.25))))
        net_vias.setdefault(net, []).append(fids)
        vias.append((x, y, net))

    def pin_xy(ref, pin):
        return next((x, y) for n, x, y in comps[ref].pins if n == pin)

    nets: dict[str, list[tuple[str, str]]] = {
        f"{P}GND": [(f"{P}U1", "4"), (f"{P}U2", "4"), (f"{P}C1", "2"), (f"{P}C2", "2"), (f"{P}C3", "2"),
                    (f"{P}C4", "2"), (f"{P}J1", "1")],
        f"{P}VCC": [(f"{P}U1", "8"), (f"{P}U2", "8"), (f"{P}C1", "1"), (f"{P}C3", "1"), (f"{P}J1", "2")],
        f"{P}CLK": [(f"{P}U1", "1"), (f"{P}R1", "1")],
        f"{P}CLK_R": [(f"{P}R1", "2"), (f"{P}U2", "2")],
        f"{P}DATA": [(f"{P}U1", "2"), (f"{P}R2", "1")],
        f"{P}DATA_R": [(f"{P}R2", "2"), (f"{P}R4", "1")],
        f"{P}SENSE": [(f"{P}R3", "1"), (f"{P}J1", "3")],
    }
    for k in range(5):
        nets[f"{P}LED{k}"] = [(f"{P}R{10 + k}", "1")]

    # CLK: U1.1 -> R1.1 on top
    x0, y0 = pin_xy(f"{P}U1", "1")
    x1, y1 = pin_xy(f"{P}R1", "1")
    trace(f"{P}CLK", "top", [(x0, y0), (x0 - 2, y0), (x0 - 2, 12), (x1 - 3, 12), (x1, y1)])
    # CLK_R: R1.2 -> via -> bottom -> U2.2
    x0, y0 = pin_xy(f"{P}R1", "2")
    x1, y1 = pin_xy(f"{P}U2", "2")
    via(f"{P}CLK_R", 33, 10)
    trace(f"{P}CLK_R", "top", [(x0, y0), (33, 10)])
    trace(f"{P}CLK_R", "bottom", [(33, 10), (x1, 10), (x1, y1)])
    # DATA: U1.2 -> R2.1 on top
    x0, y0 = pin_xy(f"{P}U1", "2")
    x1, y1 = pin_xy(f"{P}R2", "1")
    trace(f"{P}DATA", "top", [(x0, y0), (x0 - 1, y0), (x0 - 1, 16), (x1, 16), (x1, y1)])
    # DATA_R: R2.2 -> via -> inner sig3 -> via -> bottom -> R4.1
    x0, y0 = pin_xy(f"{P}R2", "2")
    x1, y1 = pin_xy(f"{P}R4", "1")
    via(f"{P}DATA_R", 28, 18)
    via(f"{P}DATA_R", 14, 12)
    trace(f"{P}DATA_R", "top", [(x0, y0), (28, 18)])
    trace(f"{P}DATA_R", "sig3", [(28, 18), (20, 18), (14, 12)])
    trace(f"{P}DATA_R", "bottom", [(14, 12), (x1, 12), (x1, y1)])
    # SENSE: R3.1 -> arc -> J1.3 on top
    x0, y0 = pin_xy(f"{P}R3", "1")
    x1, y1 = pin_xy(f"{P}J1", "3")
    s = L["top"].sym("round", 0.3)
    net_trc.setdefault(f"{P}SENSE", []).append(("top", L["top"].line(x0, y0, 40, y0, s)))
    net_trc.setdefault(f"{P}SENSE", []).append(("top", L["top"].arc(40, y0, 45, y0 + 5, 40, y0 + 5, s, cw=False)))
    trace(f"{P}SENSE", "top", [(45, y0 + 5), (45, 28), (x1, 28), (x1, y1)], w=0.3)
    # GND vias next to GND pins, VCC via
    for ref, pin in nets[f"{P}GND"][:-1]:
        x, y = pin_xy(ref, pin)
        vx, vy = x + 1.2, y - 1.2
        via(f"{P}GND", vx, vy)
        layer = "top" if comps[ref].side == "top" else "bottom"
        trace(f"{P}GND", layer, [(x, y), (vx, vy)], w=0.3)
    x, y = pin_xy(f"{P}U1", "8")
    via(f"{P}VCC", x + 1.5, y + 1.5)
    trace(f"{P}VCC", "top", [(x, y), (x + 1.5, y + 1.5)], w=0.4)

    # GND plane: island with a rounded corner, holes around non-GND vias
    island = [("S", 1, 1), ("S", 59, 1), ("S", 59, 34), ("C", 54, 39, 54, 34, False), ("S", 1, 39)]
    contours = [(False, island)]
    for vx, vy, n in vias:
        if not n.endswith("GND"):
            r = 0.9
            pts = [(vx + r * math.cos(a * math.pi / 4), vy + r * math.sin(a * math.pi / 4)) for a in range(8)]
            contours.append((True, [("S", px, py) for px, py in reversed(pts)]))
    net_pln[f"{P}GND"] = [("gnd", L["gnd"].surface(contours))]

    # fiducials with a user symbol on both sides + standard-symbol sampler on top
    usym = "fid_star"
    for ln, x, y in (("top", 3, 3), ("top", 57, 37), ("bottom", 57, 3)):
        L[ln].pad(x, y, _sym_raw(L[ln], usym), mirror=(ln == "bottom"))
    sampler = [("oval", 1.5, 0.8), ("di", 1.0, 1.4), ("oct", 1.2, 1.2, 0.3), ("donut_r", 1.2, 0.6),
               ("hex_l", 1.4, 1.0, 0.3), ("tri", 1.0, 1.0), ("el", 1.4, 0.8), ("bfr", 1.2),
               ("rrect", 1.2, 0.7, 0.2), ("square", 1.0)]
    for i, (shape, *dims) in enumerate(sampler):
        L["top"].pad(6 + 2.2 * i, 26, L["top"].sym(shape, *dims), angle=15 * i)
    L["top"].pad(30, 26, _sym_raw(L["top"], "moire50x5x2x0x200x0"))  # unknown std symbol
    L["drawing"].text(2, -3, "DEMO BOARD", 2.0)

    # --------------------------------------------------------- write job
    for sub in ("matrix", "misc", "steps/pcb/eda", f"symbols/{usym}"):
        (job / sub).mkdir(parents=True, exist_ok=True)
    matrix = ["STEP {", "   COL=1", "   NAME=PCB", "}", ""]
    for row, (name, typ, ctx) in enumerate(LAYERS, 1):
        matrix += ["LAYER {", f"   ROW={row}", f"   CONTEXT={ctx}", f"   TYPE={typ}", f"   NAME={name.upper()}",
                   "   POLARITY=POSITIVE"]
        if typ == "DRILL":
            matrix += ["   START_NAME=TOP", "   END_NAME=BOTTOM"]
        matrix += ["}", ""]
    (job / "matrix" / "matrix").write_text("\n".join(matrix))
    (job / "misc" / "info").write_text(f"JOB_NAME={job_name}\nODB_VERSION_MAJOR=7\n")
    k = 1 / INCH if units == "inch" else 1.0
    U = "INCH" if units == "inch" else "MM"
    (job / "steps/pcb/stephdr").write_text(f"UNITS={U}\nX_DATUM=0\nY_DATUM=0\n")

    prof = LayerW()
    prof.surface([(False, [("S", 0, 0), ("S", 60, 0), ("S", 60, 40), ("S", 0, 40)])])
    (job / "steps/pcb/profile").write_text(prof.render(units))

    for name, w in L.items():
        d = job / "steps/pcb/layers" / name
        d.mkdir(parents=True, exist_ok=True)
        text = w.render(units)
        if name in compress_layers:
            (d / "features.Z").write_bytes(lzw_compress(text.encode()))
        else:
            (d / "features").write_text(text)

    usw = LayerW()
    usw.surface([(False, [("S", 0.6 * math.cos(a * math.pi / 5) * (1 if a % 2 == 0 else 0.45),
                                 0.6 * math.sin(a * math.pi / 5) * (1 if a % 2 == 0 else 0.45)) for a in range(10)])])
    usw.pad(0, 0, usw.sym("donut_r", 1.6, 1.4))
    (job / f"symbols/{usym}/features").write_text(usw.render(units))

    # nets + subnets
    net_names = list(nets)
    all_pins = [(p.refdes, n) for p in placements for n, _x, _y in p.pins]
    connected = {rp for pins in nets.values() for rp in pins}
    nets["$NONE$"] = [rp for rp in all_pins if rp not in connected]
    net_names.append("$NONE$")
    side_index = {}
    for side in ("top", "bottom"):
        for i, p in enumerate(q for q in placements if q.side == side):
            side_index[p.refdes] = i
    pin_ref: dict[tuple[str, str], tuple[int, int]] = {}
    eda = ["HDR SYNTH", f"UNITS={U}", "LYR " + " ".join(EDA_LAYERS), "#"]
    li = {n: i for i, n in enumerate(EDA_LAYERS)}

    def fid_lines(fids):
        return [f"FID {'H' if ln == 'drill' else 'C'} {li[ln]} {idx}" for ln, idx in fids]

    for ni, name in enumerate(net_names):
        eda.append(f"NET {name};;ID={ni}")
        sub = 0
        for ref, pin in nets[name]:
            p = comps[ref]
            pidx = [n for n, _x, _y in p.pins].index(pin)
            eda.append(f"SNT TOP {'T' if p.side == 'top' else 'B'} {side_index[ref]} {pidx}")
            eda += fid_lines(pad_fids[(ref, pin)])
            pin_ref[(ref, pin)] = (ni, sub)
            sub += 1
        if net_trc.get(name):
            eda.append("SNT TRC")
            eda += fid_lines(net_trc[name])
        for vf in net_vias.get(name, []):
            eda.append("SNT VIA")
            eda += fid_lines(vf)
        for pf in net_pln.get(name, []):
            eda.append("SNT PLN S C 0")
            eda += fid_lines([pf])
    eda.append("#")
    for pk in PKG_ORDER:
        pins, _sym, (ox, oy, ow, oh), th = PACKAGES[pk]
        eda.append(f"PKG {pk} 0.05 {ox * k:.6f} {oy * k:.6f} {(ox + ow) * k:.6f} {(oy + oh) * k:.6f};;ID=1")
        eda.append(f"RC {ox * k:.6f} {oy * k:.6f} {ow * k:.6f} {oh * k:.6f}")
        for n, u, v in pins:
            eda.append(f"PIN {n} {'T' if th else 'S'} {u * k:.6f} {v * k:.6f} 0 E {'T' if th else 'S'}")
            eda.append(f"CR {u * k:.6f} {v * k:.6f} {0.3 * k:.6f}")
    (job / "steps/pcb/eda/data").write_text("\n".join(eda) + "\n")

    for side, lname in (("top", "comp_+_top"), ("bottom", "comp_+_bot")):
        d = job / "steps/pcb/layers" / lname
        d.mkdir(parents=True, exist_ok=True)
        out = [f"UNITS={U}", "#", "@0 .comp_mount_type", "#"]
        for i, p in enumerate(q for q in placements if q.side == side):
            m = "M" if side == "bottom" else "N"
            out.append(f"CMP {PKG_ORDER.index(p.pkg)} {p.x * k:.6f} {p.y * k:.6f} {p.rot:g} {m} {p.refdes} "
                       f"{p.part};0=1;ID={100 + i}")
            out.append(f"PRP VALUE '{p.part}'")
            for pidx, (n, x, y) in enumerate(p.pins):
                ni, sub = pin_ref[(p.refdes, n)]
                out.append(f"TOP {pidx} {x * k:.6f} {y * k:.6f} {p.rot:g} {m} {ni} {sub} {n};ID={1000 + pidx}")
            out.append("#")
        (d / "components").write_text("\n".join(out) + "\n")

    secrets = [t for t in (P, job_name) if t]
    return Manifest(job, units, comps, nets, vias, [n for n, _t, _c in LAYERS], secrets)


def write_archive(job_dir: Path, dest: Path) -> Path:
    dest = Path(dest)
    dest.parent.mkdir(parents=True, exist_ok=True)
    if dest.suffix.lower() == ".zip":
        with zipfile.ZipFile(dest, "w", zipfile.ZIP_DEFLATED) as zf:
            for f in job_dir.rglob("*"):
                if f.is_file():
                    zf.write(f, f"{job_dir.name}/{f.relative_to(job_dir).as_posix()}")
    else:
        with tarfile.open(dest, "w:gz") as tf:
            tf.add(job_dir, arcname=job_dir.name)
    return dest


def make_demo(dest: str | Path, units: str = "mm", compress: bool = False, prefix: str = "") -> Path:
    """Write a demo job to ``dest`` (.tgz/.zip archive, or a folder)."""
    import tempfile

    dest = Path(dest)
    layers = ("top", "gnd") if compress else ()
    if dest.suffix.lower() in (".tgz", ".gz", ".zip", ".tar"):
        with tempfile.TemporaryDirectory() as tmp:
            m = build_job(tmp, units=units, prefix=prefix, job_name=dest.name.split(".")[0], compress_layers=layers)
            return write_archive(m.job_dir, dest)
    m = build_job(dest.parent, units=units, prefix=prefix, job_name=dest.name, compress_layers=layers)
    return m.job_dir


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Write a synthetic ODB++ job")
    ap.add_argument("dest", help="output .tgz/.zip or folder")
    ap.add_argument("--units", choices=("mm", "inch"), default="mm")
    ap.add_argument("--compress", action="store_true", help="store some features files as .Z")
    a = ap.parse_args(argv)
    print(make_demo(a.dest, a.units, a.compress))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
