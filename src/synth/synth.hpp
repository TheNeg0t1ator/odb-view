// Synthetic ODB++ boards for tests and demos. No customer data is involved.
//
// The board is 60 x 40 mm with 4 copper layers, parts on both sides (rotated and
// mirrored), vias, an inner trace, a GND plane with holes and clearances, thermal
// pads, text, arcs, a user symbol and a sampler of standard symbols.
#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace synth {

struct Placement {
    std::string refdes, pkg;
    double x, y, rot;
    std::string side, part;
    std::vector<std::tuple<std::string, double, double>> pins;  // name, x, y (mm)
};

// What the generator wrote, so tests can compare the loader against it (mm).
struct Manifest {
    std::filesystem::path jobDir;
    std::string units;
    std::vector<Placement> comps;
    std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> nets;  // incl. $NONE$
    std::vector<std::tuple<double, double, std::string>> vias;
    std::vector<std::string> layerNames;
};

struct Options {
    std::string units = "mm";      // mm or inch
    std::string prefix;            // put in front of every refdes, net and part name
    std::string jobName = "synthjob";
    std::vector<std::string> compressLayers;  // write these features files as .Z
};

// Writes <outDir>/<jobName>/...
Manifest buildJob(const std::filesystem::path &outDir, const Options &o = {});

// Packs a job folder as .tgz or .zip (decided by the extension).
void writeArchive(const std::filesystem::path &jobDir, const std::filesystem::path &dest);

// Folder, or archive when dest ends in .tgz / .zip. Returns what was written.
std::filesystem::path makeDemo(const std::filesystem::path &dest, const std::string &units, bool compress);

}  // namespace synth
