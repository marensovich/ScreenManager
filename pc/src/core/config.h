// config.toml model: PC-wide settings + per-tablet settings (keyed by serial number).
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "profile.h"
#include "protocol.h"

namespace td {

enum class CursorMode { Hybrid, Local, Video };
enum class LockBehavior { Auto, AlwaysBlack };

struct TabletSettings {
    // Profile. width/height/fps == 0 means "use recommended".
    uint16_t width = 0, height = 0;
    uint8_t fps = 0;
    uint32_t bitrate_kbps = 0;  // 0 = profile default
    proto::Codec codec = proto::Codec::H264;
    // Display
    uint16_t refresh_hz = 60;
    bool portrait = false;
    // Latency
    CursorMode cursor = CursorMode::Hybrid;
    bool vsync_sync = true;
    uint32_t vsync_margin_us = 2500;
    bool dec_low_latency = true;
    bool dec_vendor_ext = true;
    bool dec_partial_frames = true;
    // Encoder (advanced)
    uint8_t nvenc_preset = 1;  // P1..P7
    uint8_t slices = 4;
    bool intra_refresh = true;
    uint8_t vbv_frames = 1;
    // Input
    bool touch = true;  // touches and stylus of the tablet act in Windows
    // Lock
    LockBehavior lock = LockBehavior::Auto;
    uint8_t blank_brightness = 0;  // percent; 0 = minimum
    // Debug
    bool stats_overlay = false;
    bool debug_logs = false;
};

struct SavedTest {
    bool valid = false;
    LinkTest link;
    uint8_t recommended = 0;  // profile id, 0 = none
    int64_t timestamp = 0;    // unix seconds
};

struct TabletConfig {
    std::string serial;
    std::string model;
    TabletSettings settings;
    SavedTest test;
};

struct AppConfig {
    bool autostart = true;
    std::string adb_path;  // empty = auto (next to exe, PATH, %LOCALAPPDATA%\Android\Sdk)
    std::string gpu;       // adapter description substring; empty = first NVIDIA
    uint16_t port = proto::kDefaultPort;
    uint32_t reconnect_wait_ms = 3000;
    std::string log_level = "warn";  // error | warn | info | debug
    std::string vdisplay = "sudovda";  // sudovda | none (stream an existing output, dev/prototype only)
    std::string dev_output;            // with vdisplay = "none": GDI name like \\.\DISPLAY1 (empty = primary)
    std::string apk_package = "app.screenmanager";

    std::map<std::string, TabletConfig> tablets;

    TabletConfig& tablet(const std::string& serial);

    static AppConfig from_toml(const std::string& text, std::string* error = nullptr);
    std::string to_toml() const;
};

// Settings <-> SETTINGS message key/values.
proto::KeyValues settings_to_kv(const TabletSettings& s, const Profile& effective);

struct SettingsChange {
    bool profile_changed = false;   // resolution/fps -> re-create monitor + encoder
    bool encoder_changed = false;   // bitrate/codec/slices... -> re-init encoder only
    bool display_changed = false;   // refresh / orientation
    bool touch_changed = false;     // touch input switched on or off
    std::vector<std::string> errors;
};
SettingsChange apply_settings(TabletSettings& s, const proto::KeyValues& kv);

// The profile actually used: user's choice if set and valid, else recommended, else safest.
Profile effective_profile(const TabletSettings& s, const SavedTest& t);

proto::KeyValues test_to_kv(const SavedTest& t, uint16_t screen_w, uint16_t screen_h);

}  // namespace td
