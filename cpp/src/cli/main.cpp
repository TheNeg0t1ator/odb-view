// odbview-cli: console tools.
//   odbview-cli check <board> [--step S] [--trace]   anonymised load report (safe to share);
//                                          --trace also follows every net through the copper
//   odbview-cli dump  <board>              JSON dump for parity tests (contains names!)
//   odbview-cli trace <board> <refdes> <pin> [--layer]   routes from one pin as JSON (contains names!);
//                                          --layer stays on the pad's own layer
//   odbview-cli lzw   <in> <out>           compress a file with Unix compress (tests)

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>

#include "../core/archive.hpp"
#include "../core/connect.hpp"
#include "../core/loader.hpp"
#include "../core/parsers.hpp"
#include "../core/util.hpp"

using namespace odb;

static const std::set<std::string> STD_FAMILIES = {
    "r", "s", "rect", "oval", "oval_h", "di", "oct", "donut_r", "donut_s", "donut_rc", "donut_sr", "donut_o",
    "hex_l", "hex_s", "bfr", "bfs", "tri", "el", "moire", "thr", "ths", "s_ths", "s_tho", "s_thr", "sr_ths",
    "rc_ths", "rc_tho", "o_ths", "oblong_ths", "hole", "null", "home_plate", "inverted_home_plate",
    "flat_home_plate", "radiused_inv_home_plate", "radiused_home_plate", "cross", "dogbone", "dpack", "rr_ths",
    "ring"};

