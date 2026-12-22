// LZ77 match finding followed by canonical Huffman coding.
#pragma once
#include <string>
#include <string_view>

namespace logarc {

// Output is self-describing: raw size, mode byte, payload. Inputs that do not
// shrink are stored verbatim, so expansion is bounded by a few bytes.
std::string lzhCompress(std::string_view input);
std::string lzhDecompress(std::string_view packed);

}  // namespace logarc
