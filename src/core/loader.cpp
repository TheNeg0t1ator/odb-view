#include "loader.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <set>
#include <thread>

#include "archive.hpp"
#include "parsers.hpp"
#include "util.hpp"

namespace odb {

using Clock = std::chrono::steady_clock;
static double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

bool featureBBox(const FeatureFile &ff, const Feature &f, std::array<double, 4> &b) {
    auto symExt = [&](int s) { return s >= 0 && s < int(ff.symbols.size()) ? ff.symbols[s].extent : 0.0; };
    auto symW = [&](int s) { return s >= 0 && s < int(ff.symbols.size()) ? ff.symbols[s].lineWidth() : 0.0; };
    switch (f.kind) {
        case Kind::Pad: {
            double e = symExt(f.sym);
            b = {f.x - e, f.y - e, f.x + e, f.y + e};
            return true;
        }
        case Kind::Line: {
            double w = symW(f.sym) / 2;
            b = {std::min(f.x, f.x2) - w, std::min(f.y, f.y2) - w, std::max(f.x, f.x2) + w, std::max(f.y, f.y2) + w};
            return true;
        }
        case Kind::Arc: {
            double w = symW(f.sym) / 2;
            const auto &a = ff.arcs[f.aux];
            double r = std::hypot(f.x - a.xc, f.y - a.yc) + w;
            b = {a.xc - r, a.yc - r, a.xc + r, a.yc + r};
            return true;
        }
        case Kind::Surface: {
            double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
            for (const auto &c : ff.surfaces[f.aux].contours)
                for (size_t i = 0; i + 1 < c.pts.size(); i += 2) {
                    x0 = std::min(x0, c.pts[i]); x1 = std::max(x1, c.pts[i]);
                    y0 = std::min(y0, c.pts[i + 1]); y1 = std::max(y1, c.pts[i + 1]);
                }
            if (x0 > x1) return false;
            b = {x0, y0, x1, y1};
            return true;
        }
        case Kind::Text: {
            const auto &t = ff.texts[f.aux];
            double L = std::max(t.xsize * std::max<size_t>(1, t.text.size()), t.ysize);
            b = {f.x - L, f.y - L, f.x + L, f.y + L};
            return true;
        }
        default: return false;
    }
}

std::optional<std::array<double, 4>> featuresBBox(const FeatureFile &ff) {
    std::array<double, 4> r = {1e300, 1e300, -1e300, -1e300}, b;
    for (const auto &f : ff.features)
        if (featureBBox(ff, f, b)) {
            r[0] = std::min(r[0], b[0]); r[1] = std::min(r[1], b[1]);
            r[2] = std::max(r[2], b[2]); r[3] = std::max(r[3], b[3]);
        }
    if (r[0] > r[2]) return std::nullopt;
    return r;
}

std::array<double, 4> Step::bbox() const {
    if (profile && !profile->features.empty())
        if (auto b = featuresBBox(*profile)) return *b;
    std::array<double, 4> r = {1e300, 1e300, -1e300, -1e300};
    auto add = [&](const std::array<double, 4> &b) {
        r[0] = std::min(r[0], b[0]); r[1] = std::min(r[1], b[1]);
        r[2] = std::max(r[2], b[2]); r[3] = std::max(r[3], b[3]);
    };
    for (const auto &l : layers)
        if (l.context == "BOARD")
            if (auto b = featuresBBox(l.data)) add(*b);
    for (const auto &c : components) add(c.bbox);
    if (r[0] > r[2]) return {0, 0, 100, 100};
    return r;
}

std::unique_ptr<Job> loadJob(const std::filesystem::path &path, const std::string &stepName) {
    auto t0 = Clock::now();
    auto job = std::make_unique<Job>();
    auto fs = std::make_shared<JobFS>(JobFS::open(path));
    job->timings.push_back({"read source", since(t0)});
    job->name = fs->name;
    job->sourceKind = fs->kind;
    job->sourceSize = fs->sourceSize;

    auto t = Clock::now();
    Step &step = job->step;
    std::vector<std::string> stepNames;
    auto mtext = fs->read("matrix/matrix");
    parseMatrix(mtext ? *mtext : "", stepNames, step.layers);
    if (stepNames.empty()) stepNames = fs->subdirs("steps");
    if (stepNames.empty()) throw SourceError("job has no steps");
    std::string chosen;
    if (!stepName.empty()) {
        for (auto &n : stepNames)
            if (lower(n) == lower(stepName)) chosen = n;
        if (chosen.empty()) throw SourceError("requested step not found in job");
    } else {
        for (auto &n : stepNames)
            if (lower(n) == "pcb") chosen = n;
        if (chosen.empty())
            for (auto &n : stepNames)
                if (fs->exists("steps/" + n + "/eda/data")) {
                    chosen = n;
                    break;
                }
        if (chosen.empty()) chosen = stepNames.front();
    }
    job->stepNames = stepNames;
    step.name = chosen;
    const std::string sbase = "steps/" + chosen;
    job->timings.push_back({"matrix", since(t)});

    // ------------------------------------------------------------- user symbols
    Job *jp = job.get();
    auto resolveUserSymbols = [jp, fs](std::vector<SymbolSpec *> specs) {
        std::vector<std::string> todo;
        for (auto *s : specs)
            if (s->shape == Shape::Unknown && !s->name.empty()) todo.push_back(s->name);
        static std::mutex mu;  // user symbol table is shared between parser threads
        std::lock_guard<std::mutex> g(mu);
        while (!todo.empty()) {
            std::string name = todo.back();
            todo.pop_back();
            std::string key = lower(name);
            if (jp->userSymbols.count(key)) continue;
            auto text = fs->read("symbols/" + name + "/features");
            if (!text) {
                jp->userSymbols[key] = nullptr;  // remember the miss
                jp->diag.warn("unknown symbol (not standard, no user symbol)");
                continue;
            }
            auto ff = std::make_unique<FeatureFile>(parseFeatures(*text, jp->diag, "symbol"));
            for (auto &s : ff->symbols) {
                specs.push_back(&s);
                if (s.shape == Shape::Unknown && !s.name.empty()) todo.push_back(s.name);
            }
            jp->userSymbols[key] = std::move(ff);
        }
        for (auto *s : specs) {
            if (s->shape != Shape::Unknown) continue;
            auto it = jp->userSymbols.find(lower(s->name));
            if (it == jp->userSymbols.end() || !it->second) continue;
            s->shape = Shape::User;
            if (auto b = featuresBBox(*it->second))
                s->extent = std::max({std::abs((*b)[0]), std::abs((*b)[1]), std::abs((*b)[2]), std::abs((*b)[3])}) *
                            1.4142;
        }
    };

    auto parseLayer = [fs, sbase, jp, resolveUserSymbols](Layer &layer) {
        std::string rel = sbase + "/layers/" + layer.name + "/features";
        layer.pending = false;
        auto text = fs->read(rel);
        if (!text) return;
        layer.present = true;
        layer.compressed = fs->isCompressed(rel);
        Diagnostics local;
        layer.data = parseFeatures(*text, local, "features");
        jp->diag.merge(local);
        std::vector<SymbolSpec *> specs;
        for (auto &s : layer.data.symbols) specs.push_back(&s);
        resolveUserSymbols(specs);
        layer.featureNet.assign(layer.data.features.size(), -1);
    };

    // Board layers are parsed now (in parallel); documentation layers on demand.
    t = Clock::now();
    std::vector<Layer *> board;
    for (auto &l : step.layers) {
        if (l.context == "BOARD")
            board.push_back(&l);
        else if (fs->exists(sbase + "/layers/" + l.name + "/features")) {
            l.present = true;
            l.pending = true;
        }
    }
    {
        std::atomic<size_t> next{0};
        // big layers first so threads finish together
        std::vector<std::exception_ptr> errors(board.size());
        unsigned nthreads = std::max(1u, std::min<unsigned>(std::thread::hardware_concurrency(), 16));
        if (const char *e = std::getenv("ODBVIEW_THREADS")) nthreads = std::max(1, std::atoi(e));
        std::vector<std::thread> pool;
        for (unsigned i = 0; i < nthreads; ++i)
            pool.emplace_back([&] {
                size_t k;
                while ((k = next++) < board.size()) {
                    try {
                        parseLayer(*board[k]);
                    } catch (...) {
                        errors[k] = std::current_exception();
                    }
                }
            });
        for (auto &th : pool) th.join();
        for (auto &e : errors)
            if (e) std::rethrow_exception(e);
    }
    job->timings.push_back({"layers", since(t)});

    // ---------------------------------------------------------------- profile
    if (auto p = fs->read(sbase + "/profile")) step.profile = std::make_unique<FeatureFile>(parseFeatures(*p, job->diag, "profile"));
    if (auto h = fs->read(sbase + "/stephdr"))
        forEachLine(*h, [&](std::string_view line) {
            if (upper(trim(line)).rfind("STEP-REPEAT", 0) == 0) ++step.stepRepeatCount;
        });

    // ------------------------------------------------------------- components
    t = Clock::now();
    std::map<std::string, std::vector<int>> bySide;  // side -> step component indices in file order
    for (size_t li = 0; li < step.layers.size(); ++li) {
        Layer &l = step.layers[li];
        if (!l.isComponent()) continue;
        auto text = fs->read(sbase + "/layers/" + l.name + "/components");
        if (!text) continue;
        l.present = true;
        std::string side = l.side == "bottom" ? "bottom" : "top";
        auto comps = parseComponents(*text, side, int(li), job->diag);
        for (auto &c : comps) {
            bySide[side].push_back(int(step.components.size()));
            step.components.push_back(std::move(c));
        }
    }
    job->timings.push_back({"components", since(t)});

    // -------------------------------------------------------------------- eda
    t = Clock::now();
    if (auto etext = fs->read(sbase + "/eda/data")) {
        EdaData eda = parseEda(*etext, job->diag);
        step.edaLayerNames = eda.layers;
        step.packages = std::move(eda.packages);
        step.nets = std::move(eda.nets);
        std::map<std::string, int> layerByKey;
        for (size_t i = 0; i < step.layers.size(); ++i) layerByKey[step.layers[i].key()] = int(i);
        for (size_t ni = 0; ni < step.nets.size(); ++ni) {
            Net &net = step.nets[ni];
            for (size_t si = 0; si < net.subnets.size(); ++si) {
                SubNet &sub = net.subnets[si];
                for (const RawFid &rf : eda.rawFids[ni][si]) {
                    ++step.fidTotal;
                    int li = -1;
                    if (rf.layer >= 0 && rf.layer < int(eda.layers.size())) {
                        auto it = layerByKey.find(eda.layers[rf.layer]);
                        if (it != layerByKey.end()) li = it->second;
                    }
                    if (li >= 0 && step.layers[li].pending) job->loader ? job->loader(step.layers[li]) : parseLayer(step.layers[li]);
                    if (li < 0 || rf.feature < 0 || rf.feature >= int(step.layers[li].data.features.size())) {
                        ++step.fidUnresolved;
                        continue;
                    }
                    sub.fids.push_back({li, rf.feature});
                    step.layers[li].featureNet[rf.feature] = int(ni);
                }
                if (sub.kind == "TOP" && sub.comp >= 0) {
                    auto &list = bySide[sub.side];
                    if (sub.comp < int(list.size())) {
                        int ci = list[sub.comp];
                        Component &c = step.components[ci];
                        for (auto &p : c.pins)
                            if (p.index == sub.pin) {
                                p.fids.insert(p.fids.end(), sub.fids.begin(), sub.fids.end());
                                if (p.net < 0) p.net = int(ni);
                                for (auto &f : sub.fids) step.padPin[fidKey(f.first, f.second)] = {ci, sub.pin};
                                break;
                            }
                    } else {
                        job->diag.warn("eda: subnet references missing component");
                    }
                }
            }
        }
        if (step.fidUnresolved) job->diag.warn("eda: feature IDs that do not resolve", step.fidUnresolved);
    } else {
        job->diag.warn("no eda/data (no net names or package outlines)");
    }
    job->timings.push_back({"eda", since(t)});

    for (size_t ci = 0; ci < step.components.size(); ++ci) {
        Component &c = step.components[ci];
        for (size_t pi = 0; pi < c.pins.size(); ++pi)
            if (c.pins[pi].net >= 0 && c.pins[pi].net < int(step.nets.size()))
                step.nets[c.pins[pi].net].pins.push_back({int(ci), int(pi)});
        const Package *pkg = c.pkgRef >= 0 && c.pkgRef < int(step.packages.size()) ? &step.packages[c.pkgRef] : nullptr;
        placeComponent(c, pkg, job->diag);
    }
    job->loader = parseLayer;
    job->timings.push_back({"total", since(t0)});
    return job;
}

}  // namespace odb