template <class M>
static void counter(std::ostream &o, const M &m) {
    if (m.empty()) {
        o << "    (none)\n";
        return;
    }
    std::vector<std::pair<std::string, long>> v(m.begin(), m.end());
    std::sort(v.begin(), v.end(), [](auto &a, auto &b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
    for (auto &kv : v) o << "    " << kv.first << ": " << kv.second << "\n";
}

static std::string fmt(double v, int prec = 2) {
    char b[64];
    std::snprintf(b, sizeof b, "%.*f", prec, v);
    return b;
}

// Follows every named net from its first pad. Counts and timings only.
static void checkTrace(Job &job, std::ostream &o) {
    using Clock = std::chrono::steady_clock;
    auto secs = [](Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); };
    auto t0 = Clock::now();
    Connectivity con(job);
    long nets = 0, whole = 0, pins = 0, reached = 0, noStart = 0, nodes = 0, fids = 0;
    double worst = 0;
    for (const Net &n : job.step.nets) {
        if (n.pins.empty() || upper(n.name) == "$NONE$") continue;
        int l = -1, f = -1;
        for (auto [ci, pi] : n.pins)
            for (auto [a, b] : job.step.components[ci].pins[pi].fids)
                if (l < 0 && con.traceable(a)) {
                    l = a;
                    f = b;
                }
        if (l < 0) {
            ++noStart;
            continue;
        }
        auto t = Clock::now();
        Trace tr = con.trace(l, f);
        worst = std::max(worst, secs(t));
        long r = 0;
        for (auto &p : tr.pins) r += p.node >= 0;
        ++nets;
        whole += r == long(tr.pins.size());
        pins += long(tr.pins.size());
        reached += r;
        for (auto &k : tr.nodes) nodes += con.namedNet(k.layer, k.feature) >= 0;
        for (auto &sb : n.subnets)
            for (auto [a, b] : sb.fids) fids += con.traceable(a);
    }
    o << "\ncopper tracing: " << nets << " nets followed, " << whole << " with every pin reached\n  pins reached "
      << reached << " of " << pins << ", copper/drill features reached " << nodes << " of " << fids
      << "\n  nets without a start pad " << noStart << ", total " << fmt(secs(t0)) << " s, slowest net " << fmt(worst)
      << " s\n";
}

// Anonymised: only counts, timings, fixed warning codes and record keywords.
static int check(const std::string &path, const std::string &stepName, bool trace) {
    std::ostringstream o;
    o << "ODB-view (C++) check report (anonymised - contains no names, values or coordinates)\n";
    auto t0 = std::chrono::steady_clock::now();
    std::unique_ptr<Job> job;
    try {
        job = loadJob(path, stepName);
    } catch (const std::exception &e) {
        double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        o << "\nRESULT: FAILED after " << fmt(s) << " s\n";
        o << "error class: " << (dynamic_cast<const SourceError *>(&e) ? "SourceError" : "std::exception") << "\n";
        std::cout << o.str();
        return 1;
    }
    Step &s = job->step;
    o << "source: " << job->sourceKind << ", " << fmt(job->sourceSize / 1e6, 1) << " MB\n";
    int stepIdx = 0;
    for (size_t i = 0; i < job->stepNames.size(); ++i)
        if (lower(job->stepNames[i]) == lower(s.name)) stepIdx = int(i) + 1;
    o << "steps: " << job->stepNames.size() << " (loaded step #" << stepIdx << ")\n\ntimings (s): ";
    for (size_t i = 0; i < job->timings.size(); ++i)
        o << (i ? ", " : "") << job->timings[i].first << " " << fmt(job->timings[i].second);
    auto t = std::chrono::steady_clock::now();
    for (auto &l : s.layers) job->ensureFeatures(l);
    o << "\non-demand layers parsed in "
      << fmt(std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count()) << " s\n\n";

    std::map<std::string, long> types, sides, feats, shapes, fams;
    int present = 0, compressed = 0;
    long holes = 0, islands = 0;
    for (auto &l : s.layers) {
        types[(l.type.empty() ? "?" : l.type) + "/" + l.context]++;
        sides[l.side.empty() ? "none" : l.side]++;
        present += l.present;
        compressed += l.compressed;
        static const char *kn[] = {"pads", "lines", "arcs", "surfaces", "texts", "barcode/unparsed"};
        for (auto &f : l.data.features) feats[kn[int(f.kind)]]++;
        for (auto &sd : l.data.surfaces)
            for (auto &c : sd.contours) (c.hole ? holes : islands)++;
        for (auto &sp : l.data.symbols) {
            if (sp.name.empty()) continue;
            shapes[shapeName(sp.shape)]++;
            if (sp.shape == Shape::Unknown) {
                std::string fam = symbolFamily(sp.name);
                fams[STD_FAMILIES.count(fam) ? fam : "<other>"]++;
            }
        }
    }
    o << "layers: " << s.layers.size() << " in matrix, " << present << " with data, " << compressed << " compressed\n";
    o << "  by type/context:\n";
    counter(o, types);
    o << "  by side:\n";
    counter(o, sides);
    o << "\nfeatures: ";
    bool firstF = true;
    for (auto &kv : feats) {
        o << (firstF ? "" : ", ") << kv.first << " " << kv.second;
        firstF = false;
    }
    o << "\n  surface contours: islands " << islands << ", holes " << holes << "\nsymbols by shape (per-layer tables):\n";
    counter(o, shapes);
    if (!fams.empty()) {
        o << "  unrecognised symbol families:\n";
        counter(o, fams);
    }
    long users = 0;
    for (auto &kv : job->userSymbols) users += kv.second != nullptr;
    o << "  user symbols loaded: " << users << "\n\n";

    long top = 0, pins = 0, withPkg = 0, withOutline = 0, noNet = 0, noFid = 0;
    std::map<std::string, long> xf;
    for (auto &c : s.components) {
        top += c.side == "top";
        pins += long(c.pins.size());
        withPkg += c.package != nullptr;
        withOutline += !c.outlines.empty();
        xf[std::string("mirror=") + (c.xfMirror ? "Y" : "N") + " " + (c.xfCw ? "cw" : "ccw") + " (file mirror=" +
           (c.mirror ? "M" : "N") + ")"]++;
        for (auto &p : c.pins) {
            noNet += p.net < 0;
            noFid += p.fids.empty();
        }
    }
    o << "components: top " << top << ", bottom " << (long(s.components.size()) - top) << ", pins " << pins
      << ", with package " << withPkg << ", with outline " << withOutline << "\n  outline transform chosen:\n";
    counter(o, xf);
    o << "  pins without net: " << noNet << ", pins without pad link (FID): " << noFid << "\n\n";
    std::map<std::string, long> subs;
    for (auto &n : s.nets)
        for (auto &sb : n.subnets) subs[sb.kind]++;
    o << "nets: " << s.nets.size() << ", packages: " << s.packages.size() << ", eda layers: " << s.edaLayerNames.size()
      << "\n  subnets:\n";
    counter(o, subs);
    o << "  feature IDs: " << s.fidTotal << " total, " << s.fidUnresolved << " unresolved\n";
    if (s.stepRepeatCount) o << "step-and-repeat entries: " << s.stepRepeatCount << " (not rendered)\n";
    o << "\nunknown records (file:keyword):\n";
    counter(o, job->diag.unknown);
    o << "warnings:\n";
    counter(o, job->diag.warnings);
    if (trace) checkTrace(*job, o);
    o << "\nRESULT: OK\n";
    std::cout << o.str();
    return 0;
}

static std::string js(const std::string &s) {
    std::string r = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') r += '\\';
        if ((unsigned char)c < 0x20) continue;
        r += c;
    }
    return r + "\"";
}

