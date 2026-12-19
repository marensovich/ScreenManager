// Synthetic test scene for the decoder test (ТЗ: "прокрутка текста и движущийся градиент"), encoded with
// the same NVENC settings the stream would use for the profile.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "capture.h"
#include "core/profile.h"
#include "nvenc.h"

namespace td::win {

struct TestClip {
    std::vector<uint8_t> csd;                  // SPS+PPS
    std::vector<std::vector<uint8_t>> frames;  // access units, first is IDR
};

std::optional<TestClip> encode_test_clip(const GpuContext& gpu, const Profile& p, const EncoderParams& base,
                                         double seconds, std::string* err);

}  // namespace td::win
