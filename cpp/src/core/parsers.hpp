#pragma once

#include <string_view>

#include "model.hpp"

namespace odb {

SymbolSpec parseSymbol(const std::string &name, double factor);
std::string symbolFamily(const std::string &name);

// Returns "mm" / "inch" when the line is a units header, empty otherwise.
std::string unitsFromLine(std::string_view line);

FeatureFile parseFeatures(std::string_view text, Diagnostics &diag, const char *filetype = "features");

void parseMatrix(std::string_view text, std::vector<std::string> &steps, std::vector<Layer> &layers);
void assignSides(std::vector<Layer> &layers);

std::vector<Component> parseComponents(std::string_view text, const std::string &side, int layer,
                                       Diagnostics &diag);

struct RawFid {
    char type;
    int layer, feature;
};

struct EdaData {
    std::vector<std::string> layers;
    std::vector<Net> nets;
    std::vector<Package> packages;
    std::vector<std::vector<std::vector<RawFid>>> rawFids;  // [net][subnet] -> fids
};
EdaData parseEda(std::string_view text, Diagnostics &diag);

void placeComponent(Component &c, const Package *pkg, Diagnostics &diag);
void compPoint(const Component &c, double u, double v, bool mirror, bool cw, double &x, double &y);

}  // namespace odb
