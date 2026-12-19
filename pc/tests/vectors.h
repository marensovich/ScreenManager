// Golden protocol samples shared with the Android tests through protocol/testvectors/vectors.txt.
// The Kotlin test (android/app/src/test/.../GoldenVectorsTest.kt) builds the same messages with the
// same values; both sides must produce byte-identical output.
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "core/protocol.h"

namespace vectors {

using namespace td::proto;

inline std::vector<std::pair<std::string, std::vector<uint8_t>>> all() {
    std::vector<std::pair<std::string, std::vector<uint8_t>>> v;

    Hello h;
    h.serial = "HA1B2C3D";
    h.model = "Lenovo TB-J706F";
    h.android_sdk = 30;
    h.screen_width = 2560;
    h.screen_height = 1600;
    h.refresh_centihz = 6000;
    h.decoders.push_back({"c2.qti.avc.decoder", Codec::H264, 7, 4096, 2160});
    h.decoders.push_back({"c2.qti.hevc.decoder", Codec::HEVC, 3, 4096, 2160});
    v.emplace_back("hello", encode(h));

    v.emplace_back("settings", encode_settings({{"profile", "2"}, {"cursor", "hybrid"}, {"slices", "4"}}));
    v.emplace_back("test_report", encode_test_report({{"valid", "1"}, {"recommended", "2"}}));

    static const uint8_t payload[] = {1, 2, 3, 4, 5};
    v.emplace_back("speedtest_data", encode(SpeedtestData{3, 7, 16, payload}));
    v.emplace_back("speedtest_result", encode(SpeedtestResult{2, 16777216, 1234567}));

    DecodeTestBegin dtb;
    dtb.profile_id = 2;
    dtb.width = 1920;
    dtb.height = 1200;
    dtb.fps = 60;
    dtb.frame_count = 120;
    dtb.csd = {0, 0, 0, 1, 0x67, 0x64, 0, 0x28};
    v.emplace_back("decode_test_begin", encode(dtb));
    static const uint8_t au[] = {0, 0, 0, 1, 0x65, 0x88};
    v.emplace_back("decode_test_frame", encode_decode_frame(2, 5, au));
    v.emplace_back("decode_test_end", encode_decode_end(2));
    v.emplace_back("decode_test_result", encode(DecodeTestResult{2, 7800, 11250, 120, 0}));

    Config c;
    c.codec = Codec::H264;
    c.width = 1920;
    c.height = 1200;
    c.fps = 60;
    c.bitrate_kbps = 25000;
    c.decoder_flags = Config::kLowLatency | Config::kVendorLowLatency;
    c.csd = {0, 0, 0, 1, 0x67, 0x64, 0, 0x28, 0, 0, 0, 1, 0x68, 0xee};
    v.emplace_back("config", encode(c));

    VideoHeader vh;
    vh.pts_us = 123456789012ull;
    vh.frame_id = 42;
    vh.slice = 1;
    vh.slices = 4;
    vh.frame_flags = kFrameKey;
    vh.encode_us = 2100;
    vh.send_us = 150;
    static const uint8_t slice[] = {0, 0, 0, 1, 0x65, 0xb8, 0x00};
    v.emplace_back("video", encode_video(vh, slice));

    v.emplace_back("cursor_pos", encode(CursorPos{-5, 900, 1, 1}));
    CursorShape cs;
    cs.width = 2;
    cs.height = 1;
    cs.hot_x = 0;
    cs.hot_y = 0;
    cs.rgba = {255, 255, 255, 255, 0, 0, 0, 128};
    v.emplace_back("cursor_shape", encode(cs));
    v.emplace_back("blank_on", encode_blank(true));
    v.emplace_back("idr_request", frame_empty(MsgType::IdrRequest));
    v.emplace_back("vsync", encode(Vsync{987654321000ull, 16666667}));
    v.emplace_back("stats", encode(Stats{5990, 8100, 11900, 1, 60, 2300}));
    v.emplace_back("notify", encode(Notify{NotifyLevel::Warning, "Снизьте профиль"}));
    v.emplace_back("command", encode_command(CommandId::Retest));
    v.emplace_back("ping", encode_ping(1000000000ull));
    v.emplace_back("pong", encode(Pong{1000000000ull, 5000000000ull}));
    v.emplace_back("bye", encode_bye(ByeReason::ScreenOff));
    v.emplace_back("touch", encode(Touch{1, 0, 100, 200, 512}));
    return v;
}

inline std::string hex(const std::vector<uint8_t>& b) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (uint8_t x : b) {
        s += d[x >> 4];
        s += d[x & 15];
    }
    return s;
}

}  // namespace vectors
