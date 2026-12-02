#include "tessellate.hpp"

#include <QFont>
#include <QFontMetricsF>
#include <QPainterPath>
#include <QTransform>
#include <algorithm>
#include <cmath>
#include <map>

#include "core/loader.hpp"
#include "core/util.hpp"

namespace odb {

// ---------------------------------------------------------------- symbol mesh
namespace {
struct MeshB {
    std::vector<float> v;
    void tri(double ax, double ay, double bx, double by, double cx, double cy) {
        for (double d : {ax, ay, bx, by, cx, cy}) v.push_back(float(d));
    }
    void convex(const std::vector<std::pair<double, double>> &p) {
        for (size_t i = 1; i + 1 < p.size(); ++i)
            tri(p[0].first, p[0].second, p[i].first, p[i].second, p[i + 1].first, p[i + 1].second);
    }
    void rect(double x0, double y0, double x1, double y1) { convex({{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}); }
    // strip between two outlines sampled at the same parameters
    void ring(const std::vector<std::pair<double, double>> &o, const std::vector<std::pair<double, double>> &i) {
        for (size_t k = 0; k + 1 < o.size(); ++k) {
            tri(o[k].first, o[k].second, o[k + 1].first, o[k + 1].second, i[k].first, i[k].second);
            tri(i[k].first, i[k].second, o[k + 1].first, o[k + 1].second, i[k + 1].first, i[k + 1].second);
        }
    }
};

std::vector<std::pair<double, double>> arcPts(double rx, double ry, double a0, double a1, int n) {
    std::vector<std::pair<double, double>> p;
    for (int i = 0; i <= n; ++i) {
        double a = a0 + (a1 - a0) * i / n;
        p.push_back({rx * std::cos(a), ry * std::sin(a)});
    }
    return p;
}
// point on an axis-aligned square of half size h in direction a
std::pair<double, double> squarePt(double h, double a) {
    double c = std::cos(a), s = std::sin(a), k = h / std::max(std::abs(c), std::abs(s));
    return {c * k, s * k};
}
int segs(double r) { return std::clamp(int(16 + r * 30), 16, 96); }
}  // namespace

std::vector<float> symbolMesh(const SymbolSpec &sp) {
    MeshB m;
    const auto &d = sp.d;
    double w = d[0] / 2, h = d[1] / 2;
    switch (sp.shape) {
        case Shape::Round: m.convex(arcPts(w, w, 0, 2 * M_PI, segs(w))); break;
        case Shape::Ellipse: m.convex(arcPts(w, h, 0, 2 * M_PI, segs(std::max(w, h)))); break;
        case Shape::Square: m.rect(-w, -w, w, w); break;
        case Shape::Rect: m.rect(-w, -h, w, h); break;
        case Shape::RRect:
        case Shape::Oval: {
            double r = sp.shape == Shape::Oval ? std::min(w, h) : std::min({d[2], w, h});
            std::vector<std::pair<double, double>> p;
            for (int q = 0; q < 4; ++q) {
                double cx = (q == 0 || q == 3) ? w - r : -w + r, cy = q < 2 ? h - r : -h + r;
                for (auto [x, y] : arcPts(r, r, q * M_PI / 2, (q + 1) * M_PI / 2, 10)) p.push_back({cx + x, cy + y});
            }
            m.convex(p);
            break;
        }
        case Shape::CRect:
        case Shape::Oct: {
            double r = std::min({d[2], w, h});
            m.convex({{-w + r, -h}, {w - r, -h}, {w, -h + r}, {w, h - r}, {w - r, h}, {-w + r, h}, {-w, h - r}, {-w, -h + r}});
            break;
        }
        case Shape::Diamond: m.convex({{0, -h}, {w, 0}, {0, h}, {-w, 0}}); break;
        case Shape::HexL: m.convex({{-w, 0}, {-w + d[2], -h}, {w - d[2], -h}, {w, 0}, {w - d[2], h}, {-w + d[2], h}}); break;
        case Shape::HexS: m.convex({{0, -h}, {w, -h + d[2]}, {w, h - d[2]}, {0, h}, {-w, h - d[2]}, {-w, -h + d[2]}}); break;
        case Shape::Tri: m.convex({{-w, -h}, {w, -h}, {0, h}}); break;
        case Shape::DonutR: m.ring(arcPts(w, w, 0, 2 * M_PI, segs(w)), arcPts(h, h, 0, 2 * M_PI, segs(w))); break;
        case Shape::DonutS:
            m.ring({{-w, -w}, {w, -w}, {w, w}, {-w, w}, {-w, -w}}, {{-h, -h}, {h, -h}, {h, h}, {-h, h}, {-h, -h}});
            break;
        case Shape::Bfr:
            for (double a : {0.0, M_PI}) {
                auto p = arcPts(w, w, a, a + M_PI / 2, 16);
                p.insert(p.begin(), {0.0, 0.0});
                m.convex(p);
            }
            break;
        case Shape::Bfs:
            m.rect(0, 0, w, w);
            m.rect(-w, -w, 0, 0);
            break;
        case Shape::ThermalR:
        case Shape::ThermalS: {
            // ring cut by parallel-sided gaps; gap half-angle differs per radius
            int n = std::max(1, int(d[3]));
            double a0 = d[2] * M_PI / 180, step = 2 * M_PI / n;
            auto half = [&](double r) { return std::asin(std::clamp(d[4] / 2 / std::max(r, 1e-9), 0.0, 1.0)); };
            bool sq = sp.shape == Shape::ThermalS;
            for (int k = 0; k < n; ++k) {
                double b = a0 + k * step, go = half(w), gi = half(h);
                if (step - 2 * gi <= 0) continue;
                const int N = 24;
                std::vector<std::pair<double, double>> o, i;
                for (int j = 0; j <= N; ++j) {
                    double ao = b + go + (step - 2 * go) * j / N, ai = b + gi + (step - 2 * gi) * j / N;
                    o.push_back(sq ? squarePt(w, ao) : std::make_pair(w * std::cos(ao), w * std::sin(ao)));
                    i.push_back(sq ? squarePt(h, ai) : std::make_pair(h * std::cos(ai), h * std::sin(ai)));
                }
                m.ring(o, i);
            }
            break;
        }
        default: break;  // null / unknown / user
    }
    return m.v;
}

void addPolyline(std::vector<LineInst> &out, const std::vector<double> &p, float hw, bool close) {
    size_t n = p.size() / 2;
    for (size_t i = 0; i + 1 < n; ++i)
        out.push_back({float(p[2 * i]), float(p[2 * i + 1]), float(p[2 * i + 2]), float(p[2 * i + 3]), hw, 0});
    if (close && n > 2) out.push_back({float(p[2 * n - 2]), float(p[2 * n - 1]), float(p[0]), float(p[1]), hw, 0});
}

// -------------------------------------------------------------- layer builder
namespace {
// Placement of a (possibly nested) user symbol: mirror X, rotate clockwise, translate.
struct Xf {
    double x = 0, y = 0, a = 0;
    bool m = false;
    void apply(double u, double v, double &ox, double &oy) const {
        rotatePoint(u, v, a, m, true, ox, oy);
        ox += x;
        oy += y;
    }
    Xf then(const Feature &f) const {  // pad f inside this frame
        Xf r;
        apply(f.x, f.y, r.x, r.y);
        r.a = a + (m ? -f.angle : f.angle);
        r.m = m != f.mirror;
        return r;
    }
};

struct Builder {
    const Job &job;
    LayerGeom &g;
    std::map<std::string, size_t> groups;  // symbol name + dims -> pad group of current run
    RunGeom *run = nullptr;

