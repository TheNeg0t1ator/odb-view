#include "parsers.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <regex>

#include "util.hpp"

namespace odb {

// -------------------------------------------------------------- diagnostics
void Diagnostics::unknownRecord(const std::string &filetype, std::string_view kw) {
    std::string k(kw.substr(0, 4));
    bool alpha = !k.empty() && std::all_of(k.begin(), k.end(), [](unsigned char c) { return std::isalpha(c); });
    std::lock_guard<std::mutex> g(mu);
    unknown[filetype + ":" + (alpha ? upper(k) : std::string("<other>"))] += 1;
}

void Diagnostics::merge(const Diagnostics &o) {
    std::lock_guard<std::mutex> g(mu);
    for (auto &kv : o.warnings) warnings[kv.first] += kv.second;
    for (auto &kv : o.unknown) unknown[kv.first] += kv.second;
}

const char *shapeName(Shape s) {
    static const char *names[] = {"round", "square", "rect", "rrect", "crect", "oval", "ellipse",
                                  "diamond", "oct", "donut_r", "donut_s", "hex_l", "hex_s", "tri",
                                  "bfr", "bfs", "thermal_r", "thermal_s", "null", "user", "unknown"};
    return names[int(s)];
}

std::string Layer::key() const { return lower(name); }

int Step::layerIndex(const std::string &n) const {
    std::string k = lower(n);
    for (size_t i = 0; i < layers.size(); ++i)
        if (layers[i].key() == k) return int(i);
    return -1;
}

// ------------------------------------------------------------------- geometry
std::vector<double> arcPoints(double xs, double ys, double xe, double ye, double xc, double yc, bool cw,
                              double tol) {
    double r = std::hypot(xs - xc, ys - yc);
    if (r <= 1e-9) return {xe, ye};
    double a0 = std::atan2(ys - yc, xs - xc), a1 = std::atan2(ye - yc, xe - xc);
    const double TWO_PI = 2 * M_PI;
    double sweep;
    if (std::abs(xs - xe) < 1e-9 && std::abs(ys - ye) < 1e-9)
        sweep = TWO_PI;
    else if (cw)
        sweep = std::fmod(std::fmod(a0 - a1, TWO_PI) + TWO_PI, TWO_PI);
    else
        sweep = std::fmod(std::fmod(a1 - a0, TWO_PI) + TWO_PI, TWO_PI);
    if (sweep <= 1e-12) sweep = TWO_PI;
    double step = r > tol ? 2 * std::acos(std::max(-1.0, 1 - tol / r)) : M_PI / 4;
    step = std::min(std::max(step, M_PI / 90), M_PI / 12);
    int n = std::max(2, std::min(360, int(std::ceil(sweep / step))));
    double sign = cw ? -1 : 1;
    std::vector<double> pts;
    pts.reserve(2 * n);
    for (int i = 1; i < n; ++i) {
        double a = a0 + sign * sweep * i / n;
        pts.push_back(xc + r * std::cos(a));
        pts.push_back(yc + r * std::sin(a));
    }
    pts.push_back(xe);
    pts.push_back(ye);
    return pts;
}

// -------------------------------------------------------------------- symbols
namespace {
struct Rule {
    std::regex rx;
    Shape shape;
    std::vector<int> raw;  // dims that are not lengths (angles / counts)
};

const std::vector<Rule> &rules() {
    static const std::string N = R"((\d+(?:\.\d+)?))";
    static const std::vector<Rule> r = {
        {std::regex("^r" + N + "$"), Shape::Round, {}},
        {std::regex("^s" + N + "$"), Shape::Square, {}},
        {std::regex("^rect" + N + "x" + N + "xr" + N + "(?:x\\d+)?$"), Shape::RRect, {}},
        {std::regex("^rect" + N + "x" + N + "xc" + N + "(?:x\\d+)?$"), Shape::CRect, {}},
        {std::regex("^rect" + N + "x" + N + "$"), Shape::Rect, {}},
        {std::regex("^oval_h" + N + "x" + N + "$"), Shape::Oval, {}},
        {std::regex("^oval" + N + "x" + N + "$"), Shape::Oval, {}},
        {std::regex("^di" + N + "x" + N + "$"), Shape::Diamond, {}},
        {std::regex("^oct" + N + "x" + N + "x" + N + "$"), Shape::Oct, {}},
        {std::regex("^donut_r" + N + "x" + N + "$"), Shape::DonutR, {}},
        {std::regex("^donut_s" + N + "x" + N + "$"), Shape::DonutS, {}},
        {std::regex("^hex_l" + N + "x" + N + "x" + N + "$"), Shape::HexL, {}},
        {std::regex("^hex_s" + N + "x" + N + "x" + N + "$"), Shape::HexS, {}},
        {std::regex("^bfr" + N + "$"), Shape::Bfr, {}},
        {std::regex("^bfs" + N + "$"), Shape::Bfs, {}},
        {std::regex("^tri" + N + "x" + N + "$"), Shape::Tri, {}},
        {std::regex("^el" + N + "x" + N + "$"), Shape::Ellipse, {}},
        {std::regex("^(?:thr|ths)" + N + "x" + N + "x" + N + "x" + N + "x" + N + "$"), Shape::ThermalR, {2, 3}},
        {std::regex("^(?:s_ths|s_tho|s_thr|sr_ths)" + N + "x" + N + "x" + N + "x" + N + "x" + N + "$"),
         Shape::ThermalS, {2, 3}},
        {std::regex("^hole" + N + "x[pnv]x" + N + "x" + N + "$"), Shape::Round, {}},
        {std::regex("^null" + N + "$"), Shape::Null, {}},
    };
    return r;
}

double extentOf(Shape s, const std::array<double, 5> &d) {
    switch (s) {
        case Shape::Round: case Shape::Bfr: case Shape::DonutR: case Shape::ThermalR: return d[0] / 2;
        case Shape::Square: case Shape::Bfs: case Shape::DonutS: case Shape::ThermalS: return d[0] * std::sqrt(2) / 2;
        case Shape::Null: return 0;
        default: return std::hypot(d[0], d[1]) / 2;
    }
}
}  // namespace

SymbolSpec parseSymbol(const std::string &name, double factor) {
    SymbolSpec s;
    s.name = name;
    std::string n = lower(trim(name));
    // (no thread_local here: MinGW's thread_local destructors corrupt the heap at thread exit)
    std::smatch m;
    for (const auto &r : rules()) {
        if (std::regex_match(n, m, r.rx)) {
            s.shape = r.shape;
            for (size_t i = 1; i < m.size() && i <= 5; ++i) {
                bool raw = std::find(r.raw.begin(), r.raw.end(), int(i - 1)) != r.raw.end();
                s.d[i - 1] = std::stod(m[i].str()) * (raw ? 1.0 : factor);
            }
            s.extent = extentOf(s.shape, s.d);
            return s;
        }
    }
    s.shape = Shape::Unknown;
    return s;
}

std::string symbolFamily(const std::string &name) {
    std::string out;
    for (char c : lower(name)) {
        if ((c >= 'a' && c <= 'z') || c == '_')
            out.push_back(c);
        else
            break;
    }
    return out.empty() ? "?" : out.substr(0, 12);
}

// ------------------------------------------------------------------- features
std::string unitsFromLine(std::string_view line) {
    std::string up = upper(line);
    up.erase(std::remove(up.begin(), up.end(), ' '), up.end());
    if (up.rfind("UNITS=", 0) == 0) return up.find("MM", 6) != std::string::npos ? "mm" : "inch";
    std::vector<std::string_view> t;
    splitWs(line, t);
    if (t.size() == 2 && upper(t[0]) == "U") return upper(t[1]).rfind("MM", 0) == 0 ? "mm" : "inch";
    return "";
}

namespace {
// orient_def at t[i]: returns consumed tokens
int orient(const std::vector<std::string_view> &t, size_t i, float &angle, bool &mirror) {
    int o = i < t.size() ? toI(t[i]) : 0;
    if (o == 8 || o == 9) {
        angle = float(toD(t.at(i + 1)));
        mirror = o == 9;
        return 2;
    }
    angle = float((o % 4) * 90);
    mirror = o >= 4;
    return 1;
}
}  // namespace

FeatureFile parseFeatures(std::string_view text, Diagnostics &diag, const char *filetype) {
    FeatureFile ff;
    double scale = INCH_MM;
    std::map<int, std::pair<std::string, std::string>> symRaw;
    SurfaceData *surf = nullptr;
    bool surfNeg = false;
    Contour contour;
    bool inContour = false;
    std::vector<std::string_view> t;
    t.reserve(16);
    std::string ft(filetype);

    forEachLine(text, [&](std::string_view raw) {
        std::string_view line = trim(raw);
        if (line.empty() || line[0] == '#') return;
        std::string_view head = line.substr(0, line.find(';'));
        splitWs(head, t);
        if (t.empty()) return;
        std::string_view kw = t[0];
        char c0 = kw[0];
        bool bad = false;
        try {
            if (kw == "L") {
                Feature f;
                f.kind = Kind::Line;
                f.x = toD(t.at(1)) * scale;
                f.y = toD(t.at(2)) * scale;
                f.x2 = toD(t.at(3)) * scale;
                f.y2 = toD(t.at(4)) * scale;
                f.sym = toI(t.at(5));
                f.neg = t.at(6)[0] == 'N';
                ff.features.push_back(f);
            } else if (kw == "OS") {
                if (!inContour) throw ParseError{};
                contour.pts.push_back(toD(t.at(1)) * scale);
                contour.pts.push_back(toD(t.at(2)) * scale);
            } else if (kw == "P") {
                Feature f;
                f.kind = Kind::Pad;
                f.x = toD(t.at(1)) * scale;
                f.y = toD(t.at(2)) * scale;
                f.sym = toI(t.at(3));
                size_t i = 4;
                if (f.sym == -1) {  // -1 <sym_num> <resize_factor>
                    f.sym = toI(t.at(4));
                    i = 6;
                    diag.warn("pad resize factor ignored");
                }
                f.neg = t.at(i) == "N";
                orient(t, i + 2, f.angle, f.mirror);
                ff.features.push_back(f);
            } else if (c0 == '$') {
                symRaw[toI(kw.substr(1))] = {std::string(t.at(1)), t.size() > 2 ? upper(t[2]) : ""};
            } else if (c0 == '@' || c0 == '&') {
                return;
            } else if (kw == "A") {
                Feature f;
                f.kind = Kind::Arc;
                f.x = toD(t.at(1)) * scale;
                f.y = toD(t.at(2)) * scale;
                f.x2 = toD(t.at(3)) * scale;
                f.y2 = toD(t.at(4)) * scale;
                double xc = toD(t.at(5)) * scale, yc = toD(t.at(6)) * scale;
                f.sym = toI(t.at(7));
                f.neg = t.at(8) == "N";
                f.cw = t.size() > 10 && upper(t[10]) == "Y";
                f.aux = uint32_t(ff.arcs.size());
                ff.arcs.push_back({xc, yc});
                ff.features.push_back(f);
            } else if (kw == "T") {
                // T x y font pol orient_def xsize ysize width_factor 'text' version
                auto q1 = line.find('\''), q2 = line.rfind('\'');
                std::string_view before = q1 != std::string_view::npos && q2 > q1 ? line.substr(0, q1) : head;
                std::string txt = q1 != std::string_view::npos && q2 > q1 ? std::string(line.substr(q1 + 1, q2 - q1 - 1)) : "";
                std::vector<std::string_view> tt;
                splitWs(before, tt);
                Feature f;
                f.kind = Kind::Text;
                f.x = toD(tt.at(1)) * scale;
                f.y = toD(tt.at(2)) * scale;
                f.neg = tt.at(4) == "N";
                size_t i = 5 + orient(tt, 5, f.angle, f.mirror);
                double xs = tt.size() > i ? toD(tt[i]) * scale : 1.0;
                double ys = tt.size() > i + 1 ? toD(tt[i + 1]) * scale : xs;
                if (txt.empty() && tt.size() > i + 3) txt = std::string(tt[i + 3]);
                f.aux = uint32_t(ff.texts.size());
                ff.texts.push_back({xs, ys, txt});
                ff.features.push_back(f);
            } else if (kw == "B") {
                Feature f;
                f.kind = Kind::Other;
                f.x = toD(t.at(1)) * scale;
                f.y = toD(t.at(2)) * scale;
                ff.features.push_back(f);
                diag.warn("barcode not rendered");
            } else if (kw == "S") {
                surfNeg = t.size() > 1 && t[1] == "N";
                ff.surfaces.emplace_back();
                surf = &ff.surfaces.back();
                Feature f;
                f.kind = Kind::Surface;
                f.neg = surfNeg;
                f.aux = uint32_t(ff.surfaces.size() - 1);
                ff.features.push_back(f);  // contours are filled in as they arrive
            } else if (kw == "OB") {
                contour = Contour{};
                contour.hole = t.size() > 3 && upper(t[3]) == "H";
                contour.pts = {toD(t.at(1)) * scale, toD(t.at(2)) * scale};
                inContour = true;
            } else if (kw == "OC") {
                if (!inContour || contour.pts.size() < 2) throw ParseError{};
                auto pts = arcPoints(contour.pts[contour.pts.size() - 2], contour.pts.back(), toD(t.at(1)) * scale,
                                     toD(t.at(2)) * scale, toD(t.at(3)) * scale, toD(t.at(4)) * scale,
                                     t.size() > 5 && upper(t[5]) == "Y");
                contour.pts.insert(contour.pts.end(), pts.begin(), pts.end());
            } else if (kw == "OE") {
                if (surf && inContour && !contour.pts.empty()) surf->contours.push_back(std::move(contour));
                contour = Contour{};
                inContour = false;
            } else if (kw == "SE") {
                surf = nullptr;
            } else if (kw == "F" || kw.find('=') != std::string_view::npos || upper(kw) == "U") {
                std::string u = unitsFromLine(line);
                if (!u.empty()) {
                    ff.units = u;
                    scale = u == "mm" ? 1.0 : INCH_MM;
                }
            } else {
                diag.unknownRecord(ft, kw);
            }
        } catch (const ParseError &) {
            bad = true;
        } catch (const std::out_of_range &) {
            bad = true;
        }
        if (!bad) return;
        diag.warn(ft + ": malformed " + (std::all_of(kw.begin(), kw.end(), [](unsigned char ch) { return std::isalpha(ch); })
                                            ? std::string(kw.substr(0, 2))
                                            : std::string("?")) + " record");
        if (kw == "P" || kw == "L" || kw == "A" || kw == "T" || kw == "B") ff.features.push_back(Feature{});
    });

    double def = ff.units == "mm" ? 0.001 : INCH_MM / 1000.0;
    if (!symRaw.empty()) {
        int maxIdx = symRaw.rbegin()->first;
        ff.symbols.resize(maxIdx + 1);
        for (int i = 0; i <= maxIdx; ++i) {
            auto it = symRaw.find(i);
            if (it == symRaw.end()) continue;
            double f = it->second.second == "M" ? 0.001 : it->second.second == "I" ? INCH_MM / 1000.0 : def;
            ff.symbols[i] = parseSymbol(it->second.first, f);
        }
    }
    return ff;
}

// --------------------------------------------------------------------- matrix
static std::string sideValue(std::string v) {
    v = upper(trim(v));
    if (v == "TOP") return "top";
    if (v == "BOTTOM" || v == "BOT") return "bottom";
    if (v == "INNER") return "inner";
    return "";
}

void parseMatrix(std::string_view text, std::vector<std::string> &steps, std::vector<Layer> &layers) {
    std::vector<std::pair<int, std::string>> st;
    std::string block;
    std::map<std::string, std::string> vals;
    forEachLine(text, [&](std::string_view raw) {
        std::string_view line = trim(raw);
        if (line.empty() || line[0] == '#') return;
        if (line.back() == '{') {
            block = upper(trim(line.substr(0, line.size() - 1)));
            vals.clear();
            return;
        }
        if (line == "}") {
            auto get = [&](const char *k, const char *def = "") {
                auto it = vals.find(k);
                return it == vals.end() ? std::string(def) : it->second;
            };
            if (block == "STEP" && vals.count("name")) {
                int col = 0;
                try { col = toI(get("col", "0")); } catch (...) {}
                st.push_back({col, vals["name"]});
            } else if (block == "LAYER" && vals.count("name")) {
                Layer l;
                l.name = vals["name"];
                l.type = upper(get("type"));
                l.context = upper(get("context", "BOARD"));
                l.polarity = upper(get("polarity", "POSITIVE"));
                try { l.row = toI(get("row", "0")); } catch (...) {}
                l.startName = get("start_name");
                l.endName = get("end_name");
                l.side = sideValue(get("side"));
                layers.push_back(std::move(l));
            }
            block.clear();
            return;
        }
        auto eq = line.find('=');
        if (eq != std::string_view::npos && !block.empty())
            vals[lower(trim(line.substr(0, eq)))] = std::string(trim(line.substr(eq + 1)));
    });
    std::stable_sort(layers.begin(), layers.end(), [](const Layer &a, const Layer &b) { return a.row < b.row; });
    std::stable_sort(st.begin(), st.end(), [](auto &a, auto &b) { return a.first < b.first; });
    for (auto &s : st) steps.push_back(s.second);
    assignSides(layers);
}

void assignSides(std::vector<Layer> &layers) {
    int first = std::numeric_limits<int>::max(), last = std::numeric_limits<int>::min();
    bool any = false;
    for (auto &l : layers)
        if (l.context == "BOARD" && l.isCopper()) {
            first = std::min(first, l.row);
            last = std::max(last, l.row);
            any = true;
        }
    for (auto &l : layers) {
        if (!l.side.empty()) continue;
        if (l.context != "BOARD") continue;
        std::string name = l.key();
        if (l.isCopper())
            l.side = l.row == first ? "top" : l.row == last ? "bottom" : "inner";
        else if (l.isDrill())
            l.side = "both";
        else if (l.isComponent() && (name.find("bot") != std::string::npos || name.find("top") != std::string::npos))
            l.side = name.find("bot") != std::string::npos ? "bottom" : "top";
        else if (!any)
            l.side = "";
        else if (l.row < first)
            l.side = "top";
        else if (l.row > last)
            l.side = "bottom";
        else
            l.side = "inner";
    }
}

// ----------------------------------------------------------------- components
std::vector<Component> parseComponents(std::string_view text, const std::string &side, int layer,
                                       Diagnostics &diag) {
    static const char *bom[] = {"CPN", "PKG", "IPN", "DSC", "VPL", "VND", "MPN", "VPN", "QLF", "BOM", "EXT", "FID", "TOE"};
    double scale = INCH_MM;
    std::vector<Component> comps;
    std::vector<std::string_view> t;
    forEachLine(text, [&](std::string_view raw) {
        std::string_view line = trim(raw);
        if (line.empty() || line[0] == '#' || line[0] == '@' || line[0] == '&') return;
        std::string_view head = line.substr(0, line.find(';'));
        splitWs(head, t);
        if (t.empty()) return;
        std::string_view kw = t[0];
        try {
            if (kw == "CMP") {
                Component c;
                c.side = side;
                c.index = int(comps.size());
                c.refdes = t.size() > 6 ? std::string(t[6]) : "#" + std::to_string(comps.size());
                if (t.size() > 7) {
                    std::string part;
                    for (size_t i = 7; i < t.size(); ++i) part += (i > 7 ? " " : "") + std::string(t[i]);
                    c.part = part;
                }
                c.pkgRef = toI(t.at(1));
                c.x = toD(t.at(2)) * scale;
                c.y = toD(t.at(3)) * scale;
                c.rot = toD(t.at(4));
                c.mirror = upper(t.at(5)) == "M";
                c.layer = layer;
                comps.push_back(std::move(c));
            } else if (kw == "TOP") {
                if (comps.empty()) return;
                Pin p;
                p.index = toI(t.at(1));
                p.name = t.size() > 8 ? std::string(t[8]) : std::to_string(p.index);
                p.x = toD(t.at(2)) * scale;
                p.y = toD(t.at(3)) * scale;
                p.net = t.size() > 6 ? toI(t[6]) : -1;
                p.subnet = t.size() > 7 ? toI(t[7]) : -1;
                comps.back().pins.push_back(std::move(p));
            } else if (kw == "PRP") {
                if (comps.empty() || t.size() < 2) return;
                auto q1 = line.find('\''), q2 = line.rfind('\'');
                comps.back().props[std::string(t[1])] =
                    q2 != std::string_view::npos && q2 > q1 ? std::string(line.substr(q1 + 1, q2 - q1 - 1)) : "";
            } else if (kw.find('=') != std::string_view::npos || upper(kw) == "U") {
                std::string u = unitsFromLine(line);
                if (!u.empty()) scale = u == "mm" ? 1.0 : INCH_MM;
            } else if (std::find_if(std::begin(bom), std::end(bom), [&](const char *b) { return upper(kw) == b; }) !=
                       std::end(bom)) {
                return;
            } else {
                diag.unknownRecord("components", kw);
            }
        } catch (...) {
            diag.warn("components: malformed record");
        }
    });
    return comps;
}

void compPoint(const Component &c, double u, double v, bool mirror, bool cw, double &x, double &y) {
    rotatePoint(u, v, c.rot, mirror, cw, x, y);
    x += c.x;
    y += c.y;
}

// Choose the outline transform that best maps package pins onto the real pins:
// ODB++ writers disagree on rotation direction for bottom-side parts.
void placeComponent(Component &c, const Package *pkg, Diagnostics &diag) {
    c.package = pkg;
    bool bm = c.mirror, bc = true;
    if (pkg && !pkg->pins.empty() && !c.pins.empty()) {
        double best = std::numeric_limits<double>::infinity();
        std::pair<bool, bool> cands[] = {{c.mirror, true}, {c.mirror, false}, {!c.mirror, true}, {!c.mirror, false}};
        for (auto [m, cw] : cands) {
            double err = 0;
            int n = 0;
            for (auto &p : c.pins) {
                if (p.index < 0 || p.index >= int(pkg->pins.size())) continue;
                double x, y;
                compPoint(c, std::get<1>(pkg->pins[p.index]), std::get<2>(pkg->pins[p.index]), m, cw, x, y);
                err += (x - p.x) * (x - p.x) + (y - p.y) * (y - p.y);
                ++n;
            }
            if (n && err < best - 1e-9) {
                best = err;
                bm = m;
                bc = cw;
            }
        }
        if (bm != c.mirror || !bc) diag.warn("component outline orientation corrected from pin positions");
    }
    c.xfMirror = bm;
    c.xfCw = bc;
    double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
    auto add = [&](double x, double y) {
        x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y);
    };
    for (auto &p : c.pins) add(p.x, p.y);
    c.outlines.clear();
    if (pkg)
        for (auto &poly : pkg->outlines) {
            std::vector<double> w;
            w.reserve(poly.size());
            for (size_t i = 0; i + 1 < poly.size(); i += 2) {
                double x, y;
                compPoint(c, poly[i], poly[i + 1], bm, bc, x, y);
                w.push_back(x);
                w.push_back(y);
                add(x, y);
            }
            c.outlines.push_back(std::move(w));
        }
    if (x0 > x1) add(c.x, c.y);
    const double pad = 0.25;
    c.bbox = {x0 - pad, y0 - pad, x1 + pad, y1 + pad};
}

