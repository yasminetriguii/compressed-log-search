// Rebuilds raw HDFS log lines from the structured CSV published with loglizer:
//   LineId,Date,Time,Pid,Level,Component,Content,EventId,EventTemplate
// becomes "Date Time Pid Level Component: Content".
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {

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
