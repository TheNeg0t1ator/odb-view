// One search index over components (both sides) and nets.
//   U12          substring on refdes and net names (case-insensitive)
//   R1*  U?3     wildcards -> full-name match
//   c:U1  n:GND  p:10K   components / nets / part numbers only
#pragma once

#include <string>
#include <vector>

#include "model.hpp"

namespace odb {

struct Hit {
    enum Type { Comp, NetHit } type;
    int index;           // component or net index in the step
    std::string name, side, detail;
    int score = 0;
};

class SearchIndex {
public:
    explicit SearchIndex(const Step &step);
    std::vector<Hit> search(const std::string &query, size_t limit = 500) const;
    size_t compCount() const { return comps_.size(); }
    size_t netCount() const { return nets_.size(); }

private:
    const Step &step_;
    std::vector<std::pair<std::string, int>> comps_, nets_, parts_;
};

bool wildcardMatch(const std::string &pattern, const std::string &s);
bool naturalLess(const std::string &a, const std::string &b);

}  // namespace odb
