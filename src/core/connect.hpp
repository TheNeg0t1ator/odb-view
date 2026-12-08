// Follows copper from one feature to everything it touches, through vias, and
// records the route. Qt-free.
//
// Inside a named net only features of that net are considered (eda/data FIDs), so
// geometry decides the route, never the net membership. Features without a net are
// followed by geometry alone.
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "model.hpp"

namespace odb {

// Uniform grid over the feature boxes of one layer.
class FeatureGrid {
public:
    explicit FeatureGrid(const FeatureFile &ff);
    size_t featureCount() const { return boxes_.size(); }
    // Calls fn(feature) once for each feature whose box overlaps b (any polarity).
    // fn must not query the same grid again.
    void query(const std::array<double, 4> &b, const std::function<void(int)> &fn);

private:
    std::vector<std::array<double, 4>> boxes_;
    std::vector<uint32_t> stamp_;
    uint32_t now_ = 0;
    std::vector<int> start_, items_, big_;
    double x0_ = 0, y0_ = 0, cell_ = 1;
    int nx_ = 0, ny_ = 0;
};

struct TraceNode {
    int layer, feature, parent, hops;  // parent: index into Trace::nodes, -1 for the start
};
struct TracePin {
    int comp, pin;  // component index, position in Component::pins
    int node = -1;  // -1: in the net, but not reached through the drawn copper
};
struct Trace {
    int net = -1;                  // -1: no named net, followed by geometry alone
    std::vector<TraceNode> nodes;  // breadth-first order, node 0 is the start
    std::vector<TracePin> pins;    // reached pins first, nearest first
};
struct RouteVia {
    double x, y;
    int from, to;  // copper layers
};
struct Route {
    std::vector<std::pair<int, int>> features;  // (layer, feature) from start to end
    std::vector<int> layers;                    // copper layers in the order they are used
    std::vector<RouteVia> vias;                 // layer changes, in order
};

struct Geo;  // collision shape of a feature

class Connectivity {
public:
    explicit Connectivity(Job &job);
    ~Connectivity();

    FeatureGrid &grid(int layer);
    bool traceable(int layer) const;  // copper or drill
    int namedNet(int layer, int feature) const;  // -1 for none and for $NONE$
    // sameLayer: only copper joined on this layer (no vias), and only the pins on it
    Trace trace(int layer, int feature, bool sameLayer = false);
    bool largeNet(int net) const;  // ground, or so many pins that showing it all hides the board
    Route route(const Trace &t, int node) const;

private:
    std::shared_ptr<Geo> geo(int layer, int feature);
    bool erased(int layer, int after, double x, double y);

    Job &job_;
    std::vector<std::unique_ptr<FeatureGrid>> grids_;
    std::vector<std::vector<int>> linked_;  // drill layer <-> copper layers it spans
    std::vector<char> netNamed_;
    std::unordered_map<uint64_t, int> barrel_;  // (layer, feature) -> id of its via / toeprint subnet
    std::vector<const SubNet *> barrels_;
    std::unordered_map<uint64_t, std::shared_ptr<Geo>> surfaces_, small_;
};

}  // namespace odb
