#include <algorithm>
#include <ostream>

#include "logarc/archive.hpp"
#include "logarc/archive_format.hpp"
#include "logarc/lzh.hpp"
#include "logarc/template_matcher.hpp"

namespace logarc {
namespace {

SegmentRef getRef(ByteReader& r) {
    SegmentRef s;
    s.offset = r.varint();
    s.size = static_cast<uint32_t>(r.varint());
    s.crc = static_cast<uint32_t>(r.fixed(4));
    return s;
}

void joinLine(std::string_view pattern, const std::vector<StringColumn>& columns, size_t row, std::string& line) {
    line.clear();
    size_t c = 0, start = 0;
    for (size_t at; (at = pattern.find(kVar, start)) != std::string_view::npos; start = at + 1) {
        line.append(pattern.data() + start, at - start);
        const std::string_view v = columns[c++][row];
        line.append(v.data(), v.size());
    }
    line.append(pattern.data() + start, pattern.size() - start);
}

}  // namespace

ArchiveReader::ArchiveReader(const std::string& path) : in_(path, std::ios::binary) {
    if (!in_) throw Error(ErrorCode::Io, "cannot open " + path);
    in_.seekg(0, std::ios::end);
    fileBytes_ = static_cast<uint64_t>(in_.tellg());
    if (fileBytes_ < kHeaderSize + kTrailerSize) throw Error(ErrorCode::Corrupt, "not a logarc archive");
    std::string buf(kTrailerSize, '\0');
    in_.seekg(static_cast<std::streamoff>(fileBytes_ - kTrailerSize));
    in_.read(&buf[0], kTrailerSize);
    ByteReader t(buf);
    SegmentRef footer;
    footer.offset = t.fixed(8);
    footer.size = static_cast<uint32_t>(t.fixed(4));
    footer.crc = static_cast<uint32_t>(t.fixed(4));
    if (!in_ || t.fixed(4) != kTrailerMagic) throw Error(ErrorCode::Corrupt, "missing trailer: truncated or not an archive");
    std::string head(kHeaderSize, '\0');
    in_.seekg(0);
    in_.read(&head[0], kHeaderSize);
    ByteReader h(head);
    if (h.fixed(4) != kHeaderMagic) throw Error(ErrorCode::Corrupt, "bad header magic");
    if (h.u8() != kFormatVersion) throw Error(ErrorCode::Corrupt, "unsupported format version");
    const uint8_t kind = h.u8();
    if (kind > 4) throw Error(ErrorCode::Corrupt, "unknown index kind");
    kind_ = static_cast<IndexKind>(kind);
    footerBytes_ = footer.size + kHeaderSize + kTrailerSize;
    parseFooter(lzhDecompress(readSegment(footer)));
    bytesRead_ = 0;
}

std::string ArchiveReader::readSegment(const SegmentRef& ref) {
    if (ref.offset > fileBytes_ || ref.size > fileBytes_ - ref.offset)
        throw Error(ErrorCode::Corrupt, "segment lies outside the file");
    std::string s(ref.size, '\0');
    in_.clear();
    in_.seekg(static_cast<std::streamoff>(ref.offset));
    in_.read(&s[0], static_cast<std::streamsize>(s.size()));
    if (static_cast<size_t>(in_.gcount()) != s.size()) throw Error(ErrorCode::Io, "short read");
    if (crc32(s) != ref.crc) throw Error(ErrorCode::Corrupt, "checksum mismatch at offset " + std::to_string(ref.offset));
    bytesRead_ += ref.size;
    return s;
}

void ArchiveReader::parseFooter(const std::string& footer) {
    ByteReader f(footer);
    lineCount_ = f.varint();
    rawBytes_ = f.varint();
    endsWithNewline_ = f.u8() != 0;
    if (f.u8() != static_cast<uint8_t>(kind_)) throw Error(ErrorCode::Corrupt, "index kind disagrees with footer");
    postings_ = getRef(f);
    templates_.resize(f.count());
    for (std::string& t : templates_) t = std::string(f.string());
    for (const std::string& t : templates_) {
        slots_.emplace_back(static_cast<size_t>(std::count(t.begin(), t.end(), kVar)));
        for (SlotStats& s : slots_.back()) {
            s.low = f.fixed(8);
            s.high = f.fixed(8);
            s.maxLength = static_cast<uint32_t>(f.varint());
        }
    }
    blocks_.resize(f.count());
    uint64_t line = 0;
    for (BlockInfo& b : blocks_) {
        b.firstLine = line;
        b.lineCount = static_cast<uint32_t>(f.varint());
        line += b.lineCount;
        b.rows = getRef(f);
        b.shared = getRef(f);
        b.filter = getRef(f);
        b.columns.resize(f.count(6));
        for (SegmentRef& s : b.columns) s = getRef(f);
        b.runs.resize(f.count(4));
        uint64_t rows = 0;
        for (TemplateRun& r : b.runs) {
            r.templateId = static_cast<uint32_t>(f.varint());
            r.count = static_cast<uint32_t>(f.varint());
            r.segment = static_cast<uint32_t>(f.varint());
            r.offset = static_cast<uint32_t>(f.varint());
            if (r.templateId >= templates_.size()) throw Error(ErrorCode::Corrupt, "bad template id");
            rows += r.count;
        }
        if (rows != b.lineCount) throw Error(ErrorCode::Corrupt, "block row counts disagree");
    }
    if (line != lineCount_) throw Error(ErrorCode::Corrupt, "line counts disagree");
}

std::vector<int64_t> ArchiveReader::readRows(const BlockInfo& b) {
    const std::string bytes = lzhDecompress(readSegment(b.rows));
    ByteReader r(bytes);
    std::vector<int64_t> rows = decodeInts(r, b.lineCount);
    std::vector<uint32_t> seen(b.runs.size(), 0);
    for (int64_t v : rows)
        if (v < 0 || static_cast<size_t>(v) >= seen.size() || ++seen[static_cast<size_t>(v)] > b.runs[static_cast<size_t>(v)].count)
            throw Error(ErrorCode::Corrupt, "row map disagrees with directory");
    return rows;
}

void ArchiveReader::reconstruct(const BlockInfo& b, const std::vector<size_t>& runs,
                                const std::function<void(size_t, uint32_t, std::string_view)>& fn) {
    std::unique_ptr<SharedDictionary> shared;
    std::string segment;
    size_t loaded = SIZE_MAX;
    std::string line;
    for (size_t i : runs) {
        const TemplateRun& run = b.runs[i];
        const std::string& pattern = templates_[run.templateId];
        std::vector<StringColumn> columns(static_cast<size_t>(std::count(pattern.begin(), pattern.end(), kVar)));
        if (!columns.empty()) {
            if (run.segment >= b.columns.size()) throw Error(ErrorCode::Corrupt, "bad column segment");
            if (loaded != run.segment) {
                segment = lzhDecompress(readSegment(b.columns[run.segment]));
                loaded = run.segment;
            }
            if (!shared) {
                const std::string bytes = lzhDecompress(readSegment(b.shared));
                ByteReader r(bytes);
                shared.reset(new SharedDictionary(SharedDictionary::decode(r)));
            }
            if (run.offset > segment.size()) throw Error(ErrorCode::Corrupt, "bad column offset");
            ByteReader r(std::string_view(segment).substr(run.offset));
            for (StringColumn& c : columns) decodeColumn(r, run.count, shared.get(), c);
        }
        for (uint32_t k = 0; k < run.count; ++k) {
            joinLine(pattern, columns, k, line);
            fn(i, k, line);
        }
    }
}

SearchStats ArchiveReader::search(std::string_view query, const SearchOptions& options, const LineSink& sink) {
    if (query.empty()) throw Error(ErrorCode::Usage, "empty query");
    if (query.find('\n') != std::string_view::npos) throw Error(ErrorCode::Usage, "query spans lines");
    bytesRead_ = 0;
    SearchStats st;
    st.blocksTotal = blocks_.size();

    // Stage 1: classify every template once, using the footer only.
    std::vector<TemplateMatch> verdict(templates_.size());
    for (size_t t = 0; t < templates_.size(); ++t) {
        verdict[t] = matchTemplate(templates_[t], slots_[t], query, options.wholeWord);
        if (verdict[t] != TemplateMatch::Never) ++st.templatesPossible;
    }

    // Stage 2: derive index keys. An inverted index answers for all blocks at once.
    const IndexProbe probe = planProbe(query, options.wholeWord);
    std::vector<char> allowed;
    if (kind_ == IndexKind::TokenInverted && !probe.tokens.empty() && st.templatesPossible) {
        if (!inverted_)
            inverted_.reset(new InvertedIndex(InvertedIndex::decode(readSegment(postings_), static_cast<uint32_t>(blocks_.size()))));
        std::vector<uint32_t> hits(blocks_.size(), 0);
        for (uint64_t key : probe.tokens)
            for (uint32_t b : inverted_->blocksWith(key)) ++hits[b];
        for (uint32_t h : hits) allowed.push_back(h == probe.tokens.size());
    }
    const std::vector<uint64_t>& keys = kind_ == IndexKind::GramXor ? probe.grams : probe.tokens;
    const auto indexExcludes = [&](size_t i) {
        if (kind_ == IndexKind::None || keys.empty()) return false;
        if (kind_ == IndexKind::TokenInverted) return !allowed.empty() && !allowed[i];
        filters_.resize(blocks_.size());
        std::string& filter = filters_[i];
        if (filter.empty()) filter = readSegment(blocks_[i].filter);
        return !std::all_of(keys.begin(), keys.end(), [&](uint64_t k) {
            return kind_ == IndexKind::TokenBloom ? BloomFilter::mayContain(filter, k) : XorFilter::mayContain(filter, k);
        });
    };

    std::vector<std::pair<uint32_t, uint32_t>> found;  // (row, position in text)
    for (size_t bi = 0; bi < blocks_.size(); ++bi) {
        const BlockInfo& b = blocks_[bi];
        std::vector<size_t> decode;
        uint64_t certain = 0;
        for (size_t i = 0; i < b.runs.size(); ++i) {
            const TemplateMatch v = verdict[b.runs[i].templateId];
            if (v == TemplateMatch::Always) certain += b.runs[i].count;
            if (v == TemplateMatch::Maybe || (v == TemplateMatch::Always && !options.countOnly)) decode.push_back(i);
        }
        if (decode.empty() && !certain) {
            ++st.blocksNoTemplate;
            continue;
        }
        // Stage 3: only blocks that could match pay for an index probe.
        if (!decode.empty() && indexExcludes(bi)) {
            ++st.blocksPrunedByIndex;
            continue;
        }
        if (options.countOnly) st.matches += certain;
        if (decode.empty()) continue;
        ++st.blocksScanned;

        // Stage 4: decompress the candidate templates' columns and test lines.
        std::string text;
        std::vector<std::vector<std::pair<uint32_t, uint32_t>>> hits(b.runs.size());  // (k, text end)
        reconstruct(b, decode, [&](size_t run, uint32_t k, std::string_view line) {
            ++st.linesReconstructed;
            if (verdict[b.runs[run].templateId] != TemplateMatch::Always && !lineMatches(line, query, options.wholeWord)) return;
            ++st.matches;
            if (options.countOnly) return;
            hits[run].emplace_back(k, static_cast<uint32_t>(text.size()));
            text.append(line.data(), line.size());
            text.push_back('\n');
        });
        if (options.countOnly || text.empty()) continue;

        // Stage 5: map (template, k-th occurrence) back to row order.
        const std::vector<int64_t> rows = readRows(b);
        std::vector<uint32_t> seen(b.runs.size(), 0);
        std::vector<size_t> cursor(b.runs.size(), 0);
        for (size_t row = 0; row < rows.size(); ++row) {
            const size_t run = static_cast<size_t>(rows[row]);
            const uint32_t k = seen[run]++;
            if (cursor[run] < hits[run].size() && hits[run][cursor[run]].first == k) {
                const size_t at = hits[run][cursor[run]++].second;
                sink(b.firstLine + row + 1, std::string_view(text).substr(at, text.find('\n', at) - at));
            }
        }
    }
    st.bytesRead = bytesRead_;
    return st;
}

void ArchiveReader::extract(std::ostream& out) {
    uint64_t written = 0;
    for (const BlockInfo& b : blocks_) {
        std::vector<size_t> all(b.runs.size());
        for (size_t i = 0; i < all.size(); ++i) all[i] = i;
        std::string text;
        std::vector<std::vector<size_t>> ends(b.runs.size());
        std::vector<size_t> base(b.runs.size(), 0);
        reconstruct(b, all, [&](size_t run, uint32_t k, std::string_view line) {
            if (k == 0) base[run] = text.size();
            text.append(line.data(), line.size());
            ends[run].push_back(text.size());
        });
        std::string ordered;
        ordered.reserve(text.size() + b.lineCount);
        std::vector<uint32_t> seen(b.runs.size(), 0);
        for (int64_t r : readRows(b)) {
            const size_t run = static_cast<size_t>(r);
            const uint32_t k = seen[run]++;
            const size_t start = k ? ends[run][k - 1] : base[run];
            ordered.append(text, start, ends[run][k] - start);
            if (++written < lineCount_ || endsWithNewline_) ordered.push_back('\n');
        }
        out.write(ordered.data(), static_cast<std::streamsize>(ordered.size()));
        if (!out) throw Error(ErrorCode::Io, "write failed");
    }
}

void ArchiveReader::verify() {
    if (postings_.size) InvertedIndex::decode(readSegment(postings_), static_cast<uint32_t>(blocks_.size()));
    for (const BlockInfo& b : blocks_) {
        if (b.filter.size) readSegment(b.filter);
        readRows(b);
        std::vector<size_t> all(b.runs.size());
        for (size_t i = 0; i < all.size(); ++i) all[i] = i;
        reconstruct(b, all, [](size_t, uint32_t, std::string_view) {});
    }
}

SizeBreakdown ArchiveReader::sizes() const {
    SizeBreakdown s;
    for (const BlockInfo& b : blocks_) {
        s.rows += b.rows.size;
        s.shared += b.shared.size;
        s.index += b.filter.size;
        for (const SegmentRef& c : b.columns) s.columns += c.size;
    }
    s.index += postings_.size;
    s.footer = footerBytes_;
    return s;
}

}  // namespace logarc
