#include "connect.hpp"

#include <algorithm>
#include <cmath>

#include "loader.hpp"
#include "util.hpp"

namespace odb {

using Box = std::array<double, 4>;
static bool overlap(const Box &a, const Box &b, double e = 0) {
    return a[0] <= b[2] + e && b[0] <= a[2] + e && a[1] <= b[3] + e && b[1] <= a[3] + e;
}
static constexpr double EPS = 0.002;  // mm; absorbs coordinate rounding

// ----------------------------------------------------------------------- grid
FeatureGrid::FeatureGrid(const FeatureFile &ff) {
    size_t n = ff.features.size();
    boxes_.resize(n, {1, 1, 0, 0});  // empty box
    stamp_.assign(n, 0);
    Box r = {1e300, 1e300, -1e300, -1e300}, b;
    for (size_t i = 0; i < n; ++i) {
        if (!featureBBox(ff, ff.features[i], b)) continue;
        boxes_[i] = b;
        r = {std::min(r[0], b[0]), std::min(r[1], b[1]), std::max(r[2], b[2]), std::max(r[3], b[3])};
    }
    if (r[0] > r[2]) return;
    x0_ = r[0];
    y0_ = r[1];
    double w = r[2] - r[0], h = r[3] - r[1];
    cell_ = std::max({std::sqrt(w * h / double(n)) * 1.5, std::max(w, h) / 1024, 0.05});
    nx_ = int(w / cell_) + 1;
    ny_ = int(h / cell_) + 1;
    start_.assign(size_t(nx_) * ny_ + 1, 0);
    auto cells = [&](const Box &q, auto &&fn) {
        int ax = int((q[0] - x0_) / cell_), bx = int((q[2] - x0_) / cell_);
        int ay = int((q[1] - y0_) / cell_), by = int((q[3] - y0_) / cell_);
        if (long(bx - ax + 1) * (by - ay + 1) > 256) return false;
        for (int y = ay; y <= by; ++y)
            for (int x = ax; x <= bx; ++x) fn(size_t(y) * nx_ + x);
        return true;
    };
    for (size_t i = 0; i < n; ++i) {
        if (boxes_[i][0] > boxes_[i][2]) continue;
        if (!cells(boxes_[i], [&](size_t c) { ++start_[c + 1]; })) big_.push_back(int(i));
    }
    for (size_t c = 1; c < start_.size(); ++c) start_[c] += start_[c - 1];
    items_.resize(start_.back());
    std::vector<int> at(start_.begin(), start_.end() - 1);
    for (size_t i = 0; i < n; ++i)
        if (boxes_[i][0] <= boxes_[i][2]) cells(boxes_[i], [&](size_t c) { items_[at[c]++] = int(i); });
}

void FeatureGrid::query(const Box &b, const std::function<void(int)> &fn) {
    if (!nx_) return;
    ++now_;
    for (int i : big_)
        if (overlap(boxes_[i], b)) fn(i);
    auto clampCell = [&](double v, int n) { return int(std::clamp(std::floor(v / cell_), 0.0, double(n - 1))); };
    int ax = clampCell(b[0] - x0_, nx_), bx = clampCell(b[2] - x0_, nx_);
    int ay = clampCell(b[1] - y0_, ny_), by = clampCell(b[3] - y0_, ny_);
    for (int y = ay; y <= by; ++y)
        for (int x = ax; x <= bx; ++x) {
            size_t c = size_t(y) * nx_ + x;
            for (int k = start_[c]; k < start_[c + 1]; ++k) {
                int i = items_[k];
                if (stamp_[i] == now_) continue;
                stamp_[i] = now_;
                if (overlap(boxes_[i], b)) fn(i);
            }
        }
}

// ------------------------------------------------------------- collision shapes
namespace {
struct Seg {
    double ax, ay, bx, by, r;
};

double ptSeg(double x, double y, const Seg &s) {
    double dx = s.bx - s.ax, dy = s.by - s.ay, l2 = dx * dx + dy * dy;
    double t = l2 > 0 ? std::clamp(((x - s.ax) * dx + (y - s.ay) * dy) / l2, 0.0, 1.0) : 0;
    return std::hypot(x - s.ax - t * dx, y - s.ay - t * dy);
}

// distance between two segments; (cx, cy) is a point of a or b where they are closest
double segSeg(const Seg &a, const Seg &b, double &cx, double &cy) {
    double rx = a.bx - a.ax, ry = a.by - a.ay, sx = b.bx - b.ax, sy = b.by - b.ay, den = rx * sy - ry * sx;
    if (std::abs(den) > 1e-15) {
        double qx = b.ax - a.ax, qy = b.ay - a.ay, t = (qx * sy - qy * sx) / den, u = (qx * ry - qy * rx) / den;
        if (t >= 0 && t <= 1 && u >= 0 && u <= 1) {
            cx = a.ax + t * rx;
            cy = a.ay + t * ry;
            return 0;
        }
    }
    double best = 1e300;
    auto tryPt = [&](double x, double y, const Seg &s) {
        double d = ptSeg(x, y, s);
        if (d < best) {
            best = d;
            cx = x;
            cy = y;
        }
    };
    tryPt(a.ax, a.ay, b);
    tryPt(a.bx, a.by, b);
    tryPt(b.ax, b.ay, a);
    tryPt(b.bx, b.by, a);
    return best;
}

// Either strokes (segments with a radius) or the closed edges of a filled area.
struct Part {
    std::vector<Seg> segs;
    std::vector<std::pair<double, double>> starts;  // one point per contour
    bool filled = false;
    Box box{1e300, 1e300, -1e300, -1e300};
    std::vector<int> binStart, binItems;  // large areas: edges by Y
    double binH = 0;

