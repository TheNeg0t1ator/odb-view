# ODB-view

A fast ODB++ viewer (C++, Qt 6, OpenGL) built for one job: **find a component or net
fast, on either side of the board, flip the board when you need to, and follow where
copper goes.**

## Build

Needs CMake, Ninja, Qt 6 (MinGW 64-bit) and Qt's MinGW compiler. Default locations:
`%USERPROFILE%\Qt\6.12.1\mingw_64` and `%USERPROFILE%\Qt\Tools\mingw1510_64`
(override with `-QtDir` / `-MinGW`). Close the viewer before rebuilding.

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1          # build + run the tests
powershell -ExecutionPolicy Bypass -File build.ps1 -Clean   # from scratch
```

Everything ends up in `build\`. To use the viewer on another PC, copy the whole
`build` folder (the Qt DLLs are next to the exe).

## Run

```powershell
.\build\odbview.exe "C:\path\to\board.tgz"                 # or Ctrl+O / drag a .tgz, .zip or folder
.\build\odbview-cli.exe synth demo.tgz                     # write a synthetic demo board
.\build\odbview-cli.exe check "C:\path\to\board.tgz"       # anonymised report, safe to share
.\build\odbview-cli.exe check "C:\path\to\board.tgz" --trace   # ... and follow every net (counts only)
.\build\odbview.exe --bench "C:\path\to\board.tgz"         # frame timings only
```

`odbview-cli trace` and `odbview --shots` print names or save images. They exist for
synthetic boards; do not share their output for real boards.

## Using it

| Key / action | What it does |
|---|---|
| **Ctrl+F** | Jump to the search box |
| type `U12`, `R1*`, `n:GND`, `p:10K` | Search refdes **and** nets on both sides at once (`n:` nets, `c:` parts, `p:` part numbers, `*`/`?` wildcards) |
| **Enter** / click a result | Go to it. A bottom-side part flips the view automatically |
| **F** | Flip: mirror the view left↔right **and** switch to the other side's layers |
| **T** / **B** | Top / bottom view |
| **Home** | Fit board |
| **U** | Toggle mm / inch coordinates |
| wheel / drag | Zoom / pan (left, middle or right drag) |
| double-click a part | Highlight it and its pins |
| double-click a layer's colour | Change the colour |

Flip keeps your layer choice: if you showed copper + silk on top, flip shows copper +
silk on bottom. Like ViewMate's *Mirrored on X*, flipping only changes the view; the
X/Y readout stays in real board coordinates.

### Select and follow copper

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

## Real boards (customer data stays with you)

Tests only use synthetic boards. `odbview-cli check` prints only counts, timings and
fixed warning codes: never file paths, job/step/layer names, refdes, net names, part
numbers or coordinates, so you can paste it back for debugging. Things to look for:

* `RESULT: FAILED`
* `unknown records`: ODB++ record types the parser skipped
* `feature IDs … unresolved` and `pins without pad link`: net or pad mapping problems
* `unrecognised symbol families`: pad shapes that are not drawn yet
* `copper tracing` (with `--trace`): pins that could not be reached through copper

If something renders wrong, describe the pattern instead of sending data, e.g.
"bottom parts with rotation 270 are drawn 180° off". The pattern can then be added to
the synthetic board generator (`src/synth`) and the tests.

## How it draws

* Geometry is uploaded to the GPU once per layer, the first time the layer is shown.
  Zoom, pan and flip only change a view uniform.
* Lines, round and oval pads: instanced capsules, anti-aliased in the shader.
* Other pads: instanced triangle meshes. User symbols are expanded.
* Surfaces and text: counting stencil (islands +1, holes -1), no triangulation.
* Each layer is drawn into a 4x MSAA buffer, so negative features only erase their
  own layer, then blended on screen in layer order.

## Layout

| Folder | What |
|---|---|
| `src/core` | Qt-free: archives and `.Z`, parsers, loader, search, copper connectivity |
| `src/gfx` | tessellation and the OpenGL board view |
| `src/ui` | main window |
| `src/cli` | `odbview-cli` (check, trace, synth) |
| `src/synth` | synthetic board generator for tests and demos |
| `tests` | `odbview-tests` |

## Tests

`build.ps1` runs `build\odbview-tests.exe` after every build. It writes synthetic boards
(mm and inch, folder, `.Z`, `.tgz`, `.zip`) and checks parsing, search, copper routes,
and that `check` leaks no names. The renderer has no automated tests.

Not supported yet: step-and-repeat panels (counted in `check` but not drawn), barcodes,
some rare standard symbols (`moire`, home plates …), negative features inside user
symbols, and the pad resize factor.
