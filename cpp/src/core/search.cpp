#include "search.hpp"

#include <algorithm>

#include "util.hpp"

namespace odb {

bool wildcardMatch(const std::string &p, const std::string &s) {
    // iterative glob with * ? and simple [abc] / [a-z] classes
    size_t pi = 0, si = 0, star = std::string::npos, mark = 0;
    auto classMatch = [&](size_t &i, char c) {
        size_t j = i + 1;
        bool neg = j < p.size() && (p[j] == '!' || p[j] == '^');
        if (neg) ++j;
        bool ok = false;
        while (j < p.size() && p[j] != ']') {
            if (j + 2 < p.size() && p[j + 1] == '-' && p[j + 2] != ']') {
                ok |= c >= p[j] && c <= p[j + 2];
                j += 3;
            } else {
                ok |= c == p[j++];
            }
        }
        if (j >= p.size()) return false;  // unterminated: treat as literal mismatch
        i = j + 1;
        return ok != neg;
    };
    while (si < s.size()) {
        if (pi < p.size() && p[pi] == '[') {
            size_t save = pi;
            if (classMatch(pi, s[si])) {
                ++si;
                continue;
            }
            pi = save;
        } else if (pi < p.size() && (p[pi] == '?' || p[pi] == s[si])) {
            ++pi;
            ++si;
            continue;
        } else if (pi < p.size() && p[pi] == '*') {
            star = pi++;
            mark = si;
            continue;
        }
        if (star != std::string::npos) {
            pi = star + 1;
            si = ++mark;
            continue;
        }
        return false;
    }
    while (pi < p.size() && p[pi] == '*') ++pi;
    return pi == p.size();
}

bool naturalLess(const std::string &a, const std::string &b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (std::isdigit((unsigned char)a[i]) && std::isdigit((unsigned char)b[j])) {
            size_t i2 = i, j2 = j;
            while (i2 < a.size() && std::isdigit((unsigned char)a[i2])) ++i2;
            while (j2 < b.size() && std::isdigit((unsigned char)b[j2])) ++j2;
            unsigned long long x = std::stoull(a.substr(i, std::min<size_t>(i2 - i, 18)));
            unsigned long long y = std::stoull(b.substr(j, std::min<size_t>(j2 - j, 18)));
            if (x != y) return x < y;
            i = i2;
            j = j2;
        } else {
            char x = char(std::tolower((unsigned char)a[i])), y = char(std::tolower((unsigned char)b[j]));
            if (x != y) return x < y;
            ++i;
            ++j;
        }
    }
    return a.size() - i < b.size() - j;
}

SearchIndex::SearchIndex(const Step &step) : step_(step) {
    for (size_t i = 0; i < step.components.size(); ++i) {
        comps_.push_back({lower(step.components[i].refdes), int(i)});
        parts_.push_back({lower(step.components[i].part), int(i)});
    }
    for (size_t i = 0; i < step.nets.size(); ++i)
        if (upper(step.nets[i].name) != "$NONE$") nets_.push_back({lower(step.nets[i].name), int(i)});
}

std::vector<Hit> SearchIndex::search(const std::string &query, size_t limit) const {
    std::string q(trim(query));
    if (q.empty()) return {};
    char scope = 0;
    if (q.size() > 2 && q[1] == ':' && std::string("cnpCNP").find(q[0]) != std::string::npos) {
        scope = char(std::tolower((unsigned char)q[0]));
        q = std::string(trim(q.substr(2)));
        if (q.empty()) return {};
    }
    std::string ql = lower(q);
    bool wild = ql.find_first_of("*?[") != std::string::npos;
    auto score = [&](const std::string &name) -> int {
        if (wild) return wildcardMatch(ql, name) ? 0 : -1;
        if (name == ql) return 0;
        if (name.rfind(ql, 0) == 0) return 1;
        if (name.find(ql) != std::string::npos) return 2;
        return -1;
    };
    std::vector<Hit> hits;
    if (scope == 0 || scope == 'c')
        for (auto &[name, i] : comps_) {
            int s = score(name);
            if (s < 0) continue;
            const auto &c = step_.components[i];
            hits.push_back({Hit::Comp, i, c.refdes, c.sideTag(), c.part, s * 2});
        }
    if (scope == 0 || scope == 'n')
        for (auto &[name, i] : nets_) {
            int s = score(name);
            if (s < 0) continue;
            const auto &n = step_.nets[i];
            hits.push_back({Hit::NetHit, i, n.name, "", std::to_string(n.pins.size()) + " pins", s * 2 + 1});
        }
    if (scope == 'p')
        for (auto &[name, i] : parts_) {
            int s = score(name);
            if (s < 0) continue;
            const auto &c = step_.components[i];
            hits.push_back({Hit::Comp, i, c.refdes, c.sideTag(), c.part, s * 2});
        }
    std::stable_sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) {
        if (a.score != b.score) return a.score < b.score;
        return naturalLess(a.name, b.name);
    });
    if (hits.size() > limit) hits.resize(limit);
    return hits;
}

}  // namespace odb
