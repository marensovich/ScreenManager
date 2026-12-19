// td_selftest: capture an existing monitor and encode it with NVENC — checks the hot path on a PC
// without a tablet or the virtual display driver.
//   td_selftest [--output \\.\DISPLAY1] [--seconds 3] [--out file.h264] [--kbps 25000] [--slices 4] [--gpu NVIDIA] [--motion]
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "win/selftest.h"
#include "win/util.h"

int main(int argc, char** argv) {
    td::win::SelftestOptions o;
    for (int i = 1; i < argc; ++i) {
        auto arg = [&](const char* name) { return std::strcmp(argv[i], name) == 0 && i + 1 < argc; };
        if (arg("--output")) o.output = td::win::widen(argv[++i]);
        else if (arg("--seconds")) o.seconds = std::atof(argv[++i]);
        else if (arg("--out")) o.out_file = td::win::widen(argv[++i]);
        else if (arg("--kbps")) o.bitrate_kbps = uint32_t(std::atoi(argv[++i]));
        else if (arg("--slices")) o.slices = uint32_t(std::atoi(argv[++i]));
        else if (arg("--gpu")) o.gpu = argv[++i];
        else if (std::strcmp(argv[i], "--motion") == 0) o.synthetic_motion = true;
        else {
            std::printf("usage: td_selftest [--output NAME] [--seconds N] [--out FILE.h264] [--kbps N] [--slices N] [--gpu SUBSTR] [--motion]\n");
            return 1;
        }
    }
    return td::win::run_selftest(o);
}
