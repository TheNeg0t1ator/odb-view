#include "synth.hpp"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <stdexcept>

#include "core/archive.hpp"

namespace fs = std::filesystem;

namespace synth {
namespace {

constexpr double INCH = 25.4;

std::string f6(double v) {
    char b[64];
    std::snprintf(b, sizeof b, "%.6f", v);
    return b;
}
std::string g(double v) {  // Python's {:g}
    char b[64];
    std::snprintf(b, sizeof b, "%g", v);
    return b;
}
std::string trimmed4(double v) {  // {:.4f} without trailing zeros
    char b[64];
    std::snprintf(b, sizeof b, "%.4f", v);
    std::string s = b;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}
std::string join(const std::vector<std::string> &v, const char *sep) {
    std::string r;
    for (size_t i = 0; i < v.size(); ++i) r += (i ? sep : "") + v[i];
    return r;
}

// ------------------------------------------------------------------ packages
struct Package {
    std::vector<std::tuple<std::string, double, double>> pins;  // name, u, v
    std::string shape;
    std::vector<double> dims;
    double ox, oy, ow, oh;  // outline rectangle
    bool th;                // through-hole
};
const std::vector<std::string> PKG_ORDER = {"SOIC8", "R0603", "C0603", "CONN4"};
const std::map<std::string, Package> PACKAGES = {
    {"SOIC8", {{{"1", -2.7, 1.905}, {"2", -2.7, 0.635}, {"3", -2.7, -0.635}, {"4", -2.7, -1.905},
                {"5", 2.7, -1.905}, {"6", 2.7, -0.635}, {"7", 2.7, 0.635}, {"8", 2.7, 1.905}},
               "rect", {1.5, 0.6}, -2.0, -2.5, 4.0, 5.0, false}},
    {"R0603", {{{"1", -0.8, 0.0}, {"2", 0.8, 0.0}}, "rect", {0.9, 0.9}, -1.3, -0.65, 2.6, 1.3, false}},
    {"C0603", {{{"1", -0.8, 0.0}, {"2", 0.8, 0.0}}, "oval", {0.9, 0.95}, -1.3, -0.65, 2.6, 1.3, false}},
    {"CONN4", {{{"1", -3.81, 0.0}, {"2", -1.27, 0.0}, {"3", 1.27, 0.0}, {"4", 3.81, 0.0}}, "round", {1.6},
               -5.0, -1.5, 10.0, 3.0, true}},
};

// Writer convention: mirror X, then rotate clockwise.
std::pair<double, double> place(double x, double y, double rot, bool mirror, double u, double v) {
    if (mirror) u = -u;
    double a = rot * M_PI / 180, c = std::cos(a), s = std::sin(a);
    return {x + u * c + v * s, y - u * s + v * c};
}

// ------------------------------------------------------------ feature writer
struct Seg {
    char t;  // 'S' line to (x, y), 'C' arc to (x, y) around (xc, yc)
    double x, y, xc = 0, yc = 0;
    bool cw = false;
};
struct Contour {
    bool hole;
    std::vector<Seg> segs;
};
struct Rec {
    char kind;
    double x = 0, y = 0, x2 = 0, y2 = 0, xc = 0, yc = 0, angle = 0, size = 0;
    int sym = 0;
    bool neg = false, mirror = false, cw = false;
    std::string text;
    std::vector<Contour> contours;
};
struct SymKey {
    std::string shape;  // "raw": dims unused, name is the literal symbol name
    std::vector<double> dims;
    std::string name;
};

std::string symbolName(const SymKey &k, const std::string &units) {
    if (k.shape == "raw") return k.name;
    double f = units == "inch" ? 1000.0 / INCH : 1000.0;  // mm -> mil / micron
    std::vector<std::string> d, raw;
    for (double v : k.dims) {
        d.push_back(trimmed4(v * f));
        raw.push_back(g(v));
    }
    const std::string &s = k.shape;
    if (s == "round") return "r" + d[0];
    if (s == "square") return "s" + d[0];
    if (s == "rect") return "rect" + d[0] + "x" + d[1];
    if (s == "rrect") return "rect" + d[0] + "x" + d[1] + "xr" + d[2];
    if (s == "oval") return "oval" + d[0] + "x" + d[1];
    if (s == "di") return "di" + d[0] + "x" + d[1];
    if (s == "oct") return "oct" + d[0] + "x" + d[1] + "x" + d[2];
    if (s == "donut_r") return "donut_r" + d[0] + "x" + d[1];
    if (s == "hex_l") return "hex_l" + d[0] + "x" + d[1] + "x" + d[2];
    if (s == "tri") return "tri" + d[0] + "x" + d[1];
    if (s == "el") return "el" + d[0] + "x" + d[1];
    if (s == "bfr") return "bfr" + d[0];
    if (s == "thr") return "thr" + d[0] + "x" + d[1] + "x" + raw[2] + "x" + raw[3] + "x" + d[4];  // od id angle spokes gap
    throw std::invalid_argument("unknown shape");
}

struct LayerW {
    std::map<std::string, int> index;
    std::vector<SymKey> syms;
    std::vector<Rec> recs;

