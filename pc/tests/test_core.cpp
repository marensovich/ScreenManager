#include "core/adb_proto.h"
#include "core/config.h"
#include "core/link_state.h"
#include "core/profile.h"
#include "core/stats.h"
#include "core/toml.h"
#include "core/touch.h"
#include "core/vsync.h"
#include "test.h"

using namespace td;

// ---------------------------------------------------------------- touch

TEST("touch: frames carry every contact, up keeps the last position") {
    using proto::Touch;
    using P = TouchContact::Phase;
    TouchTracker t;
    CHECK(t.add(Touch{Touch::kDown, 0, 100, 200, 500}));
    auto f = t.take_frame();
    REQUIRE(f.size() == 1);
    CHECK(f[0].phase == P::Down);
    CHECK(t.add(Touch{Touch::kDown, 1, 300, 400, 5000}));
    f = t.take_frame();
    REQUIRE(f.size() == 2);
    CHECK(f[0].phase == P::Update);
    CHECK(f[1].phase == P::Down);
    CHECK_EQ(f[1].pressure, uint16_t(1024));
    // two moves in one tablet frame
    CHECK(!t.add(Touch{uint8_t(Touch::kMove | Touch::kMore), 0, 110, 210, 1}));
    CHECK(t.add(Touch{Touch::kMove, 1, 310, 410, 1}));
    f = t.take_frame();
    CHECK_EQ(f[0].x, uint16_t(110));
    CHECK_EQ(f[1].y, uint16_t(410));
    t.add(Touch{Touch::kUp, 0, 999, 999, 0});
    f = t.take_frame();
    REQUIRE(f.size() == 2);
    CHECK(f[0].phase == P::Up);
    CHECK_EQ(f[0].x, uint16_t(110));
    CHECK_EQ(t.contacts().size(), size_t(1));
    t.cancel_all();
    CHECK(t.take_frame()[0].phase == P::Cancel);
    CHECK(t.empty());
}

TEST("touch: stray messages, refused contacts and the contact limit") {
    using proto::Touch;
    TouchTracker t;
    t.add(Touch{Touch::kMove, 3, 1, 1, 1});
    t.add(Touch{Touch::kUp, 3, 1, 1, 1});
    CHECK(t.take_frame().empty());
    t.add(Touch{Touch::kDown, 0, 1, 1, 1});
    t.add(Touch{uint8_t(Touch::kDown | Touch::kPen), 0, 2, 2, 1});  // same id, another device
    CHECK_EQ(t.contacts().size(), size_t(2));
    t.drop(0, false);
    REQUIRE(t.contacts().size() == 1);
    CHECK(t.contacts()[0].pen);
    for (uint8_t i = 1; i < 40; ++i) t.add(Touch{Touch::kDown, i, 1, 1, 1});
    CHECK_EQ(t.contacts().size(), TouchTracker::kMaxContacts);
}

// ---------------------------------------------------------------- profiles

static LinkTest good_link() {
    LinkTest t;
    t.usb = UsbMode::High;
    t.throughput_mbps = 280;
    t.rtt_p50_ms = 0.6;
    t.rtt_p99_ms = 1.8;
    for (auto& p : profiles()) t.decode.push_back({p.id, 7.0, 10.0, 120});
    return t;
}

TEST("profile: thresholds ~ bitrate x 2.5 (table rounds to 5 Mbit)") {
    for (auto& p : profiles()) CHECK_NEAR(p.min_link_mbps, p.bitrate_kbps / 1000.0 * 2.5, 2.5);
}

TEST("profile: recommends highest that fits the screen") {
    auto t = good_link();
    CHECK_EQ(recommend(t, 2560, 1600).value_or(0), uint8_t(1));
    CHECK_EQ(recommend(t, 1920, 1200).value_or(0), uint8_t(2));
    CHECK_EQ(recommend(t, 1200, 1920).value_or(0), uint8_t(2));  // portrait report
}

