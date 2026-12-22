#include "logarc/block_index.hpp"

#include <algorithm>

#include "logarc/line_parser.hpp"

namespace logarc {
namespace {

constexpr unsigned kBloomBitsPerKey = 10;
constexpr unsigned kBloomProbes = 7;

uint64_t loadLe64(const char* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= uint64_t(static_cast<uint8_t>(p[i])) << (8 * i);
    return v;
}

uint64_t remix(uint64_t h, uint64_t seed) {
    h += seed;
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33;
    h *= 0xC4CEB9FE1A85EC53ull;
    return h ^ (h >> 33);
}

// Maps a 32-bit value to [0, n) without division.
uint32_t reduce(uint32_t x, uint32_t n) { return static_cast<uint32_t>((uint64_t(x) * n) >> 32); }
uint32_t rotl32(uint64_t h, unsigned r) { return static_cast<uint32_t>((h << r) | (h >> (64 - r))); }

struct XorSlots {
    uint32_t s[3];
    uint8_t fingerprint;
};
XorSlots xorSlots(uint64_t key, uint64_t seed, uint32_t segment) {
    const uint64_t h = remix(key, seed);
    return {{reduce(static_cast<uint32_t>(h), segment), segment + reduce(rotl32(h, 21), segment),
             2 * segment + reduce(rotl32(h, 42), segment)},
            static_cast<uint8_t>(h ^ (h >> 32))};
}

}  // namespace

const char* indexName(IndexKind kind) {
    switch (kind) {
        case IndexKind::None: return "none";
        case IndexKind::TokenBloom: return "token-bloom";
        case IndexKind::TokenXor: return "token-xor";
        case IndexKind::TokenInverted: return "token-inverted";
        case IndexKind::GramXor: return "gram-xor";
    }
    return "?";
}

IndexKind indexFromName(const std::string& name) {
    for (int k = 0; k <= 4; ++k)
        if (name == indexName(static_cast<IndexKind>(k))) return static_cast<IndexKind>(k);
    throw Error(ErrorCode::Usage, "unknown index '" + name + "'");
}

std::string BloomFilter::build(const std::vector<uint64_t>& keys) {
    const size_t bytes = std::max<size_t>(8, (keys.size() * kBloomBitsPerKey + 7) / 8);
    std::string bits(bytes, '\0');
    for (uint64_t key : keys) {
        // Double hashing: probe i is h1 + i * h2.
        const uint32_t h1 = static_cast<uint32_t>(key), h2 = static_cast<uint32_t>(key >> 32) | 1;
        for (unsigned i = 0; i < kBloomProbes; ++i) {
            const uint32_t b = reduce(h1 + i * h2, static_cast<uint32_t>(bytes * 8));
            bits[b >> 3] = static_cast<char>(bits[b >> 3] | (1 << (b & 7)));
        }
    }
    return bits;
}

bool BloomFilter::mayContain(std::string_view bits, uint64_t key) {
    if (bits.empty()) return true;
    const uint32_t h1 = static_cast<uint32_t>(key), h2 = static_cast<uint32_t>(key >> 32) | 1;
    for (unsigned i = 0; i < kBloomProbes; ++i) {
        const uint32_t b = reduce(h1 + i * h2, static_cast<uint32_t>(bits.size() * 8));
        if (!(static_cast<uint8_t>(bits[b >> 3]) & (1 << (b & 7)))) return false;
    }
    return true;
}

// Construction peels a random 3-partite hypergraph: a slot touched by exactly
// one remaining key fixes that key, whose removal may expose further slots.
// Assigning fingerprints in reverse peel order satisfies every key at once.
std::string XorFilter::build(std::vector<uint64_t> keys) {
    const uint32_t segment = static_cast<uint32_t>((keys.size() * 123 / 100 + 32) / 3 + 1);
    const uint32_t slots = segment * 3;
    struct Cell {
        uint64_t xorOfKeys;
        uint32_t count;
    };
    std::vector<Cell> cells(slots);
    std::vector<uint32_t> queue;
    std::vector<std::pair<uint64_t, uint32_t>> peeled;
    uint64_t seed = 0;
    for (int attempt = 0;; ++attempt) {
        if (attempt == 100) throw Error(ErrorCode::Usage, "xor filter keys are not distinct");
        seed = remix(0x5EED + attempt, 0x9E3779B97F4A7C15ull);
        std::fill(cells.begin(), cells.end(), Cell{0, 0});
        for (uint64_t k : keys)
            for (uint32_t s : xorSlots(k, seed, segment).s) {
                cells[s].xorOfKeys ^= k;
                ++cells[s].count;
            }
        queue.clear();
        peeled.clear();
        for (uint32_t i = 0; i < slots; ++i)
            if (cells[i].count == 1) queue.push_back(i);
        while (!queue.empty()) {
            const uint32_t i = queue.back();
            queue.pop_back();
            if (cells[i].count != 1) continue;
            const uint64_t k = cells[i].xorOfKeys;
            peeled.emplace_back(k, i);
            for (uint32_t s : xorSlots(k, seed, segment).s) {
                cells[s].xorOfKeys ^= k;
                if (--cells[s].count == 1) queue.push_back(s);
            }
        }
        if (peeled.size() == keys.size()) break;
    }
    std::string table(slots, '\0');
    for (size_t i = peeled.size(); i-- > 0;) {
        const XorSlots x = xorSlots(peeled[i].first, seed, segment);
        table[peeled[i].second] = static_cast<char>(x.fingerprint ^ table[x.s[0]] ^ table[x.s[1]] ^ table[x.s[2]]);
    }
    ByteWriter out;
    out.fixed(seed, 8);
    out.raw(table);
    return out.take();
}

bool XorFilter::mayContain(std::string_view image, uint64_t key) {
    if (image.size() < 11 || (image.size() - 8) % 3) return true;  // unusable: never prune on it
    const uint32_t segment = static_cast<uint32_t>((image.size() - 8) / 3);
    const XorSlots x = xorSlots(key, loadLe64(image.data()), segment);
    const char* t = image.data() + 8;
    return static_cast<uint8_t>(t[x.s[0]] ^ t[x.s[1]] ^ t[x.s[2]]) == x.fingerprint;
}

IndexProbe planProbe(std::string_view query, bool wholeWord) {
    IndexProbe probe;
    for (size_t i = 0; i < query.size();) {
        if (!isTokenChar(query[i])) {
            ++i;
            continue;
        }
        const size_t start = i;
        bool variable = false;
        for (; i < query.size() && isTokenChar(query[i]); ++i)
            variable |= isDigit(query[i]) || query[i] == kVar;
        if (!variable) continue;
        const std::string_view piece = query.substr(start, i - start);
        if (wholeWord || (start > 0 && i < query.size())) probe.tokens.push_back(hash64(piece));
        for (size_t g = 0; g + kGram <= piece.size(); ++g) probe.grams.push_back(hash64(piece.substr(g, kGram)));
    }
    return probe;
}

void BlockIndexBuilder::add(std::string_view token) {
    if (kind_ == IndexKind::None) return;
    if (kind_ != IndexKind::GramXor) {
        keys_.push_back(hash64(token));
        return;
    }
    for (size_t g = 0; g + kGram <= token.size(); ++g) keys_.push_back(hash64(token.substr(g, kGram)));
}

std::vector<uint64_t>& BlockIndexBuilder::distinct() {
    std::sort(keys_.begin(), keys_.end());
    keys_.erase(std::unique(keys_.begin(), keys_.end()), keys_.end());
    return keys_;
}

std::string BlockIndexBuilder::finishFilter() {
    std::string image;
    if (kind_ == IndexKind::TokenBloom) image = BloomFilter::build(distinct());
    if (kind_ == IndexKind::TokenXor || kind_ == IndexKind::GramXor) image = XorFilter::build(distinct());
    if (kind_ != IndexKind::TokenInverted) keys_.clear();
    return image;
}

void BlockIndexBuilder::finishPostings(uint32_t block) {
    if (kind_ != IndexKind::TokenInverted) return;
    // 48-bit hashes: delta coding shortens keys, and any collision only adds a
    // block that is then scanned and rejected.
    for (uint64_t k : distinct()) postings_.emplace_back(k >> 16, block);
    keys_.clear();
}

std::string BlockIndexBuilder::encodePostings() {
    if (kind_ != IndexKind::TokenInverted) return {};
    std::sort(postings_.begin(), postings_.end());
    postings_.erase(std::unique(postings_.begin(), postings_.end()), postings_.end());
    ByteWriter body;
    uint64_t terms = 0, prevKey = 0;
    for (size_t i = 0; i < postings_.size();) {
        size_t j = i;
        while (j < postings_.size() && postings_[j].first == postings_[i].first) ++j;
        body.varint(postings_[i].first - prevKey);
        prevKey = postings_[i].first;
        body.varint(j - i);
        uint32_t prevBlock = 0;
        for (; i < j; ++i) {
            body.varint(postings_[i].second - prevBlock);
            prevBlock = postings_[i].second;
        }
        ++terms;
    }
    ByteWriter out;
    out.varint(terms);
    out.raw(body.data());
    return out.take();
}

InvertedIndex InvertedIndex::decode(std::string_view image, uint32_t blockCount) {
    InvertedIndex ix;
    ByteReader in(image);
    const size_t terms = in.count(3);
    uint64_t key = 0;
    ix.starts_.push_back(0);
    for (size_t t = 0; t < terms; ++t) {
        key += in.varint();
        const size_t n = in.count();
        uint64_t block = 0;
        for (size_t i = 0; i < n; ++i) {
            block += in.varint();
            if (block >= blockCount) throw Error(ErrorCode::Corrupt, "posting out of range");
            ix.blocks_.push_back(static_cast<uint32_t>(block));
        }
        ix.keys_.push_back(key);
        ix.starts_.push_back(static_cast<uint32_t>(ix.blocks_.size()));
    }
    return ix;
}

std::vector<uint32_t> InvertedIndex::blocksWith(uint64_t key) const {
    const auto it = std::lower_bound(keys_.begin(), keys_.end(), key >> 16);
    if (it == keys_.end() || *it != key >> 16) return {};
    const size_t t = static_cast<size_t>(it - keys_.begin());
    return {blocks_.begin() + starts_[t], blocks_.begin() + starts_[t + 1]};
}

}  // namespace logarc