    int symbol(const SymKey &k) {
        std::string key = k.shape + "|" + k.name;
        for (double d : k.dims) key += "|" + f6(d);
        auto it = index.find(key);
        if (it != index.end()) return it->second;
        index[key] = int(syms.size());
        syms.push_back(k);
        return int(syms.size()) - 1;
    }
    int sym(const std::string &shape, std::vector<double> dims) { return symbol({shape, std::move(dims), ""}); }
    int raw(const std::string &name) { return symbol({"raw", {}, name}); }
    int add(Rec r) {
        recs.push_back(std::move(r));
        return int(recs.size()) - 1;
    }
    int pad(double x, double y, int s, bool neg = false, double angle = 0, bool mirror = false) {
        Rec r{'P'};
        r.x = x, r.y = y, r.sym = s, r.neg = neg, r.angle = angle, r.mirror = mirror;
        return add(r);
    }
    int line(double xs, double ys, double xe, double ye, int s) {
        Rec r{'L'};
        r.x = xs, r.y = ys, r.x2 = xe, r.y2 = ye, r.sym = s;
        return add(r);
    }
    int arc(double xs, double ys, double xe, double ye, double xc, double yc, int s, bool cw) {
        Rec r{'A'};
        r.x = xs, r.y = ys, r.x2 = xe, r.y2 = ye, r.xc = xc, r.yc = yc, r.sym = s, r.cw = cw;
        return add(r);
    }
    int surface(std::vector<Contour> c) {
        Rec r{'S'};
        r.contours = std::move(c);
        return add(r);
    }
    int text(double x, double y, const std::string &s, double size, bool mirror = false) {
        Rec r{'T'};
        r.x = x, r.y = y, r.text = s, r.size = size, r.mirror = mirror;
        return add(r);
    }

