#include "logarc/workload.hpp"

#include <cstdio>
#include <vector>

namespace logarc {

void writeServiceLog(std::ostream& out, uint64_t lines, uint64_t seed) {
    static const char* const kServices[] = {"gateway", "auth", "search", "checkout", "inventory", "billing", "ranking", "profile"};
    static const char* const kRoutes[] = {"/v1/items", "/v1/cart", "/v2/search", "/v1/login", "/v1/orders"};
    struct Request {
        uint64_t id;
        unsigned step, service, route, client;
    };
    Rng rng(seed);
    std::vector<Request> live(64);
    const auto fresh = [&](Request& r) {
        r.id = rng.next();
        r.step = 0;
        r.service = static_cast<unsigned>(rng.below(8) & rng.below(8));  // skewed towards 0
        r.route = static_cast<unsigned>(rng.below(5));
        r.client = static_cast<unsigned>(rng.below(4096));
    };
    for (Request& r : live) fresh(r);
    uint64_t us = 0;
    char buf[320];
    for (uint64_t i = 0; i < lines; ++i) {
        us += rng.below(900);
        Request& r = live[rng.below(live.size())];
        const uint64_t s = us / 1000000;
        int n = std::snprintf(buf, sizeof buf, "2026-03-%02u %02u:%02u:%02u.%06u ", unsigned(1 + s / 86400 % 28),
                              unsigned(s / 3600 % 24), unsigned(s / 60 % 60), unsigned(s % 60), unsigned(us % 1000000));
        char* p = buf + n;
        const size_t room = sizeof buf - static_cast<size_t>(n);
        const char* svc = kServices[r.service];
        const unsigned long long id = r.id;
        const unsigned pod = unsigned(rng.below(40));
        const unsigned long long latency = 120 + (rng.below(4000) * rng.below(4000)) / (1 + rng.below(4000));
        switch (r.step++) {
            case 0: n = std::snprintf(p, room, "INFO %s-pod%u accepted request req-%016llx from 10.%u.%u.%u:%u route=%s", svc, pod, id, r.client >> 8, r.client & 255, unsigned(rng.below(250)), unsigned(1024 + rng.below(60000)), kRoutes[r.route]); break;
            case 1: n = std::snprintf(p, room, "DEBUG %s-pod%u cache lookup req-%016llx key=item:%u hit=%s", svc, pod, id, unsigned(rng.below(100000)), rng.below(4) ? "true" : "false"); break;
            case 2: n = std::snprintf(p, room, "INFO %s-pod%u rpc call req-%016llx peer=%s-pod%u latency_us=%llu", svc, pod, id, kServices[rng.below(8)], unsigned(rng.below(40)), latency); break;
            case 3:
                if (rng.below(200) == 0) n = std::snprintf(p, room, "ERROR %s-pod%u upstream timeout req-%016llx after %u ms, attempt %u", svc, pod, id, unsigned(1000 + rng.below(4000)), unsigned(1 + rng.below(3)));
                else n = std::snprintf(p, room, "DEBUG %s-pod%u db query req-%016llx rows=%u shard=%u", svc, pod, id, unsigned(rng.below(500)), unsigned(rng.below(16)));
                break;
            default:
                n = std::snprintf(p, room, "INFO %s-pod%u completed request req-%016llx status=%u bytes=%u latency_us=%llu", svc, pod, id, rng.below(50) ? 200u : 503u, unsigned(rng.below(65536)), latency * 3);
                fresh(r);
        }
        out.write(buf, (p - buf) + n);
        out.put('\n');
    }
}

}  // namespace logarc
