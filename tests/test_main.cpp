// Self-contained test runner: no framework, so the project opens and builds in
// Code::Blocks without extra setup. Exit code is the number of failed cases.
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "logarc/archive.hpp"
#include "logarc/lzh.hpp"
#include "logarc/template_matcher.hpp"
#include "logarc/workload.hpp"

using namespace logarc;

namespace {

int checks = 0;
struct Failure {
    std::string what;
};
#define CHECK(cond)                                                                          \
    do {                                                                                     \
        ++checks;                                                                            \
        if (!(cond)) throw Failure{std::string(#cond) + " (line " + std::to_string(__LINE__) + ")"}; \
    } while (0)

template <class F>
bool throwsCode(F f, ErrorCode code) {
    try {
        f();
    } catch (const Error& e) {
        return e.code() == code;
    }
    return false;
}

const char kPath[] = "logarc_test.tmp";
const IndexKind kAllKinds[] = {IndexKind::None, IndexKind::TokenBloom, IndexKind::TokenXor,
                               IndexKind::TokenInverted, IndexKind::GramXor};

void writeArchive(const std::string& text, const WriterOptions& opt) {
    std::istringstream in(text);
    ArchiveWriter w(kPath, opt);
    w.finish(w.appendStream(in));
}
std::string extractAll() {
    ArchiveReader r(kPath);
    std::ostringstream out;
    r.extract(out);
    return out.str();
}
std::string readFile(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream s;
    s << f.rdbuf();
    return s.str();
}

// Reference implementation: scan the original text line by line.
std::vector<std::pair<uint64_t, std::string>> scan(const std::string& text, const std::string& q, bool word) {
    std::vector<std::pair<uint64_t, std::string>> out;
    std::istringstream in(text);
    std::string line;
    for (uint64_t n = 1; std::getline(in, line); ++n)
        if (lineMatches(line, q, word)) out.emplace_back(n, line);
    return out;
}

void expectSameAsScan(const std::string& text, const std::string& q, bool word) {
    ArchiveReader r(kPath);
    std::vector<std::pair<uint64_t, std::string>> got;
    SearchOptions opt;
    opt.wholeWord = word;
    const SearchStats a = r.search(q, opt, [&](uint64_t n, std::string_view l) { got.emplace_back(n, std::string(l)); });
    const auto want = scan(text, q, word);
    CHECK(got == want);
    CHECK(a.matches == want.size());
    opt.countOnly = true;
    CHECK(r.search(q, opt, nullptr).matches == want.size());
}

std::string randomText(Rng& rng, size_t n, const std::string& alphabet) {
    std::string s;
    while (s.size() < n) s.push_back(alphabet[rng.below(alphabet.size())]);
    return s;
}

std::string serviceLog(uint64_t lines, uint64_t seed) {
    std::ostringstream s;
    writeServiceLog(s, lines, seed);
    return s.str();
}

void sharedGroupsIgnoreHexLetters() {
    CHECK(SharedDictionary::groupKey("req-ab3f00") == "req" && SharedDictionary::groupKey("req-7c01ab") == "req");
    CHECK(SharedDictionary::groupKey("blk_-160") == "blk" && SharedDictionary::groupKey("blk_160") == "blk");
    CHECK(SharedDictionary::groupKey("ab3f") == "" && SharedDictionary::groupKey("3fab") == "");
    CHECK(SharedDictionary::groupKey("pod7") == "pod");
}

// ---- cases ----

void crcKnownVector() { CHECK(crc32("123456789") == 0xCBF43926u); }

void varintRoundTrip() {
    ByteWriter w;
    const uint64_t v[] = {0, 1, 127, 128, 16383, 16384, UINT64_MAX};
    for (uint64_t x : v) w.varint(x);
    ByteReader r(w.data());
    for (uint64_t x : v) CHECK(r.varint() == x);
    for (int64_t x : {INT64_MIN, int64_t(-1), int64_t(0), INT64_MAX}) CHECK(unzigzag(zigzag(x)) == x);
    CHECK(throwsCode([&] { r.u8(); }, ErrorCode::Corrupt));
}

void lzhRoundTrip() {
    Rng rng(1);
    std::string all;
    for (int i = 0; i < 256; ++i) all.push_back(static_cast<char>(i));
    std::vector<std::string> inputs = {"", "a", "abcd", std::string(100000, 'z'), all, serviceLog(3000, 2)};
    for (size_t n : {15u, 16u, 17u, 1000u, 70000u}) {
        inputs.push_back(randomText(rng, n, "ab"));
        inputs.push_back(randomText(rng, n, all));
        inputs.push_back(randomText(rng, n, "0123456789 ,.\n"));
    }
    for (const auto& s : inputs) {
        const std::string packed = lzhCompress(s);
        CHECK(lzhDecompress(packed) == s);
        CHECK(packed.size() <= s.size() + 6);
    }
}

void lzhSkewedSymbolsHitLengthLimit() {
    // Fibonacci frequencies force an unconstrained Huffman tree deeper than the
    // 13-bit cap, which exercises the Kraft repair step.
    std::string s;
    uint32_t a = 1, b = 1;
    Rng rng(9);
    for (int i = 0; i < 24; ++i) {
        s.append(a, static_cast<char>('A' + i));
        const uint32_t c = a + b;
        a = b;
        b = c;
    }
    for (size_t i = s.size(); i > 1; --i) std::swap(s[i - 1], s[rng.below(i)]);
    CHECK(lzhDecompress(lzhCompress(s)) == s);
}

void lzhRejectsDamage() {
    const std::string good = lzhCompress(serviceLog(500, 3));
    Rng rng(4);
    int rejected = 0;
    for (int i = 0; i < 3000; ++i) {
        std::string bad = good;
        if (i % 2) bad.resize(rng.below(good.size()));
        else bad[rng.below(bad.size())] ^= static_cast<char>(1 + rng.below(255));
        try {
            lzhDecompress(bad);  // may decode to wrong bytes; must never crash
        } catch (const Error&) {
            ++rejected;
        } catch (const std::bad_alloc&) {
            ++rejected;
        }
    }
    CHECK(rejected > 1500);
}

void parserSeparatesVariables() {
    ParsedLine p;
    parseLine("Receiving block blk_-160 src: /10.0.0.1:54106", p);
    CHECK(p.pattern == std::string("Receiving block ") + kVar + " src: /" + kVar + ":" + kVar);
    CHECK(p.vars.size() == 3 && p.vars[0] == "blk_-160" && p.vars[1] == "10.0.0.1" && p.vars[2] == "54106");
    const std::string tricky = std::string("raw ") + kVar + " byte";
    parseLine(tricky, p);
    CHECK(p.vars.size() == 1 && p.vars[0] == std::string(1, kVar));
}

void columnsRoundTrip() {
    Rng rng(5);
    std::vector<std::vector<std::string>> columns = {
        {"only"}, {"same", "same", "same"}, {"", "", "x1"}, {"-0", "0", "00"}, {"007", "008", "010"},
        {"9223372036854775807", "-9223372036854775807", "5"}, {"9223372036854775808", "1"},
        {"99999999999999999999999", "1"}, {"a1", "a01", "a001"}, {"1.2.3.4", "10.20.30.40"}, {"1.2.3", "1.2"},
        {std::string(1, kVar), "1"}, {"x-5", "x--5"}};
    std::vector<std::string> ids, ips, mixed, late;
    for (int i = 0; i < 5000; ++i) {
        ids.push_back("blk_" + std::to_string(static_cast<int64_t>(rng.next())));
        ips.push_back("10.250." + std::to_string(rng.below(20)) + "." + std::to_string(rng.below(250)));
        mixed.push_back(randomText(rng, 1 + rng.below(12), "ab-_.0123"));
        late.push_back(i < 4000 ? std::to_string(i) : "n" + std::to_string(i));  // numeric only at first
    }
    columns.insert(columns.end(), {ids, ips, mixed, late});
    for (const auto& c : columns)
        for (int typed = 0; typed < 2; ++typed) {
            std::vector<std::string_view> v(c.begin(), c.end());
            ByteWriter w;
            ColumnOptions opt;
            opt.typed = typed != 0;
            encodeColumn(v, nullptr, opt, w);
            ByteReader r(w.data());
            StringColumn out;
            decodeColumn(r, v.size(), nullptr, out);
            CHECK(r.remaining() == 0 && out.size() == v.size());
            for (size_t i = 0; i < v.size(); ++i) CHECK(out[i] == v[i]);
        }
}

void typedEncodingBeatsText() {
    Rng rng(6);
    std::vector<std::string> ids;
    for (int i = 0; i < 4000; ++i) ids.push_back("blk_" + std::to_string(static_cast<int64_t>(rng.next())));
    const std::vector<std::string_view> v(ids.begin(), ids.end());
    ColumnOptions text;
    text.typed = false;
    ByteWriter a, b;
    encodeColumn(v, nullptr, ColumnOptions(), a);
    encodeColumn(v, nullptr, text, b);
    CHECK(lzhCompress(a.data()).size() < lzhCompress(b.data()).size());
}

void filtersHaveNoFalseNegatives() {
    Rng rng(7);
    for (size_t n : {0u, 1u, 2u, 10u, 1000u, 50000u}) {
        std::set<uint64_t> keys;
        while (keys.size() < n) keys.insert(rng.next());
        const std::vector<uint64_t> k(keys.begin(), keys.end());
        const std::string bloom = BloomFilter::build(k), xr = XorFilter::build(k);
        for (uint64_t x : k) CHECK(BloomFilter::mayContain(bloom, x) && XorFilter::mayContain(xr, x));
        if (n < 1000) continue;
        int fb = 0, fx = 0;
        const int trials = 100000;
        for (int i = 0; i < trials; ++i) {
            const uint64_t x = rng.next();
            fb += BloomFilter::mayContain(bloom, x);
            fx += XorFilter::mayContain(xr, x);
        }
        CHECK(fb < trials * 0.015);  // theory: 0.8%
        CHECK(fx < trials * 0.007);  // theory: 0.39%
    }
}

void invertedIndexFindsBlocks() {
    BlockIndexBuilder b(IndexKind::TokenInverted);
    b.add("alpha1"); b.add("beta2"); b.add("alpha1"); b.finishPostings(0);
    b.add("beta2"); b.finishPostings(1);
    b.add("alpha1"); b.finishPostings(2);
    const InvertedIndex ix = InvertedIndex::decode(b.encodePostings(), 3);
    CHECK((ix.blocksWith(hash64("alpha1")) == std::vector<uint32_t>{0, 2}));
    CHECK((ix.blocksWith(hash64("beta2")) == std::vector<uint32_t>{0, 1}));
    CHECK(ix.blocksWith(hash64("gamma3")).empty());
}

void templateMatcherVerdicts() {
    const std::string p = std::string("took ") + kVar + " ms on host";
    SlotStats digits;
    digits.add("0123456789");
    const std::vector<SlotStats> s{digits};
    CHECK(matchTemplate(p, s, "on host", false) == TemplateMatch::Always);
    CHECK(matchTemplate(p, s, "42 ms", false) == TemplateMatch::Maybe);
    CHECK(matchTemplate(p, s, "took 42", false) == TemplateMatch::Maybe);
    CHECK(matchTemplate(p, s, "42 sec", false) == TemplateMatch::Never);
    CHECK(matchTemplate(p, s, "took  ms", false) == TemplateMatch::Never);
    CHECK(matchTemplate(p, s, "abc", false) == TemplateMatch::Never);          // slot never held letters
    CHECK(matchTemplate(p, s, "12345678901", false) == TemplateMatch::Never);  // longer than any value
    CHECK(matchTemplate(p, s, "on host", true) == TemplateMatch::Maybe);
}

void archiveRoundTripEdgeCases() {
    std::string binary;
    for (int i = 0; i < 1024; ++i) binary.push_back(static_cast<char>(i * 7));
    const std::vector<std::string> texts = {
        "", "\n", "\n\n\n", "no newline", "one\n", "a\n\nb", "crlf 1\r\ncrlf 2\r\n", binary, binary + "\n",
        std::string(300000, '7') + "\nshort 1\n", std::string("ctl \x11 5 \x11\x11\n \x11")};
    for (const auto& t : texts)
        for (uint32_t lines : {1u, 2u, 16384u}) {
            WriterOptions opt;
            opt.linesPerBlock = lines;
            writeArchive(t, opt);
            CHECK(extractAll() == t);
            ArchiveReader(kPath).verify();
        }
}

void archiveRoundTripAllOptions() {
    const std::string text = serviceLog(6000, 11);
    for (IndexKind k : kAllKinds)
        for (int mask = 0; mask < 4; ++mask) {
            WriterOptions opt;
            opt.index = k;
            opt.linesPerBlock = 1000;
            opt.columns.typed = mask & 1;
            opt.columns.shared = mask & 2;
            writeArchive(text, opt);
            CHECK(extractAll() == text);
        }
}

// The central guarantee: indexes and pruning never change the answer.
void searchEqualsScanOnServiceLog() {
    const std::string text = serviceLog(8000, 12);
    Rng rng(13);
    for (IndexKind k : kAllKinds) {
        WriterOptions opt;
        opt.index = k;
        opt.linesPerBlock = 700;
        writeArchive(text, opt);
        for (const char* q : {"ERROR", "upstream timeout", "status=503", "gateway-pod7 ", "zzz", "latency_us=", " ", "-", "10.", "=true"})
            for (bool word : {false, true}) expectSameAsScan(text, q, word);
        for (int i = 0; i < 60; ++i) {  // random windows of the text itself
            const size_t at = rng.below(text.size() - 40), n = 1 + rng.below(30);
            std::string q = text.substr(at, n);
            q = q.substr(0, q.find('\n'));
            if (!q.empty()) expectSameAsScan(text, q, rng.below(2) != 0);
        }
    }
}

void searchEqualsScanOnRandomText() {
    Rng rng(14);
    const std::string alphabet = std::string("ab01-. :\n\n") + kVar;
    for (int round = 0; round < 60; ++round) {
        const std::string text = randomText(rng, 400, alphabet);
        WriterOptions opt;
        opt.index = kAllKinds[round % 5];
        opt.linesPerBlock = 1 + static_cast<uint32_t>(rng.below(9));
        writeArchive(text, opt);
        CHECK(extractAll() == text);
        for (int i = 0; i < 40; ++i) {
            std::string q = randomText(rng, 1 + rng.below(8), alphabet);
            q.erase(std::remove(q.begin(), q.end(), '\n'), q.end());
            if (!q.empty()) expectSameAsScan(text, q, rng.below(2) != 0);
        }
    }
}

void damagedArchivesAreRejected() {
    writeArchive(serviceLog(3000, 15), WriterOptions());
    const std::string good = readFile(kPath);
    const auto put = [](const std::string& s) {
        std::ofstream f(kPath, std::ios::binary | std::ios::trunc);
        f.write(s.data(), static_cast<std::streamsize>(s.size()));
    };
    Rng rng(16);
    for (int i = 0; i < 300; ++i) {
        std::string bad = good;
        if (i % 3 == 0) bad.resize(rng.below(good.size()));
        else bad[rng.below(bad.size())] ^= static_cast<char>(1 << rng.below(8));
        put(bad);
        CHECK(throwsCode([] { ArchiveReader(kPath).verify(); }, ErrorCode::Corrupt));
    }
    CHECK(throwsCode([] { ArchiveReader("does/not/exist"); }, ErrorCode::Io));
}

void badQueriesAreUsageErrors() {
    writeArchive("x 1\n", WriterOptions());
    ArchiveReader r(kPath);
    CHECK(throwsCode([&] { r.search("", SearchOptions(), nullptr); }, ErrorCode::Usage));
    CHECK(throwsCode([&] { r.search("a\nb", SearchOptions(), nullptr); }, ErrorCode::Usage));
}

void pruningSkipsWork() {
    const std::string text = serviceLog(20000, 17);
    WriterOptions opt;
    opt.linesPerBlock = 1000;
    opt.index = IndexKind::GramXor;
    writeArchive(text, opt);
    ArchiveReader r(kPath);
    const std::string id = text.substr(text.find("req-", text.size() / 2), 20);
    const SearchStats s = r.search(id, SearchOptions(), [](uint64_t, std::string_view) {});
    CHECK(s.matches >= 1 && s.blocksTotal == 20);
    CHECK(s.blocksScanned <= 3 && s.linesReconstructed <= 3000);
}

}  // namespace

int main() {
    const std::pair<const char*, void (*)()> cases[] = {
        {"crc32 matches the published check value", crcKnownVector},
        {"varint and zigzag round trip", varintRoundTrip},
        {"lzh round trip over varied inputs", lzhRoundTrip},
        {"lzh length-limited Huffman codes", lzhSkewedSymbolsHitLengthLimit},
        {"lzh survives 3000 damaged streams", lzhRejectsDamage},
        {"parser separates template and variables", parserSeparatesVariables},
        {"column encodings round trip", columnsRoundTrip},
        {"shared dictionary grouping", sharedGroupsIgnoreHexLetters},
        {"typed encoding smaller than text", typedEncodingBeatsText},
        {"filters: no false negatives, FPR in bounds", filtersHaveNoFalseNegatives},
        {"inverted index postings", invertedIndexFindsBlocks},
        {"template matcher verdicts", templateMatcherVerdicts},
        {"archive round trip: edge cases", archiveRoundTripEdgeCases},
        {"archive round trip: every option", archiveRoundTripAllOptions},
        {"search equals scan: service log", searchEqualsScanOnServiceLog},
        {"search equals scan: random text", searchEqualsScanOnRandomText},
        {"damaged archives are rejected", damagedArchivesAreRejected},
        {"invalid queries are usage errors", badQueriesAreUsageErrors},
        {"pruning skips unrelated blocks", pruningSkipsWork},
    };
    int failed = 0;
    for (const auto& c : cases) {
        const int before = checks;
        try {
            c.second();
            std::printf("[ ok ] %-46s %8d checks\n", c.first, checks - before);
        } catch (const Failure& f) {
            ++failed;
            std::printf("[FAIL] %-46s %s\n", c.first, f.what.c_str());
        } catch (const std::exception& e) {
            ++failed;
            std::printf("[FAIL] %-46s unexpected: %s\n", c.first, e.what());
        }
        std::fflush(stdout);
    }
    std::remove(kPath);
    std::printf("\n%d of %d cases passed, %d checks\n", int(sizeof cases / sizeof *cases) - failed,
                int(sizeof cases / sizeof *cases), checks);
    return failed;
}
