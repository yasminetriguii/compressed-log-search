// Benchmark driver. Prints tables and writes the same numbers as CSV.
//   logarc_bench [log file] [output directory] [largest synthetic size in lines]
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include "logarc/archive.hpp"
#include "logarc/lzh.hpp"
#include "logarc/template_matcher.hpp"
#include "logarc/workload.hpp"

#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

using namespace logarc;

namespace {

// Ignores "already exists"; opening the first CSV reports any real problem.
void makeDirectory(const std::string& path) {
#ifdef _WIN32
    _mkdir(path.c_str());
#else
    mkdir(path.c_str(), 0755);
#endif
}

const char kPath[] = "logarc_bench.tmp";
constexpr size_t kChunk = size_t(1) << 20;
constexpr int kRepeats = 3;       // best-of-n for bulk operations
constexpr size_t kQueries = 60;   // each query is timed once; medians are reported

double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
template <class F>
double bestOf(int n, F f) {
    double best = 1e99;
    for (int i = 0; i < n; ++i) {
        const double t = now();
        f();
        best = std::min(best, now() - t);
    }
    return best;
}
double percentile(std::vector<double> v, double p) {
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, static_cast<size_t>(p * double(v.size())))];
}

class Csv {
public:
    Csv(const std::string& dir, const std::string& name, const std::string& header) : f_(dir + "/" + name) {
        if (!f_) throw Error(ErrorCode::Io, "cannot write " + dir + "/" + name);
        f_ << header << '\n';
    }
    void row(const std::string& s) { f_ << s << '\n'; }

private:
    std::ofstream f_;
};
template <class... A>
std::string fmt(const char* f, A... a) {
    char b[512];
    std::snprintf(b, sizeof b, f, a...);
    return b;
}

void build(const std::string& text, const WriterOptions& opt) {
    std::istringstream in(text);
    ArchiveWriter w(kPath, opt);
    w.finish(w.appendStream(in));
}

// Baseline: plain text in 1 MiB chunks through the same LZ77+Huffman codec, so
// differences come from log-aware layout rather than from the entropy coder.
std::vector<std::string> packText(const std::string& text) {
    std::vector<std::string> out;
    for (size_t at = 0; at < text.size();) {
        size_t end = std::min(text.size(), at + kChunk);
        const size_t nl = end < text.size() ? text.rfind('\n', end) : std::string::npos;
        if (nl != std::string::npos && nl > at) end = nl + 1;
        out.push_back(lzhCompress(std::string_view(text).substr(at, end - at)));
        at = end;
    }
    return out;
}
uint64_t countLines(std::string_view text, const std::string& q, bool word) {
    uint64_t n = 0;
    for (size_t at = text.find(q); at != std::string_view::npos; at = text.find(q, at)) {
        const size_t prev = text.rfind('\n', at);  // npos + 1 == 0
        size_t end = text.find('\n', at);
        if (end == std::string_view::npos) end = text.size();
        n += lineMatches(text.substr(prev + 1, end - prev - 1), q, word);
        at = end;
    }
    return n;
}

void benchCompression(const std::string& name, const std::string& text, Csv& csv) {
    const double mb = double(text.size()) / 1e6;
    std::printf("\nCompression: %s, %.1f MB\n%-26s %12s %8s %12s %12s\n", name.c_str(), mb, "layout", "bytes", "ratio", "pack MB/s", "unpack MB/s");
    const auto report = [&](const char* layout, uint64_t bytes, double pack, double unpack) {
        std::printf("%-26s %12llu %7.2fx %12.1f %12.1f\n", layout, static_cast<unsigned long long>(bytes), double(text.size()) / double(bytes), mb / pack, mb / unpack);
        csv.row(fmt("%s,%s,%llu,%.3f,%.2f,%.2f", name.c_str(), layout, static_cast<unsigned long long>(bytes), double(text.size()) / double(bytes), mb / pack, mb / unpack));
    };
    {
        std::vector<std::string> chunks;
        const double p = bestOf(kRepeats, [&] { chunks = packText(text); });
        uint64_t bytes = 0;
        for (const auto& c : chunks) bytes += c.size();
        const double u = bestOf(kRepeats, [&] { for (const auto& c : chunks) lzhDecompress(c); });
        report("text + LZ77/Huffman", bytes, p, u);
    }
    const struct { const char* name; bool typed, shared; } layouts[] = {
        {"columns only", false, false}, {"columns + typed", true, false}, {"columns + shared", false, true}, {"columns + typed + shared", true, true}};
    for (const auto& l : layouts) {
        WriterOptions opt;
        opt.index = IndexKind::None;
        opt.columns.typed = l.typed;
        opt.columns.shared = l.shared;
        const double p = bestOf(kRepeats, [&] { build(text, opt); });
        ArchiveReader r(kPath);
        const double u = bestOf(kRepeats, [&] { std::ostringstream o; r.extract(o); });
        report(l.name, r.fileBytes(), p, u);
    }
}

struct QuerySet {
    const char* name;
    bool word;
    std::vector<std::string> queries;
};

