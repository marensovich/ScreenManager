#include "config.h"

#include <algorithm>
#include <charconv>
#include <cstdio>

#include "toml.h"

namespace td {

namespace {

const char* cursor_str(CursorMode m) {
    switch (m) {
        case CursorMode::Local: return "local";
        case CursorMode::Video: return "video";
        default: return "hybrid";
    }
}
std::optional<CursorMode> parse_cursor(const std::string& s) {
    if (s == "hybrid") return CursorMode::Hybrid;
    if (s == "local") return CursorMode::Local;
    if (s == "video") return CursorMode::Video;
    return std::nullopt;
}
const char* lock_str(LockBehavior l) { return l == LockBehavior::AlwaysBlack ? "black" : "auto"; }
const char* codec_str(proto::Codec c) { return c == proto::Codec::HEVC ? "hevc" : "h264"; }

std::optional<int64_t> to_int(const std::string& s) {
    int64_t v = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size()) return std::nullopt;
    return v;
}
std::optional<bool> to_bool(const std::string& s) {
    if (s == "1" || s == "true") return true;
    if (s == "0" || s == "false") return false;
    return std::nullopt;
}
std::string b(bool v) { return v ? "1" : "0"; }

std::string fnum(double v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.3f", v);
    return buf;
}

}  // namespace

TabletConfig& AppConfig::tablet(const std::string& serial) {
    auto& t = tablets[serial];
    t.serial = serial;
    return t;
}

AppConfig AppConfig::from_toml(const std::string& text, std::string* error) {
    AppConfig c;
    auto doc = toml::Document::parse(text, error);
    if (!doc) return c;
    const std::vector<std::string> pc = {"pc"};
    c.autostart = doc->get_bool(pc, "autostart", c.autostart);
    c.adb_path = doc->get_string(pc, "adb_path", c.adb_path);
    c.gpu = doc->get_string(pc, "gpu", c.gpu);
    c.port = static_cast<uint16_t>(doc->get_int(pc, "port", c.port));
    c.reconnect_wait_ms = static_cast<uint32_t>(doc->get_int(pc, "reconnect_wait_ms", c.reconnect_wait_ms));
    c.log_level = doc->get_string(pc, "log_level", c.log_level);
    c.vdisplay = doc->get_string(pc, "vdisplay", c.vdisplay);
    c.dev_output = doc->get_string(pc, "dev_output", c.dev_output);
    c.apk_package = doc->get_string(pc, "apk_package", c.apk_package);

    for (auto& path : doc->tables()) {
        if (path.size() != 2 || path[0] != "tablet") continue;
        auto& t = c.tablet(path[1]);
        auto& s = t.settings;
        const auto& p = path;
        t.model = doc->get_string(p, "model");
        s.width = uint16_t(doc->get_int(p, "width", 0));
        s.height = uint16_t(doc->get_int(p, "height", 0));
        s.fps = uint8_t(doc->get_int(p, "fps", 0));
        s.bitrate_kbps = uint32_t(doc->get_int(p, "bitrate_kbps", 0));
        s.codec = doc->get_string(p, "codec", "h264") == "hevc" ? proto::Codec::HEVC : proto::Codec::H264;
        s.refresh_hz = uint16_t(doc->get_int(p, "refresh_hz", 60));
        s.portrait = doc->get_bool(p, "portrait", false);
        s.cursor = parse_cursor(doc->get_string(p, "cursor", "hybrid")).value_or(CursorMode::Hybrid);
        s.vsync_sync = doc->get_bool(p, "vsync_sync", true);
        s.vsync_margin_us = uint32_t(doc->get_int(p, "vsync_margin_us", 2500));
        s.dec_low_latency = doc->get_bool(p, "dec_low_latency", true);
        s.dec_vendor_ext = doc->get_bool(p, "dec_vendor_ext", true);
        s.dec_partial_frames = doc->get_bool(p, "dec_partial_frames", true);
        s.nvenc_preset = uint8_t(doc->get_int(p, "nvenc_preset", 1));
        s.slices = uint8_t(doc->get_int(p, "slices", 4));
        s.intra_refresh = doc->get_bool(p, "intra_refresh", true);
        s.vbv_frames = uint8_t(doc->get_int(p, "vbv_frames", 1));
        s.touch = doc->get_bool(p, "touch", true);
        s.lock = doc->get_string(p, "lock", "auto") == "black" ? LockBehavior::AlwaysBlack : LockBehavior::Auto;
        s.blank_brightness = uint8_t(doc->get_int(p, "blank_brightness", 0));
        s.stats_overlay = doc->get_bool(p, "stats_overlay", false);
        s.debug_logs = doc->get_bool(p, "debug_logs", false);

        auto tp = std::vector<std::string>{"tablet", path[1], "test"};
        if (doc->get(tp, "throughput_mbps")) {
            auto& st = t.test;
            st.valid = true;
            st.link.usb = static_cast<UsbMode>(doc->get_int(tp, "usb_mode", 0));
            st.link.throughput_mbps = doc->get_double(tp, "throughput_mbps");
            st.link.rtt_p50_ms = doc->get_double(tp, "rtt_p50_ms");
            st.link.rtt_p99_ms = doc->get_double(tp, "rtt_p99_ms");
            st.recommended = uint8_t(doc->get_int(tp, "recommended", 0));
            st.timestamp = doc->get_int(tp, "timestamp", 0);
            for (auto& prof : profiles()) {
                std::string k = "decode_p95_ms_" + std::to_string(prof.id);
                if (doc->get(tp, k)) {
                    DecodeResult d;
                    d.profile_id = prof.id;
                    d.p95_ms = doc->get_double(tp, k);
                    d.avg_ms = doc->get_double(tp, "decode_avg_ms_" + std::to_string(prof.id));
                    d.frames = uint32_t(doc->get_int(tp, "decode_frames_" + std::to_string(prof.id), 0));
                    st.link.decode.push_back(d);
                }
            }
        }
    }
    return c;
}

