// td_selftest: capture an existing monitor and encode it with NVENC — checks the hot path on a PC
// without a tablet or the virtual display driver.
//   td_selftest --to-poc0 IN.h264 OUT.h264   (debug: POC type 2 -> 0, to test --rewrite on real streams)
//   td_selftest --rewrite IN.h264 OUT.h264   (offline: run the low-latency H.264 rewriter over a file)
//   td_selftest --touch                      (inject touches and a pen into a small window of its own)
//   td_selftest --touch-window SECONDS       (only show that window and print the pointer input it gets)
//   td_selftest [--output \\.\DISPLAY1] [--seconds 3] [--out file.h264] [--kbps 25000] [--slices 4] [--gpu NVIDIA] [--motion]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include "core/h264.h"

#include "win/selftest.h"
#include "win/touch_selftest.h"
#include "win/util.h"

int main(int argc, char** argv) {
    if (argc == 4 && std::strcmp(argv[1], "--to-poc0") == 0) {  // debug: inverse conversion
        std::ifstream in(argv[2], std::ios::binary);
        std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto out = td::h264::debug_to_poc0(data);
        if (!out) {
            std::printf("to-poc0 failed\n");
            return 2;
        }
        std::ofstream(argv[3], std::ios::binary).write(reinterpret_cast<const char*>(out->data()), std::streamsize(out->size()));
        std::printf("to-poc0: %zu -> %zu bytes\n", data.size(), out->size());
        return 0;
    }
    if (argc == 4 && std::strcmp(argv[1], "--rewrite") == 0) {
        std::ifstream in(argv[2], std::ios::binary);
        std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        td::h264::LowLatencyRewriter rw(true);
        auto out = rw.process(data);
        if (!out) {
            std::printf("rewrite failed (unsupported slice)\n");
            return 2;
        }
        std::ofstream(argv[3], std::ios::binary).write(reinterpret_cast<const char*>(out->data()), std::streamsize(out->size()));
        std::printf("rewrite: %zu -> %zu bytes, poc2 %s\n", data.size(), out->size(), rw.poc2_active() ? "on" : "off");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--touch") == 0) return td::win::run_touch_selftest(0);
    if (argc == 3 && std::strcmp(argv[1], "--touch-window") == 0) return td::win::run_touch_selftest(std::atof(argv[2]));
    td::win::SelftestOptions o;
    for (int i = 1; i < argc; ++i) {
        auto arg = [&](const char* name) { return std::strcmp(argv[i], name) == 0 && i + 1 < argc; };
        if (arg("--output")) o.output = td::win::widen(argv[++i]);
        else if (arg("--seconds")) o.seconds = std::atof(argv[++i]);
        else if (arg("--out")) o.out_file = td::win::widen(argv[++i]);
        else if (arg("--raw")) o.raw_file = td::win::widen(argv[++i]);
        else if (arg("--kbps")) o.bitrate_kbps = uint32_t(std::atoi(argv[++i]));
        else if (arg("--slices")) o.slices = uint32_t(std::atoi(argv[++i]));
        else if (arg("--gpu")) o.gpu = argv[++i];
        else if (std::strcmp(argv[i], "--motion") == 0) o.synthetic_motion = true;
        else if (std::strcmp(argv[i], "--trim") == 0) o.trim = true;
        else {
            std::printf("usage: td_selftest [--output NAME] [--seconds N] [--out FILE.h264] [--raw FILE.h264] [--kbps N] [--slices N] [--gpu SUBSTR] [--motion] [--trim]\n");
            return 1;
        }
    }
    return td::win::run_selftest(o);
}