    void contour(std::vector<double> p, int orientation) {  // +1 ccw, -1 cw, 0 keep
        size_t n = p.size() / 2;
        if (n < 3) return;
        if (orientation) {
            double area = 0;
            for (size_t i = 0; i < n; ++i) {
                size_t j = (i + 1) % n;
                area += (p[2 * i] - p[0]) * (p[2 * j + 1] - p[1]) - (p[2 * j] - p[0]) * (p[2 * i + 1] - p[1]);
            }
            if ((area > 0) != (orientation > 0))
                for (size_t i = 0; i < n / 2; ++i) {
                    std::swap(p[2 * i], p[2 * (n - 1 - i)]);
                    std::swap(p[2 * i + 1], p[2 * (n - 1 - i) + 1]);
                }
        }
        auto &b = run->fanBox;
        for (size_t i = 0; i < n; ++i) {
            b[0] = std::min(b[0], float(p[2 * i])); b[1] = std::min(b[1], float(p[2 * i + 1]));
            b[2] = std::max(b[2], float(p[2 * i])); b[3] = std::max(b[3], float(p[2 * i + 1]));
        }
        for (size_t i = 1; i + 1 < n; ++i)
            for (size_t k : {size_t(0), i, i + 1}) {
                run->fans.push_back(float(p[2 * k]));
                run->fans.push_back(float(p[2 * k + 1]));
            }
    }

