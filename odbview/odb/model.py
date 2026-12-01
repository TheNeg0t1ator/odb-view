"""In-memory model of an ODB++ step. All coordinates are millimetres, Y up."""

from __future__ import annotations

from collections import Counter
from dataclasses import dataclass, field

INCH_MM = 25.4
COPPER_TYPES = {"SIGNAL", "POWER_GROUND", "MIXED"}


class Diagnostics:
    """Warning codes and unknown-record counters.

    Codes are fixed strings chosen by this code base and never contain values
    read from the board, so they are safe to print in anonymised reports.
    """

    def __init__(self) -> None:
        self.warnings: Counter[str] = Counter()
        self.unknown: Counter[str] = Counter()

    def warn(self, code: str, n: int = 1) -> None:
        self.warnings[code] += n

    def unknown_record(self, filetype: str, keyword: str) -> None:
        kw = keyword[:4]
        if not kw.isalpha():
            kw = "<other>"
        self.unknown[f"{filetype}:{kw.upper()}"] += 1


# --------------------------------------------------------------------- features
class Pad:
    __slots__ = ("x", "y", "sym", "neg", "angle", "mirror")
    kind = "P"

    def __init__(self, x, y, sym, neg, angle, mirror):
        self.x, self.y, self.sym, self.neg, self.angle, self.mirror = x, y, sym, neg, angle, mirror


class Line:
    __slots__ = ("xs", "ys", "xe", "ye", "sym", "neg")
    kind = "L"

    def __init__(self, xs, ys, xe, ye, sym, neg):
        self.xs, self.ys, self.xe, self.ye, self.sym, self.neg = xs, ys, xe, ye, sym, neg


class Arc:
    __slots__ = ("xs", "ys", "xe", "ye", "xc", "yc", "sym", "neg", "cw")
    kind = "A"

    def __init__(self, xs, ys, xe, ye, xc, yc, sym, neg, cw):
        self.xs, self.ys, self.xe, self.ye = xs, ys, xe, ye
        self.xc, self.yc, self.sym, self.neg, self.cw = xc, yc, sym, neg, cw


class Surface:
    """contours: list of (is_hole, [x0, y0, x1, y1, ...]) with arcs flattened."""

    __slots__ = ("neg", "contours")
    kind = "S"

    def __init__(self, neg, contours):
        self.neg, self.contours = neg, contours


class Text:
    __slots__ = ("x", "y", "neg", "angle", "mirror", "xsize", "ysize", "text")
    kind = "T"

    def __init__(self, x, y, neg, angle, mirror, xsize, ysize, text):
        self.x, self.y, self.neg, self.angle, self.mirror = x, y, neg, angle, mirror
        self.xsize, self.ysize, self.text = xsize, ysize, text


class Other:
    """Barcodes and unparsable records; kept so feature indices stay aligned."""

    __slots__ = ("x", "y", "neg")
    kind = "X"

    def __init__(self, x=0.0, y=0.0, neg=False):
        self.x, self.y, self.neg = x, y, neg


@dataclass(eq=False)
class SymbolSpec:
    name: str
    shape: str  # round, square, rect, rrect, crect, oval, diamond, oct, donut_r, ... user, null, unknown
    dims: tuple = ()
    extent: float = 0.0  # radius of a circle that contains the symbol (mm)

    @property
    def line_width(self) -> float:
        if self.shape in ("round", "square"):
            return self.dims[0]
        return self.extent * 2


@dataclass(eq=False)
class FeatureFile:
    units: str = "inch"
    features: list = field(default_factory=list)
    symbols: list[SymbolSpec] = field(default_factory=list)


# ------------------------------------------------------------------- structure
@dataclass(eq=False)
class Layer:
    name: str
    type: str
    context: str
    polarity: str = "POSITIVE"
    row: int = 0
    side: str | None = None  # top / bottom / inner / both / None
    start_name: str = ""
    end_name: str = ""
    present: bool = False
    pending: bool = False  # features exist but are parsed on first use (Job.ensure_features)
    compressed: bool = False
    units: str = "inch"
    features: list = field(default_factory=list)
    symbols: list[SymbolSpec] = field(default_factory=list)
    feature_net: dict[int, int] = field(default_factory=dict)

    @property
    def key(self) -> str:
        return self.name.lower()

    @property
    def is_copper(self) -> bool:
        return self.type in COPPER_TYPES

    @property
    def is_component(self) -> bool:
        return self.type == "COMPONENT"

    @property
    def is_drill(self) -> bool:
        return self.type in ("DRILL", "ROUT")


