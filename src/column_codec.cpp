#include "logarc/column_codec.hpp"

#include <algorithm>
#include <functional>

#include "logarc/line_parser.hpp"
#include "logarc/lzh.hpp"

namespace logarc {
namespace {

enum Format : uint8_t { kPlain, kConstant, kLocalDict, kNumeric, kComposite, kShared };
enum IntFormat : uint8_t { kVarint, kDelta, kFixed };

constexpr size_t kSample = 1024;
constexpr unsigned kMaxDigits = 18;  // any 18-digit decimal fits in int64_t

using Views = std::vector<std::string_view>;
using Ints = std::vector<int64_t>;

size_t packedSize(const std::string& s) { return lzhCompress(s).size(); }

void appendUnsigned(std::string& out, uint64_t v, unsigned width = 0) {
    char buf[20];
    unsigned n = 0;
    do {
        buf[n++] = static_cast<char>('0' + v % 10);
        v /= 10;
    } while (v);
    for (unsigned i = n; i < width; ++i) out.push_back('0');
    while (n) out.push_back(buf[--n]);
}

// Accepts only spellings that print back identically: no leading zeros, no "-0",
// no overflow.
bool parseCanonical(std::string_view s, int64_t& out) {
    const bool neg = !s.empty() && s[0] == '-';
    if (neg) s.remove_prefix(1);
    if (s.empty() || s.size() > 19 || (s[0] == '0' && (s.size() > 1 || neg))) return false;
    uint64_t v = 0;
    for (char c : s) {
        if (!isDigit(c)) return false;
        v = v * 10 + static_cast<uint64_t>(c - '0');
    }
    if (v > uint64_t(INT64_MAX)) return false;
    out = neg ? -static_cast<int64_t>(v) : static_cast<int64_t>(v);
    return true;
}

// Everything before the first digit, minus a trailing '-': the sign belongs to
// the number.
std::string_view numericPrefix(std::string_view s) {
    size_t i = 0;
    while (i < s.size() && !isDigit(s[i])) ++i;
    if (i && i < s.size() && s[i - 1] == '-') --i;
    return s.substr(0, i);
}

// prefix + canonical signed integer, e.g. blk_-1608999687919862906
bool encodeNumeric(const Views& v, ByteWriter& out) {
    const std::string_view prefix = numericPrefix(v[0]);
    Ints ints;
    ints.reserve(v.size());
    for (std::string_view s : v) {
        int64_t x;
        if (s.size() <= prefix.size() || s.substr(0, prefix.size()) != prefix ||
            !parseCanonical(s.substr(prefix.size()), x))
            return false;
        ints.push_back(x);
    }
    out.string(prefix);
    encodeInts(ints, out);
    return true;
}

// Values sharing one shape are split into a column per digit run:
// 10.250.19.102 -> {10, 250, 19, 102}, R02-M1-N0 -> {02, 1, 0}.
bool encodeComposite(const Views& v, ByteWriter& out) {
    std::string shape;
    std::vector<Ints> runs;
    std::vector<unsigned> width;  // 0 once widths differ (then no leading zeros allowed)
    std::vector<bool> leadingZero;
    for (char c : v[0]) {
        if (c == kVar) return false;
        if (!isDigit(c)) shape.push_back(c);
        else if (shape.empty() || shape.back() != kVar) shape.push_back(kVar);
    }
    const size_t k = static_cast<size_t>(std::count(shape.begin(), shape.end(), kVar));
    if (k == 0 || k > 16) return false;
    runs.resize(k);
    width.assign(k, 0);
    leadingZero.assign(k, false);
    for (size_t row = 0; row < v.size(); ++row) {
        const std::string_view s = v[row];
        size_t pos = 0, run = 0;
        for (char c : shape) {
            if (c != kVar) {
                if (pos >= s.size() || s[pos++] != c) return false;
                continue;
            }
            const size_t start = pos;
            uint64_t x = 0;
            while (pos < s.size() && isDigit(s[pos])) {
                if (pos - start >= kMaxDigits) return false;
                x = x * 10 + static_cast<uint64_t>(s[pos++] - '0');
            }
            const unsigned len = static_cast<unsigned>(pos - start);
            if (!len) return false;
            if (len > 1 && s[start] == '0') leadingZero[run] = true;
            if (row == 0) width[run] = len;
            else if (width[run] != len) width[run] = 0;
            runs[run++].push_back(static_cast<int64_t>(x));
        }
        if (pos != s.size()) return false;
    }
    for (size_t r = 0; r < k; ++r)
        if (leadingZero[r] && !width[r]) return false;
    out.string(shape);
    for (size_t r = 0; r < k; ++r) {
        out.u8(static_cast<uint8_t>(leadingZero[r] ? width[r] : 0));
        encodeInts(runs[r], out);
    }
    return true;
}

bool encodeLocalDict(const Views& v, ByteWriter& out) {
    std::unordered_map<std::string_view, uint32_t> ids;
    Views order;
    Ints refs;
    refs.reserve(v.size());
    for (std::string_view s : v) {
        const auto r = ids.emplace(s, static_cast<uint32_t>(order.size()));
        if (r.second) order.push_back(s);
        refs.push_back(r.first->second);
    }
    if (order.size() * 2 > v.size()) return false;
    out.varint(order.size());
    // The dictionary is a column too, so it reuses the typed encodings.
    ColumnOptions opt;
    opt.shared = false;
    encodeColumn(order, nullptr, opt, out);
    encodeInts(refs, out);
    return true;
}

void encodePlain(const Views& v, ByteWriter& out) {
    for (std::string_view s : v) out.varint(s.size());
    for (std::string_view s : v) out.raw(s);
}

}  // namespace

void encodeInts(const Ints& v, ByteWriter& out) {
    const auto write = [](const Ints& x, size_t n, IntFormat f, ByteWriter& w) {
        w.u8(f);
        if (f == kVarint) {
            for (size_t i = 0; i < n; ++i) w.varint(zigzag(x[i]));
        } else if (f == kDelta) {
            // Unsigned subtraction: wraps instead of overflowing.
            uint64_t prev = 0;
            for (size_t i = 0; i < n; ++i) {
                w.varint(zigzag(static_cast<int64_t>(static_cast<uint64_t>(x[i]) - prev)));
                prev = static_cast<uint64_t>(x[i]);
            }
        } else {
            uint64_t all = 0;
            for (int64_t e : x) all |= zigzag(e);
            unsigned bytes = 1;
            while (bytes < 8 && (all >> (8 * bytes))) ++bytes;
            w.u8(static_cast<uint8_t>(bytes));
            for (size_t i = 0; i < n; ++i) w.fixed(zigzag(x[i]), bytes);
        }
    };
    IntFormat best = kVarint;
    if (v.size() > 4) {
        size_t bestSize = SIZE_MAX;
        for (IntFormat f : {kVarint, kDelta, kFixed}) {
            ByteWriter w;
            write(v, std::min(v.size(), kSample), f, w);
            const size_t size = packedSize(w.data());
            if (size < bestSize) {
                bestSize = size;
                best = f;
            }
        }
    }
    write(v, v.size(), best, out);
}

Ints decodeInts(ByteReader& in, size_t count) {
    const uint8_t f = in.u8();
    if (count > in.remaining()) throw Error(ErrorCode::Corrupt, "integer column truncated");
    Ints v(count);
    if (f == kVarint) {
        for (auto& x : v) x = unzigzag(in.varint());
    } else if (f == kDelta) {
        uint64_t prev = 0;
        for (auto& x : v) {
            prev += static_cast<uint64_t>(unzigzag(in.varint()));
            x = static_cast<int64_t>(prev);
        }
    } else if (f == kFixed) {
        const unsigned bytes = in.u8();
        if (bytes < 1 || bytes > 8) throw Error(ErrorCode::Corrupt, "bad integer width");
        for (auto& x : v) x = unzigzag(in.fixed(bytes));
    } else {
        throw Error(ErrorCode::Corrupt, "unknown integer format");
    }
    return v;
}

std::string_view SharedDictionary::groupKey(std::string_view s) {
    // Cut at the first separator so that req-ab3f and req-7c01 share a group.
    // A bare run of hex letters is part of the id, not a name for it.
    bool hexOnly = true;
    size_t i = 0;
    for (; i < s.size() && !isDigit(s[i]); ++i) {
        if (s[i] == '-' || s[i] == '_' || s[i] == '.') return s.substr(0, i);
        hexOnly &= (s[i] >= 'a' && s[i] <= 'f') || (s[i] >= 'A' && s[i] <= 'F');
    }
    return hexOnly ? std::string_view() : s.substr(0, i);
}

void SharedDictionary::observe(std::string_view value) {
    if (value.size() < 8) return;  // short values cost no more than a reference
    const std::string_view key = groupKey(value);
    const auto r = byKey_.emplace(key, static_cast<int>(groups_.size()));
    if (r.second) {
        groups_.emplace_back();
        groups_.back().key = std::string(key);
    }
    Group& g = groups_[r.first->second];
    ++g.occurrences;
    g.ids.emplace(value, 0);
}

void SharedDictionary::finalizeGroups() {
    for (Group& g : groups_) {
        g.meanRepeat = double(g.occurrences) / double(g.ids.size());
        g.eligible = g.meanRepeat >= 1.5;
        g.ids.clear();
    }
}

int SharedDictionary::groupOf(const Views& column) const {
    const std::string_view key = groupKey(column[0]);
    const auto it = byKey_.find(key);
    if (it == byKey_.end() || !groups_[it->second].eligible) return -1;
    for (std::string_view s : column)
        if (s.size() < 8 || groupKey(s) != key) return -1;
    return it->second;
}

uint32_t SharedDictionary::intern(int group, std::string_view value) {
    Group& g = groups_[group];
    const auto r = g.ids.emplace(value, static_cast<uint32_t>(g.order.size()));
    if (r.second) g.order.push_back(value);
    return r.first->second;
}

void SharedDictionary::encode(ByteWriter& out, const ColumnOptions& opt) const {
    ColumnOptions inner = opt;
    inner.shared = false;
    out.varint(groups_.size());
    for (const Group& g : groups_) {
        out.varint(g.order.size());
        if (!g.order.empty()) encodeColumn(g.order, nullptr, inner, out);
    }
}

SharedDictionary SharedDictionary::decode(ByteReader& in) {
    SharedDictionary d;
    d.groups_.resize(in.count());
    for (Group& g : d.groups_) {
        const size_t n = static_cast<size_t>(in.varint());
        if (n) decodeColumn(in, n, nullptr, g.decoded);
    }
    return d;
}

const StringColumn& SharedDictionary::values(size_t group) const {
    if (group >= groups_.size()) throw Error(ErrorCode::Corrupt, "bad shared dictionary group");
    return groups_[group].decoded;
}

void encodeColumn(const Views& values, SharedDictionary* shared, const ColumnOptions& opt,
                  ByteWriter& out) {
    if (values.empty()) throw Error(ErrorCode::Usage, "cannot encode an empty column");
    if (std::all_of(values.begin(), values.end(), [&](std::string_view s) { return s == values[0]; })) {
        out.u8(kConstant);
        out.string(values[0]);
        return;
    }
    const auto write = [](Format f, const Views& v, ByteWriter& w) {
        switch (f) {
            case kPlain: encodePlain(v, w); return true;
            case kLocalDict: return encodeLocalDict(v, w);
            case kNumeric: return encodeNumeric(v, w);
            case kComposite: return encodeComposite(v, w);
            default: return false;
        }
    };
    std::vector<Format> order{kPlain, kLocalDict};
    if (opt.typed) order = {kPlain, kLocalDict, kNumeric, kComposite};
    const Views sample(values.begin(), values.begin() + std::min(values.size(), kSample));
    std::vector<std::pair<size_t, Format>> ranked;
    for (Format f : order) {
        ByteWriter w;
        if (write(f, sample, w)) ranked.emplace_back(packedSize(w.data()), f);
    }
    std::sort(ranked.begin(), ranked.end());

    if (opt.shared && shared) {
        const int group = shared->groupOf(values);
        if (group >= 0) {
            // A reference costs its id plus this column's share of the entry.
            const double entryShare = double(ranked[0].first) / shared->meanRepeat(group);
            const double refCost = double(sample.size()) * 1.6;
            if (entryShare + refCost < double(ranked[0].first)) {
                Ints refs;
                refs.reserve(values.size());
                for (std::string_view s : values) refs.push_back(shared->intern(group, s));
                out.u8(kShared);
                out.varint(static_cast<uint64_t>(group));
                encodeInts(refs, out);
                return;
            }
        }
    }
    // A format can fit the sample yet fail on a later value; fall back in order.
    for (const auto& candidate : ranked) {
        ByteWriter w;
        if (!write(candidate.second, values, w)) continue;
        out.u8(candidate.second);
        out.raw(w.data());
        return;
    }
}

void decodeColumn(ByteReader& in, size_t count, const SharedDictionary* shared, StringColumn& out) {
    // Decoded columns use 32-bit offsets and rows per block are capped, so any
    // larger count can only come from damaged input.
    if (count > (size_t(1) << 26)) throw Error(ErrorCode::Corrupt, "implausible column length");
    out.arena.clear();
    out.ends.clear();
    switch (in.u8()) {
        case kPlain: {
            if (count > in.remaining()) throw Error(ErrorCode::Corrupt, "column truncated");
            uint64_t total = 0;
            for (size_t i = 0; i < count; ++i) {
                const uint64_t len = in.varint();
                if (len > in.remaining()) throw Error(ErrorCode::Corrupt, "column truncated");
                total += len;
                if (total > in.remaining()) throw Error(ErrorCode::Corrupt, "column truncated");
                out.ends.push_back(static_cast<uint32_t>(total));
            }
            out.arena = std::string(in.raw(static_cast<size_t>(total)));
            break;
        }
        case kConstant: {
            const std::string_view s = in.string();
            if (s.size() * count > (size_t(1) << 31)) throw Error(ErrorCode::Corrupt, "column too large");
            for (size_t i = 0; i < count; ++i) out.append(s);
            break;
        }
        case kLocalDict: {
            const size_t n = in.count();
            StringColumn dict;
            decodeColumn(in, n, nullptr, dict);
            for (int64_t r : decodeInts(in, count)) {
                if (r < 0 || static_cast<size_t>(r) >= n) throw Error(ErrorCode::Corrupt, "bad reference");
                out.append(dict[static_cast<size_t>(r)]);
            }
            break;
        }
        case kNumeric: {
            const std::string_view prefix = in.string();
            for (int64_t v : decodeInts(in, count)) {
                out.arena.append(prefix.data(), prefix.size());
                if (v < 0) out.arena.push_back('-');
                appendUnsigned(out.arena, v < 0 ? 0 - static_cast<uint64_t>(v) : static_cast<uint64_t>(v));
                out.endValue();
            }
            break;
        }
        case kComposite: {
            const std::string shape(in.string());
            std::vector<unsigned> width;
            std::vector<Ints> runs;
            for (char c : shape) {
                if (c != kVar) continue;
                width.push_back(in.u8());
                if (width.back() > kMaxDigits) throw Error(ErrorCode::Corrupt, "bad digit width");
                runs.push_back(decodeInts(in, count));
            }
            for (size_t i = 0; i < count; ++i) {
                size_t r = 0;
                for (char c : shape) {
                    if (c != kVar) {
                        out.arena.push_back(c);
                        continue;
                    }
                    appendUnsigned(out.arena, static_cast<uint64_t>(runs[r][i]), width[r]);
                    ++r;
                }
                out.endValue();
            }
            break;
        }
        case kShared: {
            if (!shared) throw Error(ErrorCode::Corrupt, "missing shared dictionary");
            const StringColumn& dict = shared->values(static_cast<size_t>(in.varint()));
            for (int64_t r : decodeInts(in, count)) {
                if (r < 0 || static_cast<size_t>(r) >= dict.size())
                    throw Error(ErrorCode::Corrupt, "bad shared reference");
                out.append(dict[static_cast<size_t>(r)]);
            }
            break;
        }
        default: throw Error(ErrorCode::Corrupt, "unknown column format");
    }
}

}  // namespace logarc