    void text(const Feature &f, const TextData &t, const Xf &xf) {
        static const QFont font = [] {
            QFont q("Arial");
            q.setPixelSize(100);
            return q;
        }();
        static const QFontMetricsF fm(font);
        QPainterPath path;
        path.addText(0, 0, font, QString::fromStdString(t.text));
        double sx = t.xsize / (fm.horizontalAdvance('M') * 0.8), sy = t.ysize / std::max(1.0, fm.capHeight());
        Xf p = xf.then(f);
        std::vector<std::vector<double>> polys;
        double total = 0;
        for (const QPolygonF &q : path.toSubpathPolygons(QTransform::fromScale(1, 1))) {
            std::vector<double> w;
            for (const QPointF &pt : q) {
                double ox, oy;
                p.apply(pt.x() * sx, -pt.y() * sy, ox, oy);
                w.push_back(ox);
                w.push_back(oy);
            }
            for (size_t i = 0, n = w.size() / 2; i < n; ++i) {
                size_t j = (i + 1) % n;
                total += (w[2 * i] - w[0]) * (w[2 * j + 1] - w[1]) - (w[2 * j] - w[0]) * (w[2 * i + 1] - w[1]);
            }
            polys.push_back(std::move(w));
        }
        for (auto &w : polys) {  // keep hole/outer relation, make outers counter-clockwise
            if (total < 0) {
                std::vector<double> r;
                for (size_t i = w.size() / 2; i-- > 0;) {
                    r.push_back(w[2 * i]);
                    r.push_back(w[2 * i + 1]);
                }
                w = std::move(r);
            }
            contour(std::move(w), 0);
        }
    }

