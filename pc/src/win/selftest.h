#pragma once

#include <cstdint>
#include <string>

namespace td::win {

struct SelftestOptions {
    std::wstring output;      // GDI name; empty = primary
    double seconds = 3.0;
    std::wstring out_file;    // optional .h264 dump
    uint32_t bitrate_kbps = 25000;
    uint32_t slices = 4;
    std::string gpu;
    bool synthetic_motion = false;  // draw a moving square and encode at a fixed fps
};

// Stage-1 check without a tablet: capture an output, encode with NVENC, print timings.
// Returns process exit code.
int run_selftest(const SelftestOptions& o);

}  // namespace td::win
