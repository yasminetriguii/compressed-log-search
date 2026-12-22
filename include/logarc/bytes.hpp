// Byte-level primitives shared by every on-disk structure.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>

namespace logarc {

enum class ErrorCode { Io, Corrupt, Usage };

// All failures in the library surface as this type so callers can map them to
// exit codes without parsing messages.
class Error : public std::runtime_error {
public:
    Error(ErrorCode code, const std::string& what) : std::runtime_error(what), code_(code) {}
    ErrorCode code() const noexcept { return code_; }

private:
    ErrorCode code_;
};

inline uint64_t zigzag(int64_t v) {
    return (static_cast<uint64_t>(v) << 1) ^ static_cast<uint64_t>(v >> 63);
}
inline int64_t unzigzag(uint64_t v) {
    return static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1);
}

// Append-only little-endian writer over a std::string buffer.
class ByteWriter {
public:
    void u8(uint8_t v) { buf_.push_back(static_cast<char>(v)); }
    void fixed(uint64_t v, unsigned bytes) {
        for (unsigned i = 0; i < bytes; ++i) u8(static_cast<uint8_t>(v >> (8 * i)));
    }
    void varint(uint64_t v) {
        while (v >= 0x80) {
            u8(static_cast<uint8_t>(v) | 0x80);
            v >>= 7;
        }
        u8(static_cast<uint8_t>(v));
    }
    void raw(std::string_view s) { buf_.append(s.data(), s.size()); }
    void string(std::string_view s) {
        varint(s.size());
        raw(s);
    }
    size_t size() const { return buf_.size(); }
    const std::string& data() const { return buf_; }
    std::string take() { return std::move(buf_); }

private:
    std::string buf_;
};

// Bounds-checked reader. Truncated or damaged input throws, never over-reads.
class ByteReader {
public:
    explicit ByteReader(std::string_view s) : p_(s.data()), end_(s.data() + s.size()) {}
    uint8_t u8() {
        need(1);
        return static_cast<uint8_t>(*p_++);
    }
    uint64_t fixed(unsigned bytes) {
        need(bytes);
        uint64_t v = 0;
        for (unsigned i = 0; i < bytes; ++i) v |= uint64_t(static_cast<uint8_t>(p_[i])) << (8 * i);
        p_ += bytes;
        return v;
    }
    uint64_t varint() {
        uint64_t v = 0;
        for (unsigned shift = 0; shift < 64; shift += 7) {
            const uint8_t b = u8();
            v |= uint64_t(b & 0x7F) << shift;
            if (!(b & 0x80)) return v;
        }
        throw Error(ErrorCode::Corrupt, "varint longer than 64 bits");
    }
    // Reads an element count and rejects values the remaining input cannot hold
    // (each element needs at least minBytes), which bounds later allocations.
    size_t count(size_t minBytes = 1) {
        const uint64_t n = varint();
        if (minBytes && n > remaining() / minBytes)
            throw Error(ErrorCode::Corrupt, "element count exceeds input");
        return static_cast<size_t>(n);
    }
    std::string_view raw(size_t n) {
        need(n);
        std::string_view s(p_, n);
        p_ += n;
        return s;
    }
    std::string_view string() { return raw(static_cast<size_t>(varint())); }
    size_t remaining() const { return static_cast<size_t>(end_ - p_); }

private:
    void need(size_t n) const {
        if (n > remaining()) throw Error(ErrorCode::Corrupt, "unexpected end of data");
    }
    const char* p_;
    const char* end_;
};

uint32_t crc32(std::string_view data);
uint64_t hash64(std::string_view data, uint64_t seed = 0);

}  // namespace logarc