TEST("profile: slow cable drops to lower profile") {
    auto t = good_link();
    t.throughput_mbps = 42;  // < 60 for 1920x1200@60, >= 40 for @30
    CHECK_EQ(recommend(t, 2560, 1600).value_or(0), uint8_t(3));
    auto w = evaluate(*find_profile(2), t);
    REQUIRE(w.size() == 1);
    CHECK(w[0].kind == WarningKind::SlowCable);
    CHECK_EQ(w[0].text, std::string("Кабель пропускает 42 Мбит/с, для этого профиля нужно ≥ 60. "
                                    "Возможны рывки, артефакты сжатия и рост задержки."));
}

TEST("profile: slow decoder warning text") {
    auto t = good_link();
    t.decode = {{1, 15.0, 19.2, 120}, {2, 8, 11, 120}};
    auto w = evaluate(*find_profile(1), t);
    REQUIRE(w.size() == 1);
    CHECK_EQ(w[0].text, std::string("Планшет декодирует кадр за 19 мс (p95), а при 60 FPS на кадр есть 16,6 мс. "
                                    "Частота кадров упадёт, задержка вырастет."));
    CHECK_EQ(recommend(t, 2560, 1600).value_or(0), uint8_t(2));
}

TEST("profile: unstable rtt and full speed warnings") {
    auto t = good_link();
    t.rtt_p99_ms = 12;
    t.usb = UsbMode::Full;
    auto w = evaluate(*find_profile(4), t);
    bool rtt = false, fs = false;
    for (auto& x : w) {
        if (x.kind == WarningKind::UnstableRtt) {
            rtt = true;
            CHECK_EQ(x.text, std::string("Задержка канала нестабильна (p99 12 мс). Возможны периодические подтормаживания."));
        }
        if (x.kind == WarningKind::FullSpeedPort) fs = true;
    }
    CHECK(rtt && fs);
}

TEST("profile: below 15 Mbit nothing recommended") {
    auto t = good_link();
    t.throughput_mbps = 9;
    CHECK(!recommend(t, 2560, 1600).has_value());
}

TEST("profile: decode candidates skip cable-failing profiles") {
    auto t = good_link();
    t.throughput_mbps = 70;
    auto c = decode_candidates(t, 2560, 1600);
    CHECK((c == std::vector<uint8_t>{2, 3, 4, 5}));
}

TEST("profile: quick check tolerance 30%") {
    CHECK(quick_check_matches(100, 75));
    CHECK(!quick_check_matches(100, 69));
    CHECK(!quick_check_matches(0, 50));
}

TEST("profile: degradation monitor fires after 10 bad seconds") {
    DegradationMonitor m;
    for (int i = 0; i < 9; ++i) CHECK(!m.on_stats(40, 10, true));
    CHECK(m.on_stats(40, 10, true));
    CHECK(!m.on_stats(40, 10, true));  // only once
    CHECK(!m.on_stats(60, 10, true));  // recovers
    DegradationMonitor s;
    for (int i = 0; i < 20; ++i) CHECK(!s.on_stats(0, 5, false));  // static screen: low fps is fine
    DegradationMonitor d;
    for (int i = 0; i < 20; ++i) CHECK(!d.on_stats(60, 18, true));  // p95 18 ms at 60 FPS: pipelined, fine
    for (int i = 0; i < 9; ++i) CHECK(!d.on_stats(60, 26, true));
    CHECK(d.on_stats(60, 26, true));  // > 1.5 frames for 10 s
    DegradationMonitor h;
    for (int i = 0; i < 20; ++i) CHECK(!h.on_stats(60, 40, true, 1000.0 / 30));  // 30 FPS profile: 50 ms limit
}

// ---------------------------------------------------------------- stats

TEST("stats: median / percentile") {
    CHECK_NEAR(median({3, 1, 2}), 2, 1e-9);
    CHECK_NEAR(median({4, 1, 2, 3}), 2.5, 1e-9);
    std::vector<double> v;
    for (int i = 1; i <= 200; ++i) v.push_back(i);
    CHECK_NEAR(percentile(v, 99), 198, 1e-9);
    CHECK_NEAR(percentile(v, 50), 100, 1e-9);
}