    void add(double ax, double ay, double bx, double by, double r) {
        segs.push_back({ax, ay, bx, by, r});
        box = {std::min({box[0], ax - r, bx - r}), std::min({box[1], ay - r, by - r}), std::max({box[2], ax + r, bx + r}),
               std::max({box[3], ay + r, by + r})};
    }
    void poly(const std::vector<double> &p) {
        size_t n = p.size() / 2;
        if (n < 3) return;
        filled = true;
        starts.push_back({p[0], p[1]});
        for (size_t i = 0, j = n - 1; i < n; j = i++) add(p[2 * j], p[2 * j + 1], p[2 * i], p[2 * i + 1], 0);
    }
    int bin(double y) const {
        return int(std::clamp((y - box[1]) / binH, 0.0, double(binStart.size()) - 2));
    }
    void finish() {
        if (segs.size() < 64 || box[3] - box[1] < 1e-9) return;
        int nb = std::clamp(int(segs.size() / 8), 8, 2048);
        binH = (box[3] - box[1]) / nb;
        binStart.assign(nb + 1, 0);
        for (const Seg &s : segs)
            for (int b = bin(std::min(s.ay, s.by)), e = bin(std::max(s.ay, s.by)); b <= e; ++b) ++binStart[b + 1];
        for (int b = 0; b < nb; ++b) binStart[b + 1] += binStart[b];
        binItems.resize(binStart[nb]);
        std::vector<int> at(binStart.begin(), binStart.end() - 1);
        for (size_t i = 0; i < segs.size(); ++i)
            for (int b = bin(std::min(segs[i].ay, segs[i].by)), e = bin(std::max(segs[i].ay, segs[i].by)); b <= e; ++b)
                binItems[at[b]++] = int(i);
    }
    // fn(seg) returns true to stop. A segment can be visited more than once.
    template <class F>
    bool near(double y0, double y1, F &&fn) const {
        if (binStart.empty()) {
            for (const Seg &s : segs)
                if (fn(s)) return true;
            return false;
        }
        if (y1 < box[1] || y0 > box[3]) return false;
        for (int b = bin(y0), e = bin(y1); b <= e; ++b)
            for (int k = binStart[b]; k < binStart[b + 1]; ++k)
                if (fn(segs[binItems[k]])) return true;
        return false;
    }
    bool contains(double x, double y) const {
        if (x < box[0] || x > box[2] || y < box[1] || y > box[3]) return false;
        if (!filled) return near(y, y, [&](const Seg &s) { return ptSeg(x, y, s) <= s.r; });
        bool in = false;  // even-odd; one Y bin holds every edge that crosses this Y, once
        near(y, y, [&](const Seg &s) {
            if ((s.ay > y) != (s.by > y) && x < (s.bx - s.ax) * (y - s.ay) / (s.by - s.ay) + s.ax) in = !in;
            return false;
        });
        return in;
    }
};

bool touch(const Part &p, const Part &q, double &cx, double &cy) {
    if (!overlap(p.box, q.box, EPS)) return false;
    const Part &a = p.segs.size() <= q.segs.size() ? p : q, &b = &a == &p ? q : p;
    for (const Seg &s : a.segs) {
        double m = s.r + EPS, y0 = std::min(s.ay, s.by) - m, y1 = std::max(s.ay, s.by) + m;
        double x0 = std::min(s.ax, s.bx) - m, x1 = std::max(s.ax, s.bx) + m;
        if (x0 > b.box[2] || x1 < b.box[0] || y0 > b.box[3] || y1 < b.box[1]) continue;
        // a stroke part is never binned, so only zero-radius edges rely on the Y range
        if (b.near(y0, y1, [&](const Seg &t) {
                if (std::min(t.ax, t.bx) - t.r > x1 || std::max(t.ax, t.bx) + t.r < x0) return false;
                return segSeg(s, t, cx, cy) <= s.r + t.r + EPS;
            }))
            return true;
    }
    auto inside = [&](const Part &in, const Part &out) {
        if (!out.filled) return false;
        auto hit = [&](double x, double y) {
            if (!out.contains(x, y)) return false;
            cx = x;
            cy = y;
            return true;
        };
        if (in.filled) {
            for (auto [x, y] : in.starts)
                if (hit(x, y)) return true;
            return false;
        }
        for (const Seg &s : in.segs)
            if (hit(s.ax, s.ay)) return true;
        return false;
    };
    return inside(a, b) || inside(b, a);
}
}  // namespace

struct Geo {
    std::vector<Part> parts;
    Box box{1e300, 1e300, -1e300, -1e300};
    bool touches(const Geo &o, double &cx, double &cy) const {
        if (!overlap(box, o.box, EPS)) return false;
        for (const Part &a : parts)
            for (const Part &b : o.parts)
                if (touch(a, b, cx, cy)) return true;
        return false;
    }
    bool contains(double x, double y) const {
        for (const Part &p : parts)
            if (p.contains(x, y)) return true;
        return false;
    }
};

namespace {
struct Place {  // nested user symbols: mirror X, rotate clockwise, translate
    double x = 0, y = 0, a = 0;
    bool m = false;
    void apply(double u, double v, double &ox, double &oy) const {
        rotatePoint(u, v, a, m, true, ox, oy);
        ox += x;
        oy += y;
    }
};

// Rings (donuts, thermals) count as solid: the hole of a via sits in their middle.
void addShape(const Job &job, const FeatureFile &ff, const Feature &f, const Place &at, Geo &g, int depth) {
    const SymbolSpec *sp = f.sym >= 0 && f.sym < int(ff.symbols.size()) ? &ff.symbols[f.sym] : nullptr;
    Part p;
    double ax, ay, bx, by;
    if (f.kind == Kind::Pad && sp) {
        Place in;
        at.apply(f.x, f.y, in.x, in.y);
        in.a = at.a + (at.m ? -f.angle : f.angle);
        in.m = at.m != f.mirror;
        double w = sp->d[0] / 2, h = sp->d[1] / 2;
        auto poly = [&](std::vector<double> v) {
            for (size_t i = 0; i + 1 < v.size(); i += 2) {
                in.apply(v[i], v[i + 1], ax, ay);
                v[i] = ax;
                v[i + 1] = ay;
            }
            p.poly(v);
        };
        auto chamfered = [&](double c) {
            poly({-w + c, -h, w - c, -h, w, -h + c, w, h - c, w - c, h, -w + c, h, -w, h - c, -w, -h + c});
        };
        switch (sp->shape) {
            case Shape::User: {
                auto it = job.userSymbols.find(lower(sp->name));
                if (it == job.userSymbols.end() || !it->second || depth > 4) return;
                for (const Feature &c : it->second->features)
                    if (!c.neg) addShape(job, *it->second, c, in, g, depth + 1);
                return;
            }
            case Shape::Round: case Shape::DonutR: case Shape::ThermalR: case Shape::Bfr:
                p.add(in.x, in.y, in.x, in.y, w);
                break;
            case Shape::Oval: {
                double r = std::min(w, h);
                in.apply(-w + r, -h + r, ax, ay);
                in.apply(w - r, h - r, bx, by);
                p.add(ax, ay, bx, by, r);
                break;
            }
            case Shape::Square: case Shape::DonutS: case Shape::ThermalS: case Shape::Bfs:
                poly({-w, -w, w, -w, w, w, -w, w});
                break;
            case Shape::Rect: poly({-w, -h, w, -h, w, h, -w, h}); break;
            case Shape::RRect: chamfered(std::min({sp->d[2], w, h}) * 0.293); break;  // touches the rounded corner
            case Shape::CRect: case Shape::Oct: chamfered(std::min({sp->d[2], w, h})); break;
            case Shape::Diamond: poly({0, -h, w, 0, 0, h, -w, 0}); break;
            case Shape::HexL: poly({-w, 0, -w + sp->d[2], -h, w - sp->d[2], -h, w, 0, w - sp->d[2], h, -w + sp->d[2], h}); break;
            case Shape::HexS: poly({0, -h, w, -h + sp->d[2], w, h - sp->d[2], 0, h, -w, h - sp->d[2], -w, -h + sp->d[2]}); break;
            case Shape::Tri: poly({-w, -h, w, -h, 0, h}); break;
            case Shape::Ellipse: {
                std::vector<double> v;
                for (int i = 0; i < 24; ++i) {
                    v.push_back(w * std::cos(i * M_PI / 12));
                    v.push_back(h * std::sin(i * M_PI / 12));
                }
                poly(v);
                break;
            }
            default: p.add(in.x, in.y, in.x, in.y, 0); break;  // unknown size: just the centre
        }
    } else if (f.kind == Kind::Line || f.kind == Kind::Arc) {
        double r = sp ? sp->lineWidth() / 2 : 0;
        at.apply(f.x, f.y, ax, ay);
        std::vector<double> pts = {f.x2, f.y2};
        if (f.kind == Kind::Arc) {
            const ArcData &c = ff.arcs[f.aux];
            pts = arcPoints(f.x, f.y, f.x2, f.y2, c.xc, c.yc, f.cw);
        }
        for (size_t i = 0; i + 1 < pts.size(); i += 2) {
            at.apply(pts[i], pts[i + 1], bx, by);
            p.add(ax, ay, bx, by, r);
            ax = bx;
            ay = by;
        }
    } else if (f.kind == Kind::Surface) {
        for (const Contour &c : ff.surfaces[f.aux].contours) {
            std::vector<double> v(c.pts.size());
            for (size_t i = 0; i + 1 < v.size(); i += 2) at.apply(c.pts[i], c.pts[i + 1], v[i], v[i + 1]);
            p.poly(v);
        }
        p.finish();
    }
    if (p.segs.empty()) return;
    g.box = {std::min(g.box[0], p.box[0]), std::min(g.box[1], p.box[1]), std::max(g.box[2], p.box[2]),
             std::max(g.box[3], p.box[3])};
    g.parts.push_back(std::move(p));
}
}  // namespace

// --------------------------------------------------------------- connectivity
Connectivity::Connectivity(Job &job) : job_(job) {
    const Step &s = job.step;
    int n = int(s.layers.size());
    grids_.resize(n);
    linked_.resize(n);
    auto find = [&](const std::string &name) {
        for (int i = 0; i < n; ++i)
            if (!name.empty() && lower(s.layers[i].name) == lower(name)) return i;
        return -1;
    };
    for (int d = 0; d < n; ++d) {
        if (s.layers[d].type != "DRILL" || s.layers[d].context != "BOARD") continue;
        int a = find(s.layers[d].startName), b = find(s.layers[d].endName);
        if (a < 0 || b < 0) {  // no span given: through hole
            a = 0;
            b = n - 1;
        }
        if (a > b) std::swap(a, b);
        for (int i = a; i <= b; ++i)
            if (s.layers[i].isCopper() && s.layers[i].context == "BOARD") {
                linked_[d].push_back(i);
                linked_[i].push_back(d);
            }
    }
    for (const Net &net : s.nets) {
        netNamed_.push_back(upper(net.name) != "$NONE$");
        for (const SubNet &sub : net.subnets) {
            if (sub.kind != "VIA" && sub.kind != "TOP") continue;
            for (auto [l, f] : sub.fids) barrel_[fidKey(l, f)] = int(barrels_.size());
            barrels_.push_back(&sub);
        }
    }
}

Connectivity::~Connectivity() = default;

FeatureGrid &Connectivity::grid(int layer) {
    const FeatureFile &ff = job_.step.layers[layer].data;
    auto &g = grids_[layer];
    if (!g || g->featureCount() != ff.features.size()) g = std::make_unique<FeatureGrid>(ff);  // loaded on demand
    return *g;
}

bool Connectivity::traceable(int layer) const {
    const Layer &l = job_.step.layers[layer];
    return l.context == "BOARD" && (l.isCopper() || l.type == "DRILL");
}

int Connectivity::namedNet(int layer, int feature) const {
    const auto &fn = job_.step.layers[layer].featureNet;
    int n = feature < int(fn.size()) ? fn[feature] : -1;
    return n >= 0 && netNamed_[n] ? n : -1;
}

std::shared_ptr<Geo> Connectivity::geo(int layer, int feature) {
    const FeatureFile &ff = job_.step.layers[layer].data;
    const Feature &f = ff.features[feature];
    auto &cache = f.kind == Kind::Surface ? surfaces_ : small_;
    auto &g = cache[fidKey(layer, feature)];
    if (!g) {
        g = std::make_shared<Geo>();
        addShape(job_, ff, f, Place{}, *g, 0);
    }
    return g;
}

// Is the point cut away by a negative feature drawn after feature `after`?
bool Connectivity::erased(int layer, int after, double x, double y) {
    const FeatureFile &ff = job_.step.layers[layer].data;
    std::vector<int> neg;
    grid(layer).query({x, y, x, y}, [&](int i) {
        if (i > after && ff.features[i].neg) neg.push_back(i);
    });
    for (int i : neg)
        if (geo(layer, i)->contains(x, y)) return true;
    return false;
}

bool Connectivity::largeNet(int net) const {
    if (net < 0) return false;
    const Net &n = job_.step.nets[net];
    std::string u = upper(n.name);
    for (const char *g : {"GND", "AGND", "DGND", "PGND", "SGND", "VSS", "GROUND"})
        if (u == g) return true;
    bool ground = u.find("GND") != std::string::npos || u.find("VSS") != std::string::npos;
    return n.pins.size() > (ground ? 50u : 300u);
}

Trace Connectivity::trace(int layer, int feature, bool sameLayer) {
    Step &s = job_.step;
    Trace t;
    t.net = namedNet(layer, feature);
    t.nodes.push_back({layer, feature, -1, 0});
    std::unordered_map<uint64_t, int> seen = {{fidKey(layer, feature), 0}};

    auto allowed = [&](int l, int f) {
        const Feature &q = s.layers[l].data.features[f];
        if (q.neg || q.kind == Kind::Text || q.kind == Kind::Other) return false;
        int n = namedNet(l, f);
        // drill hits often carry no net; they only lead on to copper of this net
        return n == t.net || (n < 0 && s.layers[l].isDrill());
    };
    auto visit = [&](int l, int f, int parent) {
        if (seen.emplace(fidKey(l, f), int(t.nodes.size())).second)
            t.nodes.push_back({l, f, parent, t.nodes[parent].hops + 1});
    };

    for (size_t k = 0; k < t.nodes.size() && traceable(layer); ++k) {
        const TraceNode cur = t.nodes[k];
        auto g = geo(cur.layer, cur.feature);
        std::vector<int> cand;
        auto expand = [&](int l) {
            cand.clear();
            Box q = {g->box[0] - EPS, g->box[1] - EPS, g->box[2] + EPS, g->box[3] + EPS};
            grid(l).query(q, [&](int f) {
                if (!seen.count(fidKey(l, f)) && allowed(l, f)) cand.push_back(f);
            });
            for (int f : cand) {
                double cx, cy;
                if (!g->touches(*geo(l, f), cx, cy)) continue;
                if (t.net < 0) {  // no net to rely on: clearances matter
                    if (l == cur.layer && erased(l, std::min(f, cur.feature), cx, cy)) continue;
                    if (l != cur.layer) {
                        bool here = s.layers[l].isCopper();
                        if (erased(here ? l : cur.layer, here ? f : cur.feature, cx, cy)) continue;
                    }
                }
                visit(l, f, int(k));
            }
        };
        if (!s.layers[cur.layer].isDrill()) expand(cur.layer);
        if (sameLayer) continue;
        // a via or through-hole pin is one piece of metal on all its layers
        auto b = barrel_.find(fidKey(cur.layer, cur.feature));
        if (b != barrel_.end())
            for (auto [l, f] : barrels_[b->second]->fids)
                if (traceable(l) && !seen.count(fidKey(l, f)) && allowed(l, f) && overlap(g->box, geo(l, f)->box, EPS))
                    visit(l, f, int(k));
        for (int l : linked_[cur.layer]) expand(l);
    }
    small_.clear();

    auto pinPos = [&](int ci, int index) {
        const auto &pins = s.components[ci].pins;
        for (size_t i = 0; i < pins.size(); ++i)
            if (pins[i].index == index) return int(i);
        return -1;
    };
    if (t.net >= 0) {
        for (auto [ci, pi] : s.nets[t.net].pins) {
            TracePin p{ci, pi};
            for (auto [l, f] : s.components[ci].pins[pi].fids) {
                auto it = seen.find(fidKey(l, f));
                if (it != seen.end() && (p.node < 0 || it->second < p.node)) p.node = it->second;
            }
            if (p.node >= 0 || !sameLayer) t.pins.push_back(p);
        }
    } else {
        std::unordered_map<uint64_t, char> done;
        for (size_t k = 0; k < t.nodes.size(); ++k) {
            auto it = s.padPin.find(fidKey(t.nodes[k].layer, t.nodes[k].feature));
            if (it == s.padPin.end() || !done.emplace(fidKey(it->second.first, it->second.second), 1).second) continue;
            int pi = pinPos(it->second.first, it->second.second);
            if (pi >= 0) t.pins.push_back({it->second.first, pi, int(k)});
        }
    }
    std::stable_sort(t.pins.begin(), t.pins.end(),
                     [](const TracePin &a, const TracePin &b) { return unsigned(a.node) < unsigned(b.node); });
    return t;
}

Route Connectivity::route(const Trace &t, int node) const {
    Route r;
    for (; node >= 0; node = t.nodes[node].parent) r.features.push_back({t.nodes[node].layer, t.nodes[node].feature});
    std::reverse(r.features.begin(), r.features.end());
    const auto &ls = job_.step.layers;
    for (size_t i = 0; i < r.features.size(); ++i) {
        auto [l, f] = r.features[i];
        if (!ls[l].isCopper()) continue;
        if (!r.layers.empty() && r.layers.back() != l) {
            // the hole or pad at the layer change gives the position
            RouteVia v{0, 0, r.layers.back(), l};
            for (auto [pl, pf] : {r.features[i - 1], r.features[i]}) {
                const Feature &q = ls[pl].data.features[pf];
                if (q.kind != Kind::Pad) continue;
                v.x = q.x;
                v.y = q.y;
                break;
            }
            r.vias.push_back(v);
        }
        if (r.layers.empty() || r.layers.back() != l) r.layers.push_back(l);
    }
    return r;
}

}  // namespace odb