// Three query classes, sampled deterministically from the data itself.
std::vector<QuerySet> makeQueries(const std::string& text, size_t n) {
    std::vector<std::string_view> ids;
    std::unordered_set<std::string_view> all;
    ParsedLine p;
    for (size_t at = 0, end; at < text.size(); at = end + 1) {
        end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        parseLine(std::string_view(text).substr(at, end - at), p);
        for (std::string_view v : p.vars) {
            all.insert(v);
            if (v.size() >= 16) ids.push_back(v);
        }
    }
    std::vector<QuerySet> sets{{"identifier present", true, {}}, {"identifier absent", true, {}}, {"identifier fragment", false, {}}};
    if (ids.empty()) return {};
    Rng rng(2026);
    while (sets[0].queries.size() < n) {
        std::string id(ids[rng.below(ids.size())]);
        sets[0].queries.push_back(id);
        sets[2].queries.push_back(id.substr(id.size() - 12, 10));
        do {
            for (size_t i = id.size() - 6; i < id.size(); ++i) id[i] = static_cast<char>('0' + rng.below(10));
        } while (all.count(id));
        sets[1].queries.push_back(id);
    }
    return sets;
}

void benchIndexes(const std::string& name, const std::string& text, uint32_t blockLines, Csv& csv) {
    const std::vector<QuerySet> sets = makeQueries(text, kQueries);
    if (sets.empty()) return;
    std::printf("\nIndexes: %s, %u lines per block, %d queries per class\n%-16s %-20s %10s %8s %9s %9s %10s %10s\n", name.c_str(), blockLines, int(kQueries),
                "index", "query class", "idx bytes", "ratio", "blocks %", "read %", "median us", "p95 us");
    std::vector<std::vector<uint64_t>> expected(sets.size());
    for (int k = 0; k <= 4; ++k) {
        WriterOptions opt;
        opt.index = static_cast<IndexKind>(k);
        opt.linesPerBlock = blockLines;
        const double buildSeconds = bestOf(kRepeats, [&] { build(text, opt); });
        ArchiveReader r(kPath);
        SearchOptions warm;
        warm.wholeWord = warm.countOnly = true;
        r.search(sets[1].queries[0], warm, nullptr);  // load the index, as a long-lived reader would
        for (size_t s = 0; s < sets.size(); ++s) {
            std::vector<double> us;
            double blocks = 0, read = 0;
            SearchOptions so;
            so.wholeWord = sets[s].word;
            so.countOnly = true;
            for (size_t q = 0; q < sets[s].queries.size(); ++q) {
                SearchStats st;
                us.push_back(1e6 * bestOf(1, [&] { st = r.search(sets[s].queries[q], so, nullptr); }));
                blocks += double(st.blocksScanned) / double(st.blocksTotal);
                read += double(st.bytesRead) / double(r.fileBytes());
                // Every index must return the same answer as the unindexed archive.
                if (k == 0) expected[s].push_back(st.matches);
                else if (expected[s][q] != st.matches) throw Error(ErrorCode::Corrupt, "index changed a result");
            }
            const double n = double(us.size());
            std::printf("%-16s %-20s %10llu %7.2fx %8.1f%% %8.1f%% %10.0f %10.0f\n", indexName(opt.index), sets[s].name,
                        static_cast<unsigned long long>(r.sizes().index), double(text.size()) / double(r.fileBytes()), 100 * blocks / n, 100 * read / n, percentile(us, 0.5), percentile(us, 0.95));
            csv.row(fmt("%s,%u,%s,%s,%llu,%llu,%.3f,%.2f,%.2f,%.1f,%.1f,%.3f", name.c_str(), blockLines, indexName(opt.index), sets[s].name,
                        static_cast<unsigned long long>(r.sizes().index), static_cast<unsigned long long>(r.fileBytes()), double(text.size()) / double(r.fileBytes()),
                        100 * blocks / n, 100 * read / n, percentile(us, 0.5), percentile(us, 0.95), buildSeconds));
        }
    }
}

void benchBlockSize(const std::string& name, const std::string& text, Csv& csv) {
    const std::vector<QuerySet> sets = makeQueries(text, kQueries);
    if (sets.empty()) return;
    std::printf("\nBlock size: %s, token-xor index\n%12s %8s %10s %14s %14s\n", name.c_str(), "lines/block", "ratio", "read %", "present us", "absent us");
    for (uint32_t lines : {1024u, 2048u, 4096u, 8192u, 16384u, 32768u, 65536u}) {
        WriterOptions opt;
        opt.index = IndexKind::TokenXor;
        opt.linesPerBlock = lines;
        build(text, opt);
        ArchiveReader r(kPath);
        SearchOptions warm;
        warm.wholeWord = warm.countOnly = true;
        r.search(sets[1].queries[0], warm, nullptr);
        double med[2], read = 0;
        for (int s = 0; s < 2; ++s) {
            std::vector<double> us;
            SearchOptions so;
            so.wholeWord = so.countOnly = true;
            for (const auto& q : sets[s].queries) {
                SearchStats st;
                us.push_back(1e6 * bestOf(1, [&] { st = r.search(q, so, nullptr); }));
                if (s == 0) read += 100 * double(st.bytesRead) / double(sets[s].queries.size()) / double(r.fileBytes());
            }
            med[s] = percentile(us, 0.5);
        }
        const double ratio = double(text.size()) / double(r.fileBytes());
        std::printf("%12u %7.2fx %9.1f%% %14.0f %14.0f\n", lines, ratio, read, med[0], med[1]);
        csv.row(fmt("%s,%u,%.3f,%.2f,%.1f,%.1f", name.c_str(), lines, ratio, read, med[0], med[1]));
    }
}

