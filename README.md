# ODB-view

A small ODB++ viewer (Python + PySide6) built for one job: **find a component or net
fast, on either side of the board, and flip the board when you need to.**

There is also a much faster **C++ / OpenGL version** in [cpp/](cpp/README.md).

## Run

```powershell
python -m pip install -e .[dev]      # once (PySide6 + pytest)
python -m odbview demo               # opens a synthetic demo board
python -m odbview C:\path\board.tgz  # open a real board (.tgz/.tar/.zip or extracted folder)
```

You can also drag a `.tgz` / `.zip` / job folder onto the window.

## Using it

| Key / action | What it does |
|---|---|
| **Ctrl+F** | Jump to the search box |
| type `U12`, `R1*`, `n:GND`, `p:10K` | Search refdes **and** nets on both sides at once (`n:` nets, `c:` parts, `p:` part numbers, `*`/`?` wildcards) |
| **Enter** / click a result | Go to it. A bottom-side part flips the view automatically |
| **F** | Flip: mirror the view left↔right **and** switch to the other side's layers |
| **T** / **B** | Top / bottom view |
| **Home** | Fit board |
| **Esc** | Clear highlight |
| **U** | Toggle mm / inch coordinates |
| click | Show what's under the cursor: layer, symbol, net, refdes.pin |
| double-click | Highlight that net (or that part) |
| wheel / drag | Zoom / pan (left, middle or right drag) |

* A highlighted net shows **filled** on visible layers and **dashed** on hidden
  layers, so you see where it goes on the other side without flipping.
* Flip keeps your layer choice: if you showed copper + silk + mask on top, flip shows
  copper + silk + mask on bottom. Inner layers keep their own on/off state.
* Like ViewMate's *Mirrored on X*, flipping only changes the view. The data and
  the X/Y readout stay in real board coordinates.
* Double-click a layer's colour swatch to change it.

## Testing on real boards (customer data stays with you)

Tests only use synthetic boards (`odbview/synth.py`). To check a real board, run:

```powershell
python -m odbview check C:\path\board.tgz
```

The report contains only counts, timings, fixed warning codes, record keywords and
code locations. It **never prints file paths, job/step/layer names, refdes, net
names, part numbers or coordinates**, so you can paste it back for debugging. Things
to look for:

* `RESULT: FAILED` plus a traceback of code locations.
* `unknown records`: ODB++ record types the parser skipped.
* `feature IDs … unresolved`, and `pins without pad link`: net or pad mapping problems.
* `unrecognised symbol families`: pad shapes that are not drawn yet.
* `outline transform chosen`: which rotation convention your CAD tool uses for
  bottom-side parts. This is detected automatically from the pin positions.

If something renders wrong, describe the pattern instead of sending data, e.g.
"bottom parts with rotation 270 are drawn 180° off" or "a `P` record with 9
fields". The pattern can then be added to the synthetic generator as a test.

## Development

```powershell
python -m pytest -q
python -m odbview.synth demo\demo_inch --units inch --compress   # write a test job
```

Layout: `odbview/io` (archive and `.Z` reading), `odbview/odb` (Qt-free parsers and
model), `odbview/search.py`, `odbview/check.py`, `odbview/ui` (PySide6).

Not supported yet: step-and-repeat panels (counted in `check` but not drawn), barcodes,
and some rare standard symbols (`moire`, home plates …). These are reported by `check`.