std::string AppConfig::to_toml() const {
    toml::Document d;
    const std::vector<std::string> pc = {"pc"};
    d.set(pc, "autostart", autostart);
    d.set(pc, "adb_path", adb_path);
    d.set(pc, "gpu", gpu);
    d.set(pc, "port", int64_t(port));
    d.set(pc, "reconnect_wait_ms", int64_t(reconnect_wait_ms));
    d.set(pc, "log_level", log_level);
    d.set(pc, "vdisplay", vdisplay);
    d.set(pc, "dev_output", dev_output);
    d.set(pc, "apk_package", apk_package);
    for (auto& [serial, t] : tablets) {
        std::vector<std::string> p = {"tablet", serial};
        auto& s = t.settings;
        d.set(p, "model", t.model);
        d.set(p, "width", int64_t(s.width));
        d.set(p, "height", int64_t(s.height));
        d.set(p, "fps", int64_t(s.fps));
        d.set(p, "bitrate_kbps", int64_t(s.bitrate_kbps));
        d.set(p, "codec", std::string(codec_str(s.codec)));
        d.set(p, "refresh_hz", int64_t(s.refresh_hz));
        d.set(p, "portrait", s.portrait);
        d.set(p, "cursor", std::string(cursor_str(s.cursor)));
        d.set(p, "vsync_sync", s.vsync_sync);
        d.set(p, "vsync_margin_us", int64_t(s.vsync_margin_us));
        d.set(p, "dec_low_latency", s.dec_low_latency);
        d.set(p, "dec_vendor_ext", s.dec_vendor_ext);
        d.set(p, "dec_partial_frames", s.dec_partial_frames);
        d.set(p, "nvenc_preset", int64_t(s.nvenc_preset));
        d.set(p, "slices", int64_t(s.slices));
        d.set(p, "intra_refresh", s.intra_refresh);
        d.set(p, "vbv_frames", int64_t(s.vbv_frames));
        d.set(p, "touch", s.touch);
        d.set(p, "lock", std::string(lock_str(s.lock)));
        d.set(p, "blank_brightness", int64_t(s.blank_brightness));
        d.set(p, "stats_overlay", s.stats_overlay);
        d.set(p, "debug_logs", s.debug_logs);
        if (t.test.valid) {
            auto tp = std::vector<std::string>{"tablet", serial, "test"};
            auto& l = t.test.link;
            d.set(tp, "usb_mode", int64_t(l.usb));
            d.set(tp, "throughput_mbps", l.throughput_mbps);
            d.set(tp, "rtt_p50_ms", l.rtt_p50_ms);
            d.set(tp, "rtt_p99_ms", l.rtt_p99_ms);
            d.set(tp, "recommended", int64_t(t.test.recommended));
            d.set(tp, "timestamp", t.test.timestamp);
            for (auto& r : l.decode) {
                auto id = std::to_string(r.profile_id);
                d.set(tp, "decode_avg_ms_" + id, r.avg_ms);
                d.set(tp, "decode_p95_ms_" + id, r.p95_ms);
                d.set(tp, "decode_frames_" + id, int64_t(r.frames));
            }
        }
    }
    return "# ScreenManager configuration. Edited by the service; tablet settings are changed from the tablet app.\n" +
           d.serialize();
}