TEST("stats: clock sync offset") {
    ClockSync c;
    // peer clock = local + 1'000'000; RTT 200 µs symmetric
    c.add(10'000'000, 11'000'100, 10'000'200);
    CHECK(c.valid());
    CHECK_EQ(c.offset_ns(), int64_t(1'000'000));
    CHECK_EQ(c.to_local(c.to_peer(5)), uint64_t(5));
}

// ---------------------------------------------------------------- toml + config

TEST("toml: parse and serialize") {
    auto d = toml::Document::parse(R"(# c
top = 1
[pc]
name = "a \"b\""  # comment
rate = 2.5
on = true
[tablet."R5.2"]
w = 1_920
)");
    REQUIRE(d.has_value());
    CHECK_EQ(d->get_int({}, "top"), int64_t(1));
    CHECK_EQ(d->get_string({"pc"}, "name"), std::string("a \"b\""));
    CHECK_NEAR(d->get_double({"pc"}, "rate"), 2.5, 1e-9);
    CHECK(d->get_bool({"pc"}, "on"));
    CHECK_EQ(d->get_int({"tablet", "R5.2"}, "w"), int64_t(1920));
    auto again = toml::Document::parse(d->serialize());
    REQUIRE(again.has_value());
    CHECK_EQ(again->get_int({"tablet", "R5.2"}, "w"), int64_t(1920));
    CHECK_EQ(again->get_string({"pc"}, "name"), std::string("a \"b\""));
}

TEST("toml: errors reported") {
    std::string err;
    CHECK(!toml::Document::parse("x = \"unterminated\n", &err).has_value());
    CHECK(!err.empty());
    CHECK(!toml::Document::parse("x = 12abc\n").has_value());
}

TEST("config: roundtrip with tablets and test results") {
    AppConfig c;
    c.port = 30000;
    auto& t = c.tablet("HA1B2C3D");
    t.model = "Lenovo";
    t.settings.width = 1920;
    t.settings.height = 1200;
    t.settings.fps = 60;
    t.settings.cursor = CursorMode::Local;
    t.settings.touch = false;
    t.test.valid = true;
    t.test.link = good_link();
    t.test.recommended = 1;
    auto back = AppConfig::from_toml(c.to_toml());
    CHECK_EQ(back.port, uint16_t(30000));
    REQUIRE(back.tablets.count("HA1B2C3D") == 1);
    auto& b = back.tablets["HA1B2C3D"];
    CHECK_EQ(b.settings.width, uint16_t(1920));
    CHECK(b.settings.cursor == CursorMode::Local);
    CHECK(!b.settings.touch);
    CHECK(b.test.valid);
    CHECK_EQ(b.test.recommended, uint8_t(1));
    CHECK_EQ(b.test.link.decode.size(), profiles().size());
    CHECK_NEAR(b.test.link.throughput_mbps, 280, 1e-6);
}

TEST("config: apply settings validates and flags changes") {
    TabletSettings s;
    auto ch = apply_settings(s, {{"profile", "3"}, {"slices", "99"}, {"cursor", "local"}, {"unknown", "x"}});
    CHECK(ch.profile_changed);
    CHECK_EQ(s.width, uint16_t(1920));
    CHECK_EQ(s.fps, uint8_t(30));
    CHECK_EQ(s.slices, uint8_t(4));  // rejected
    CHECK_EQ(ch.errors.size(), size_t(1));
    CHECK(s.cursor == CursorMode::Local);
    auto ch2 = apply_settings(s, {{"profile", "0"}});
    CHECK(ch2.profile_changed);
    CHECK_EQ(s.width, uint16_t(0));
}

TEST("config: effective profile falls back to recommended then 1920x1200") {
    TabletSettings s;
    SavedTest t;
    CHECK_EQ(effective_profile(s, t).id, uint8_t(2));
    t.valid = true;
    t.recommended = 4;
    CHECK_EQ(effective_profile(s, t).id, uint8_t(4));
    s.width = 2560; s.height = 1600; s.fps = 60; s.bitrate_kbps = 30000;
    auto p = effective_profile(s, t);
    CHECK_EQ(p.id, uint8_t(1));
    CHECK_EQ(p.bitrate_kbps, 30000u);
}

