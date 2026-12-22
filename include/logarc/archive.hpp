// Archive container: writing, exact substring search, extraction, verification.
#pragma once
#include <cstdint>
#include <fstream>
#include <functional>
#include <iosfwd>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "logarc/block_index.hpp"
#include "logarc/column_codec.hpp"
#include "logarc/line_parser.hpp"

namespace logarc {

struct WriterOptions {
    uint32_t linesPerBlock = 16384;
    IndexKind index = IndexKind::TokenXor;
    ColumnOptions columns;
};

struct SegmentRef {
    uint64_t offset = 0;
    uint32_t size = 0;
    uint32_t crc = 0;
};

// Rows of one template inside a block, and where their columns live.
struct TemplateRun {
    uint32_t templateId = 0;
    uint32_t count = 0;
    uint32_t segment = 0;  // index into BlockInfo::columns
    uint32_t offset = 0;   // position inside the decompressed segment
};

struct BlockInfo {
    uint64_t firstLine = 0;
    uint32_t lineCount = 0;
    SegmentRef rows;    // template of each row
    SegmentRef shared;  // values referenced from several columns
    SegmentRef filter;  // stored uncompressed: filters are incompressible
    std::vector<SegmentRef> columns;
    std::vector<TemplateRun> runs;
};

struct SizeBreakdown {
    uint64_t rows = 0, shared = 0, columns = 0, index = 0, footer = 0;
};

class ArchiveWriter {
public:
    ArchiveWriter(const std::string& path, const WriterOptions& options);
    void append(std::string_view line);  // line without its terminator
    void finish(bool endsWithNewline);   // writes the footer; required

    // Splits a stream into lines and appends them all. Returns true when the
    // last line was newline-terminated.
    bool appendStream(std::istream& in);

private:
    void flushBlock();
    SegmentRef writeSegment(std::string_view bytes);

    std::string path_;
    std::ofstream out_;
    WriterOptions options_;
    TemplateDictionary templates_;
    BlockIndexBuilder index_;
    std::vector<BlockInfo> blocks_;
    std::string pending_;
    std::vector<uint32_t> pendingEnds_;
    uint64_t offset_ = 0, lineCount_ = 0, rawBytes_ = 0;
};

struct SearchOptions {
    bool wholeWord = false;
    bool countOnly = false;
};

struct SearchStats {
    uint64_t matches = 0;
    uint64_t templatesPossible = 0;
    uint64_t blocksTotal = 0, blocksNoTemplate = 0, blocksPrunedByIndex = 0, blocksScanned = 0;
    uint64_t linesReconstructed = 0;
    // From the archive file. Excludes the footer, and index data that an earlier
    // query on the same reader already loaded.
    uint64_t bytesRead = 0;
};

class ArchiveReader {
public:
    using LineSink = std::function<void(uint64_t lineNumber, std::string_view line)>;

    explicit ArchiveReader(const std::string& path);

    // Exact substring search: returns the same lines a scan of the original
    // text would. Lines are delivered in order, numbered from 1.
    SearchStats search(std::string_view query, const SearchOptions& options, const LineSink& sink);
    void extract(std::ostream& out);
    void verify();  // checks every checksum and decodes every block

    uint64_t lineCount() const { return lineCount_; }
    uint64_t rawBytes() const { return rawBytes_; }
    uint64_t fileBytes() const { return fileBytes_; }
    IndexKind indexKind() const { return kind_; }
    const std::vector<BlockInfo>& blocks() const { return blocks_; }
    const std::vector<std::string>& templates() const { return templates_; }
    SizeBreakdown sizes() const;

private:
    std::string readSegment(const SegmentRef& ref);
    void parseFooter(const std::string& footer);
    std::vector<int64_t> readRows(const BlockInfo& b);
    // Rebuilds all lines of the chosen runs, calling fn(run, k, line).
    void reconstruct(const BlockInfo& b, const std::vector<size_t>& runs,
                     const std::function<void(size_t, uint32_t, std::string_view)>& fn);

    std::ifstream in_;
    IndexKind kind_ = IndexKind::None;
    bool endsWithNewline_ = true;
    uint64_t fileBytes_ = 0, footerBytes_ = 0, lineCount_ = 0, rawBytes_ = 0, bytesRead_ = 0;
    std::vector<std::string> templates_;
    std::vector<std::vector<SlotStats>> slots_;
    std::vector<BlockInfo> blocks_;
    SegmentRef postings_;
    std::unique_ptr<InvertedIndex> inverted_;
    std::vector<std::string> filters_;  // loaded on first use, then kept
};

}  // namespace logarc
