#include <algorithm>
#include <istream>

#include "logarc/archive.hpp"
#include "logarc/archive_format.hpp"
#include "logarc/lzh.hpp"

namespace logarc {
namespace {

// Small template groups share a segment so that each pays only a fraction of a
// Huffman table; large ones stand alone and can be skipped individually.
constexpr size_t kSegmentTarget = 32 * 1024;
constexpr size_t kMaxBlockBytes = size_t(64) << 20;

void putRef(ByteWriter& w, const SegmentRef& r) {
    w.varint(r.offset);
    w.varint(r.size);
    w.fixed(r.crc, 4);
}

}  // namespace

ArchiveWriter::ArchiveWriter(const std::string& path, const WriterOptions& options)
    : path_(path), out_(path, std::ios::binary | std::ios::trunc), options_(options), index_(options.index) {
    if (!out_) throw Error(ErrorCode::Io, "cannot create " + path);
    if (options.linesPerBlock < 1 || options.linesPerBlock > (1u << 20))
        throw Error(ErrorCode::Usage, "lines per block must be between 1 and 1048576");
    ByteWriter header;
    header.fixed(kHeaderMagic, 4);
    header.u8(kFormatVersion);
    header.u8(static_cast<uint8_t>(options.index));
    out_.write(header.data().data(), static_cast<std::streamsize>(header.size()));
    offset_ = header.size();
}

SegmentRef ArchiveWriter::writeSegment(std::string_view bytes) {
    SegmentRef ref{offset_, static_cast<uint32_t>(bytes.size()), crc32(bytes)};
    out_.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!out_) throw Error(ErrorCode::Io, "write failed: " + path_);
    offset_ += bytes.size();
    return ref;
}

void ArchiveWriter::append(std::string_view line) {
    if (line.size() > kMaxBlockBytes) throw Error(ErrorCode::Usage, "line longer than 64 MiB");
    if (pending_.size() + line.size() > kMaxBlockBytes) flushBlock();
    pending_.append(line.data(), line.size());
    pendingEnds_.push_back(static_cast<uint32_t>(pending_.size()));
    if (pendingEnds_.size() == options_.linesPerBlock) flushBlock();
}

bool ArchiveWriter::appendStream(std::istream& in) {
    std::string chunk(size_t(1) << 20, '\0'), carry;
    bool terminated = true;
    while (in) {
        in.read(&chunk[0], static_cast<std::streamsize>(chunk.size()));
        const std::string_view data(chunk.data(), static_cast<size_t>(in.gcount()));
        size_t start = 0;
        for (size_t nl; (nl = data.find('\n', start)) != std::string_view::npos; start = nl + 1) {
            if (carry.empty()) {
                append(data.substr(start, nl - start));
            } else {
                carry.append(data.data() + start, nl - start);
                append(carry);
                carry.clear();
            }
        }
        carry.append(data.data() + start, data.size() - start);
        rawBytes_ += data.size();
        if (!data.empty()) terminated = data.back() == '\n';
    }
    if (in.bad()) throw Error(ErrorCode::Io, "read failed");
    if (!carry.empty()) append(carry);
    return terminated;
}

void ArchiveWriter::flushBlock() {
    if (pendingEnds_.empty()) return;
    struct Group {
        uint32_t templateId;
        uint32_t count = 0;
        std::vector<std::vector<std::string_view>> columns;
    };
    std::vector<Group> groups;
    std::unordered_map<uint32_t, uint32_t> localId;
    std::vector<int64_t> rows;
    rows.reserve(pendingEnds_.size());
    SharedDictionary shared;
    ParsedLine parsed;

    uint32_t begin = 0;
    for (uint32_t end : pendingEnds_) {
        parseLine(std::string_view(pending_).substr(begin, end - begin), parsed);
        begin = end;
        const uint32_t id = templates_.intern(parsed.pattern);
        templates_.observe(id, parsed.vars);
        const auto r = localId.emplace(id, static_cast<uint32_t>(groups.size()));
        if (r.second) {
            groups.emplace_back();
            groups.back().templateId = id;
            groups.back().columns.resize(parsed.vars.size());
        }
        Group& g = groups[r.first->second];
        ++g.count;
        for (size_t c = 0; c < parsed.vars.size(); ++c) {
            g.columns[c].push_back(parsed.vars[c]);
            index_.add(parsed.vars[c]);
            if (options_.columns.shared) shared.observe(parsed.vars[c]);
        }
        rows.push_back(r.first->second);
    }
    shared.finalizeGroups();

    BlockInfo block;
    block.firstLine = lineCount_;
    block.lineCount = static_cast<uint32_t>(rows.size());
    ByteWriter rowBytes;
    encodeInts(rows, rowBytes);
    block.rows = writeSegment(lzhCompress(rowBytes.data()));

    ByteWriter segment;
    const auto closeSegment = [&] {
        block.columns.push_back(writeSegment(lzhCompress(segment.data())));
        segment = ByteWriter();
    };
    for (const Group& g : groups) {
        block.runs.push_back({g.templateId, g.count, static_cast<uint32_t>(block.columns.size()),
                              static_cast<uint32_t>(segment.size())});
        for (const auto& column : g.columns) encodeColumn(column, &shared, options_.columns, segment);
        if (segment.size() >= kSegmentTarget) closeSegment();
    }
    if (segment.size()) closeSegment();

    ByteWriter sharedBytes;
    shared.encode(sharedBytes, options_.columns);
    block.shared = writeSegment(lzhCompress(sharedBytes.data()));

    const std::string filter = index_.finishFilter();
    if (!filter.empty()) block.filter = writeSegment(filter);
    index_.finishPostings(static_cast<uint32_t>(blocks_.size()));

    lineCount_ += rows.size();
    blocks_.push_back(std::move(block));
    pending_.clear();
    pendingEnds_.clear();
}

void ArchiveWriter::finish(bool endsWithNewline) {
    flushBlock();
    SegmentRef postings;
    if (options_.index == IndexKind::TokenInverted) postings = writeSegment(index_.encodePostings());

    ByteWriter f;
    f.varint(lineCount_);
    f.varint(rawBytes_);
    f.u8(endsWithNewline ? 1 : 0);
    f.u8(static_cast<uint8_t>(options_.index));  // repeated here so the checksum covers it
    putRef(f, postings);
    f.varint(templates_.patterns().size());
    for (const std::string& t : templates_.patterns()) f.string(t);
    for (const auto& slots : templates_.slots())
        for (const SlotStats& s : slots) {
            f.fixed(s.low, 8);
            f.fixed(s.high, 8);
            f.varint(s.maxLength);
        }
    f.varint(blocks_.size());
    for (const BlockInfo& b : blocks_) {
        f.varint(b.lineCount);
        putRef(f, b.rows);
        putRef(f, b.shared);
        putRef(f, b.filter);
        f.varint(b.columns.size());
        for (const SegmentRef& s : b.columns) putRef(f, s);
        f.varint(b.runs.size());
        for (const TemplateRun& r : b.runs) {
            f.varint(r.templateId);
            f.varint(r.count);
            f.varint(r.segment);
            f.varint(r.offset);
        }
    }
    const SegmentRef footer = writeSegment(lzhCompress(f.data()));
    ByteWriter trailer;
    trailer.fixed(footer.offset, 8);
    trailer.fixed(footer.size, 4);
    trailer.fixed(footer.crc, 4);
    trailer.fixed(kTrailerMagic, 4);
    writeSegment(trailer.data());
    out_.close();
    if (!out_) throw Error(ErrorCode::Io, "write failed: " + path_);
}

}  // namespace logarc
