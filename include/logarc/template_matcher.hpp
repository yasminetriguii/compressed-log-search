// Decides from the template alone whether a substring query can match.
#pragma once
#include <string>
#include <string_view>
#include <vector>

#include "logarc/line_parser.hpp"

namespace logarc {

enum class TemplateMatch {
    Never,   // no assignment of variables can produce the query
    Always,  // the query lies inside static text: every line matches
    Maybe    // depends on variable values; lines must be reconstructed
};

// Simulates an NFA whose states are "k query characters matched so far". A
// variable consumes one or more characters its slot is known to have held, up
// to its longest recorded value. O(|pattern| * |query|) for
// static text and O(|query|^2) per variable.
TemplateMatch matchTemplate(const std::string& pattern, const std::vector<SlotStats>& slots,
                            std::string_view query, bool wholeWord);

// Substring test used on reconstructed lines. wholeWord requires that neither
// end of the match cuts a token.
bool lineMatches(std::string_view line, std::string_view query, bool wholeWord);

}  // namespace logarc
