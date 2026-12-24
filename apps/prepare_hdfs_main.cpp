// Rebuilds raw HDFS log lines from the structured CSV published with loglizer:
//   LineId,Date,Time,Pid,Level,Component,Content,EventId,EventTemplate
// becomes "Date Time Pid Level Component: Content". On Windows the CSV is
// downloaded first when it is missing; elsewhere use scripts/fetch_data.sh.
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

const char kUrl[] =
    "https://raw.githubusercontent.com/logpai/loglizer/master/data/HDFS/HDFS_100k.log_structured.csv";

bool fetchIfMissing(const std::string& path) {
    if (std::ifstream(path)) return true;
#ifdef _WIN32
    // urlmon is resolved at run time so the project needs no extra linker setting.
    CreateDirectoryA("data", nullptr);
    using Download = HRESULT(WINAPI*)(void*, LPCSTR, LPCSTR, DWORD, void*);
    const HMODULE lib = LoadLibraryA("urlmon.dll");
    if (!lib) return false;
    const auto fn = reinterpret_cast<Download>(reinterpret_cast<void*>(GetProcAddress(lib, "URLDownloadToFileA")));
    std::printf("downloading %s\n", kUrl);
    return fn && fn(nullptr, kUrl, path.c_str(), 0, nullptr) == S_OK;
#else
    std::fprintf(stderr, "missing %s; download it from %s\n", path.c_str(), kUrl);
    return false;
#endif
}

// RFC 4180 record reader: handles quoted fields, doubled quotes, embedded newlines.
bool readRecord(std::istream& in, std::vector<std::string>& fields) {
    fields.assign(1, std::string());
    bool quoted = false, any = false;
    for (int c; (c = in.get()) != EOF;) {
        any = true;
        if (quoted) {
            if (c != '"') fields.back().push_back(static_cast<char>(c));
            else if (in.peek() == '"') fields.back().push_back(static_cast<char>(in.get()));
            else quoted = false;
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            fields.emplace_back();
        } else if (c == '\n') {
            return true;
        } else if (c != '\r') {
            fields.back().push_back(static_cast<char>(c));
        }
    }
    return any;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string source = argc > 1 ? argv[1] : "data/HDFS_100k.log_structured.csv";
    const std::string target = argc > 2 ? argv[2] : "data/HDFS_100k.log";
    if (!fetchIfMissing(source)) {
        std::fprintf(stderr, "no input data\n");
        return 3;
    }
    std::ifstream in(source, std::ios::binary);
    std::ofstream out(target, std::ios::binary);
    if (!in || !out) {
        std::fprintf(stderr, "cannot open %s\n", !in ? source.c_str() : target.c_str());
        return 3;
    }
    std::vector<std::string> f;
    readRecord(in, f);  // header
    unsigned long lines = 0, skipped = 0;
    while (readRecord(in, f)) {
        if (f.size() != 9) {
            ++skipped;
            continue;
        }
        out << f[1] << ' ' << f[2] << ' ' << f[3] << ' ' << f[4] << ' ' << f[5] << ": " << f[6] << '\n';
        ++lines;
    }
    std::printf("%s: %lu lines written, %lu malformed records skipped\n", target.c_str(), lines, skipped);
    return out ? 0 : 3;
}