    std::string render(const std::string &units) const {
        double k = units == "inch" ? 1 / INCH : 1.0;
        auto f = [&](double v) { return f6(v * k); };
        std::vector<std::string> out = {std::string("UNITS=") + (units == "inch" ? "INCH" : "MM"), "#", "#Num Features", "#",
                                        "F " + std::to_string(recs.size()), "#", "#Feature symbol names", "#"};
        for (size_t i = 0; i < syms.size(); ++i) out.push_back("$" + std::to_string(i) + " " + symbolName(syms[i], units));
        for (const char *l : {"#", "#Feature attribute names", "#", "@0 .smd", "#", "#Layer features", "#"}) out.push_back(l);
        for (const Rec &r : recs) {
            std::string pol = r.neg ? "N" : "P";
            if (r.kind == 'P') {
                std::string orient;
                if (std::fmod(r.angle, 90) == 0 && !(r.mirror && r.angle != 0))
                    orient = std::to_string(int(std::floor(r.angle / 90)) % 4 + (r.mirror ? 4 : 0));
                else
                    orient = std::string(r.mirror ? "9 " : "8 ") + g(r.angle);
                out.push_back("P " + f(r.x) + " " + f(r.y) + " " + std::to_string(r.sym) + " " + pol + " 0 " + orient + ";0");
            } else if (r.kind == 'L') {
                out.push_back("L " + f(r.x) + " " + f(r.y) + " " + f(r.x2) + " " + f(r.y2) + " " + std::to_string(r.sym) + " " +
                              pol + " 0");
            } else if (r.kind == 'A') {
                out.push_back("A " + f(r.x) + " " + f(r.y) + " " + f(r.x2) + " " + f(r.y2) + " " + f(r.xc) + " " + f(r.yc) +
                              " " + std::to_string(r.sym) + " " + pol + " 0 " + (r.cw ? "Y" : "N"));
            } else if (r.kind == 'S') {
                out.push_back("S " + pol + " 0");
                for (const Contour &c : r.contours) {
                    double x0 = c.segs[0].x, y0 = c.segs[0].y;
                    out.push_back("OB " + f(x0) + " " + f(y0) + (c.hole ? " H" : " I"));
                    for (size_t i = 1; i < c.segs.size(); ++i) {
                        const Seg &s = c.segs[i];
                        if (s.t == 'S')
                            out.push_back("OS " + f(s.x) + " " + f(s.y));
                        else
                            out.push_back("OC " + f(s.x) + " " + f(s.y) + " " + f(s.xc) + " " + f(s.yc) + (s.cw ? " Y" : " N"));
                    }
                    out.push_back("OS " + f(x0) + " " + f(y0));
                    out.push_back("OE");
                }
                out.push_back("SE");
            } else if (r.kind == 'T') {
                std::string orient = std::to_string(int(std::floor(r.angle / 90)) % 4 + (r.mirror ? 4 : 0));
                out.push_back("T " + f(r.x) + " " + f(r.y) + " standard P " + orient + " " + f(r.size * 0.8) + " " + f(r.size) +
                              " 1.00000 '" + r.text + "' 1");
            }
        }
        return join(out, "\n") + "\n";
    }
};

void writeFile(const fs::path &p, const std::string &data) {
    fs::create_directories(p.parent_path());
    std::ofstream o(p, std::ios::binary);
    o << data;
    if (!o) throw std::runtime_error("cannot write file");
}

struct LayerDef {
    const char *name, *type, *context;
};
const std::vector<LayerDef> LAYERS = {
    {"comp_+_top", "COMPONENT", "BOARD"}, {"sst", "SILK_SCREEN", "BOARD"}, {"smt", "SOLDER_MASK", "BOARD"},
    {"top", "SIGNAL", "BOARD"},           {"gnd", "POWER_GROUND", "BOARD"}, {"sig3", "SIGNAL", "BOARD"},
    {"bottom", "SIGNAL", "BOARD"},        {"smb", "SOLDER_MASK", "BOARD"},  {"ssb", "SILK_SCREEN", "BOARD"},
    {"comp_+_bot", "COMPONENT", "BOARD"}, {"drill", "DRILL", "BOARD"},      {"drawing", "DOCUMENT", "MISC"},
};
const std::vector<std::string> EDA_LAYERS = {"top", "gnd", "sig3", "bottom", "drill", "sst", "smt", "smb", "ssb"};

using Fid = std::pair<std::string, int>;  // layer name, feature index
}  // namespace

Manifest buildJob(const fs::path &outDir, const Options &o) {
    const std::string &P = o.prefix;
    const fs::path job = outDir / o.jobName;
    std::map<std::string, LayerW> L;
    for (const LayerDef &d : LAYERS)
        if (std::string(d.type) != "COMPONENT") L[d.name];

    std::vector<Placement> pl = {
        {P + "U1", "SOIC8", 15, 20, 0, "top", P + "MCU-A"},     {P + "R1", "R0603", 30, 10, 0, "top", P + "RES-10K"},
        {P + "R2", "R0603", 30, 15, 90, "top", P + "RES-10K"},  {P + "R3", "R0603", 35, 12, 45, "top", P + "RES-1K"},
        {P + "C1", "C0603", 10, 30, 0, "top", P + "CAP-100N"},  {P + "C2", "C0603", 20, 31, 270, "top", P + "CAP-100N"},
        {P + "J1", "CONN4", 48, 32, 0, "top", P + "HDR-4"},     {P + "U2", "SOIC8", 40, 20, 90, "bottom", P + "MCU-B"},
        {P + "R4", "R0603", 12, 8, 0, "bottom", P + "RES-10K"}, {P + "R5", "R0603", 25, 27, 180, "bottom", P + "RES-10K"},
        {P + "C3", "C0603", 46, 8, 0, "bottom", P + "CAP-1U"},  {P + "C4", "C0603", 53, 15, 30, "bottom", P + "CAP-1U"},
    };
    for (int k = 0; k < 5; ++k)
        pl.push_back({P + "R" + std::to_string(10 + k), "R0603", 5 + 3.2 * k, 36, 0, "top", P + "RES-330"});
    for (int k = 0; k < 3; ++k)
        pl.push_back({P + "C" + std::to_string(10 + k), "C0603", 8 + 4.0 * k, 4, 90, "bottom", P + "CAP-10N"});
    auto comp = [&](const std::string &ref) -> Placement & {
        for (auto &p : pl)
            if (p.refdes == ref) return p;
        throw std::logic_error("no such part");
    };

    // ---------------------------------------------------------------- pads
    std::map<std::pair<std::string, std::string>, std::vector<Fid>> padFids;
    auto plus = [](std::vector<double> d, double e) {
        for (double &v : d) v += e;
        return d;
    };
    for (Placement &p : pl) {
        const Package &pk = PACKAGES.at(p.pkg);
        bool mirror = p.side == "bottom";
        std::string copper = mirror ? "bottom" : "top", mask = mirror ? "smb" : "smt", silk = mirror ? "ssb" : "sst";
        for (auto &[name, u, v] : pk.pins) {
            auto [x, y] = place(p.x, p.y, p.rot, mirror, u, v);
            p.pins.push_back({name, x, y});
            std::vector<Fid> fids;
            std::vector<std::string> layers = pk.th ? std::vector<std::string>{"top", "sig3", "bottom"} : std::vector{copper};
            for (auto &ln : layers) fids.push_back({ln, L[ln].pad(x, y, L[ln].sym(pk.shape, pk.dims), false, p.rot, mirror)});
            if (pk.th) {
                fids.push_back({"drill", L["drill"].pad(x, y, L["drill"].sym("round", {0.9}))});
                L["gnd"].pad(x, y, L["gnd"].sym("round", {2.2}), true);  // clearance
                for (const char *m : {"smt", "smb"}) L[m].pad(x, y, L[m].sym(pk.shape, plus(pk.dims, 0.15)));
            } else {
                L[mask].pad(x, y, L[mask].sym(pk.shape, plus(pk.dims, 0.1)), false, p.rot, mirror);
            }
            padFids[{p.refdes, name}] = fids;
        }
        // silkscreen body outline and refdes text
        std::vector<std::pair<double, double>> corners;
        for (auto [u, v] : std::vector<std::pair<double, double>>{
                 {pk.ox, pk.oy}, {pk.ox + pk.ow, pk.oy}, {pk.ox + pk.ow, pk.oy + pk.oh}, {pk.ox, pk.oy + pk.oh}})
            corners.push_back(place(p.x, p.y, p.rot, mirror, u, v));
        int s = L[silk].sym("round", {0.15});
        for (int i = 0; i < 4; ++i)
            L[silk].line(corners[i].first, corners[i].second, corners[(i + 1) % 4].first, corners[(i + 1) % 4].second, s);
        auto [tx, ty] = place(p.x, p.y, 0, mirror, -pk.ow / 2, pk.oh / 2 + 0.4);
        L[silk].text(tx, ty, p.refdes, 1.0, mirror);
    }

    // ------------------------------------------------------- routing helpers
    std::map<std::string, std::vector<Fid>> netTrc, netPln;
    std::map<std::string, std::vector<std::vector<Fid>>> netVias;
    std::vector<std::tuple<double, double, std::string>> vias;
    using Pts = std::vector<std::pair<double, double>>;
    auto trace = [&](const std::string &net, const std::string &layer, const Pts &pts, double w = 0.25) {
        int s = L[layer].sym("round", {w});
        for (size_t i = 0; i + 1 < pts.size(); ++i)
            netTrc[net].push_back(
                {layer, L[layer].line(pts[i].first, pts[i].second, pts[i + 1].first, pts[i + 1].second, s)});
    };
    auto via = [&](const std::string &net, double x, double y) {
        std::vector<Fid> fids;
        for (const char *ln : {"top", "sig3", "bottom"}) fids.push_back({ln, L[ln].pad(x, y, L[ln].sym("round", {0.8}))});
        fids.push_back({"drill", L["drill"].pad(x, y, L["drill"].sym("round", {0.4}))});
        if (net.size() >= 3 && net.compare(net.size() - 3, 3, "GND") == 0)
            fids.push_back({"gnd", L["gnd"].pad(x, y, L["gnd"].sym("thr", {1.4, 0.9, 45, 4, 0.25}))});
        netVias[net].push_back(fids);
        vias.push_back({x, y, net});
    };
    auto pinXY = [&](const std::string &ref, const std::string &pin) {
        for (auto &[n, x, y] : comp(P + ref).pins)
            if (n == pin) return std::make_pair(x, y);
        throw std::logic_error("no such pin");
    };

    using PinList = std::vector<std::pair<std::string, std::string>>;
    auto pins = [&](std::initializer_list<std::pair<const char *, const char *>> l) {
        PinList r;
        for (auto [a, b] : l) r.push_back({P + a, b});
        return r;
    };
    std::vector<std::pair<std::string, PinList>> nets = {
        {P + "GND", pins({{"U1", "4"}, {"U2", "4"}, {"C1", "2"}, {"C2", "2"}, {"C3", "2"}, {"C4", "2"}, {"J1", "1"}})},
        {P + "VCC", pins({{"U1", "8"}, {"U2", "8"}, {"C1", "1"}, {"C3", "1"}, {"J1", "2"}})},
        {P + "CLK", pins({{"U1", "1"}, {"R1", "1"}})},
        {P + "CLK_R", pins({{"R1", "2"}, {"U2", "2"}})},
        {P + "DATA", pins({{"U1", "2"}, {"R2", "1"}})},
        {P + "DATA_R", pins({{"R2", "2"}, {"R4", "1"}})},
        {P + "SENSE", pins({{"R3", "1"}, {"J1", "3"}})},
    };
    for (int k = 0; k < 5; ++k) nets.push_back({P + "LED" + std::to_string(k), {{P + "R" + std::to_string(10 + k), "1"}}});

    // CLK: U1.1 -> R1.1 on top
    auto [x0, y0] = pinXY("U1", "1");
    auto [x1, y1] = pinXY("R1", "1");
    trace(P + "CLK", "top", {{x0, y0}, {x0 - 2, y0}, {x0 - 2, 12}, {x1 - 3, 12}, {x1, y1}});
    // CLK_R: R1.2 -> via -> bottom -> U2.2
    std::tie(x0, y0) = pinXY("R1", "2");
    std::tie(x1, y1) = pinXY("U2", "2");
    via(P + "CLK_R", 33, 10);
    trace(P + "CLK_R", "top", {{x0, y0}, {33, 10}});
    trace(P + "CLK_R", "bottom", {{33, 10}, {x1, 10}, {x1, y1}});
    // DATA: U1.2 -> R2.1 on top
    std::tie(x0, y0) = pinXY("U1", "2");
    std::tie(x1, y1) = pinXY("R2", "1");
    trace(P + "DATA", "top", {{x0, y0}, {x0 - 1, y0}, {x0 - 1, 16}, {x1, 16}, {x1, y1}});
    // DATA_R: R2.2 -> via -> inner sig3 -> via -> bottom -> R4.1
    std::tie(x0, y0) = pinXY("R2", "2");
    std::tie(x1, y1) = pinXY("R4", "1");
    via(P + "DATA_R", 28, 18);
    via(P + "DATA_R", 14, 12);
    trace(P + "DATA_R", "top", {{x0, y0}, {28, 18}});
    trace(P + "DATA_R", "sig3", {{28, 18}, {20, 18}, {14, 12}});
    trace(P + "DATA_R", "bottom", {{14, 12}, {x1, 12}, {x1, y1}});
    // SENSE: R3.1 -> line, arc -> J1.3 on top
    std::tie(x0, y0) = pinXY("R3", "1");
    std::tie(x1, y1) = pinXY("J1", "3");
    int s3 = L["top"].sym("round", {0.3});
    netTrc[P + "SENSE"].push_back({"top", L["top"].line(x0, y0, 40, y0, s3)});
    netTrc[P + "SENSE"].push_back({"top", L["top"].arc(40, y0, 45, y0 + 5, 40, y0 + 5, s3, false)});
    trace(P + "SENSE", "top", {{45, y0 + 5}, {45, 28}, {x1, 28}, {x1, y1}}, 0.3);
    // GND vias next to GND pins (not J1), VCC via
    const PinList &gnd = nets[0].second;
    for (size_t i = 0; i + 1 < gnd.size(); ++i) {
        auto [x, y] = pinXY(gnd[i].first.substr(P.size()), gnd[i].second);
        double vx = x + 1.2, vy = y - 1.2;
        via(P + "GND", vx, vy);
        trace(P + "GND", comp(gnd[i].first).side == "top" ? "top" : "bottom", {{x, y}, {vx, vy}}, 0.3);
    }
    auto [vx, vy] = pinXY("U1", "8");
    via(P + "VCC", vx + 1.5, vy + 1.5);
    trace(P + "VCC", "top", {{vx, vy}, {vx + 1.5, vy + 1.5}}, 0.4);

    // GND plane: island with a rounded corner, holes around the non-GND vias
    std::vector<Contour> contours = {
        {false, {{'S', 1, 1}, {'S', 59, 1}, {'S', 59, 34}, {'C', 54, 39, 54, 34, false}, {'S', 1, 39}}}};
    for (auto &[x, y, n] : vias) {
        if (n.size() >= 3 && n.compare(n.size() - 3, 3, "GND") == 0) continue;
        Contour c{true, {}};
        for (int a = 7; a >= 0; --a) c.segs.push_back({'S', x + 0.9 * std::cos(a * M_PI / 4), y + 0.9 * std::sin(a * M_PI / 4)});
        contours.push_back(c);
    }
    netPln[P + "GND"] = {{"gnd", L["gnd"].surface(contours)}};

    // fiducials with a user symbol on both sides, standard-symbol sampler on top
    const std::string usym = "fid_star";
    for (auto [ln, x, y] : std::vector<std::tuple<const char *, double, double>>{{"top", 3, 3}, {"top", 57, 37}, {"bottom", 57, 3}})
        L[ln].pad(x, y, L[ln].raw(usym), false, 0, std::string(ln) == "bottom");
    std::vector<std::pair<std::string, std::vector<double>>> sampler = {
        {"oval", {1.5, 0.8}}, {"di", {1.0, 1.4}},       {"oct", {1.2, 1.2, 0.3}}, {"donut_r", {1.2, 0.6}},
        {"hex_l", {1.4, 1.0, 0.3}}, {"tri", {1.0, 1.0}}, {"el", {1.4, 0.8}},      {"bfr", {1.2}},
        {"rrect", {1.2, 0.7, 0.2}}, {"square", {1.0}}};
    for (size_t i = 0; i < sampler.size(); ++i)
        L["top"].pad(6 + 2.2 * i, 26, L["top"].sym(sampler[i].first, sampler[i].second), false, 15.0 * i);
    L["top"].pad(30, 26, L["top"].raw("moire50x5x2x0x200x0"));  // unknown standard symbol
    L["drawing"].text(2, -3, "DEMO BOARD", 2.0);

    // ------------------------------------------------------------- write job
    const std::string U = o.units == "inch" ? "INCH" : "MM";
    const double k = o.units == "inch" ? 1 / INCH : 1.0;
    std::vector<std::string> matrix = {"STEP {", "   COL=1", "   NAME=PCB", "}", ""};
    for (size_t row = 0; row < LAYERS.size(); ++row) {
        std::string up = LAYERS[row].name;
        std::transform(up.begin(), up.end(), up.begin(), ::toupper);
        for (std::string l : {std::string("LAYER {"), "   ROW=" + std::to_string(row + 1),
                              std::string("   CONTEXT=") + LAYERS[row].context, std::string("   TYPE=") + LAYERS[row].type,
                              "   NAME=" + up, std::string("   POLARITY=POSITIVE")})
            matrix.push_back(l);
        if (std::string(LAYERS[row].type) == "DRILL") {
            matrix.push_back("   START_NAME=TOP");
            matrix.push_back("   END_NAME=BOTTOM");
        }
        matrix.push_back("}");
        matrix.push_back("");
    }
    writeFile(job / "matrix" / "matrix", join(matrix, "\n"));
    writeFile(job / "misc" / "info", "JOB_NAME=" + o.jobName + "\nODB_VERSION_MAJOR=7\n");
    writeFile(job / "steps/pcb/stephdr", "UNITS=" + U + "\nX_DATUM=0\nY_DATUM=0\n");

    LayerW prof;
    prof.surface({{false, {{'S', 0, 0}, {'S', 60, 0}, {'S', 60, 40}, {'S', 0, 40}}}});
    writeFile(job / "steps/pcb/profile", prof.render(o.units));
    for (auto &[name, w] : L) {
        fs::path d = job / "steps/pcb/layers" / name;
        std::string text = w.render(o.units);
        if (std::find(o.compressLayers.begin(), o.compressLayers.end(), name) != o.compressLayers.end())
            writeFile(d / "features.Z", odb::lzwCompress(text));
        else
            writeFile(d / "features", text);
    }
    LayerW usw;
    Contour star{false, {}};
    for (int a = 0; a < 10; ++a) {
        double r = 0.6 * (a % 2 == 0 ? 1 : 0.45);
        star.segs.push_back({'S', r * std::cos(a * M_PI / 5), r * std::sin(a * M_PI / 5)});
    }
    usw.surface({star});
    usw.pad(0, 0, usw.sym("donut_r", {1.6, 1.4}));
    writeFile(job / "symbols" / usym / "features", usw.render(o.units));

    // nets and subnets
    std::set<std::pair<std::string, std::string>> connected;
    for (auto &[n, ps] : nets) connected.insert(ps.begin(), ps.end());
    PinList none;
    for (auto &p : pl)
        for (auto &[n, x, y] : p.pins)
            if (!connected.count({p.refdes, n})) none.push_back({p.refdes, n});
    nets.push_back({"$NONE$", none});
    std::map<std::string, int> sideIndex;
    for (const char *side : {"top", "bottom"}) {
        int i = 0;
        for (auto &p : pl)
            if (p.side == side) sideIndex[p.refdes] = i++;
    }
    std::map<std::pair<std::string, std::string>, std::pair<int, int>> pinRef;
    std::vector<std::string> eda = {"HDR SYNTH", "UNITS=" + U, "LYR " + join(EDA_LAYERS, " "), "#"};
    auto fidLines = [&](const std::vector<Fid> &fids) {
        for (auto &[ln, idx] : fids) {
            int li = int(std::find(EDA_LAYERS.begin(), EDA_LAYERS.end(), ln) - EDA_LAYERS.begin());
            eda.push_back(std::string("FID ") + (ln == "drill" ? "H" : "C") + " " + std::to_string(li) + " " + std::to_string(idx));
        }
    };
    for (size_t ni = 0; ni < nets.size(); ++ni) {
        const auto &[name, ps] = nets[ni];
        eda.push_back("NET " + name + ";;ID=" + std::to_string(ni));
        int sub = 0;
        for (auto &[ref, pin] : ps) {
            Placement &p = comp(ref);
            int pidx = 0;
            while (std::get<0>(p.pins[pidx]) != pin) ++pidx;
            eda.push_back(std::string("SNT TOP ") + (p.side == "top" ? "T " : "B ") + std::to_string(sideIndex[ref]) + " " +
                          std::to_string(pidx));
            fidLines(padFids[{ref, pin}]);
            pinRef[{ref, pin}] = {int(ni), sub++};
        }
        if (netTrc.count(name)) {
            eda.push_back("SNT TRC");
            fidLines(netTrc[name]);
        }
        for (auto &vf : netVias[name]) {
            eda.push_back("SNT VIA");
            fidLines(vf);
        }
        for (auto &pf : netPln[name]) {
            eda.push_back("SNT PLN S C 0");
            fidLines({pf});
        }
    }
    eda.push_back("#");
    for (const std::string &name : PKG_ORDER) {
        const Package &pk = PACKAGES.at(name);
        eda.push_back("PKG " + name + " 0.05 " + f6(pk.ox * k) + " " + f6(pk.oy * k) + " " + f6((pk.ox + pk.ow) * k) + " " +
                      f6((pk.oy + pk.oh) * k) + ";;ID=1");
        eda.push_back("RC " + f6(pk.ox * k) + " " + f6(pk.oy * k) + " " + f6(pk.ow * k) + " " + f6(pk.oh * k));
        for (auto &[n, u, v] : pk.pins) {
            std::string t = pk.th ? "T" : "S";
            eda.push_back("PIN " + n + " " + t + " " + f6(u * k) + " " + f6(v * k) + " 0 E " + t);
            eda.push_back("CR " + f6(u * k) + " " + f6(v * k) + " " + f6(0.3 * k));
        }
    }
    writeFile(job / "steps/pcb/eda/data", join(eda, "\n") + "\n");

    for (auto [side, lname] : {std::pair{"top", "comp_+_top"}, std::pair{"bottom", "comp_+_bot"}}) {
        std::vector<std::string> out = {"UNITS=" + U, "#", "@0 .comp_mount_type", "#"};
        int i = 0;
        for (auto &p : pl) {
            if (p.side != side) continue;
            std::string m = p.side == "bottom" ? "M" : "N";
            int pkg = int(std::find(PKG_ORDER.begin(), PKG_ORDER.end(), p.pkg) - PKG_ORDER.begin());
            out.push_back("CMP " + std::to_string(pkg) + " " + f6(p.x * k) + " " + f6(p.y * k) + " " + g(p.rot) + " " + m + " " +
                          p.refdes + " " + p.part + ";0=1;ID=" + std::to_string(100 + i++));
            out.push_back("PRP VALUE '" + p.part + "'");
            for (size_t pidx = 0; pidx < p.pins.size(); ++pidx) {
                auto &[n, x, y] = p.pins[pidx];
                auto [ni, sub] = pinRef[{p.refdes, n}];
                out.push_back("TOP " + std::to_string(pidx) + " " + f6(x * k) + " " + f6(y * k) + " " + g(p.rot) + " " + m + " " +
                              std::to_string(ni) + " " + std::to_string(sub) + " " + n + ";ID=" + std::to_string(1000 + pidx));
            }
            out.push_back("#");
        }
        writeFile(job / "steps/pcb/layers" / lname / "components", join(out, "\n") + "\n");
    }

    Manifest m{job, o.units, pl, nets, vias, {}};
    for (auto &d : LAYERS) m.layerNames.push_back(d.name);
    return m;
}

// ------------------------------------------------------------------ archives
namespace {
std::string readAll(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), {});
}

