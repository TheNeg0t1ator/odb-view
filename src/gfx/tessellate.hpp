// Turns ODB++ features into GPU-ready arrays (mm, Y up) and does CPU hit tests.
#pragma once

#include <array>
#include <vector>

#include "core/model.hpp"

namespace odb {

struct PadInst {
    float x, y, c, s, m;  // position, cos/sin of the clockwise rotation, mirror (+1/-1)
};
// Capsule or box swept along a segment. hw < 0: half width in pixels.
struct LineInst {
    float x0, y0, x1, y1, hw, square;
};
struct PadGroup {
    std::vector<float> mesh;  // triangle list, local coords
    std::vector<PadInst> inst;
};

// Features of one polarity. Order inside a run does not matter.
struct RunGeom {
    bool neg = false;
    std::vector<PadGroup> pads;
    std::vector<LineInst> lines;
    std::vector<float> fans;  // triangle fans of all contours (counting stencil)
    std::array<float, 4> fanBox{1e30f, 1e30f, -1e30f, -1e30f};
};

struct LayerGeom {
    std::vector<RunGeom> runs;
    long droppedNegatives = 0;  // negative features inside user symbols (not drawn)
};

// subset == nullptr: every feature. forcePositive: ignore polarity (highlights).
LayerGeom buildLayer(const Job &job, const FeatureFile &ff, const std::vector<int> *subset = nullptr,
                     bool forcePositive = false);

void addPolyline(std::vector<LineInst> &out, const std::vector<double> &pts, float hw, bool close);

std::vector<float> symbolMesh(const SymbolSpec &s);

bool featureHit(const Job &job, const FeatureFile &ff, const Feature &f, double x, double y, double tol,
                int depth = 0);

}  // namespace odb
