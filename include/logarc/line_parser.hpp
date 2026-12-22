// Splits log lines into a static template and the variable tokens it carries.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace logarc {

// Placeholder for a variable inside a template. Input lines may legally contain
// this byte: tokenizing treats it as variable text, so it never leaks into the
// static part and the mapping stays lossless for arbitrary binary input.
constexpr char kVar = '\x11';

inline bool isDigit(char c) { return c >= '0' && c <= '9'; }

// Token characters. Everything else (spaces, ':', '/', '=', brackets, ...) is a
// delimiter and always belongs to the template.
inline bool isTokenChar(char c) {
    return isDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-' ||
           c == '.' || c == kVar;
}

// Which characters a variable slot has ever held, and its longest value. Lets
// the planner reject text no value of that slot could contain.
struct SlotStats {
    uint64_t low = 0, high = 0;  // ASCII 0-63 and 64-127; tokens are pure ASCII
    uint32_t maxLength = 0;
    void add(std::string_view value) {
        for (char c : value) {
            const unsigned u = static_cast<unsigned char>(c);
            (u < 64 ? low : high) |= uint64_t(1) << (u & 63);
        }
        if (value.size() > maxLength) maxLength = static_cast<uint32_t>(value.size());
    }
    bool admits(char c) const {
        const unsigned u = static_cast<unsigned char>(c);
        return u < 128 && (((u < 64 ? low : high) >> (u & 63)) & 1);
    }
};

struct ParsedLine {
    std::string pattern;                  // static text with kVar per variable
    std::vector<std::string_view> vars;   // views into the parsed line
};

// A token is variable when it contains a digit. This one-pass rule needs no
// training or similarity threshold; docs/ARCHITECTURE.md covers its cost.
void parseLine(std::string_view line, ParsedLine& out);

// Assigns dense ids to distinct templates in first-seen order.
class TemplateDictionary {
public:
    uint32_t intern(const std::string& pattern);
    void observe(uint32_t id, const std::vector<std::string_view>& vars);
    const std::vector<std::string>& patterns() const { return patterns_; }
    const std::vector<std::vector<SlotStats>>& slots() const { return slots_; }

private:
    std::unordered_map<std::string, uint32_t> ids_;
    std::vector<std::string> patterns_;
    std::vector<std::vector<SlotStats>> slots_;
};

}  // namespace logarc
