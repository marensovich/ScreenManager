#include "profile.h"

#include <cmath>
#include <cstdio>

namespace td {

const char* to_string(UsbMode m) {
    switch (m) {
        case UsbMode::Low: return "USB 1.0 Low Speed (1,5 Мбит/с)";
        case UsbMode::Full: return "USB 1.1 Full Speed (12 Мбит/с)";
        case UsbMode::High: return "USB 2.0 High Speed (480 Мбит/с)";
        case UsbMode::Super: return "USB 3.x SuperSpeed (5 Гбит/с)";
        case UsbMode::SuperPlus: return "USB 3.x SuperSpeed+ (10+ Гбит/с)";
        default: return "неизвестно";
    }
}

std::string Profile::name() const {
    char b[64];
    std::snprintf(b, sizeof b, "%u\xC3\x97%u @ %u", unsigned(width), unsigned(height), unsigned(fps));
    return b;
}

const std::vector<Profile>& profiles() {
    // ТЗ table "Пороги профилей"; link threshold = bitrate × 2.5
    static const std::vector<Profile> p = {
        {1, 2560, 1600, 60, 40000, 100.0, 5.0},
        {2, 1920, 1200, 60, 25000, 60.0, 5.0},
        {3, 1920, 1200, 30, 15000, 40.0, 10.0},
        {4, 1280, 800, 60, 12000, 30.0, 5.0},
        {5, 1280, 800, 30, 6000, 15.0, 10.0},
    };
    return p;
}

const Profile* find_profile(uint8_t id) {
    for (auto& p : profiles())
        if (p.id == id) return &p;
    return nullptr;
}

const Profile* find_profile(uint16_t w, uint16_t h, uint8_t fps) {
    for (auto& p : profiles())
        if (p.width == w && p.height == h && p.fps == fps) return &p;
    return nullptr;
}

const DecodeResult* LinkTest::decode_for(uint8_t id) const {
    for (auto& d : decode)
        if (d.profile_id == id) return &d;
    return nullptr;
}

// Number with a Russian decimal comma.
static std::string num(double v, int decimals) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", decimals, v);
    for (char* c = buf; *c; ++c)
        if (*c == '.') *c = ',';
    return buf;
}

std::vector<Warning> evaluate(const Profile& p, const LinkTest& t) {
    std::vector<Warning> w;
    if (t.usb == UsbMode::Full || t.usb == UsbMode::Low) {
        w.push_back({WarningKind::FullSpeedPort,
                     "Порт работает в режиме USB 1.1 (12 Мбит/с). Замените кабель или подключите к другому порту."});
    }
    if (t.throughput_mbps > 0 && t.throughput_mbps < p.min_link_mbps) {
        w.push_back({WarningKind::SlowCable,
                     "Кабель пропускает " + num(std::floor(t.throughput_mbps), 0) +
                         " Мбит/с, для этого профиля нужно \xE2\x89\xA5 " + num(p.min_link_mbps, 0) +
                         ". Возможны рывки, артефакты сжатия и рост задержки."});
    }
    if (auto d = t.decode_for(p.id); d && d->p95_ms > kDecodeP95LimitMs) {
        w.push_back({WarningKind::SlowDecoder,
                     "Планшет декодирует кадр за " + num(std::round(d->p95_ms), 0) + " мс (p95), а при " +
                         std::to_string(p.fps) + " FPS на кадр есть " +
                         num(std::floor(10000.0 / p.fps) / 10.0, 1) +
                         " мс. Частота кадров упадёт, задержка вырастет."});
    }
    if (t.rtt_p99_ms > p.max_rtt_p99_ms) {
        w.push_back({WarningKind::UnstableRtt, "Задержка канала нестабильна (p99 " + num(std::round(t.rtt_p99_ms), 0) +
                                                   " мс). Возможны периодические подтормаживания."});
    }
    return w;
}

static bool fits(const Profile& p, uint16_t sw, uint16_t sh) {
    // Tablet may report portrait dimensions; compare orientation-independent.
    uint16_t lw = sw > sh ? sw : sh, lh = sw > sh ? sh : sw;
    return p.width <= lw && p.height <= lh;
}

std::vector<uint8_t> decode_candidates(const LinkTest& t, uint16_t sw, uint16_t sh) {
    std::vector<uint8_t> out;
    for (auto& p : profiles()) {
        if (!fits(p, sw, sh)) continue;
        if (t.throughput_mbps > 0 && t.throughput_mbps < p.min_link_mbps) continue;
        if (t.rtt_p99_ms > p.max_rtt_p99_ms) continue;
        out.push_back(p.id);
    }
    return out;
}

std::optional<uint8_t> recommend(const LinkTest& t, uint16_t sw, uint16_t sh) {
    if (t.throughput_mbps > 0 && t.throughput_mbps < kMinRecommendLinkMbps) return std::nullopt;
    for (auto& p : profiles()) {
        if (!fits(p, sw, sh)) continue;
        bool ok = true;
        for (auto& w : evaluate(p, t)) {
            // Full-speed port warning is about the port, not this profile: cable threshold decides.
            if (w.kind != WarningKind::FullSpeedPort) ok = false;
        }
        // A profile is recommended only if its decoder test actually ran and passed.
        if (ok && t.decode_for(p.id) == nullptr && !t.decode.empty()) ok = false;
        if (ok) return p.id;
    }
    return std::nullopt;
}

bool DegradationMonitor::on_stats(double fps, double p95, bool motion, double frame_ms) {
    bool bad = (motion && fps < 55.0) || p95 > kDecodeFrames * frame_ms;
    bad_seconds_ = bad ? bad_seconds_ + 1 : 0;
    if (bad_seconds_ >= 10 && !fired_) {
        fired_ = true;
        return true;
    }
    if (!bad) fired_ = false;
    return false;
}

bool quick_check_matches(double saved, double quick) {
    if (saved <= 0) return false;
    return std::fabs(quick - saved) / saved < kQuickCheckTolerance;
}

}  // namespace td