Profile effective_profile(const TabletSettings& s, const SavedTest& t) {
    if (s.width && s.height && s.fps) {
        if (auto p = find_profile(s.width, s.height, s.fps)) {
            Profile r = *p;
            if (s.bitrate_kbps) r.bitrate_kbps = s.bitrate_kbps;
            return r;
        }
    }
    const Profile* p = t.valid && t.recommended ? find_profile(t.recommended) : nullptr;
    if (!p) p = find_profile(2);  // 1920×1200@60 – default
    Profile r = *p;
    if (s.bitrate_kbps) r.bitrate_kbps = s.bitrate_kbps;
    return r;
}

proto::KeyValues settings_to_kv(const TabletSettings& s, const Profile& e) {
    return {
        {"profile", std::to_string(e.id)},
        {"width", std::to_string(e.width)},
        {"height", std::to_string(e.height)},
        {"fps", std::to_string(e.fps)},
        {"bitrate_kbps", std::to_string(e.bitrate_kbps)},
        {"profile_auto", b(s.width == 0)},
        {"codec", codec_str(s.codec)},
        {"refresh_hz", std::to_string(s.refresh_hz)},
        {"portrait", b(s.portrait)},
        {"cursor", cursor_str(s.cursor)},
        {"vsync_sync", b(s.vsync_sync)},
        {"vsync_margin_us", std::to_string(s.vsync_margin_us)},
        {"dec_low_latency", b(s.dec_low_latency)},
        {"dec_vendor_ext", b(s.dec_vendor_ext)},
        {"dec_partial_frames", b(s.dec_partial_frames)},
        {"nvenc_preset", std::to_string(s.nvenc_preset)},
        {"slices", std::to_string(s.slices)},
        {"intra_refresh", b(s.intra_refresh)},
        {"vbv_frames", std::to_string(s.vbv_frames)},
        {"touch", b(s.touch)},
        {"lock", lock_str(s.lock)},
        {"blank_brightness", std::to_string(s.blank_brightness)},
        {"stats_overlay", b(s.stats_overlay)},
        {"debug_logs", b(s.debug_logs)},
    };
}