// ---------------------------------------------------------------- adb

TEST("adb: request framing") { CHECK_EQ(adb::request("host:version"), std::string("000chost:version")); }

TEST("adb: device list parse and diff") {
    auto a = adb::parse_device_list("");
    auto b = adb::parse_device_list("HA1\tdevice\nEMU\toffline\n");
    CHECK_EQ(b.size(), size_t(2));
    auto d = adb::diff(a, b);
    CHECK((d.attached == std::vector<std::string>{"HA1"}));
    CHECK_EQ(d.needs_attention.size(), size_t(1));
    auto c = adb::parse_device_list("EMU\tdevice\n");
    auto d2 = adb::diff(b, c);
    CHECK((d2.detached == std::vector<std::string>{"HA1"}));
    CHECK((d2.attached == std::vector<std::string>{"EMU"}));
}

TEST("adb: length prefixed reader") {
    adb::LengthPrefixedReader r;
    r.feed("000bHA1\tdevi");
    CHECK(!r.next().has_value());
    r.feed("ce\n0000");
    auto p = r.next();
    REQUIRE(p.has_value());
    CHECK_EQ(*p, std::string("HA1\tdevice\n"));
    auto empty = r.next();  // "0000": device list became empty
    REQUIRE(empty.has_value());
    CHECK(empty->empty());
    r.feed("zz");
    r.feed("zz");
    CHECK(!r.next().has_value());
    CHECK(r.error());
}

// ---------------------------------------------------------------- link state

TEST("link: grace period then removal") {
    using namespace std::chrono_literals;
    LinkState l(3000ms, 2000ms);
    auto t0 = Clock::now();
    l.on_connected(t0);
    CHECK(l.poll(t0 + 500ms) == LinkState::Action::None);
    CHECK(l.on_disconnect(t0 + 1s));
    CHECK(l.poll(t0 + 3s) == LinkState::Action::None);
    CHECK(l.poll(t0 + 4100ms) == LinkState::Action::RemoveMonitor);
    CHECK(l.phase() == LinkState::Phase::Idle);
}

TEST("link: reconnect inside grace keeps monitor") {
    using namespace std::chrono_literals;
    LinkState l;
    auto t0 = Clock::now();
    l.on_connected(t0);
    l.on_disconnect(t0);
    l.on_connected(t0 + 1s);
    CHECK(l.poll(t0 + 5s) == LinkState::Action::StopStream);  // no pings since reconnect -> timeout
    CHECK(l.phase() == LinkState::Phase::Grace);
}

TEST("link: ping timeout") {
    using namespace std::chrono_literals;
    LinkState l;
    auto t0 = Clock::now();
    l.on_connected(t0);
    l.on_rx(t0 + 1s);
    CHECK(l.poll(t0 + 2500ms) == LinkState::Action::None);
    CHECK(l.poll(t0 + 3100ms) == LinkState::Action::StopStream);
}

// ---------------------------------------------------------------- vsync

TEST("vsync: slack and 120 Hz gating") {
    ClockSync clk;
    clk.add(0, 0, 0);  // offset 0
    VsyncPlanner v;
    v.on_vsync(100'000'000, 16'666'667);
    v.set_pipeline_ns(10'000'000);
    v.set_margin_ns(2'500'000);
    // capture at 100 ms -> done at 110 ms -> next vsync at 116.67 -> slack 6.67 ms
    CHECK_NEAR(double(v.slack_ns(100'000'000, clk)), 6'666'667.0, 2.0);
    // 120 Hz captures every 8.33 ms: capture at 100 ms has slack-margin 4.17 < 8.33 -> encode
    CHECK(v.should_encode(100'000'000, 8'333'333, clk));
    // capture at 92 ms: done 102, slack 14.67-2.5 = 12.17 >= 8.33 -> skip (next one still makes it)
    CHECK(!v.should_encode(92'000'000, 8'333'333, clk));
    // 60 Hz capture interval: always encode
    CHECK(v.should_encode(92'000'000, 16'666'667, clk));
}
