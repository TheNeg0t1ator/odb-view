"""Load an ODB++ job (folder or archive) into the in-memory model."""

from __future__ import annotations

import os
import time

from ..io.archive import JobFS
from .components import parse_components, place_component
from .eda import parse_eda
from .features import parse_features
from .geom import features_bbox
from .matrix import parse_matrix
from .model import Diagnostics, FeatureFile, Job, Step


def _pick_step(names: list[str], fs: JobFS, wanted: str | None) -> str:
    if wanted:
        for n in names:
            if n.lower() == wanted.lower():
                return n
        raise ValueError("requested step not found in job")
    for n in names:
        if n.lower() == "pcb":
            return n
    for n in names:
        if fs.exists(f"steps/{n}/eda/data"):
            return n
    return names[0]


def load_job(path: str | os.PathLike, step_name: str | None = None) -> Job:
    timings: dict[str, float] = {}
    t0 = time.perf_counter()
    diag = Diagnostics()

    fs = JobFS.open(path)
    timings["read source"] = time.perf_counter() - t0

    t = time.perf_counter()
    mtext = fs.text("matrix/matrix") or ""
    step_names, layers = parse_matrix(mtext)
    if not step_names:
        step_names = fs.subdirs("steps")
    if not step_names:
        raise ValueError("job has no steps")
    chosen = _pick_step(step_names, fs, step_name)
    step = Step(name=chosen, layers=layers)
    sbase = f"steps/{chosen}"
    timings["matrix"] = time.perf_counter() - t

    # ---------------------------------------------------------------- layers
    user_symbols: dict[str, FeatureFile] = {}
    seen_symbols: set[str] = set()
    extents: dict[str, float] = {}

    def resolve_user_symbols(specs: list) -> None:
        all_specs = list(specs)
        todo = [s.name for s in all_specs if s.shape == "unknown" and s.name]
        while todo:
            name = todo.pop()
            key = name.lower()
            if key in seen_symbols:
                continue
            seen_symbols.add(key)
            text = fs.text(f"symbols/{name}/features")
            if text is None:
                diag.warn("unknown symbol (not standard, no user symbol)")
                continue
            ff = parse_features(text, diag, "symbol")
            user_symbols[key] = ff
            all_specs += ff.symbols
            todo += [s.name for s in ff.symbols if s.shape == "unknown" and s.name]
            b = features_bbox(ff.features, ff.symbols)
            extents[key] = max(abs(v) for v in b) * 1.4142 if b else 0.0
        for s in all_specs:
            key = s.name.lower()
            if s.shape == "unknown" and key in user_symbols:
                s.shape = "user"
                s.extent = extents[key]

    def parse_layer(layer) -> None:
        rel = f"{sbase}/layers/{layer.name}/features"
        text = fs.text(rel)
        layer.pending = False
        if text is None:
            return
        layer.present = True
        layer.compressed = fs.is_compressed(rel)
        ff = parse_features(text, diag, "features")
        layer.units, layer.features, layer.symbols = ff.units, ff.features, ff.symbols
        resolve_user_symbols(ff.symbols)

    # Board layers are parsed now (nets reference them); documentation / misc
    # layers are often huge and rarely looked at, so they are parsed on demand.
    t = time.perf_counter()
    for layer in layers:
        if layer.context == "BOARD":
            parse_layer(layer)
        elif fs.exists(f"{sbase}/layers/{layer.name}/features"):
            layer.present = True
            layer.pending = True
    timings["layers"] = time.perf_counter() - t

    # ------------------------------------------------------------- profile
    ptext = fs.text(f"{sbase}/profile")
    if ptext is not None:
        step.profile = parse_features(ptext, diag, "profile")
    hdr = fs.text(f"{sbase}/stephdr") or ""
    step.step_repeat_count = sum(1 for ln in hdr.splitlines() if ln.strip().upper().startswith("STEP-REPEAT"))

    # ---------------------------------------------------------- components
    t = time.perf_counter()
    by_side: dict[str, list] = {"top": [], "bottom": []}
    for layer in layers:
        if not layer.is_component:
            continue
        text = fs.text(f"{sbase}/layers/{layer.name}/components")
        if text is None:
            continue
        layer.present = True
        side = layer.side if layer.side in ("top", "bottom") else "top"
        comps = parse_components(text, side, layer.key, diag)
        by_side[side] += comps
        step.components += comps
    timings["components"] = time.perf_counter() - t

    # ----------------------------------------------------------------- eda
    t = time.perf_counter()
    etext = fs.text(f"{sbase}/eda/data")
    if etext is not None:
        eda = parse_eda(etext, diag)
        step.eda_layer_names = eda.layers
        step.packages = eda.packages
        step.nets = eda.nets
        layer_by_key = {l.key: l for l in layers}
        for net in eda.nets:
            for sub in net.subnets:
                for _typ, li, fi in eda.raw_fids.get(id(sub), ()):
                    step.fid_total += 1
                    lname = eda.layers[li] if 0 <= li < len(eda.layers) else None
                    layer = layer_by_key.get(lname) if lname else None
                    if layer is not None and layer.pending:
                        parse_layer(layer)
                    if layer is None or not 0 <= fi < len(layer.features):
                        step.fid_unresolved += 1
                        continue
                    sub.fids.append((layer.key, fi))
                    layer.feature_net[fi] = net.index
                if sub.kind == "TOP" and sub.comp >= 0:
                    comps = by_side.get(sub.side, [])
                    if sub.comp < len(comps):
                        comp = comps[sub.comp]
                        pin = next((p for p in comp.pins if p.index == sub.pin), None)
                        if pin is not None:
                            pin.fids += sub.fids
                            if pin.net < 0:
                                pin.net = net.index
                            for key in sub.fids:
                                step.pad_pin[key] = (comp, sub.pin)
                    else:
                        diag.warn("eda: subnet references missing component")
        if step.fid_unresolved:
            diag.warn("eda: feature IDs that do not resolve", step.fid_unresolved)
    else:
        diag.warn("no eda/data (no net names or package outlines)")
    timings["eda"] = time.perf_counter() - t

    # net -> pins, from the components files (authoritative pin positions)
    for comp in step.components:
        for i, pin in enumerate(comp.pins):
            if 0 <= pin.net < len(step.nets):
                step.nets[pin.net].pins.append((comp, i))
        pkg = step.packages[comp.pkg_ref] if 0 <= comp.pkg_ref < len(step.packages) else None
        place_component(comp, pkg, diag)

    timings["total"] = time.perf_counter() - t0
    return Job(
        name=fs.name, source_kind=fs.kind, source_size=fs.source_size,
        step_names=step_names, step=step, diag=diag, user_symbols=user_symbols, timings=timings,
        loader=parse_layer,
    )