@dataclass(eq=False)
class Pin:
    index: int
    name: str
    x: float
    y: float
    net: int = -1
    subnet: int = -1
    fids: list[tuple[str, int]] = field(default_factory=list)


@dataclass(eq=False)
class Package:
    index: int
    name: str
    outlines: list[list[float]] = field(default_factory=list)  # closed polylines, local coords
    pins: list[tuple[str, float, float]] = field(default_factory=list)


@dataclass(eq=False)
class Component:
    side: str  # "top" / "bottom"
    index: int  # index within its components file (used by eda SNT TOP records)
    refdes: str
    part: str
    pkg_ref: int
    x: float
    y: float
    rot: float
    mirror: bool
    pins: list[Pin] = field(default_factory=list)
    props: dict[str, str] = field(default_factory=dict)
    layer_key: str = ""
    package: Package | None = None
    xform: tuple[bool, bool] = (False, True)  # (mirror, clockwise) chosen by best pin fit
    outlines: list[list[float]] = field(default_factory=list)  # world coords
    bbox: tuple[float, float, float, float] = (0.0, 0.0, 0.0, 0.0)

    @property
    def side_tag(self) -> str:
        return "TOP" if self.side == "top" else "BOT"


@dataclass(eq=False)
class SubNet:
    kind: str  # TOP, VIA, TRC, PLN, TOE, ...
    side: str = ""
    comp: int = -1
    pin: int = -1
    fids: list[tuple[str, int]] = field(default_factory=list)


@dataclass(eq=False)
class Net:
    index: int
    name: str
    subnets: list[SubNet] = field(default_factory=list)
    pins: list[tuple[Component, int]] = field(default_factory=list)

    @property
    def pin_count(self) -> int:
        return len(self.pins)


@dataclass(eq=False)
class Step:
    name: str
    layers: list[Layer] = field(default_factory=list)
    components: list[Component] = field(default_factory=list)
    packages: list[Package] = field(default_factory=list)
    nets: list[Net] = field(default_factory=list)
    profile: FeatureFile | None = None
    eda_layer_names: list[str] = field(default_factory=list)
    step_repeat_count: int = 0
    # (layer key, feature index) -> (component, pin index)
    pad_pin: dict[tuple[str, int], tuple[Component, int]] = field(default_factory=dict)
    fid_total: int = 0
    fid_unresolved: int = 0

    def layer(self, name: str) -> Layer | None:
        n = name.lower()
        for layer in self.layers:
            if layer.key == n:
                return layer
        return None

    @property
    def bbox(self) -> tuple[float, float, float, float]:
        from .geom import features_bbox

        if self.profile and self.profile.features:
            b = features_bbox(self.profile.features, self.profile.symbols)
            if b:
                return b
        boxes = [features_bbox(l.features, l.symbols) for l in self.layers if l.context == "BOARD"]
        boxes = [b for b in boxes if b]
        boxes += [c.bbox for c in self.components]
        if not boxes:
            return (0.0, 0.0, 100.0, 100.0)
        return (min(b[0] for b in boxes), min(b[1] for b in boxes),
                max(b[2] for b in boxes), max(b[3] for b in boxes))


@dataclass(eq=False)
class Job:
    name: str
    source_kind: str
    source_size: int
    step_names: list[str]
    step: Step
    diag: Diagnostics
    user_symbols: dict[str, FeatureFile] = field(default_factory=dict)
    timings: dict[str, float] = field(default_factory=dict)
    loader: object = None  # callable(layer) that parses a pending layer

    def ensure_features(self, layer: Layer) -> None:
        if layer.pending and self.loader is not None:
            self.loader(layer)