std::string deflateWith(const std::string &data, int windowBits) {
    z_stream z{};
    if (deflateInit2(&z, Z_BEST_COMPRESSION, Z_DEFLATED, windowBits, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        throw std::runtime_error("deflateInit failed");
    std::string out(deflateBound(&z, uLong(data.size())) + 64, '\0');
    z.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.data()));
    z.avail_in = uInt(data.size());
    z.next_out = reinterpret_cast<Bytef *>(out.data());
    z.avail_out = uInt(out.size());
    int rc = deflate(&z, Z_FINISH);
    out.resize(z.total_out);
    deflateEnd(&z);
    if (rc != Z_STREAM_END) throw std::runtime_error("deflate failed");
    return out;
}

void put16(std::string &s, unsigned v) { s += char(v & 0xff), s += char((v >> 8) & 0xff); }
void put32(std::string &s, unsigned long v) { put16(s, v & 0xffff), put16(s, (v >> 16) & 0xffff); }

// (name inside the archive, path on disk) for every file, folders first by sort order
std::vector<std::pair<std::string, fs::path>> listFiles(const fs::path &jobDir) {
    std::vector<std::pair<std::string, fs::path>> v;
    for (auto &e : fs::recursive_directory_iterator(jobDir))
        if (e.is_regular_file())
            v.push_back({jobDir.filename().generic_string() + "/" + fs::relative(e.path(), jobDir).generic_string(), e.path()});
    std::sort(v.begin(), v.end());
    return v;
}
}  // namespace