// ------------------------------------------------------------------------ eda
static std::vector<double> circlePoly(double xc, double yc, double r) {
    std::vector<double> pts = {xc + r, yc};
    auto a = arcPoints(xc + r, yc, xc + r, yc, xc, yc, false, std::max(r * 0.01, 0.002));
    pts.insert(pts.end(), a.begin(), a.end());
    return pts;
}

EdaData parseEda(std::string_view text, Diagnostics &diag) {
    EdaData d;
    double scale = INCH_MM;
    Net *net = nullptr;
    Package *pkg = nullptr;
    bool inPin = false;
    std::vector<double> contour;
    bool inContour = false;
    std::vector<std::string_view> t;
    static const char *outlineKw[] = {"RC", "CR", "SQ", "CT", "OB", "OS", "OC", "OE", "CE"};
    forEachLine(text, [&](std::string_view raw) {
        std::string_view line = trim(raw);
        if (line.empty() || line[0] == '#' || line[0] == '@' || line[0] == '&') return;
        std::string_view head = line.substr(0, line.find(';'));
        splitWs(head, t);
        if (t.empty()) return;
        std::string_view kw = t[0];
        try {
            if (kw == "LYR") {
                for (size_t i = 1; i < t.size(); ++i) d.layers.push_back(lower(t[i]));
            } else if (kw == "NET") {
                Net n;
                n.index = int(d.nets.size());
                n.name = t.size() > 1 ? std::string(t[1]) : "#" + std::to_string(d.nets.size());
                d.nets.push_back(std::move(n));
                d.rawFids.emplace_back();
                net = &d.nets.back();
                pkg = nullptr;
            } else if (kw == "SNT") {
                if (!net) return;
                SubNet s;
                s.kind = t.size() > 1 ? upper(t[1]) : "?";
                if (s.kind == "TOP" && t.size() >= 5) {
                    s.side = upper(t[2]) == "T" ? "top" : "bottom";
                    s.comp = toI(t[3]);
                    s.pin = toI(t[4]);
                }
                net->subnets.push_back(std::move(s));
                d.rawFids.back().emplace_back();
            } else if (kw == "FID") {
                if (!net || net->subnets.empty()) return;
                d.rawFids.back().back().push_back({upper(t.at(1))[0], toI(t.at(2)), toI(t.at(3))});
            } else if (kw == "PKG") {
                Package p;
                p.index = int(d.packages.size());
                p.name = t.size() > 1 ? std::string(t[1]) : "#" + std::to_string(d.packages.size());
                d.packages.push_back(std::move(p));
                pkg = &d.packages.back();
                net = nullptr;
                inPin = false;
            } else if (kw == "PIN") {
                if (!pkg) return;
                inPin = true;
                pkg->pins.emplace_back(std::string(t.at(1)), toD(t.at(3)) * scale, toD(t.at(4)) * scale);
            } else if (std::find(std::begin(outlineKw), std::end(outlineKw), kw) != std::end(outlineKw)) {
                if (!pkg) return;
                std::vector<double> poly;
                if (kw == "RC") {
                    double x = toD(t.at(1)) * scale, y = toD(t.at(2)) * scale, w = toD(t.at(3)) * scale,
                           h = toD(t.at(4)) * scale;
                    poly = {x, y, x + w, y, x + w, y + h, x, y + h, x, y};
                } else if (kw == "CR") {
                    poly = circlePoly(toD(t.at(1)) * scale, toD(t.at(2)) * scale, toD(t.at(3)) * scale);
                } else if (kw == "SQ") {
                    double xc = toD(t.at(1)) * scale, yc = toD(t.at(2)) * scale, hs = toD(t.at(3)) * scale;
                    poly = {xc - hs, yc - hs, xc + hs, yc - hs, xc + hs, yc + hs, xc - hs, yc + hs, xc - hs, yc - hs};
                } else if (kw == "OB") {
                    contour = {toD(t.at(1)) * scale, toD(t.at(2)) * scale};
                    inContour = true;
                    return;
                } else if (kw == "OS" && inContour) {
                    contour.push_back(toD(t.at(1)) * scale);
                    contour.push_back(toD(t.at(2)) * scale);
                    return;
                } else if (kw == "OC" && inContour) {
                    auto pts = arcPoints(contour[contour.size() - 2], contour.back(), toD(t.at(1)) * scale,
                                         toD(t.at(2)) * scale, toD(t.at(3)) * scale, toD(t.at(4)) * scale,
                                         t.size() > 5 && upper(t[5]) == "Y");
                    contour.insert(contour.end(), pts.begin(), pts.end());
                    return;
                } else if (kw == "OE" && inContour) {
                    poly = std::move(contour);
                    contour.clear();
                    inContour = false;
                } else {
                    return;
                }
                if (!inPin) pkg->outlines.push_back(std::move(poly));
            } else if (kw == "HDR" || kw == "PRP" || kw == "FGR") {
                return;
            } else if (kw.find('=') != std::string_view::npos || upper(kw) == "U") {
                std::string u = unitsFromLine(line);
                if (!u.empty()) scale = u == "mm" ? 1.0 : INCH_MM;
            } else {
                diag.unknownRecord("eda", kw);
            }
        } catch (...) {
            diag.warn("eda: malformed record");
        }
    });
    return d;
}

}  // namespace odb
