#include <fstream>
#include <map>
#include <sstream>

#include "core/protocol.h"
#include "test.h"
#include "vectors.h"

using namespace td::proto;

static std::span<const uint8_t> body(const std::vector<uint8_t>& m) {
    return std::span<const uint8_t>(m).subspan(kHeaderSize);
}

TEST("protocol: header layout") {
    auto m = encode_blank(true);
    REQUIRE(m.size() == 9);
    CHECK_EQ(m[0], uint8_t(0x40));
    CHECK_EQ(m[1], uint8_t(0));
    CHECK_EQ(m[4], uint8_t(1));
    CHECK_EQ(m[5], uint8_t(0));
    auto h = read_header(m.data());
    CHECK(h.type == MsgType::Blank);
    CHECK_EQ(h.length, 1u);
}

TEST("protocol: hello roundtrip") {
    Hello h;
    h.serial = "ABC";
    h.model = "Tab";
    h.android_sdk = 33;
    h.screen_width = 2560;
    h.screen_height = 1600;
    h.decoders.push_back({"c2.qti.avc.decoder", Codec::H264, 7, 4096, 2160});
    auto m = encode(h);
    auto d = decode_hello(body(m));
    REQUIRE(d.has_value());
    CHECK_EQ(d->serial, std::string("ABC"));
    CHECK_EQ(d->android_sdk, uint16_t(33));
    REQUIRE(d->decoders.size() == 1);
    CHECK_EQ(d->decoders[0].name, std::string("c2.qti.avc.decoder"));
    CHECK_EQ(d->decoders[0].max_height, uint16_t(2160));
}

TEST("protocol: truncated hello rejected") {
    Hello h;
    h.serial = "ABCDEF";
    auto m = encode(h);
    std::vector<uint8_t> b(m.begin() + kHeaderSize, m.end() - 3);
    CHECK(!decode_hello(b).has_value());
}

TEST("protocol: video prefix + data") {
    VideoHeader v;
    v.pts_us = 77;
    v.frame_id = 9;
    v.slice = 2;
    v.slices = 4;
    v.frame_flags = kFrameKey;
    v.encode_us = 1500;
    v.send_us = 30;
    std::vector<uint8_t> data = {0, 0, 1, 0x65, 1, 2, 3};
    auto m = encode_video(v, data);
    CHECK_EQ(m.size(), kHeaderSize + VideoHeader::kSize + data.size());
    std::span<const uint8_t> got;
    auto d = decode_video(body(m), &got);
    REQUIRE(d.has_value());
    CHECK_EQ(d->pts_us, uint64_t(77));
    CHECK_EQ(d->slice, uint8_t(2));
    CHECK_EQ(d->encode_us, uint16_t(1500));
    CHECK_EQ(std::vector<uint8_t>(got.begin(), got.end()), data);
}

TEST("protocol: kv roundtrip with utf8") {
    KeyValues kv = {{"a", "1"}, {"текст", "значение"}};
    auto m = encode_settings(kv);
    auto d = decode_kv(body(m));
    REQUIRE(d.has_value());
    CHECK(*d == kv);
}

TEST("protocol: stream parser splits and reassembles") {
    std::vector<uint8_t> stream;
    for (int i = 0; i < 5; ++i) {
        auto m = encode_ping(uint64_t(i));
        stream.insert(stream.end(), m.begin(), m.end());
    }
    auto big = encode(CursorShape{32, 32, 1, 1, std::vector<uint8_t>(32 * 32 * 4, 7)});
    stream.insert(stream.end(), big.begin(), big.end());
    StreamParser p;
    int pings = 0, shapes = 0;
    // feed in odd-sized chunks
    for (size_t i = 0; i < stream.size(); i += 7) {
        p.feed(stream.data() + i, std::min<size_t>(7, stream.size() - i));
        StreamParser::Message msg;
        while (p.next(msg)) {
            if (msg.header.type == MsgType::Ping) {
                auto t = decode_ping(msg.body);
                CHECK(t.has_value() && *t == uint64_t(pings));
                ++pings;
            } else if (msg.header.type == MsgType::CursorShape) {
                auto s = decode_cursor_shape(msg.body);
                CHECK(s.has_value() && s->rgba.size() == 4096);
                ++shapes;
            }
        }
    }
    CHECK_EQ(pings, 5);
    CHECK_EQ(shapes, 1);
    CHECK(!p.error());
}

TEST("protocol: parser rejects absurd length") {
    uint8_t hdr[8];
    write_header(hdr, MsgType::Video, 0xFFFFFFF0u);
    StreamParser p;
    p.feed(hdr, 8);
    StreamParser::Message m;
    CHECK(!p.next(m));
    CHECK(p.error());
}

TEST("protocol: all messages decode") {
    for (auto& [name, msg] : vectors::all()) {
        auto h = read_header(msg.data());
        CHECK_EQ(size_t(h.length) + kHeaderSize, msg.size());
        auto b = body(msg);
        bool ok = true;
        switch (h.type) {
            case MsgType::Hello: ok = decode_hello(b).has_value(); break;
            case MsgType::Settings:
            case MsgType::TestReport: ok = decode_kv(b).has_value(); break;
            case MsgType::SpeedtestData: ok = decode_speedtest_data(b).has_value(); break;
            case MsgType::SpeedtestResult: ok = decode_speedtest_result(b).has_value(); break;
            case MsgType::DecodeTestResult: ok = decode_decode_test_result(b).has_value(); break;
            case MsgType::Config: ok = decode_config(b).has_value(); break;
            case MsgType::Video: ok = decode_video(b, nullptr).has_value(); break;
            case MsgType::CursorPos: ok = decode_cursor_pos(b).has_value(); break;
            case MsgType::CursorShape: ok = decode_cursor_shape(b).has_value(); break;
            case MsgType::Blank: ok = decode_blank(b).has_value(); break;
            case MsgType::Vsync: ok = decode_vsync(b).has_value(); break;
            case MsgType::Stats: ok = decode_stats(b).has_value(); break;
            case MsgType::Notify: ok = decode_notify(b).has_value(); break;
            case MsgType::Command: ok = decode_command(b).has_value(); break;
            case MsgType::Ping: ok = decode_ping(b).has_value(); break;
            case MsgType::Pong: ok = decode_pong(b).has_value(); break;
            case MsgType::Bye: ok = decode_bye(b).has_value(); break;
            case MsgType::Touch: ok = decode_touch(b).has_value(); break;
            default: break;
        }
        if (!ok) tt::fail(__FILE__, __LINE__, "decode failed: " + name);
    }
}

// Golden file check: protocol/testvectors/vectors.txt must match the encoder.
// Regenerate with: td_tests --write-vectors <path>  (see CMake target `vectors`)
TEST("protocol: golden vectors file is up to date") {
#ifdef TD_VECTORS_FILE
    std::ifstream f(TD_VECTORS_FILE);
    REQUIRE(f.good());
    std::map<std::string, std::string> file;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ls(line);
        std::string name, hex;
        ls >> name >> hex;
        file[name] = hex;
    }
    for (auto& [name, msg] : vectors::all()) {
        auto it = file.find(name);
        if (it == file.end()) {
            tt::fail(__FILE__, __LINE__, "missing vector " + name);
            continue;
        }
        if (it->second != vectors::hex(msg)) tt::fail(__FILE__, __LINE__, "vector differs: " + name);
    }
#endif
}
