// odbview-tests: loads synthetic boards and checks parsing, search, copper tracing,
// archives and that `odbview-cli check` leaks no names. No customer data.
//   odbview-tests            run everything (exit code = number of failures)

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include <regex>
#include <set>

#include "core/archive.hpp"
#include "core/connect.hpp"
#include "core/loader.hpp"
#include "core/parsers.hpp"
#include "core/search.hpp"
#include "core/util.hpp"
#include "synth/synth.hpp"

namespace fs = std::filesystem;
using namespace odb;

static int failures = 0, checks = 0;
static std::string current;
#define CHECK(cond)                                                                                     \
    do {                                                                                                \
        ++checks;                                                                                       \
        if (!(cond)) {                                                                                  \
            ++failures;                                                                                 \
            std::cout << "  FAIL " << current << ": " #cond " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
        }                                                                                               \
    } while (0)

static bool close(double a, double b, double tol = 1e-3) { return std::abs(a - b) <= tol; }

static fs::path tmpRoot() {
    static fs::path p = [] {
        auto r = fs::temp_directory_path() /
                 ("odbview-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(r);
        return r;
    }();
    return p;
}
static synth::Manifest makeJob(const std::string &name, const std::string &units, bool compress = false,
                               const std::string &prefix = "", const std::string &job = "synthjob") {
    synth::Options o;
    o.units = units;
    o.prefix = prefix;
    o.jobName = job;
    if (compress) o.compressLayers = {"top", "gnd"};
    return synth::buildJob(tmpRoot() / name, o);
}
static const Layer &layer(const Step &s, const std::string &key) {
    for (const Layer &l : s.layers)
        if (l.key() == key) return l;
    throw std::logic_error("no layer " + key);
}
static const Component &comp(const Step &s, const std::string &ref) {
    for (const Component &c : s.components)
        if (c.refdes == ref) return c;
    throw std::logic_error("no part " + ref);
}

// ---------------------------------------------------------------- loader
static void testLayersAndSides() {
    for (const char *u : {"mm", "inch"}) {
        auto m = makeJob(std::string("sides_") + u, u);
        auto job = loadJob(m.jobDir);
        std::map<std::string, std::string> sides;
        std::vector<std::string> keys;
        for (auto &l : job->step.layers) {
            sides[l.key()] = l.side;
            keys.push_back(l.key());
        }
        CHECK(sides["top"] == "top" && sides["bottom"] == "bottom");
        CHECK(sides["gnd"] == "inner" && sides["sig3"] == "inner");
        CHECK(sides["sst"] == "top" && sides["smb"] == "bottom");
        CHECK(sides["comp_+_top"] == "top" && sides["comp_+_bot"] == "bottom");
        CHECK(sides["drill"] == "both" && sides["drawing"].empty());
        CHECK(keys == m.layerNames);
    }
}

static void testUnitsGiveSameGeometry() {
    auto a = loadJob(makeJob("units_mm", "mm").jobDir), b = loadJob(makeJob("units_in", "inch").jobDir);
    for (size_t i = 0; i < a->step.layers.size(); ++i) {
        Layer &la = a->step.layers[i], &lb = b->step.layers[i];
        a->ensureFeatures(la);
        b->ensureFeatures(lb);
        CHECK(la.data.features.size() == lb.data.features.size());
        bool same = true;
        for (size_t k = 0; k < la.data.features.size() && k < lb.data.features.size(); ++k) {
            const Feature &fa = la.data.features[k], &fb = lb.data.features[k];
            same &= fa.kind == fb.kind;
            if (fa.kind != Kind::Pad) continue;
            same &= close(fa.x, fb.x) && close(fa.y, fb.y) && fa.angle == fb.angle;
            const SymbolSpec &sa = la.data.symbols[fa.sym], &sb = lb.data.symbols[fb.sym];
            same &= sa.shape == sb.shape;
            for (int d = 0; d < 5; ++d) same &= close(sa.d[d], sb.d[d]);
        }
        CHECK(same);
    }
}

static void testCompressedAndArchives() {
    auto m = makeJob("compressed", "inch", true);
    auto job = loadJob(m.jobDir);
    CHECK(layer(job->step, "top").compressed && layer(job->step, "gnd").compressed);
    CHECK(layer(job->step, "top").data.features.size() > 50);
    for (const char *ext : {".tgz", ".zip"}) {
        fs::path dest = tmpRoot() / (std::string("archive") + ext);
        synth::writeArchive(m.jobDir, dest);
        auto j = loadJob(dest);
        CHECK(j->step.components.size() == m.comps.size());
        CHECK(j->sourceKind.rfind(ext + 1, 0) == 0);
        CHECK(j->step.fidUnresolved == 0 && j->step.fidTotal == job->step.fidTotal);
    }
}

static void testComponentsMatchManifest() {
    auto m = makeJob("comps", "mm");
    auto job = loadJob(m.jobDir);
    const Step &s = job->step;
    CHECK(s.components.size() == m.comps.size());
    for (const synth::Placement &p : m.comps) {
        const Component &c = comp(s, p.refdes);
        CHECK(c.side == p.side && close(c.x, p.x) && close(c.y, p.y));
        CHECK(c.pins.size() == p.pins.size());
        for (size_t i = 0; i < c.pins.size() && i < p.pins.size(); ++i) {
            auto &[name, x, y] = p.pins[i];
            CHECK(c.pins[i].name == name && close(c.pins[i].x, x) && close(c.pins[i].y, y));
        }
        // chosen outline transform maps package pins onto real pins
        CHECK(!c.outlines.empty() && c.bbox[0] <= c.x && c.x <= c.bbox[2]);
        CHECK(c.xfMirror == (p.side == "bottom") && c.xfCw);
    }
}

static void testNetsAndFids() {
    auto m = makeJob("nets", "mm");
    auto job = loadJob(m.jobDir);
    Step &s = job->step;
    CHECK(s.fidTotal > 0 && s.fidUnresolved == 0);
    std::map<std::string, const Net *> nets;
    for (const Net &n : s.nets) nets[n.name] = &n;
    for (auto &[name, pins] : m.nets) {
        CHECK(nets.count(name));
        if (!nets.count(name)) continue;
        std::multiset<std::pair<std::string, std::string>> got, want(pins.begin(), pins.end());
        for (auto [ci, pi] : nets[name]->pins) got.insert({s.components[ci].refdes, s.components[ci].pins[pi].name});
        current = name;
        CHECK(got == want);
    }
    current.clear();
    // every pin pad FID resolves to a pad at the pin location
    bool ok = true;
    for (const Component &c : s.components)
        for (const Pin &p : c.pins) {
            ok &= !p.fids.empty();
            for (auto [l, f] : p.fids) {
                const Feature &q = s.layers[l].data.features[f];
                ok &= q.kind == Kind::Pad && close(q.x, p.x) && close(q.y, p.y);
            }
        }
    CHECK(ok);
    // vias of a net are linked on top, inner and bottom copper and the drill
    std::set<std::string> viaLayers;
    for (const SubNet &sb : nets["DATA_R"]->subnets)
        if (sb.kind == "VIA")
            for (auto [l, f] : sb.fids) viaLayers.insert(s.layers[l].key());
    CHECK((viaLayers == std::set<std::string>{"top", "sig3", "bottom", "drill"}));
    bool pln = false;
    for (const SubNet &sb : nets["GND"]->subnets) pln |= sb.kind == "PLN";
    CHECK(pln);
}

static void testSurfaceAndUserSymbol() {
    auto job = loadJob(makeJob("surface", "mm").jobDir);
    const Layer &gnd = layer(job->step, "gnd");
    const SurfaceData *plane = nullptr;
    for (const Feature &f : gnd.data.features)
        if (f.kind == Kind::Surface) plane = &gnd.data.surfaces[f.aux];
    CHECK(plane && plane->contours.size() == 5);
    int holes = 0;
    if (plane)
        for (auto &c : plane->contours) holes += c.hole;
    CHECK(holes == 4);
    CHECK(job->userSymbols.count("fid_star") && job->userSymbols["fid_star"]);
    bool user = false;
    for (const SymbolSpec &sp : layer(job->step, "top").data.symbols) user |= sp.shape == Shape::User && sp.extent > 0.5;
    CHECK(user);
    CHECK(job->diag.warnings["unknown symbol (not standard, no user symbol)"] == 1);
    // documentation layers are parsed on first use
    Layer &doc = job->step.layers[layer(job->step, "drawing").row - 1];
    CHECK(doc.pending);
    job->ensureFeatures(doc);
    CHECK(!doc.pending && doc.data.features.size() == 1);
}

static void testSymbolNames() {
    struct Case {
        const char *name;
        Shape shape;
        std::vector<double> dims;
    };
    std::vector<Case> cases = {
        {"r10", Shape::Round, {0.254}},
        {"rect20x10", Shape::Rect, {0.508, 0.254}},
        {"rect20x10xr2", Shape::RRect, {0.508, 0.254, 0.0508}},
        {"oval20x10", Shape::Oval, {0.508, 0.254}},
        {"donut_r40x20", Shape::DonutR, {1.016, 0.508}},
        {"thr40x30x45x4x8", Shape::ThermalR, {1.016, 0.762, 45.0, 4.0, 0.2032}},
        {"hole10xpx1x1", Shape::Round, {0.254}},
        {"weird_logo", Shape::Unknown, {}},
    };
    for (auto &c : cases) {
        current = c.name;
        SymbolSpec s = parseSymbol(c.name, 0.0254);
        CHECK(s.shape == c.shape);
        for (size_t i = 0; i < c.dims.size(); ++i) CHECK(close(s.d[i], c.dims[i], 1e-6));
    }
    current.clear();
}

static void testFeatureRecordVariants() {
    const char *text = "UNITS=MM\n$0 r100\n$1 rect200x100 M\nP 1 2 0 P 0 1;.smd\nP 3 4 1 N 0 9 30.5\nP 5 6 -1 1 2.0 P 0 0\n"
                       "L 0 0 1 1 0 P 0\nA 0 0 2 0 1 0 0 P 0 Y\nT 1 1 standard P 8 45 1.0 1.2 1.0 'HELLO WORLD' 1\n"
                       "B 0 0 UPC39 fnt P 0 E 1 1 Y N N T 'x'\nX something odd\nS P 0\nOB 0 0 I\nOS 1 0\nOC 1 1 1 0.5 N\n"
                       "OE\nSE\n";
    Diagnostics d;
    FeatureFile ff = parseFeatures(text, d);
    std::vector<Kind> kinds;
    for (auto &f : ff.features) kinds.push_back(f.kind);
    CHECK((kinds == std::vector<Kind>{Kind::Pad, Kind::Pad, Kind::Pad, Kind::Line, Kind::Arc, Kind::Text, Kind::Other,
                                      Kind::Other, Kind::Surface}) ||
          (kinds == std::vector<Kind>{Kind::Pad, Kind::Pad, Kind::Pad, Kind::Line, Kind::Arc, Kind::Text, Kind::Other,
                                      Kind::Surface}));
    if (ff.features.size() < 6) return;
    CHECK(ff.features[0].angle == 90 && !ff.features[0].mirror);
    CHECK(ff.features[1].neg && ff.features[1].mirror && ff.features[1].angle == 30.5f);
    CHECK(ff.features[2].sym == 1);
    CHECK(ff.features[4].cw);
    const TextData &t = ff.texts[ff.features[5].aux];
    CHECK(t.text == "HELLO WORLD" && ff.features[5].angle == 45 && close(t.ysize, 1.2));
    CHECK(close(ff.symbols[0].d[0], 0.1, 1e-9));
    CHECK(d.unknown["features:X"] == 1);
    const Feature &surf = ff.features.back();
    CHECK(surf.kind == Kind::Surface);
    const auto &pts = ff.surfaces[surf.aux].contours[0].pts;
    CHECK(pts.size() > 6);
}

// ---------------------------------------------------------------- search
static void testSearch() {
    auto job = loadJob(makeJob("search", "mm").jobDir);
    SearchIndex idx(job->step);
    auto names = [&](const std::string &q) {
        std::vector<std::string> v;
        for (auto &h : idx.search(q)) v.push_back(h.name);
        return v;
    };
    auto hits = idx.search("u");
    bool u1 = false, u2 = false;
    for (auto &h : hits) {
        u1 |= h.type == Hit::Comp && h.name == "U1" && h.side == "TOP";
        u2 |= h.type == Hit::Comp && h.name == "U2" && h.side == "BOT";
    }
    CHECK(u1 && u2);
    hits = idx.search("r1");
    CHECK(!hits.empty() && hits[0].name == "R1");
    std::vector<std::string> comps;
    for (auto &h : hits)
        if (h.type == Hit::Comp) comps.push_back(h.name);
    CHECK((comps == std::vector<std::string>{"R1", "R10", "R11", "R12", "R13", "R14"}));
    CHECK((names("C1?") == std::vector<std::string>{"C10", "C11", "C12"}));
    CHECK((names("n:clk") == std::vector<std::string>{"CLK", "CLK_R"}));
    bool allComp = true;
    for (auto &h : idx.search("c:c")) allComp &= h.type == Hit::Comp;
    CHECK(allComp);
    auto parts = names("p:mcu");
    std::sort(parts.begin(), parts.end());
    CHECK((parts == std::vector<std::string>{"U1", "U2"}));
    hits = idx.search("gnd");
    CHECK(!hits.empty() && hits[0].type == Hit::NetHit && hits[0].detail == "7 pins");
    CHECK(idx.search("$none$").empty() && idx.search("").empty() && idx.search("n:").empty() && idx.search("zzz").empty());
}

// --------------------------------------------------------------- tracing
struct RouteInfo {
    bool reached;
    std::vector<std::string> layers;
    std::vector<std::pair<double, double>> vias;
};
static std::pair<Trace, std::map<std::string, RouteInfo>> traceFrom(Job &job, Connectivity &con, const std::string &ref,
                                                                      const std::string &pin, bool sameLayer = false) {
    const Step &s = job.step;
    for (const Pin &p : comp(s, ref).pins) {
        if (p.name != pin) continue;
        for (auto [l, f] : p.fids) {
            if (!con.traceable(l)) continue;
            Trace t = con.trace(l, f, sameLayer);
            std::map<std::string, RouteInfo> out;
            for (const TracePin &tp : t.pins) {
                const Component &c = s.components[tp.comp];
                Route r = con.route(t, tp.node);
                RouteInfo ri{tp.node >= 0, {}, {}};
                for (int li : r.layers) ri.layers.push_back(s.layers[li].key());
                for (auto &v : r.vias) ri.vias.push_back({v.x, v.y});
                out[c.refdes + "." + c.pins[tp.pin].name] = ri;
            }
            return {t, out};
        }
    }
    throw std::logic_error("no start pad");
}

static void testTraceRoutes() {
    for (const char *u : {"mm", "inch"}) {
        current = u;
        auto job = loadJob(makeJob(std::string("trace_") + u, u).jobDir);
        Connectivity con(*job);
        using V = std::vector<std::string>;
        // via, inner layer, via, bottom
        auto [t, pins] = traceFrom(*job, con, "R2", "2");
        CHECK(t.net >= 0 && job->step.nets[t.net].name == "DATA_R");
        CHECK((pins["R4.1"].layers == V{"top", "sig3", "bottom"}));
        auto &v = pins["R4.1"].vias;
        CHECK(v.size() == 2 && close(v[0].first, 28) && close(v[0].second, 18) && close(v[1].first, 14) &&
              close(v[1].second, 12));
        // same net from the other end
        CHECK((traceFrom(*job, con, "R4", "1").second["R2.2"].layers == V{"bottom", "sig3", "top"}));
        // line + arc on one layer
        CHECK((traceFrom(*job, con, "R3", "1").second["J1.3"].layers == V{"top"}));
        // through the ground plane to the other side
        auto gnd = traceFrom(*job, con, "C1", "2").second;
        bool all = gnd.size() == 7;
        for (auto &[k, r] : gnd) all &= r.reached;
        CHECK(all);
        CHECK((gnd["U2.4"].layers == V{"top", "gnd", "bottom"}));
        // VCC pins share a net but are not routed together: not reported as reached
        auto vcc = traceFrom(*job, con, "U1", "8").second;
        V reached;
        for (auto &[k, r] : vcc)
            if (r.reached) reached.push_back(k);
        CHECK(vcc.size() == 5 && (reached == V{"U1.8"}));
        // no net: plated pin crosses the plane through a clearance and must not join it
        auto [t2, p2] = traceFrom(*job, con, "J1", "4");
        CHECK(t2.net < 0 && p2.size() == 1 && p2.count("J1.4") && t2.nodes.size() == 4);
        // one layer only: stops at the via, lists no pins from elsewhere
        auto [t3, p3] = traceFrom(*job, con, "R2", "2", true);
        CHECK(p3.size() == 1 && p3.count("R2.2") && t3.nodes.size() == 3);  // pad, line, via pad
        auto p4 = traceFrom(*job, con, "U1", "1", true).second;
        CHECK(p4.size() == 2 && p4.count("U1.1") && p4.count("R1.1"));
        // large nets
        int gi = -1, ci = -1;
        for (size_t i = 0; i < job->step.nets.size(); ++i) {
            if (job->step.nets[i].name == "GND") gi = int(i);
            if (job->step.nets[i].name == "CLK") ci = int(i);
        }
        CHECK(con.largeNet(gi) && !con.largeNet(ci) && !con.largeNet(-1));
    }
    current.clear();
}

// ------------------------------------------------------------------- lzw
static void testLzw() {
    std::mt19937 rng(7);
    std::string random(200000, '\0');
    for (char &c : random) c = char(rng() & 0xff);
    std::string lines;
    for (int i = 0; i < 30000; ++i) lines += "P 1.000 2.000 0 P 0 0;0\n";
    std::string rep;
    for (int i = 0; i < 2000; ++i) rep += "abababababababab";
    for (const std::string &s : {std::string(), std::string("x"), rep, lines, random}) {
        current = std::to_string(s.size()) + " bytes";
        CHECK(lzwDecompress(lzwCompress(s)) == s);
    }
    current = "garbage";
    bool threw = false;
    try {
        lzwDecompress("not compressed");
    } catch (...) {
        threw = true;
    }
    CHECK(threw);
    current.clear();
}

// ------------------------------------------------- check report anonymity
#ifdef ODBVIEW_CLI
static std::pair<int, std::string> run(const std::string &args) {
    fs::path out = tmpRoot() / "cli_out.txt";
    std::string cmd = "\"\"" + std::string(ODBVIEW_CLI) + "\" " + args + " > \"" + out.string() + "\" 2>&1\"";
    int rc = std::system(cmd.c_str());
    std::ifstream in(out, std::ios::binary);
    return {rc, std::string((std::istreambuf_iterator<char>(in)), {})};
}

static void testCheckIsAnonymous() {
    auto m = makeJob("ZQXDIR", "inch", true, "ZQX", "ZQXJOB");
    fs::path tgz = tmpRoot() / "ZQXCUSTOMER.tgz";
    synth::writeArchive(m.jobDir, tgz);
    for (const fs::path &target : {m.jobDir, tgz}) {
        current = target.extension().string();
        auto [rc, out] = run("check \"" + target.string() + "\" --trace");
        std::string up = upper(out), lo = lower(out);
        CHECK(rc == 0);
        CHECK(out.find("RESULT: OK") != std::string::npos);
        CHECK(up.find("ZQX") == std::string::npos && lo.find(lower(tmpRoot().string())) == std::string::npos);
        for (const char *name : {"sst", "smt", "sig3", "comp_+_top", "fid_star"}) CHECK(lo.find(name) == std::string::npos);
        CHECK(!std::regex_search(out, std::regex(R"(\d+\.\d{3,})")));
        CHECK(out.find("components: top 12, bottom 8") != std::string::npos);
        CHECK(out.find("0 unresolved") != std::string::npos);
        CHECK(out.find("12 nets followed, 11 with every pin reached") != std::string::npos);
    }
    current = "broken";
    fs::path bad = tmpRoot() / "ZQXBROKEN.tgz";
    std::ofstream(bad, std::ios::binary) << "not an archive ZQX";
    auto [rc, out] = run("check \"" + bad.string() + "\"");
    CHECK(rc == 1 && out.find("FAILED") != std::string::npos && upper(out).find("ZQX") == std::string::npos);
    current.clear();
}
#endif

int main() {
    std::vector<std::pair<const char *, std::function<void()>>> tests = {
        {"layers and sides", testLayersAndSides},
        {"mm and inch give the same geometry", testUnitsGiveSameGeometry},
        {".Z layers, .tgz and .zip", testCompressedAndArchives},
        {"components match what was written", testComponentsMatchManifest},
        {"nets and feature IDs", testNetsAndFids},
        {"surface holes, user symbol, on-demand layer", testSurfaceAndUserSymbol},
        {"symbol names", testSymbolNames},
        {"feature record variants", testFeatureRecordVariants},
        {"search", testSearch},
        {"copper routes", testTraceRoutes},
        {"lzw (.Z)", testLzw},
#ifdef ODBVIEW_CLI
        {"check report is anonymous", testCheckIsAnonymous},
#endif
    };
    for (auto &[name, fn] : tests) {
        int before = failures;
        try {
            fn();
        } catch (const std::exception &e) {
            ++failures;
            std::cout << "  FAIL exception: " << e.what() << "\n";
        }
        std::cout << (failures == before ? "ok    " : "FAILED") << "  " << name << "\n";
    }
    std::error_code ec;
    fs::remove_all(tmpRoot(), ec);
    std::cout << "\n" << checks << " checks, " << failures << " failed\n";
    return failures;
}
