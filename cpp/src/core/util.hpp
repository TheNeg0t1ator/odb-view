// Small parsing helpers.
#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace odb {

inline std::string lower(std::string_view s) {
    std::string r(s);
    std::transform(r.begin(), r.end(), r.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return r;
}

inline std::string upper(std::string_view s) {
    std::string r(s);
    std::transform(r.begin(), r.end(), r.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    return r;
}

inline bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }

inline std::string_view trim(std::string_view s) {
    while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && isSpace(s.back())) s.remove_suffix(1);
    return s;
}

// Split on whitespace into `out` (reused buffer). Stops after `maxTokens` (rest
// of the line becomes the last token) when maxTokens > 0.
inline void splitWs(std::string_view s, std::vector<std::string_view> &out, size_t maxTokens = 0) {
    out.clear();
    size_t i = 0, n = s.size();
    while (i < n) {
        while (i < n && isSpace(s[i])) ++i;
        if (i >= n) break;
        if (maxTokens && out.size() + 1 == maxTokens) {
            out.push_back(trim(s.substr(i)));
            return;
        }
        size_t j = i;
        while (j < n && !isSpace(s[j])) ++j;
        out.push_back(s.substr(i, j - i));
        i = j;
    }
}

struct ParseError {};

inline double toD(std::string_view s) {
    double v = 0;
    if (!s.empty() && s.front() == '+') s.remove_prefix(1);
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size()) throw ParseError{};
    return v;
}

inline int toI(std::string_view s) {
    int v = 0;
    if (!s.empty() && s.front() == '+') s.remove_prefix(1);
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size()) throw ParseError{};
    return v;
}

// Iterate lines of a buffer without copying.
template <class F>
inline void forEachLine(std::string_view text, F &&f) {
    size_t i = 0, n = text.size();
    while (i < n) {
        size_t j = text.find('\n', i);
        if (j == std::string_view::npos) j = n;
        std::string_view line = text.substr(i, j - i);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        f(line);
        i = j + 1;
    }
}

// Flatten an arc into points (excluding the start point), mm, Y up.
std::vector<double> arcPoints(double xs, double ys, double xe, double ye, double xc, double yc, bool cw,
                              double tol = 0.005);

// ODB transform of a local point: mirror X, then rotate (clockwise by default).
inline void rotatePoint(double u, double v, double angleDeg, bool mirror, bool cw, double &x, double &y) {
    if (mirror) u = -u;
    double a = angleDeg * M_PI / 180.0, c = std::cos(a), s = std::sin(a);
    if (cw) {
        x = u * c + v * s;
        y = -u * s + v * c;
    } else {
        x = u * c - v * s;
        y = u * s + v * c;
    }
}

}  // namespace odb