void benchScaling(uint64_t maxLines, Csv& csv) {
    std::printf("\nScaling: synthetic service log, token-xor index, identifier lookup\n%10s %9s %8s %12s %14s %18s %16s\n", "lines", "raw MB", "ratio", "ingest MB/s",
                "archive us", "unpack+scan us", "raw scan us");
    for (uint64_t lines = 62500; lines <= maxLines; lines *= 2) {
        std::ostringstream o;
        writeServiceLog(o, lines, 42);
        const std::string text = o.str();
        o.str("");
        WriterOptions opt;
        opt.index = IndexKind::TokenXor;
        const double ingest = bestOf(2, [&] { build(text, opt); });
        ArchiveReader r(kPath);
        const std::vector<std::string> chunks = packText(text);
        const std::vector<QuerySet> sets = makeQueries(text, 20);
        std::vector<double> a, b, c;
        SearchOptions so;
        so.wholeWord = so.countOnly = true;
        for (size_t i = 0; i < sets[0].queries.size(); ++i) {
            const std::string& q = sets[0].queries[i];
            uint64_t x = 0, y = 0, z = 0;
            a.push_back(1e6 * bestOf(kRepeats, [&] { x = r.search(q, so, nullptr).matches; }));
            c.push_back(1e6 * bestOf(kRepeats, [&] { z = countLines(text, q, true); }));
            if (i < 3) {
                b.push_back(1e6 * bestOf(1, [&] { y = 0; for (const auto& ch : chunks) y += countLines(lzhDecompress(ch), q, true); }));
                if (y != z) throw Error(ErrorCode::Corrupt, "baseline disagreement");
            }
            if (x != z) throw Error(ErrorCode::Corrupt, "archive search disagrees with raw scan");
        }
        const double mb = double(text.size()) / 1e6, ratio = double(text.size()) / double(r.fileBytes());
        std::printf("%10llu %9.1f %7.2fx %12.1f %14.0f %18.0f %16.0f\n", static_cast<unsigned long long>(lines), mb, ratio, mb / ingest, percentile(a, 0.5), percentile(b, 0.5), percentile(c, 0.5));
        csv.row(fmt("%llu,%.3f,%.3f,%.2f,%.1f,%.1f,%.1f", static_cast<unsigned long long>(lines), mb, ratio, mb / ingest, percentile(a, 0.5), percentile(b, 0.5), percentile(c, 0.5)));
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        std::setvbuf(stdout, nullptr, _IONBF, 0);  // show progress inside IDE consoles
        const std::string input = argc > 1 ? argv[1] : "data/HDFS_100k.log";
        const std::string dir = argc > 2 ? argv[2] : "results";
        makeDirectory(dir);
        const uint64_t maxLines = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 1000000;
        std::ifstream f(input, std::ios::binary);
        if (!f) throw Error(ErrorCode::Io, "cannot open " + input + " (see docs/DATA.md)");
        std::ostringstream buf;
        buf << f.rdbuf();
        const std::string real = buf.str();
        std::ostringstream gen;
        writeServiceLog(gen, 250000, 42);
        const std::string synthetic = gen.str();
#ifdef __VERSION__
        std::printf("logarc benchmark, compiler %s, %s\n", __VERSION__, sizeof(void*) == 8 ? "64-bit" : "32-bit");
#endif
        Csv compression(dir, "compression.csv", "dataset,layout,bytes,ratio,pack_mb_s,unpack_mb_s");
        benchCompression("HDFS", real, compression);
        benchCompression("synthetic", synthetic, compression);
        Csv index(dir, "index.csv", "dataset,lines_per_block,index,query_class,index_bytes,archive_bytes,ratio,blocks_scanned_pct,bytes_read_pct,median_us,p95_us,build_s");
        benchIndexes("HDFS", real, 4096, index);
        benchIndexes("synthetic", synthetic, 4096, index);
        Csv block(dir, "block_size.csv", "dataset,lines_per_block,ratio,bytes_read_pct,present_median_us,absent_median_us");
        benchBlockSize("HDFS", real, block);
        Csv scaling(dir, "scaling.csv", "lines,raw_mb,ratio,ingest_mb_s,archive_us,unpack_scan_us,raw_scan_us");
        benchScaling(maxLines, scaling);
        std::remove(kPath);
        std::printf("\nCSV files written to %s\n", dir.c_str());
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "logarc_bench: %s\n", e.what());
        return 3;
    }
}
