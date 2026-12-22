#include "logarc/bytes.hpp"

#include <array>

namespace logarc {

uint32_t crc32(std::string_view data) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char b : data) c = table[(c ^ b) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// Multiply-xorshift over 8-byte lanes with the MurmurHash3 64-bit finalizer.
// Keys are short tokens, so setup cost matters more than bulk throughput.
uint64_t hash64(std::string_view s, uint64_t seed) {
    constexpr uint64_t kMul = 0x9E3779B97F4A7C15ull;
    uint64_t h = seed ^ (s.size() * kMul);
    const char* p = s.data();
    size_t n = s.size();
    while (n) {
        uint64_t lane = 0;
        const size_t take = n < 8 ? n : 8;
        std::memcpy(&lane, p, take);
        h = (h ^ lane) * kMul;
        h ^= h >> 32;
        p += take;
        n -= take;
    }
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33;
    h *= 0xC4CEB9FE1A85EC53ull;
    h ^= h >> 33;
    return h;
}

}  // namespace logarc
