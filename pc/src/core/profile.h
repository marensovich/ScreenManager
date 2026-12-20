// Stream profiles, cable/decoder test evaluation and profile recommendation (ТЗ: "Тест кабеля и подбор профиля").
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace td {

enum class UsbMode : uint8_t { Unknown = 0, Low, Full, High, Super, SuperPlus };
const char* to_string(UsbMode m);

struct Profile {
    uint8_t id;
    uint16_t width;
    uint16_t height;
    uint8_t fps;
    uint32_t bitrate_kbps;
    double min_link_mbps;   // = bitrate * 2.5
    double max_rtt_p99_ms;
    std::string name() const;  // "1920×1200 @ 60"
};

// Ordered from highest to lowest quality.
const std::vector<Profile>& profiles();
const Profile* find_profile(uint8_t id);
const Profile* find_profile(uint16_t w, uint16_t h, uint8_t fps);

inline constexpr double kDecodeP95LimitMs = 14.0;     // 16.6 ms frame budget minus 2.6 ms margin
inline constexpr double kMinRecommendLinkMbps = 15.0;
inline constexpr double kQuickCheckTolerance = 0.30;   // quick test may differ ≤30 % from saved

struct DecodeResult {
    uint8_t profile_id = 0;
    double avg_ms = 0;
    double p95_ms = 0;
    uint32_t frames = 0;
};

struct LinkTest {
    UsbMode usb = UsbMode::Unknown;
    double throughput_mbps = 0;  // median of blocks
    double rtt_p50_ms = 0;
    double rtt_p99_ms = 0;
    std::vector<DecodeResult> decode;
    const DecodeResult* decode_for(uint8_t profile_id) const;
};

enum class WarningKind { SlowCable, SlowDecoder, UnstableRtt, FullSpeedPort, CableTooSlowForAny };

struct Warning {
    WarningKind kind;
    std::string text;  // user-facing, Russian (ТЗ wording)
};

// Warnings for running `p` given the measured link. Empty == profile is fine.
std::vector<Warning> evaluate(const Profile& p, const LinkTest& t);

// Highest profile without warnings, constrained by the tablet's screen (and decoder max size).
// Returns nullopt only when nothing passes (caller falls back to the lowest profile + warning).
std::optional<uint8_t> recommend(const LinkTest& t, uint16_t screen_w, uint16_t screen_h);

// Profiles that should get a decode test: fit the screen and pass the cable thresholds.
std::vector<uint8_t> decode_candidates(const LinkTest& t, uint16_t screen_w, uint16_t screen_h);

// Runtime watchdog (ТЗ: "если 10 с подряд FPS ниже 55 или p95 декодирования выше 16 мс").
// The decode threshold is 1.5 frame periods, not a flat 16 ms: the tablet measures decode time from the first
// slice queued to the output buffer, i.e. latency, and a pipelined decoder keeps 60 FPS with p95 ~16-18 ms
// (Snapdragon 730G at 1920x1200). Only a decoder slower than ~1.5 frames really falls behind.
class DegradationMonitor {
public:
    static constexpr double kDecodeFrames = 1.5;
    // feed once per second from STATS; fps is scaled to a 60 FPS profile, frame_ms is the profile's frame period.
    // Returns true exactly once when the condition has held for 10 s.
    bool on_stats(double fps, double decode_p95_ms, bool streaming_motion, double frame_ms = 1000.0 / 60);
    void reset() { bad_seconds_ = 0; fired_ = false; }

private:
    int bad_seconds_ = 0;
    bool fired_ = false;
};

bool quick_check_matches(double saved_mbps, double quick_mbps);

}  // namespace td