static int dump(const std::string &path) {
    auto job = loadJob(path);
    Step &s = job->step;
    for (auto &l : s.layers) job->ensureFeatures(l);
    std::ostringstream o;
    o.precision(9);
    o << "{\"layers\":[";
    for (size_t i = 0; i < s.layers.size(); ++i) {
        auto &l = s.layers[i];
        long k[6] = {};
        for (auto &f : l.data.features) k[int(f.kind)]++;
        o << (i ? "," : "") << "{\"name\":" << js(l.key()) << ",\"side\":" << js(l.side) << ",\"P\":" << k[0]
          << ",\"L\":" << k[1] << ",\"A\":" << k[2] << ",\"S\":" << k[3] << ",\"T\":" << k[4] << ",\"X\":" << k[5]
          << ",\"pad_xy_sum\":";
        double sum = 0;
        for (auto &f : l.data.features)
            if (f.kind == Kind::Pad) sum += f.x + f.y;
        o << sum << "}";
    }
    o << "],\"components\":[";
    for (size_t i = 0; i < s.components.size(); ++i) {
        auto &c = s.components[i];
        o << (i ? "," : "") << "{\"refdes\":" << js(c.refdes) << ",\"side\":" << js(c.side) << ",\"x\":" << c.x
          << ",\"y\":" << c.y << ",\"xf\":[" << (c.xfMirror ? "true" : "false") << "," << (c.xfCw ? "true" : "false")
          << "],\"pins\":[";
        for (size_t p = 0; p < c.pins.size(); ++p)
            o << (p ? "," : "") << "[" << js(c.pins[p].name) << "," << c.pins[p].x << "," << c.pins[p].y << ","
              << c.pins[p].net << "," << c.pins[p].fids.size() << "]";
        o << "]}";
    }
    o << "],\"nets\":[";
    for (size_t i = 0; i < s.nets.size(); ++i) {
        auto &n = s.nets[i];
        size_t fids = 0;
        for (auto &sb : n.subnets) fids += sb.fids.size();
        o << (i ? "," : "") << "{\"name\":" << js(n.name) << ",\"pins\":" << n.pins.size()
          << ",\"subnets\":" << n.subnets.size() << ",\"fids\":" << fids << "}";
    }
    o << "],\"fid_total\":" << s.fidTotal << ",\"fid_unresolved\":" << s.fidUnresolved
      << ",\"user_symbols\":" << job->userSymbols.size() << "}\n";
    std::cout << o.str();
    return 0;
}

static int trace(const std::string &path, const std::string &ref, const std::string &pin, bool sameLayer) {
    auto job = loadJob(path);
    Step &s = job->step;
    Connectivity con(*job);
    for (auto &c : s.components)
        for (auto &p : c.pins) {
            if (c.refdes != ref || p.name != pin) continue;
            for (auto [l, f] : p.fids) {
                if (!con.traceable(l)) continue;
                Trace t = con.trace(l, f, sameLayer);
                std::cout << "{\"net\":" << (t.net < 0 ? "null" : js(s.nets[t.net].name))
                          << ",\"features\":" << t.nodes.size() << ",\"pins\":[";
                for (size_t i = 0; i < t.pins.size(); ++i) {
                    const Component &pc = s.components[t.pins[i].comp];
                    Route r = con.route(t, t.pins[i].node);
                    std::cout << (i ? "," : "") << "{\"pin\":" << js(pc.refdes + "." + pc.pins[t.pins[i].pin].name)
                              << ",\"reached\":" << (t.pins[i].node >= 0 ? "true" : "false") << ",\"layers\":[";
                    for (size_t k = 0; k < r.layers.size(); ++k)
                        std::cout << (k ? "," : "") << js(s.layers[r.layers[k]].key());
                    std::cout << "],\"vias\":[";
                    for (size_t k = 0; k < r.vias.size(); ++k)
                        std::cout << (k ? "," : "") << "[" << r.vias[k].x << "," << r.vias[k].y << "]";
                    std::cout << "]}";
                }
                std::cout << "]}\n";
                return 0;
            }
        }
    return 1;
}

int main(int argc, char **argv) {
    std::vector<std::string> a(argv + 1, argv + argc);
    try {
        if (a.size() >= 2 && a[0] == "check") {
            std::string step;
            for (size_t i = 2; i + 1 < a.size(); ++i)
                if (a[i] == "--step") step = a[i + 1];
            return check(a[1], step, std::find(a.begin(), a.end(), "--trace") != a.end());
        }
        if (a.size() >= 4 && a[0] == "trace") return trace(a[1], a[2], a[3], a.back() == "--layer");
        if (a.size() >= 2 && a[0] == "dump") return dump(a[1]);
        if (a.size() >= 3 && a[0] == "lzw") {
            std::ifstream in(a[1], std::ios::binary);
            std::string data((std::istreambuf_iterator<char>(in)), {});
            std::ofstream(a[2], std::ios::binary) << lzwCompress(data);
            return 0;
        }
    } catch (const std::exception &) {
        std::cerr << "error (details withheld)\n";
        return 2;
    }
    std::cerr << "usage: odbview-cli check <board> [--step S] [--trace] | dump <board> | trace <board> <refdes> <pin> | lzw <in> <out>\n";
    return 2;
}
