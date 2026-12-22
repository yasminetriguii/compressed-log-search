// Constants shared by the archive writer and reader. Layout:
//   header   magic(4) version(1) index kind(1)
//   blocks   rows | column segments | shared dictionary | filter
//   postings (inverted index only)
//   footer   compressed directory and template dictionary
//   trailer  footer offset(8) size(4) crc(4) magic(4)
#pragma once
#include <cstddef>
#include <cstdint>

namespace logarc {
constexpr uint32_t kHeaderMagic = 0x4352414C;   // "LARC"
constexpr uint32_t kTrailerMagic = 0x4C415243;  // "CRAL"
constexpr uint8_t kFormatVersion = 1;
constexpr size_t kHeaderSize = 6;
constexpr size_t kTrailerSize = 20;
}  // namespace logarc
