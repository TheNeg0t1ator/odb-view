# ODB-view (C++ / OpenGL)

C++ port of the Python viewer in the parent folder, with the same search, flip,
layers, highlight and click query. Same shortcuts (see the main README).

## Build

Needs CMake, Ninja, Qt 6 (MinGW 64-bit) and Qt's MinGW compiler. Default locations:
`%USERPROFILE%\Qt\6.12.1\mingw_64` and `%USERPROFILE%\Qt\Tools\mingw1510_64`
(override with `-QtDir` / `-MinGW`). Close the viewer before rebuilding.

```powershell
powershell -ExecutionPolicy Bypass -File cpp\build.ps1
```

## Run

```powershell
.\cpp\build\odbview.exe "C:\path\to\board.tgz"
.\cpp\build\odbview-cli.exe check "C:\path\to\board.tgz"   # anonymised, safe to share
.\cpp\build\odbview.exe --bench "C:\path\to\board.tgz"     # frame timings only
```

`odbview-cli dump`, `odbview-cli trace` and `odbview --shots` reveal names / save images. They exist for
tests on synthetic boards; do not share their output for real boards.

## Select and follow copper

| Action | What it does |
|---|---|
| **S**: Select tool (default), click copper | Shows the net name and marks the copper joined to it on that layer (yellow). Vias are not followed and the view does not move |
| **P**: Path tool, click copper | The **Selection** panel lists the pins it reaches and the layers on the way |
| double-click with the Path tool | Highlight the whole net on all layers (hatched on hidden layers) |
| click a row in the panel, or **N** / **Shift+N** | Follow the route to that pin. Each via is numbered, e.g. `1: TOP > SIG3` |
| **G**: Large nets (off by default) | Off: clicking GND and the like marks only the clicked item. On: both tools work on them too; the view still stays where it is |
| **Esc** | Clear |

A net is "large" when it is called GND, AGND, DGND, PGND, SGND, VSS or GROUND, has
GND/VSS in its name and more than 50 pins, or has more than 300 pins. Finding a large
net through the search box always shows all of it.

Where things overlap, a click picks pads and traces first, then parts, then copper
areas. Only visible layers can be clicked, but routes run through hidden layers too.

The route is the one with the fewest pieces of copper, not the shortest in mm. Inside
a named net only that net's copper is used. Copper without a net name is followed by
geometry alone. Routes stop at components: they do not continue through a resistor.

`odbview-cli check <board> --trace` follows every net and prints counts only.

## How it draws

* Geometry is uploaded to the GPU once per layer, the first time the layer is shown.
  Zoom, pan and flip only change a view uniform.
* Lines, round and oval pads: instanced capsules, anti-aliased in the shader.
* Other pads: instanced triangle meshes. User symbols are expanded.
* Surfaces and text: counting stencil (islands +1, holes -1), no triangulation.
* Each layer is drawn into a 4x MSAA buffer, so negative features only erase their
  own layer, then blended on screen in layer order.

## Differences from the Python version

* Highlighted parts of a net on hidden layers are hatched instead of dashed.
* Negative features inside user symbols are not drawn (`--bench` counts them).

## Tests

`python -m pytest -q` compares the C++ loader with the Python loader on synthetic
boards, tests the routes, and checks that `check` leaks nothing (skipped when the CLI is not built).
The renderer itself has no automated tests.
