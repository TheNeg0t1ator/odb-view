"""Parser for ODB++ ``features`` files (layers, profile and user symbols)."""

from __future__ import annotations

from .geom import arc_points
from .model import INCH_MM, Arc, Diagnostics, FeatureFile, Line, Other, Pad, Surface, Text
from .symbols import parse_symbol


def units_from_line(line: str) -> str | None:
    """Recognise 'UNITS=MM' / 'U MM' header lines."""
    up = line.upper().replace(" ", "")
    if up.startswith("UNITS="):
        return "mm" if "MM" in up[6:] else "inch"
    t = line.split()
    if len(t) == 2 and t[0].upper() == "U":
        return "mm" if t[1].upper().startswith("MM") else "inch"
    return None


def _orient(tokens: list[str], i: int) -> tuple[float, bool, int]:
    """Return (angle, mirror, tokens consumed) for an orient_def starting at tokens[i]."""
    o = int(tokens[i]) if i < len(tokens) else 0
    if o in (8, 9):
        return float(tokens[i + 1]), o == 9, 2
    return (o % 4) * 90.0, o >= 4, 1


def parse_features(text: str, diag: Diagnostics, filetype: str = "features") -> FeatureFile:
    scale = INCH_MM
    units = "inch"
    sym_raw: dict[int, tuple[str, str | None]] = {}
    feats: list = []
    surf: Surface | None = None
    contour: list[float] | None = None
    hole = False

    append = feats.append
    for raw in text.splitlines():
        # fast paths for the two most frequent records (lines, surface vertices)
        t = raw.split(None, 7)
        if not t:
            continue
        kw = t[0]
        if kw == "L":
            try:
                append(Line(float(t[1]) * scale, float(t[2]) * scale, float(t[3]) * scale,
                            float(t[4]) * scale, int(t[5]), t[6][0] == "N"))
                continue
            except (ValueError, IndexError):
                pass  # fall through to the general parser (reports the problem)
        elif kw == "OS" and contour is not None:
            try:
                contour.append(float(t[1]) * scale)
                contour.append(float(t[2].split(";", 1)[0]) * scale)
                continue
            except (ValueError, IndexError):
                del contour[len(contour) - (len(contour) % 2):]
        elif kw[0] == "#":
            continue
        line = raw.strip()
        head = line.split(";", 1)[0]
        t = head.split()
        if not t:
            continue
        kw = t[0]
        c0 = kw[0]
        try:
            if c0 == "$":
                sym_raw[int(kw[1:])] = (t[1], t[2].upper() if len(t) > 2 else None)
            elif c0 in "@&":
                continue
            elif kw == "P":
                x, y = float(t[1]) * scale, float(t[2]) * scale
                sym = int(t[3])
                i = 4
                if sym == -1:  # resized symbol: -1 <sym_num> <resize_factor>
                    sym = int(t[4])
                    i = 6
                    diag.warn("pad resize factor ignored")
                neg = t[i] == "N"
                angle, mirror, _ = _orient(t, i + 2)
                feats.append(Pad(x, y, sym, neg, angle, mirror))
            elif kw == "L":
                feats.append(Line(float(t[1]) * scale, float(t[2]) * scale, float(t[3]) * scale,
                                  float(t[4]) * scale, int(t[5]), t[6] == "N"))
            elif kw == "A":
                cw = len(t) > 10 and t[10].upper() == "Y"
                feats.append(Arc(float(t[1]) * scale, float(t[2]) * scale, float(t[3]) * scale,
                                 float(t[4]) * scale, float(t[5]) * scale, float(t[6]) * scale,
                                 int(t[7]), t[8] == "N", cw))
            elif kw == "T":
                feats.append(_parse_text(line, scale))
            elif kw == "B":
                feats.append(Other(float(t[1]) * scale, float(t[2]) * scale))
                diag.warn("barcode not rendered")
            elif kw == "S":
                surf = Surface(len(t) > 1 and t[1] == "N", [])
            elif kw == "OB":
                contour = [float(t[1]) * scale, float(t[2]) * scale]
                hole = len(t) > 3 and t[3].upper() == "H"
            elif kw == "OS":
                contour += [float(t[1]) * scale, float(t[2]) * scale]
            elif kw == "OC":
                contour += arc_points(contour[-2], contour[-1], float(t[1]) * scale, float(t[2]) * scale,
                                      float(t[3]) * scale, float(t[4]) * scale,
                                      len(t) > 5 and t[5].upper() == "Y")
            elif kw == "OE":
                if surf is not None and contour:
                    surf.contours.append((hole, contour))
                contour = None
            elif kw == "SE":
                if surf is not None:
                    feats.append(surf)
                surf = None
            elif kw == "F" or "=" in kw:
                u = units_from_line(line)
                if u:
                    units, scale = u, (1.0 if u == "mm" else INCH_MM)
            elif kw.upper() == "U":
                u = units_from_line(line)
                if u:
                    units, scale = u, (1.0 if u == "mm" else INCH_MM)
            else:
                diag.unknown_record(filetype, kw)
        except (ValueError, IndexError, TypeError):
            diag.warn(f"{filetype}: malformed {kw[:2] if kw.isalpha() else '?'} record")
            if kw in ("P", "L", "A", "T", "B"):
                feats.append(Other())  # keep feature indices aligned with FIDs
            elif kw == "S":
                surf = Surface(False, [])

    if surf is not None:  # unterminated surface
        feats.append(surf)
        diag.warn(f"{filetype}: unterminated surface")

    default_factor = 0.001 if units == "mm" else INCH_MM / 1000.0
    symbols = []
    if sym_raw:
        for i in range(max(sym_raw) + 1):
            if i not in sym_raw:
                symbols.append(parse_symbol("", default_factor))
                continue
            name, suffix = sym_raw[i]
            factor = 0.001 if suffix == "M" else (INCH_MM / 1000.0 if suffix == "I" else default_factor)
            symbols.append(parse_symbol(name, factor))
    return FeatureFile(units, feats, symbols)


def _parse_text(line: str, scale: float) -> Text:
    q1 = line.find("'")
    q2 = line.rfind("'")
    if q1 != -1 and q2 > q1:
        before, txt = line[:q1], line[q1 + 1:q2]
    else:
        before, txt = line.split(";", 1)[0], ""
    t = before.split()
    # T x y font pol orient_def xsize ysize width_factor
    x, y = float(t[1]) * scale, float(t[2]) * scale
    neg = t[4] == "N"
    angle, mirror, used = _orient(t, 5)
    i = 5 + used
    xsize = float(t[i]) * scale if len(t) > i else 1.0
    ysize = float(t[i + 1]) * scale if len(t) > i + 1 else xsize
    if not txt and len(t) > i + 3:
        txt = t[i + 3]
    return Text(x, y, neg, angle, mirror, xsize, ysize, txt)
