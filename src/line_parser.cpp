#include "logarc/line_parser.hpp"

namespace logarc {

void parseLine(std::string_view line, ParsedLine& out) {
    out.pattern.clear();
    out.vars.clear();
    size_t i = 0;
    while (i < line.size()) {
        const size_t start = i;
        if (!isTokenChar(line[i])) {
            while (i < line.size() && !isTokenChar(line[i])) ++i;
            out.pattern.append(line.data() + start, i - start);
            continue;
        }
        bool variable = false;
        for (; i < line.size() && isTokenChar(line[i]); ++i)
            variable |= isDigit(line[i]) || line[i] == kVar;
        if (variable) {
            out.pattern.push_back(kVar);
            out.vars.push_back(line.substr(start, i - start));
        } else {
            out.pattern.append(line.data() + start, i - start);
        }
    }
}

uint32_t TemplateDictionary::intern(const std::string& pattern) {
    const auto it = ids_.find(pattern);
    if (it != ids_.end()) return it->second;
    const uint32_t id = static_cast<uint32_t>(patterns_.size());
    ids_.emplace(pattern, id);
    patterns_.push_back(pattern);
    slots_.emplace_back();
    return id;
}

void TemplateDictionary::observe(uint32_t id, const std::vector<std::string_view>& vars) {
    std::vector<SlotStats>& s = slots_[id];
    s.resize(vars.size());
    for (size_t i = 0; i < vars.size(); ++i) s[i].add(vars[i]);
}

}  // namespace logarc
