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

`odbview-cli dump` and `odbview --shots` reveal names / save images. They exist for
tests on synthetic boards; do not share their output for real boards.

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
boards and checks that `check` leaks nothing (skipped when the CLI is not built).
The renderer itself has no automated tests.