SettingsChange apply_settings(TabletSettings& s, const proto::KeyValues& kv) {
    SettingsChange ch;
    auto err = [&](const std::string& k, const std::string& v) { ch.errors.push_back(k + "=" + v); };
    for (auto& [k, v] : kv) {
        auto i = to_int(v);
        auto bl = to_bool(v);
        auto int_in = [&](int64_t lo, int64_t hi) { return i && *i >= lo && *i <= hi; };
        if (k == "profile") {
            // "0" = auto (recommended)
            if (!i) { err(k, v); continue; }
            if (*i == 0) {
                if (s.width) ch.profile_changed = true;
                s.width = s.height = 0;
                s.fps = 0;
            } else if (auto p = find_profile(uint8_t(*i))) {
                if (s.width != p->width || s.height != p->height || s.fps != p->fps) ch.profile_changed = true;
                s.width = p->width;
                s.height = p->height;
                s.fps = p->fps;
            } else err(k, v);
        } else if (k == "bitrate_kbps") {
            if (int_in(0, 150000)) { s.bitrate_kbps = uint32_t(*i); ch.encoder_changed = true; } else err(k, v);
        } else if (k == "codec") {
            if (v == "h264" || v == "hevc") {
                auto c = v == "hevc" ? proto::Codec::HEVC : proto::Codec::H264;
                if (c != s.codec) ch.encoder_changed = true;
                s.codec = c;
            } else err(k, v);
        } else if (k == "refresh_hz") {
            if (i && (*i == 60 || *i == 120)) {
                if (s.refresh_hz != *i) ch.display_changed = true;
                s.refresh_hz = uint16_t(*i);
            } else err(k, v);
        } else if (k == "portrait") {
            if (bl) { if (s.portrait != *bl) ch.display_changed = true; s.portrait = *bl; } else err(k, v);
        } else if (k == "cursor") {
            if (auto c = parse_cursor(v)) s.cursor = *c; else err(k, v);
        } else if (k == "vsync_sync") {
            if (bl) s.vsync_sync = *bl; else err(k, v);
        } else if (k == "vsync_margin_us") {
            if (int_in(0, 16000)) s.vsync_margin_us = uint32_t(*i); else err(k, v);
        } else if (k == "dec_low_latency") {
            if (bl) { s.dec_low_latency = *bl; ch.encoder_changed = true; } else err(k, v);
        } else if (k == "dec_vendor_ext") {
            if (bl) { s.dec_vendor_ext = *bl; ch.encoder_changed = true; } else err(k, v);
        } else if (k == "dec_partial_frames") {
            if (bl) { s.dec_partial_frames = *bl; ch.encoder_changed = true; } else err(k, v);
        } else if (k == "nvenc_preset") {
            if (int_in(1, 7)) { s.nvenc_preset = uint8_t(*i); ch.encoder_changed = true; } else err(k, v);
        } else if (k == "slices") {
            if (int_in(1, 16)) { s.slices = uint8_t(*i); ch.encoder_changed = true; } else err(k, v);
        } else if (k == "intra_refresh") {
            if (bl) { s.intra_refresh = *bl; ch.encoder_changed = true; } else err(k, v);
        } else if (k == "vbv_frames") {
            if (int_in(1, 10)) { s.vbv_frames = uint8_t(*i); ch.encoder_changed = true; } else err(k, v);
        } else if (k == "touch") {
            if (bl) { ch.touch_changed = s.touch != *bl; s.touch = *bl; } else err(k, v);
        } else if (k == "lock") {
            if (v == "auto") s.lock = LockBehavior::Auto;
            else if (v == "black") s.lock = LockBehavior::AlwaysBlack;
            else err(k, v);
        } else if (k == "blank_brightness") {
            if (int_in(0, 100)) s.blank_brightness = uint8_t(*i); else err(k, v);
        } else if (k == "stats_overlay") {
            if (bl) s.stats_overlay = *bl; else err(k, v);
        } else if (k == "debug_logs") {
            if (bl) s.debug_logs = *bl; else err(k, v);
        } else if (k == "reset") {
            s = TabletSettings{};
            ch.profile_changed = ch.encoder_changed = ch.display_changed = true;
        }
        // unknown keys are ignored for forward compatibility
    }
    return ch;
}

proto::KeyValues test_to_kv(const SavedTest& t, uint16_t sw, uint16_t sh) {
    proto::KeyValues kv;
    kv.emplace_back("valid", b(t.valid));
    if (!t.valid) return kv;
    auto& l = t.link;
    kv.emplace_back("usb_mode", to_string(l.usb));
    kv.emplace_back("usb_full_speed", b(l.usb == UsbMode::Full || l.usb == UsbMode::Low));
    kv.emplace_back("throughput_mbps", fnum(l.throughput_mbps));
    kv.emplace_back("rtt_p50_ms", fnum(l.rtt_p50_ms));
    kv.emplace_back("rtt_p99_ms", fnum(l.rtt_p99_ms));
    kv.emplace_back("recommended", std::to_string(t.recommended));
    kv.emplace_back("timestamp", std::to_string(t.timestamp));
    for (auto& p : profiles()) {
        auto id = std::to_string(p.id);
        kv.emplace_back("profile." + id + ".name", p.name());
        bool fits = (std::max(sw, sh) >= p.width && std::min(sw, sh) >= p.height) || sw == 0;
        kv.emplace_back("profile." + id + ".available", b(fits));
        if (auto d = l.decode_for(p.id)) {
            kv.emplace_back("profile." + id + ".decode_avg_ms", fnum(d->avg_ms));
            kv.emplace_back("profile." + id + ".decode_p95_ms", fnum(d->p95_ms));
        }
        std::string warn;
        for (auto& w : evaluate(p, l)) {
            if (!warn.empty()) warn += "\n";
            warn += w.text;
        }
        kv.emplace_back("profile." + id + ".warnings", warn);
    }
    if (l.throughput_mbps > 0 && l.throughput_mbps < kMinRecommendLinkMbps)
        kv.emplace_back("cable_advice",
                        "Скорость кабеля ниже 15 Мбит/с: ни один профиль не рекомендуется. "
                        "Замените кабель или подключите планшет к другому порту.");
    return kv;
}

}  // namespace td
