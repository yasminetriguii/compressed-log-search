// Command-line front end.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "logarc/archive.hpp"

using namespace logarc;

namespace {

const char kUsage[] =
    "usage:\n"
    "  logarc compress <input.log> <archive> [--index KIND] [--block-lines N]\n"
    "  logarc search   <archive> <text> [--word] [--count] [--line-number] [--explain]\n"
    "  logarc extract  <archive> <output.log>\n"
    "  logarc stats    <archive>\n"
    "  logarc verify   <archive>\n"
    "\n"
    "KIND: none, token-bloom, token-xor (default), token-inverted, gram-xor\n"
    "exit codes: 0 success, 1 no match, 2 usage, 3 I/O error, 4 damaged archive\n";

bool takeFlag(std::vector<std::string>& a, const std::string& name) {
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i] == name) {
            a.erase(a.begin() + static_cast<long>(i));
            return true;
        }
    return false;
}

std::string takeValue(std::vector<std::string>& a, const std::string& name, const std::string& fallback) {
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i] == name) {
            if (i + 1 == a.size()) throw Error(ErrorCode::Usage, name + " needs a value");
            const std::string v = a[i + 1];
            a.erase(a.begin() + static_cast<long>(i), a.begin() + static_cast<long>(i) + 2);
            return v;
        }
    return fallback;
}

void requireArgs(const std::vector<std::string>& a, size_t n) {
    if (a.size() != n) throw Error(ErrorCode::Usage, "wrong number of arguments");
}

double pct(uint64_t part, uint64_t whole) { return whole ? 100.0 * double(part) / double(whole) : 0.0; }

void printStats(ArchiveReader& r) {
    const SizeBreakdown s = r.sizes();
    const uint64_t total = r.fileBytes();
    std::printf("lines            %llu\n", static_cast<unsigned long long>(r.lineCount()));
    std::printf("templates        %zu\n", r.templates().size());
    std::printf("blocks           %zu\n", r.blocks().size());
    std::printf("raw bytes        %llu\n", static_cast<unsigned long long>(r.rawBytes()));
    std::printf("archive bytes    %llu  (%.2fx)\n", static_cast<unsigned long long>(total),
                total ? double(r.rawBytes()) / double(total) : 0.0);
    std::printf("index kind       %s\n", indexName(r.indexKind()));
    const std::pair<const char*, uint64_t> parts[] = {{"row map", s.rows}, {"columns", s.columns},
        {"shared values", s.shared}, {"index", s.index}, {"footer", s.footer}};
    for (const auto& p : parts)
        std::printf("  %-14s %10llu  %5.1f%%\n", p.first, static_cast<unsigned long long>(p.second), pct(p.second, total));
}

int run(std::vector<std::string> a) {
    if (a.empty()) throw Error(ErrorCode::Usage, "missing command");
    const std::string cmd = a[0];
    a.erase(a.begin());
    if (cmd == "compress") {
        WriterOptions opt;
        opt.index = indexFromName(takeValue(a, "--index", indexName(opt.index)));
        const std::string lines = takeValue(a, "--block-lines", std::to_string(opt.linesPerBlock));
        if (lines.empty() || lines.size() > 9 || lines.find_first_not_of("0123456789") != std::string::npos)
            throw Error(ErrorCode::Usage, "--block-lines expects a number");
        opt.linesPerBlock = static_cast<uint32_t>(std::stoul(lines));
        requireArgs(a, 2);
        std::ifstream in(a[0], std::ios::binary);
        if (!in) throw Error(ErrorCode::Io, "cannot open " + a[0]);
        ArchiveWriter w(a[1], opt);
        w.finish(w.appendStream(in));
        ArchiveReader r(a[1]);
        printStats(r);
        return 0;
    }
    if (cmd == "search") {
        SearchOptions opt;
        opt.wholeWord = takeFlag(a, "--word");
        opt.countOnly = takeFlag(a, "--count");
        const bool number = takeFlag(a, "--line-number"), explain = takeFlag(a, "--explain");
        requireArgs(a, 2);
        ArchiveReader r(a[0]);
        const SearchStats s = r.search(a[1], opt, [&](uint64_t n, std::string_view line) {
            if (number) std::printf("%llu:", static_cast<unsigned long long>(n));
            std::fwrite(line.data(), 1, line.size(), stdout);
            std::fputc('\n', stdout);
        });
        if (opt.countOnly) std::printf("%llu\n", static_cast<unsigned long long>(s.matches));
        if (explain) {
            std::fflush(stdout);
            const auto u = [](uint64_t v) { return static_cast<unsigned long long>(v); };
            std::fprintf(stderr, "-- query plan\n");
            std::fprintf(stderr, "   templates that could match   %llu of %zu\n", u(s.templatesPossible), r.templates().size());
            std::fprintf(stderr, "   blocks without them          %llu of %llu\n", u(s.blocksNoTemplate), u(s.blocksTotal));
            std::fprintf(stderr, "   blocks excluded by index     %llu\n", u(s.blocksPrunedByIndex));
            std::fprintf(stderr, "   blocks decompressed          %llu\n", u(s.blocksScanned));
            std::fprintf(stderr, "   lines rebuilt                %llu of %llu (%.2f%%)\n", u(s.linesReconstructed), u(r.lineCount()), pct(s.linesReconstructed, r.lineCount()));
            std::fprintf(stderr, "   archive bytes read           %llu of %llu (%.2f%%)\n", u(s.bytesRead), u(r.fileBytes()), pct(s.bytesRead, r.fileBytes()));
            std::fprintf(stderr, "   matches                      %llu\n", u(s.matches));
        }
        return s.matches ? 0 : 1;
    }
    if (cmd == "extract") {
        requireArgs(a, 2);
        ArchiveReader r(a[0]);
        std::ofstream out(a[1], std::ios::binary);
        if (!out) throw Error(ErrorCode::Io, "cannot create " + a[1]);
        r.extract(out);
        return 0;
    }
    if (cmd == "stats" || cmd == "verify") {
        requireArgs(a, 1);
        ArchiveReader r(a[0]);
        if (cmd == "stats") {
            printStats(r);
        } else {
            r.verify();
            std::printf("ok: %zu blocks, %llu lines\n", r.blocks().size(), static_cast<unsigned long long>(r.lineCount()));
        }
        return 0;
    }
    throw Error(ErrorCode::Usage, "unknown command '" + cmd + "'");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(std::vector<std::string>(argv + 1, argv + argc));
    } catch (const Error& e) {
        std::fprintf(stderr, "logarc: %s\n", e.what());
        if (e.code() == ErrorCode::Usage) std::fputs(kUsage, stderr);
        return e.code() == ErrorCode::Usage ? 2 : e.code() == ErrorCode::Io ? 3 : 4;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "logarc: %s\n", e.what());
        return 3;
    }
}
