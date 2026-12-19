#pragma once

#include <cstdint>
#include <string>

namespace td::win {

struct SelftestOptions {
    std::wstring output;      // GDI name; empty = primary
    double seconds = 3.0;
    std::wstring out_file;    // optional .h264 dump
    std::wstring raw_file;  // NVENC output before the low-latency rewrite (for comparison)
    uint32_t bitrate_kbps = 25000;
    uint32_t slices = 4;
    std::string gpu;
    bool trim = false;              // trim the working set once after start-up (as the service does)
    bool synthetic_motion = false;  // draw a moving square and encode at a fixed fps
};

// Stage-1 check without a tablet: capture an output, encode with NVENC, print timings.
// Returns process exit code.
int run_selftest(const SelftestOptions& o);

}  // namespace td::win
