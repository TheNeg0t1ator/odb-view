# Build ODB-view (C++) with the Qt 6 MinGW toolchain.
#   .\build.ps1            configure + build (Release) + deploy Qt DLLs + run the tests
#   .\build.ps1 -Clean     wipe the build folder first
#   .\build.ps1 -CliOnly   build only the console tools and tests (no Qt needed)
#   .\build.ps1 -NoTest    skip the tests
param(
    [switch]$Clean,
    [switch]$CliOnly,
    [switch]$NoTest,
    [string]$QtDir = "$env:USERPROFILE\Qt\6.12.1\mingw_64",
    [string]$MinGW = "$env:USERPROFILE\Qt\Tools\mingw1510_64"
)
$ErrorActionPreference = 'Continue'  # native tools write progress to stderr; check $LASTEXITCODE instead
$src = $PSScriptRoot
$build = Join-Path $src 'build'

if (-not (Test-Path "$MinGW\bin\g++.exe")) { throw "MinGW not found at $MinGW" }
if (-not $CliOnly -and -not (Test-Path "$QtDir\lib\cmake\Qt6")) { throw "Qt not found at $QtDir" }

# Qt's own compiler first on PATH so headers, libs and runtime match.
$env:PATH = "$MinGW\bin;$QtDir\bin;$env:PATH"
if ($Clean -and (Test-Path $build)) { Remove-Item -Recurse -Force $build }

$cfg = @('-S', $src, '-B', $build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
         "-DCMAKE_CXX_COMPILER=$MinGW\bin\g++.exe", "-DZLIB_ROOT=$MinGW\x86_64-w64-mingw32")
if ($CliOnly) { $cfg += '-DCMAKE_DISABLE_FIND_PACKAGE_Qt6=ON' } else { $cfg += "-DCMAKE_PREFIX_PATH=$QtDir", '-DCMAKE_DISABLE_FIND_PACKAGE_Qt6=OFF' }
cmake @cfg
if ($LASTEXITCODE) { throw 'configure failed' }
cmake --build $build --parallel
if ($LASTEXITCODE) { throw 'build failed' }

if (-not $CliOnly) {
    if (-not (Test-Path "$build\odbview.exe")) { throw 'odbview.exe was not built (Qt6 not found by CMake?)' }
    # copy Qt DLLs + plugins (+ software OpenGL fallback) next to the exe
    windeployqt --release --no-translations --no-system-d3d-compiler --compiler-runtime "$build\odbview.exe" | Out-Null
    if ($LASTEXITCODE) { throw 'windeployqt failed' }
    Copy-Item "$QtDir\bin\opengl32sw.dll" $build -Force
    Write-Host "Built: $build\odbview.exe"
}
Write-Host "Built: $build\odbview-cli.exe"
if (-not $NoTest) {
    & "$build\odbview-tests.exe"
    if ($LASTEXITCODE) { throw 'tests failed' }
}
