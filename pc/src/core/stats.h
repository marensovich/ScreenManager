#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace td {

// Percentile with nearest-rank method; p in [0,100]. Copies the input.
inline double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    if (p <= 0) return v.front();
    if (p >= 100) return v.back();
    size_t rank = static_cast<size_t>(std::ceil(p / 100.0 * double(v.size())));
    if (rank == 0) rank = 1;
    return v[rank - 1];
}

inline double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

inline double mean(const std::vector<double>& v) {
    if (v.empty()) return 0;
    double s = 0;
    for (double x : v) s += x;
    return s / double(v.size());
}

// Clock offset estimation from PING/PONG (NTP-style, keeps the sample with the lowest RTT).
class ClockSync {
public:
    // t0: local send, t1: peer time at answer, t2: local receive (all ns)
    void add(uint64_t t0, uint64_t t1, uint64_t t2) {
        if (t2 < t0) return;
        uint64_t rtt = t2 - t0;
        int64_t offset = int64_t(t1) - int64_t(t0 + rtt / 2);  // peer - local
        last_rtt_ns_ = rtt;
        if (samples_ == 0 || rtt <= best_rtt_ns_ * 2) {
            // exponential smoothing biased to low-RTT samples
            if (samples_ == 0 || rtt < best_rtt_ns_) best_rtt_ns_ = rtt;
            offset_ns_ = samples_ == 0 ? offset : (offset_ns_ * 7 + offset) / 8;
            ++samples_;
        }
    }
    bool valid() const { return samples_ > 0; }
    int64_t offset_ns() const { return offset_ns_; }  // peer = local + offset
    uint64_t last_rtt_ns() const { return last_rtt_ns_; }
    uint64_t best_rtt_ns() const { return best_rtt_ns_; }
    uint64_t to_peer(uint64_t local_ns) const { return uint64_t(int64_t(local_ns) + offset_ns_); }
    uint64_t to_local(uint64_t peer_ns) const { return uint64_t(int64_t(peer_ns) - offset_ns_); }

private:
    int64_t offset_ns_ = 0;
    uint64_t best_rtt_ns_ = 0;
    uint64_t last_rtt_ns_ = 0;
    int samples_ = 0;
};

}  // namespace td
