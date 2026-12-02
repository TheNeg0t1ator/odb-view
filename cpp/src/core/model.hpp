// In-memory model of an ODB++ step. All coordinates are millimetres, Y up.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace odb {

constexpr double INCH_MM = 25.4;

// Warning codes and unknown-record counters. Codes are fixed strings chosen by
// this code base and never contain board data, so they are safe to print.
struct Diagnostics {
    std::map<std::string, long> warnings;
    std::map<std::string, long> unknown;
    std::mutex mu;
    void warn(const std::string &code, long n = 1) {
        std::lock_guard<std::mutex> g(mu);
        warnings[code] += n;
    }
    void unknownRecord(const std::string &filetype, std::string_view kw);
    void merge(const Diagnostics &o);
};

enum class Shape : uint8_t {
    Round, Square, Rect, RRect, CRect, Oval, Ellipse, Diamond, Oct, DonutR, DonutS,
    HexL, HexS, Tri, Bfr, Bfs, ThermalR, ThermalS, Null, User, Unknown
};
const char *shapeName(Shape s);

struct SymbolSpec {
    std::string name;
    Shape shape = Shape::Unknown;
    std::array<double, 5> d{};  // dimensions in mm (angles/counts raw)
    double extent = 0;          // radius of a circle containing the symbol (mm)
    double lineWidth() const {
        if (shape == Shape::Round || shape == Shape::Square) return d[0];
        return extent * 2;
    }
};

enum class Kind : uint8_t { Pad, Line, Arc, Surface, Text, Other };

struct Contour {
    bool hole = false;
    std::vector<double> pts;  // x0,y0,x1,y1,... arcs flattened
};

struct SurfaceData {
    std::vector<Contour> contours;
};

struct ArcData {
    double xc, yc;
};

struct TextData {
    double xsize, ysize;
    std::string text;
};

struct Feature {
    Kind kind = Kind::Other;
    bool neg = false;
    bool mirror = false;
    bool cw = false;
    int32_t sym = -1;
    float angle = 0;     // pads/text, degrees clockwise
    uint32_t aux = 0;    // index into arcs / surfaces / texts
    double x = 0, y = 0;  // pad/text position, line/arc start
    double x2 = 0, y2 = 0;  // line/arc end
};

struct FeatureFile {
    std::string units = "inch";
    std::vector<Feature> features;
    std::vector<SymbolSpec> symbols;
    std::vector<ArcData> arcs;
    std::vector<SurfaceData> surfaces;
    std::vector<TextData> texts;
};

struct Layer {
    std::string name, type, context, polarity = "POSITIVE";
    int row = 0;
    std::string side;  // top / bottom / inner / both / "" (none)
    std::string startName, endName;
    bool present = false, pending = false, compressed = false;
    FeatureFile data;
    std::vector<int32_t> featureNet;  // per feature, -1 = none (filled from eda FIDs)

    std::string key() const;
    bool isCopper() const { return type == "SIGNAL" || type == "POWER_GROUND" || type == "MIXED"; }
    bool isComponent() const { return type == "COMPONENT"; }
    bool isDrill() const { return type == "DRILL" || type == "ROUT"; }
};

struct Pin {
    int index = 0;
    std::string name;
    double x = 0, y = 0;
    int net = -1, subnet = -1;
    std::vector<std::pair<int, int>> fids;  // (layer index, feature index)
};

struct Package {
    int index = 0;
    std::string name;
    std::vector<std::vector<double>> outlines;  // closed polylines, local coords
    std::vector<std::tuple<std::string, double, double>> pins;
};

struct Component {
    std::string side;  // top / bottom
    int index = 0;     // index within its components file
    std::string refdes, part;
    int pkgRef = -1;
    double x = 0, y = 0, rot = 0;
    bool mirror = false;
    std::vector<Pin> pins;
    std::map<std::string, std::string> props;
    int layer = -1;  // component layer index
    const Package *package = nullptr;
    bool xfMirror = false, xfCw = true;  // outline transform chosen by best pin fit
    std::vector<std::vector<double>> outlines;  // world coords
    std::array<double, 4> bbox{};  // x0, y0, x1, y1
    const char *sideTag() const { return side == "top" ? "TOP" : "BOT"; }
};

struct SubNet {
    std::string kind;  // TOP, VIA, TRC, PLN, ...
    std::string side;
    int comp = -1, pin = -1;
    std::vector<std::pair<int, int>> fids;  // resolved (layer, feature)
};

struct Net {
    int index = 0;
    std::string name;
    std::vector<SubNet> subnets;
    std::vector<std::pair<int, int>> pins;  // (component index in step, pin index in component)
};

struct Step {
    std::string name;
    std::vector<Layer> layers;
    std::vector<Component> components;
    std::vector<Package> packages;
    std::vector<Net> nets;
    std::unique_ptr<FeatureFile> profile;
    std::vector<std::string> edaLayerNames;
    int stepRepeatCount = 0;
    long fidTotal = 0, fidUnresolved = 0;
    // (layer, feature) -> (component index, pin index)
    std::unordered_map<uint64_t, std::pair<int, int>> padPin;

    int layerIndex(const std::string &name) const;
    std::array<double, 4> bbox() const;
};

struct Job {
    std::string name, sourceKind;
    uint64_t sourceSize = 0;
    std::vector<std::string> stepNames;
    Step step;
    Diagnostics diag;
    std::unordered_map<std::string, std::unique_ptr<FeatureFile>> userSymbols;
    std::vector<std::pair<std::string, double>> timings;
    std::function<void(Layer &)> loader;  // parses a pending layer

    void ensureFeatures(Layer &l) {
        if (l.pending && loader) loader(l);
    }
};

inline uint64_t fidKey(int layer, int feature) {
    return (uint64_t(uint32_t(layer)) << 32) | uint32_t(feature);
}

}  // namespace odb