void writeArchive(const fs::path &jobDir, const fs::path &dest) {
    std::string ext = dest.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    if (!dest.parent_path().empty()) fs::create_directories(dest.parent_path());
    std::string out;
    if (ext == ".zip") {
        std::string central;
        unsigned count = 0;
        for (auto &[name, path] : listFiles(jobDir)) {
            std::string data = readAll(path), packed = deflateWith(data, -15);
            unsigned long crc = crc32(0, reinterpret_cast<const Bytef *>(data.data()), uInt(data.size()));
            unsigned long offset = out.size();
            std::string h;
            put32(h, 0x04034b50), put16(h, 20), put16(h, 0), put16(h, 8), put16(h, 0), put16(h, 0x21);
            put32(h, crc), put32(h, packed.size()), put32(h, data.size()), put16(h, unsigned(name.size())), put16(h, 0);
            out += h + name + packed;
            std::string c;
            put32(c, 0x02014b50), put16(c, 20), put16(c, 20), put16(c, 0), put16(c, 8), put16(c, 0), put16(c, 0x21);
            put32(c, crc), put32(c, packed.size()), put32(c, data.size()), put16(c, unsigned(name.size()));
            put16(c, 0), put16(c, 0), put16(c, 0), put16(c, 0), put32(c, 0), put32(c, offset);
            central += c + name;
            ++count;
        }
        unsigned long start = out.size();
        out += central;
        std::string e;
        put32(e, 0x06054b50), put16(e, 0), put16(e, 0), put16(e, count), put16(e, count);
        put32(e, central.size()), put32(e, start), put16(e, 0);
        out += e;
    } else {  // ustar inside gzip
        std::string tar;
        for (auto &[name, path] : listFiles(jobDir)) {
            if (name.size() > 99) throw std::runtime_error("path too long for tar");
            std::string data = readAll(path);
            char h[512] = {};
            std::snprintf(h, 100, "%s", name.c_str());
            std::snprintf(h + 100, 8, "%07o", 0644);
            std::snprintf(h + 108, 8, "%07o", 0);
            std::snprintf(h + 116, 8, "%07o", 0);
            std::snprintf(h + 124, 12, "%011llo", static_cast<unsigned long long>(data.size()));
            std::snprintf(h + 136, 12, "%011o", 0);
            h[156] = '0';
            std::memcpy(h + 257, "ustar\0" "00", 8);
            std::memset(h + 148, ' ', 8);
            unsigned sum = 0;
            for (unsigned char c : h) sum += c;
            std::snprintf(h + 148, 8, "%06o", sum);
            tar.append(h, 512);
            tar += data;
            tar.append((512 - data.size() % 512) % 512, '\0');
        }
        tar.append(1024, '\0');
        out = deflateWith(tar, 31);  // gzip wrapper
    }
    std::ofstream o(dest, std::ios::binary);
    o << out;
    if (!o) throw std::runtime_error("cannot write archive");
}

fs::path makeDemo(const fs::path &dest, const std::string &units, bool compress) {
    Options o;
    o.units = units;
    if (compress) o.compressLayers = {"top", "gnd"};
    std::string ext = dest.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    if (ext == ".tgz" || ext == ".zip") {
        o.jobName = dest.stem().string();
        fs::path tmp = fs::temp_directory_path() / ("odbview-synth-" + std::to_string(std::rand()));
        Manifest m = buildJob(tmp, o);
        writeArchive(m.jobDir, dest);
        fs::remove_all(tmp);
        return dest;
    }
    o.jobName = dest.filename().string();
    return buildJob(dest.parent_path().empty() ? fs::path(".") : dest.parent_path(), o).jobDir;
}

}  // namespace synth
