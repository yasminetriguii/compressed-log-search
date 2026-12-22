// Deterministic synthetic service log for scaling and stress tests.
#pragma once
#include <cstdint>
#include <ostream>

namespace logarc {

// Simulates interleaved requests crossing a service mesh: each request id
// appears on several lines, services follow a skewed popularity distribution,
// latencies are heavy-tailed, and timestamps increase. Same seed, same bytes.
void writeServiceLog(std::ostream& out, uint64_t lines, uint64_t seed);

// SplitMix64: small, fast, reproducible on every platform.
class Rng {
public:
    explicit Rng(uint64_t seed) : s_(seed) {}
    uint64_t next() {
        uint64_t z = (s_ += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    uint64_t below(uint64_t n) { return next() % n; }

private:
    uint64_t s_;
};

}  // namespace logarc
