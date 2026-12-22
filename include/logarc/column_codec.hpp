// Type-aware encoding of variable columns.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "logarc/bytes.hpp"

namespace logarc {

// Decoded column: values stored back to back, addressed by offset.
struct StringColumn {
    std::string arena;
    std::vector<uint32_t> ends;
    size_t size() const { return ends.size(); }
    std::string_view operator[](size_t i) const {
        const uint32_t b = i ? ends[i - 1] : 0;
        return std::string_view(arena).substr(b, ends[i] - b);
    }
    void append(std::string_view s) {
        arena.append(s.data(), s.size());
        endValue();
    }
    void endValue() { ends.push_back(static_cast<uint32_t>(arena.size())); }
};

struct ColumnOptions {
    bool typed = true;   // numeric and structural encodings
    bool shared = true;  // per-block dictionary for values repeated across columns
};

// Values that recur across the columns of a block (request ids, block ids).
// They are grouped by leading name (blk_..., req-...) so each group tends to be
// uniform and can itself be stored with a typed encoding.
class SharedDictionary {
public:
    static std::string_view groupKey(std::string_view value);

    void observe(std::string_view value);       // pass 1: count occurrences
    void finalizeGroups();                      // keep only groups worth sharing
    int groupOf(const std::vector<std::string_view>& column) const;  // -1 when not eligible
    double meanRepeat(int group) const { return groups_[group].meanRepeat; }
    uint32_t intern(int group, std::string_view value);  // pass 2: assign ids
    void encode(ByteWriter& out, const ColumnOptions& opt) const;

    static SharedDictionary decode(ByteReader& in);
    const StringColumn& values(size_t group) const;

private:
    struct Group {
        std::string key;
        uint64_t occurrences = 0;
        double meanRepeat = 0;
        bool eligible = false;
        std::unordered_map<std::string_view, uint32_t> ids;
        std::vector<std::string_view> order;
        StringColumn decoded;
    };
    std::vector<Group> groups_;
    std::unordered_map<std::string_view, int> byKey_;
};

// Tries every applicable encoding on a sample and keeps the one whose output
// compresses smallest. Views in `values` must outlive `shared`.
void encodeColumn(const std::vector<std::string_view>& values, SharedDictionary* shared,
                  const ColumnOptions& opt, ByteWriter& out);
void decodeColumn(ByteReader& in, size_t count, const SharedDictionary* shared, StringColumn& out);

// Integer vectors: plain varint, delta varint or fixed width, whichever wins.
void encodeInts(const std::vector<int64_t>& v, ByteWriter& out);
std::vector<int64_t> decodeInts(ByteReader& in, size_t count);

}  // namespace logarc
