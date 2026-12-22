#include "logarc/lzh.hpp"

#include <algorithm>
#include <cstdint>
#include <queue>
#include <vector>

#include "logarc/bytes.hpp"

namespace logarc {
namespace {

constexpr unsigned kMinMatch = 4;
constexpr size_t kMaxInput = size_t(1) << 28;
constexpr unsigned kMaxCodeLen = 13;
constexpr unsigned kSlots = 116;                // covers values below 2^29
constexpr unsigned kLitLen = 256 + kSlots;      // literals, then match lengths
constexpr size_t kOpsPerTable = 1 << 15;        // Huffman tables are refreshed at this interval
constexpr unsigned kChainDepth = 24;

unsigned log2floor(uint32_t v) { return 31u - static_cast<unsigned>(__builtin_clz(v)); }

// Values below 16 get their own slot. Larger ones share a slot per quarter
// octave and carry the low bits verbatim, so slot count grows with log(value).
struct Slot {
    unsigned slot, extraBits;
    uint32_t extra;
};
Slot toSlot(uint32_t v) {
    if (v < 16) return {v, 0, 0};
    const unsigned lg = log2floor(v);
    const unsigned bits = lg - 2;
    return {16 + (lg - 4) * 4 + ((v >> bits) & 3), bits, v & ((1u << bits) - 1)};
}
struct SlotBase {
    uint32_t base;
    unsigned extraBits;
};
SlotBase fromSlot(unsigned slot) {
    if (slot < 16) return {slot, 0};
    const unsigned lg = 4 + (slot - 16) / 4;
    return {(4u | ((slot - 16) & 3)) << (lg - 2), lg - 2};
}

class BitWriter {
public:
    explicit BitWriter(ByteWriter& out) : out_(out) {}
    void put(uint32_t v, unsigned n) {
        acc_ |= uint64_t(v) << fill_;
        fill_ += n;
        while (fill_ >= 8) {
            out_.u8(static_cast<uint8_t>(acc_));
            acc_ >>= 8;
            fill_ -= 8;
        }
    }
    void finish() {
        if (fill_) out_.u8(static_cast<uint8_t>(acc_));
        acc_ = 0;
        fill_ = 0;
    }

private:
    ByteWriter& out_;
    uint64_t acc_ = 0;
    unsigned fill_ = 0;
};

class BitReader {
public:
    explicit BitReader(std::string_view s)
        : p_(reinterpret_cast<const uint8_t*>(s.data())), end_(p_ + s.size()) {}
    // Guarantees at least 56 readable bits. Past the end, zero bits are supplied
    // and counted, and finish() rejects any that were actually consumed.
    void refill() {
        while (fill_ <= 56) {
            uint64_t b = 0;
            if (p_ < end_) b = *p_++;
            else ++padding_;
            acc_ |= b << fill_;
            fill_ += 8;
        }
    }
    uint32_t peek(unsigned n) const { return static_cast<uint32_t>(acc_ & ((uint64_t(1) << n) - 1)); }
    void skip(unsigned n) {
        acc_ >>= n;
        fill_ -= n;
    }
    uint32_t take(unsigned n) {
        const uint32_t v = peek(n);
        skip(n);
        return v;
    }
    void checkOverrun() const {
        if (padding_ * 8 > fill_) throw Error(ErrorCode::Corrupt, "compressed stream truncated");
    }

private:
    const uint8_t* p_;
    const uint8_t* end_;
    uint64_t acc_ = 0;
    unsigned fill_ = 0;
    unsigned padding_ = 0;
};

// Huffman code lengths capped at kMaxCodeLen. The optimal tree is built first;
// over-long codes are clamped and the Kraft sum is repaired by lengthening the
// deepest codes that still have room, which costs the fewest expected bits.
std::vector<uint8_t> buildLengths(const std::vector<uint32_t>& freq) {
    const size_t n = freq.size();
    std::vector<uint8_t> len(n, 0);
    struct Node {
        uint64_t w;
        int left, right;
    };
    std::vector<Node> nodes;
    using Item = std::pair<uint64_t, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> heap;
    std::vector<int> leafSym;
    for (size_t s = 0; s < n; ++s) {
        if (!freq[s]) continue;
        heap.emplace(freq[s], static_cast<int>(nodes.size()));
        nodes.push_back({freq[s], -1, -1});
        leafSym.push_back(static_cast<int>(s));
    }
    if (nodes.empty()) return len;
    if (nodes.size() == 1) {
        len[leafSym[0]] = 1;
        return len;
    }
    while (heap.size() > 1) {
        const Item a = heap.top();
        heap.pop();
        const Item b = heap.top();
        heap.pop();
        heap.emplace(a.first + b.first, static_cast<int>(nodes.size()));
        nodes.push_back({a.first + b.first, a.second, b.second});
    }
    // Children always precede parents, so one reverse sweep assigns depths.
    std::vector<unsigned> depth(nodes.size(), 0);
    for (size_t i = nodes.size(); i-- > 0;) {
        if (nodes[i].left < 0) continue;
        depth[nodes[i].left] = depth[i] + 1;
        depth[nodes[i].right] = depth[i] + 1;
    }
    uint32_t kraft = 0;
    for (size_t i = 0; i < leafSym.size(); ++i) {
        const unsigned d = std::min(depth[i], kMaxCodeLen);
        len[leafSym[i]] = static_cast<uint8_t>(d);
        kraft += 1u << (kMaxCodeLen - d);
    }
    while (kraft > (1u << kMaxCodeLen)) {
        int best = -1;
        for (int s : leafSym) {
            if (len[s] >= kMaxCodeLen) continue;
            if (best < 0 || len[s] > len[best] || (len[s] == len[best] && freq[s] < freq[best])) best = s;
        }
        kraft -= 1u << (kMaxCodeLen - len[best] - 1);
        ++len[best];
    }
    return len;
}

std::vector<uint16_t> canonicalCodes(const std::vector<uint8_t>& len) {
    uint32_t countByLen[kMaxCodeLen + 2] = {0};
    for (uint8_t l : len) ++countByLen[l];
    countByLen[0] = 0;
    uint32_t next[kMaxCodeLen + 2] = {0};
    for (unsigned l = 1; l <= kMaxCodeLen; ++l) next[l + 1] = (next[l] + countByLen[l]) << 1;
    std::vector<uint16_t> code(len.size(), 0);
    for (size_t s = 0; s < len.size(); ++s) {
        if (!len[s]) continue;
        uint32_t c = next[len[s]]++, r = 0;
        for (unsigned b = 0; b < len[s]; ++b) r |= ((c >> b) & 1) << (len[s] - 1 - b);
        code[s] = static_cast<uint16_t>(r);  // bit-reversed for LSB-first output
    }
    return code;
}

// Lengths as nibbles: 0..13 literal, 14 = run of zeros, 15 = repeat previous.
void writeLengths(BitWriter& out, const std::vector<uint8_t>& len) {
    for (size_t i = 0; i < len.size();) {
        size_t run = 1;
        while (i + run < len.size() && len[i + run] == len[i]) ++run;
        if (len[i] == 0 && run >= 3) {
            const size_t take = std::min<size_t>(run, 66);
            out.put(14, 4);
            out.put(static_cast<uint32_t>(take - 3), 6);
            i += take;
        } else {
            out.put(len[i], 4);
            ++i;
            --run;
            if (run >= 3 && len[i - 1] != 0) {
                const size_t take = std::min<size_t>(run, 18);
                out.put(15, 4);
                out.put(static_cast<uint32_t>(take - 3), 4);
                i += take;
            }
        }
    }
}

std::vector<uint8_t> readLengths(BitReader& in, size_t n) {
    std::vector<uint8_t> len;
    len.reserve(n + 66);
    while (len.size() < n) {
        in.refill();
        const uint32_t v = in.take(4);
        if (v <= kMaxCodeLen) {
            len.push_back(static_cast<uint8_t>(v));
        } else if (v == 14) {
            len.insert(len.end(), in.take(6) + 3, 0);
        } else {
            if (len.empty()) throw Error(ErrorCode::Corrupt, "bad code length run");
            const uint8_t prev = len.back();
            len.insert(len.end(), in.take(4) + 3, prev);
        }
    }
    if (len.size() != n) throw Error(ErrorCode::Corrupt, "code length table overflow");
    in.checkOverrun();
    return len;
}

// Single-level lookup table: index by the next maxLen bits, read symbol+length.
class Decoder {
public:
    explicit Decoder(const std::vector<uint8_t>& len) {
        uint32_t kraft = 0;
        for (uint8_t l : len) {
            bits_ = std::max<unsigned>(bits_, l);
            if (l) kraft += 1u << (kMaxCodeLen - l);
        }
        if (kraft > (1u << kMaxCodeLen)) throw Error(ErrorCode::Corrupt, "oversubscribed Huffman code");
        table_.assign(size_t(1) << bits_, 0);
        const std::vector<uint16_t> code = canonicalCodes(len);
        for (size_t s = 0; s < len.size(); ++s) {
            if (!len[s]) continue;
            for (size_t i = code[s]; i < table_.size(); i += size_t(1) << len[s])
                table_[i] = static_cast<uint16_t>(s << 4 | len[s]);
        }
    }
    unsigned decode(BitReader& in) const {
        const uint16_t e = table_[in.peek(bits_)];
        if (!(e & 15)) throw Error(ErrorCode::Corrupt, "invalid Huffman code");
        in.skip(e & 15);
        return e >> 4;
    }

private:
    unsigned bits_ = 0;
    std::vector<uint16_t> table_;
};

struct Op {
    uint32_t value;  // literal byte, or match length - kMinMatch
    uint32_t dist;   // 0 = literal, 1 = repeat last distance, d + 1 otherwise
};

uint32_t load32(const char* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

std::vector<Op> findMatches(std::string_view in) {
    const size_t n = in.size();
    const char* d = in.data();
    std::vector<Op> ops;
    ops.reserve(n / 4 + 16);
    unsigned hashBits = 8;
    while (hashBits < 16 && (size_t(1) << hashBits) < n) ++hashBits;
    std::vector<int32_t> head(size_t(1) << hashBits, -1), prev(n, -1);
    const auto slotOf = [&](size_t i) { return (load32(d + i) * 2654435761u) >> (32 - hashBits); };
    const auto insert = [&](size_t i) {
        if (i + kMinMatch > n) return;
        const uint32_t h = slotOf(i);
        prev[i] = head[h];
        head[h] = static_cast<int32_t>(i);
    };
    const auto extend = [&](size_t a, size_t b) {
        size_t l = 0;
        while (b + l < n && d[a + l] == d[b + l]) ++l;
        return l;
    };
    size_t lastDist = 0;
    const auto longest = [&](size_t i, size_t& dist) -> size_t {
        size_t best = 0;
        dist = 0;
        if (i + kMinMatch > n) return 0;
        // Column data repeats at a fixed stride, so the previous distance is
        // tried first and wins ties: it costs one short symbol to encode.
        if (lastDist && lastDist <= i) {
            const size_t l = extend(i - lastDist, i);
            if (l >= kMinMatch) {
                best = l + 1;
                dist = lastDist;
            }
        }
        unsigned depth = kChainDepth;
        for (int32_t c = head[slotOf(i)]; c >= 0 && depth--; c = prev[c]) {
            if (best && (i + best >= n || d[c + best] != d[i + best])) continue;
            const size_t l = extend(static_cast<size_t>(c), i);
            if (l >= kMinMatch && l > best) {
                best = l;
                dist = i - static_cast<size_t>(c);
            }
        }
        return best && dist == lastDist ? extend(i - dist, i) : best;
    };
    for (size_t i = 0; i < n;) {
        size_t dist = 0, len = longest(i, dist);
        insert(i);
        if (len >= kMinMatch && len < 32 && i + 1 < n) {  // one-step lazy evaluation
            size_t dist2 = 0;
            if (longest(i + 1, dist2) > len + 1) len = 0;
        }
        if (len >= kMinMatch) {
            ops.push_back({static_cast<uint32_t>(len - kMinMatch),
                           dist == lastDist ? 1u : static_cast<uint32_t>(dist + 1)});
            lastDist = dist;
            for (size_t k = 1; k < len; ++k) insert(i + k);
            i += len;
        } else {
            ops.push_back({static_cast<uint8_t>(d[i]), 0});
            ++i;
        }
    }
    return ops;
}

}  // namespace

std::string lzhCompress(std::string_view input) {
    if (input.size() >= kMaxInput) throw Error(ErrorCode::Usage, "segment exceeds 256 MiB");
    ByteWriter out;
    out.varint(input.size());
    if (input.size() >= 16) {
        const std::vector<Op> ops = findMatches(input);
        ByteWriter body;
        body.varint(ops.size());
        BitWriter bits(body);
        for (size_t start = 0; start < ops.size(); start += kOpsPerTable) {
            const size_t stop = std::min(ops.size(), start + kOpsPerTable);
            std::vector<uint32_t> litFreq(kLitLen, 0), distFreq(kSlots, 0);
            for (size_t i = start; i < stop; ++i) {
                if (!ops[i].dist) {
                    ++litFreq[ops[i].value];
                } else {
                    ++litFreq[256 + toSlot(ops[i].value).slot];
                    ++distFreq[toSlot(ops[i].dist - 1).slot];
                }
            }
            const auto litLen = buildLengths(litFreq), distLen = buildLengths(distFreq);
            const auto litCode = canonicalCodes(litLen), distCode = canonicalCodes(distLen);
            writeLengths(bits, litLen);
            writeLengths(bits, distLen);
            for (size_t i = start; i < stop; ++i) {
                if (!ops[i].dist) {
                    bits.put(litCode[ops[i].value], litLen[ops[i].value]);
                    continue;
                }
                const Slot l = toSlot(ops[i].value), ds = toSlot(ops[i].dist - 1);
                bits.put(litCode[256 + l.slot], litLen[256 + l.slot]);
                bits.put(l.extra, l.extraBits);
                bits.put(distCode[ds.slot], distLen[ds.slot]);
                bits.put(ds.extra, ds.extraBits);
            }
        }
        bits.finish();
        if (body.size() < input.size()) {
            out.u8(1);
            out.raw(body.data());
            return out.take();
        }
    }
    out.u8(0);
    out.raw(input);
    return out.take();
}

std::string lzhDecompress(std::string_view packed) {
    ByteReader in(packed);
    const uint64_t rawSize = in.varint();
    if (rawSize >= kMaxInput) throw Error(ErrorCode::Corrupt, "implausible segment size");
    const uint8_t mode = in.u8();
    if (mode == 0) {
        if (in.remaining() != rawSize) throw Error(ErrorCode::Corrupt, "stored segment size mismatch");
        return std::string(in.raw(in.remaining()));
    }
    if (mode != 1) throw Error(ErrorCode::Corrupt, "unknown compression mode");
    uint64_t opsLeft = in.varint();
    std::string out(static_cast<size_t>(rawSize), '\0');
    char* dst = &out[0];
    size_t pos = 0, lastDist = 0;
    BitReader bits(in.raw(in.remaining()));
    while (opsLeft) {
        const Decoder lit(readLengths(bits, kLitLen));
        const Decoder dist(readLengths(bits, kSlots));
        const uint64_t batch = std::min<uint64_t>(opsLeft, kOpsPerTable);
        for (uint64_t i = 0; i < batch; ++i) {
            bits.refill();
            const unsigned sym = lit.decode(bits);
            if (sym < 256) {
                if (pos >= rawSize) throw Error(ErrorCode::Corrupt, "segment overflow");
                dst[pos++] = static_cast<char>(sym);
                continue;
            }
            const SlotBase lb = fromSlot(sym - 256);
            const size_t len = lb.base + bits.take(lb.extraBits) + kMinMatch;
            bits.refill();
            const SlotBase db = fromSlot(dist.decode(bits));
            const size_t dv = db.base + bits.take(db.extraBits);
            const size_t d = dv ? dv : lastDist;
            if (!d || d > pos || len > rawSize - pos) throw Error(ErrorCode::Corrupt, "invalid match");
            if (d >= len) std::memcpy(dst + pos, dst + pos - d, len);
            else
                for (size_t k = 0; k < len; ++k) dst[pos + k] = dst[pos + k - d];
            pos += len;
            lastDist = d;
        }
        bits.checkOverrun();
        opsLeft -= batch;
    }
    if (pos != rawSize) throw Error(ErrorCode::Corrupt, "segment size mismatch");
    return out;
}

}  // namespace logarc
