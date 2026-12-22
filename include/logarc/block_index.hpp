// Block-skipping indexes: which blocks can contain a given variable token?
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "logarc/bytes.hpp"

namespace logarc {

enum class IndexKind : uint8_t {
    None = 0,
    TokenBloom = 1,     // Bloom filter over whole tokens, 10 bits per key
    TokenXor = 2,       // 8-bit xor filter over whole tokens
    TokenInverted = 3,  // sorted token hashes with delta-coded block postings
    GramXor = 4         // 8-bit xor filter over 6-character windows of tokens
};
const char* indexName(IndexKind kind);
IndexKind indexFromName(const std::string& name);
constexpr size_t kGram = 6;

// Bloom filter with k = 7 probes derived from one 64-bit hash.
class BloomFilter {
public:
    static std::string build(const std::vector<uint64_t>& keys);
    static bool mayContain(std::string_view image, uint64_t key);
};

// Xor filter (Graf & Lemire, 2020). Immutable, one byte per slot, 1.23 slots per
// key, three probes, false positive rate 2^-8.
class XorFilter {
public:
    static std::string build(std::vector<uint64_t> keys);  // keys must be distinct
    static bool mayContain(std::string_view image, uint64_t key);
};

// What a query lets the index check. Every listed key must be present in a
// block, otherwise no line in it can match.
struct IndexProbe {
    std::vector<uint64_t> tokens;
    std::vector<uint64_t> grams;
};
// A digit in a query fragment proves the enclosing token was stored as a
// variable. Whole-token keys are only usable when both token edges are known:
// delimited inside the query, or at its ends when wholeWord is set.
IndexProbe planProbe(std::string_view query, bool wholeWord);

// Collects keys for one block and serializes them.
class BlockIndexBuilder {
public:
    explicit BlockIndexBuilder(IndexKind kind) : kind_(kind) {}
    void add(std::string_view token);
    std::string finishFilter();                 // Bloom, Xor and Gram kinds
    void finishPostings(uint32_t block);        // Inverted kind
    std::string encodePostings();

private:
    std::vector<uint64_t>& distinct();
    IndexKind kind_;
    std::vector<uint64_t> keys_;
    std::vector<std::pair<uint64_t, uint32_t>> postings_;
};

class InvertedIndex {
public:
    static InvertedIndex decode(std::string_view image, uint32_t blockCount);
    std::vector<uint32_t> blocksWith(uint64_t key) const;  // ascending

private:
    std::vector<uint64_t> keys_;
    std::vector<uint32_t> starts_;
    std::vector<uint32_t> blocks_;
};

}  // namespace logarc
