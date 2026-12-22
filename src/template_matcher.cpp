#include "logarc/template_matcher.hpp"

#include <algorithm>

namespace logarc {

TemplateMatch matchTemplate(const std::string& pattern, const std::vector<SlotStats>& slots,
                            std::string_view query, bool wholeWord) {
    const size_t m = query.size();
    // The query cannot contain kVar here if it is to match static text, because
    // static text never contains that byte.
    if (!wholeWord && query.find(kVar) == std::string_view::npos &&
        pattern.find(query.data(), 0, m) != std::string::npos)
        return TemplateMatch::Always;

    std::vector<char> cur(m + 1, 0), next(m + 1, 0);
    cur[0] = 1;  // a match may start at any position
    size_t slot = 0;
    for (char c : pattern) {
        std::fill(next.begin(), next.end(), 0);
        next[0] = 1;
        if (c != kVar) {
            for (size_t j = 0; j < m; ++j)
                if (cur[j] && query[j] == c) next[j + 1] = 1;
        } else {
            // cur[0] is always set, which also covers matches that open part-way
            // through the variable.
            const SlotStats& s = slots[slot++];
            for (size_t j = 0; j < m; ++j) {
                if (!cur[j]) continue;
                const size_t stop = std::min<size_t>(m, j + s.maxLength);
                for (size_t t = j; t < stop && s.admits(query[t]); ++t) next[t + 1] = 1;
            }
        }
        if (next[m]) return TemplateMatch::Maybe;
        cur.swap(next);
    }
    return TemplateMatch::Never;
}

bool lineMatches(std::string_view line, std::string_view query, bool wholeWord) {
    size_t at = line.find(query);
    if (!wholeWord) return at != std::string_view::npos;
    for (; at != std::string_view::npos; at = line.find(query, at + 1)) {
        const size_t end = at + query.size();
        const bool left = at == 0 || !isTokenChar(line[at - 1]) || !isTokenChar(query.front());
        const bool right = end == line.size() || !isTokenChar(line[end]) || !isTokenChar(query.back());
        if (left && right) return true;
    }
    return false;
}

}  // namespace logarc