    void feature(const FeatureFile &ff, const Feature &f, const Xf &xf, int depth) {
        const SymbolSpec *sp = f.sym >= 0 && f.sym < int(ff.symbols.size()) ? &ff.symbols[f.sym] : nullptr;
        switch (f.kind) {
            case Kind::Pad: {
                if (!sp) return;
                Xf p = xf.then(f);
                if (sp->shape == Shape::User) {
                    auto it = job.userSymbols.find(lower(sp->name));
                    if (it == job.userSymbols.end() || !it->second || depth > 4) return;
                    for (const Feature &c : it->second->features) {
                        if (c.neg)
                            ++g.droppedNegatives;
                        else
                            feature(*it->second, c, p, depth + 1);
                    }
                    return;
                }
                if (sp->shape == Shape::Round || sp->shape == Shape::Oval) {  // capsule: one quad
                    double hx = 0, hy = 0, r = sp->d[0] / 2;
                    if (sp->shape == Shape::Oval) {
                        r = std::min(sp->d[0], sp->d[1]) / 2;
                        hx = sp->d[0] / 2 - r;
                        hy = sp->d[1] / 2 - r;
                    }
                    double ax, ay, bx, by;
                    p.apply(-hx, -hy, ax, ay);
                    p.apply(hx, hy, bx, by);
                    run->lines.push_back({float(ax), float(ay), float(bx), float(by), float(r), 0});
                    return;
                }
                std::string key = sp->name + "|" + std::to_string(sp->d[0]);
                auto it = groups.find(key);
                if (it == groups.end()) {
                    it = groups.emplace(key, run->pads.size()).first;
                    run->pads.push_back({symbolMesh(*sp), {}});
                }
                double a = p.a * M_PI / 180;
                run->pads[it->second].inst.push_back(
                    {float(p.x), float(p.y), float(std::cos(a)), float(std::sin(a)), p.m ? -1.f : 1.f});
                return;
            }
            case Kind::Line:
            case Kind::Arc: {
                float hw = float(sp ? sp->lineWidth() / 2 : 0);
                float sq = sp && sp->shape == Shape::Square ? 1.f : 0.f;
                double ax, ay, bx, by;
                xf.apply(f.x, f.y, ax, ay);
                if (f.kind == Kind::Line) {
                    xf.apply(f.x2, f.y2, bx, by);
                    run->lines.push_back({float(ax), float(ay), float(bx), float(by), hw, sq});
                    return;
                }
                const ArcData &c = ff.arcs[f.aux];
                auto pts = arcPoints(f.x, f.y, f.x2, f.y2, c.xc, c.yc, f.cw, 0.002);
                for (size_t i = 0; i + 1 < pts.size(); i += 2) {
                    xf.apply(pts[i], pts[i + 1], bx, by);
                    run->lines.push_back({float(ax), float(ay), float(bx), float(by), hw, 0});
                    ax = bx;
                    ay = by;
                }
                return;
            }
            case Kind::Surface:
                for (const Contour &c : ff.surfaces[f.aux].contours) {
                    std::vector<double> w(c.pts.size());
                    for (size_t i = 0; i + 1 < c.pts.size(); i += 2) xf.apply(c.pts[i], c.pts[i + 1], w[i], w[i + 1]);
                    contour(std::move(w), c.hole ? -1 : 1);
                }
                return;
            case Kind::Text: text(f, ff.texts[f.aux], xf); return;
            default: return;
        }
    }
};
}  // namespace

LayerGeom buildLayer(const Job &job, const FeatureFile &ff, const std::vector<int> *subset, bool forcePositive) {
    LayerGeom g;
    Builder b{job, g, {}, nullptr};
    auto add = [&](const Feature &f) {
        if (f.kind == Kind::Other) return;
        bool neg = f.neg && !forcePositive;
        if (g.runs.empty() || g.runs.back().neg != neg) {
            g.runs.emplace_back();
            g.runs.back().neg = neg;
            b.run = &g.runs.back();
            b.groups.clear();
        }
        b.feature(ff, f, Xf{}, 0);
    };
    if (subset)
        for (int i : *subset) add(ff.features[i]);
    else
        for (const Feature &f : ff.features) add(f);
    return g;
}

// ------------------------------------------------------------------ hit tests
static double segDist(double x, double y, double ax, double ay, double bx, double by) {
    double dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
    double t = l2 > 0 ? std::clamp(((x - ax) * dx + (y - ay) * dy) / l2, 0.0, 1.0) : 0;
    return std::hypot(x - ax - t * dx, y - ay - t * dy);
}

bool featureHit(const Job &job, const FeatureFile &ff, const Feature &f, double x, double y, double tol, int depth) {
    std::array<double, 4> b;
    if (!featureBBox(ff, f, b) || x < b[0] - tol || x > b[2] + tol || y < b[1] - tol || y > b[3] + tol) return false;
    const SymbolSpec *sp = f.sym >= 0 && f.sym < int(ff.symbols.size()) ? &ff.symbols[f.sym] : nullptr;
    switch (f.kind) {
        case Kind::Pad: {
            if (!sp) return false;
            // inverse placement: undo translation, clockwise rotation, mirror
            double dx = x - f.x, dy = y - f.y, a = f.angle * M_PI / 180, c = std::cos(a), s = std::sin(a);
            double u = dx * c - dy * s, v = dx * s + dy * c;
            if (f.mirror) u = -u;
            if (sp->shape == Shape::User) {
                auto it = job.userSymbols.find(lower(sp->name));
                if (it == job.userSymbols.end() || !it->second || depth > 4) return false;
                for (const Feature &k : it->second->features)
                    if (!k.neg && featureHit(job, *it->second, k, u, v, tol, depth + 1)) return true;
                return false;
            }
            auto m = symbolMesh(*sp);
            for (size_t i = 0; i + 5 < m.size(); i += 6) {
                auto side = [&](int p, int q) {
                    return (m[i + 2 * q] - m[i + 2 * p]) * (v - m[i + 2 * p + 1]) -
                           (m[i + 2 * q + 1] - m[i + 2 * p + 1]) * (u - m[i + 2 * p]);
                };
                double s0 = side(0, 1), s1 = side(1, 2), s2 = side(2, 0);
                if ((s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0)) return true;
            }
            return false;
        }
        case Kind::Line: return segDist(x, y, f.x, f.y, f.x2, f.y2) <= (sp ? sp->lineWidth() / 2 : 0) + tol;
        case Kind::Arc: {
            const ArcData &c = ff.arcs[f.aux];
            auto p = arcPoints(f.x, f.y, f.x2, f.y2, c.xc, c.yc, f.cw);
            double ax = f.x, ay = f.y, w = (sp ? sp->lineWidth() / 2 : 0) + tol;
            for (size_t i = 0; i + 1 < p.size(); i += 2) {
                if (segDist(x, y, ax, ay, p[i], p[i + 1]) <= w) return true;
                ax = p[i];
                ay = p[i + 1];
            }
            return false;
        }
        case Kind::Surface: {
            bool in = false;
            for (const Contour &c : ff.surfaces[f.aux].contours)
                for (size_t n = c.pts.size() / 2, i = 0, j = n - 1; i < n; j = i++) {
                    double xi = c.pts[2 * i], yi = c.pts[2 * i + 1], xj = c.pts[2 * j], yj = c.pts[2 * j + 1];
                    if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi) in = !in;
                }
            return in;
        }
        case Kind::Text: return true;
        default: return false;
    }
}

}  // namespace odb
