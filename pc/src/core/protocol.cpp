#include "protocol.h"

#include <bit>

static_assert(std::endian::native == std::endian::little, "protocol assumes little-endian host");

namespace td::proto {

const char* to_string(MsgType t) {
    switch (t) {
        case MsgType::Hello: return "HELLO";
        case MsgType::Settings: return "SETTINGS";
        case MsgType::SpeedtestData: return "SPEEDTEST_DATA";
        case MsgType::SpeedtestResult: return "SPEEDTEST_RESULT";
        case MsgType::DecodeTest: return "DECODE_TEST";
        case MsgType::DecodeTestResult: return "DECODE_TEST_RESULT";
        case MsgType::Config: return "CONFIG";
        case MsgType::Video: return "VIDEO";
        case MsgType::TestReport: return "TEST_REPORT";
        case MsgType::CursorPos: return "CURSOR_POS";
        case MsgType::CursorShape: return "CURSOR_SHAPE";
        case MsgType::Blank: return "BLANK";
        case MsgType::IdrRequest: return "IDR_REQUEST";
        case MsgType::Vsync: return "VSYNC";
        case MsgType::Stats: return "STATS";
        case MsgType::Notify: return "NOTIFY";
        case MsgType::Command: return "COMMAND";
        case MsgType::Ping: return "PING";
        case MsgType::Pong: return "PONG";
        case MsgType::Bye: return "BYE";
        case MsgType::Touch: return "TOUCH";
    }
    return "?";
}

void write_header(uint8_t* out, MsgType t, uint32_t len, uint8_t flags) {
    out[0] = static_cast<uint8_t>(t);
    out[1] = flags;
    out[2] = 0;
    out[3] = 0;
    std::memcpy(out + 4, &len, 4);
}

Header read_header(const uint8_t* in) {
    Header h;
    h.type = static_cast<MsgType>(in[0]);
    h.flags = in[1];
    std::memcpy(&h.length, in + 4, 4);
    return h;
}

std::vector<uint8_t> frame(MsgType t, const Writer& body, uint8_t flags) {
    std::vector<uint8_t> out(kHeaderSize + body.buf.size());
    write_header(out.data(), t, static_cast<uint32_t>(body.buf.size()), flags);
    if (!body.buf.empty()) std::memcpy(out.data() + kHeaderSize, body.buf.data(), body.buf.size());
    return out;
}

std::vector<uint8_t> frame_empty(MsgType t) { return frame(t, Writer{}); }

// ---------------------------------------------------------------- encoders

std::vector<uint8_t> encode(const Hello& m) {
    Writer w;
    w.u16(m.version);
    w.str(m.serial);
    w.str(m.model);
    w.u16(m.android_sdk);
    w.u16(m.screen_width);
    w.u16(m.screen_height);
    w.u16(m.refresh_centihz);
    w.u8(static_cast<uint8_t>(m.decoders.size()));
    for (auto& d : m.decoders) {
        w.str(d.name);
        w.u8(static_cast<uint8_t>(d.codec));
        w.u8(d.flags);
        w.u16(d.max_width);
        w.u16(d.max_height);
    }
    return frame(MsgType::Hello, w);
}

static Writer kv_body(const KeyValues& kv) {
    Writer w;
    w.u16(static_cast<uint16_t>(kv.size()));
    for (auto& [k, v] : kv) {
        w.str(k);
        w.str(v);
    }
    return w;
}

std::vector<uint8_t> encode_settings(const KeyValues& kv) { return frame(MsgType::Settings, kv_body(kv)); }
std::vector<uint8_t> encode_test_report(const KeyValues& kv) { return frame(MsgType::TestReport, kv_body(kv)); }

std::vector<uint8_t> encode(const SpeedtestData& m) {
    Writer w;
    w.u8(m.block_id);
    w.u8(m.chunk);
    w.u8(m.chunk_count);
    w.bytes(m.payload.data(), m.payload.size());
    return frame(MsgType::SpeedtestData, w);
}

std::vector<uint8_t> encode(const SpeedtestResult& m) {
    Writer w;
    w.u8(m.block_id);
    w.u32(m.bytes);
    w.u32(m.elapsed_us);
    return frame(MsgType::SpeedtestResult, w);
}

std::vector<uint8_t> encode(const DecodeTestBegin& m) {
    Writer w;
    w.u8(m.profile_id);
    w.u8(static_cast<uint8_t>(DecodePhase::Begin));
    w.u8(static_cast<uint8_t>(m.codec));
    w.u16(m.width);
    w.u16(m.height);
    w.u8(m.fps);
    w.u16(m.frame_count);
    w.u32(static_cast<uint32_t>(m.csd.size()));
    w.bytes(m.csd.data(), m.csd.size());
    return frame(MsgType::DecodeTest, w);
}

std::vector<uint8_t> encode_decode_frame(uint8_t profile_id, uint16_t frame_idx, std::span<const uint8_t> au) {
    Writer w;
    w.u8(profile_id);
    w.u8(static_cast<uint8_t>(DecodePhase::Frame));
    w.u16(frame_idx);
    w.bytes(au.data(), au.size());
    return frame(MsgType::DecodeTest, w);
}

std::vector<uint8_t> encode_decode_end(uint8_t profile_id) {
    Writer w;
    w.u8(profile_id);
    w.u8(static_cast<uint8_t>(DecodePhase::End));
    return frame(MsgType::DecodeTest, w);
}

std::vector<uint8_t> encode(const DecodeTestResult& m) {
    Writer w;
    w.u8(m.profile_id);
    w.u32(m.avg_us);
    w.u32(m.p95_us);
    w.u16(m.frames);
    w.u16(m.errors);
    return frame(MsgType::DecodeTestResult, w);
}

std::vector<uint8_t> encode(const Config& m) {
    Writer w;
    w.u8(static_cast<uint8_t>(m.codec));
    w.u16(m.width);
    w.u16(m.height);
    w.u8(m.fps);
    w.u32(m.bitrate_kbps);
    w.u8(m.decoder_flags);
    w.u32(static_cast<uint32_t>(m.csd.size()));
    w.bytes(m.csd.data(), m.csd.size());
    return frame(MsgType::Config, w);
}

void encode_video_prefix(const VideoHeader& v, uint32_t slice_len, uint8_t out[kHeaderSize + VideoHeader::kSize]) {
    write_header(out, MsgType::Video, static_cast<uint32_t>(VideoHeader::kSize) + slice_len);
    uint8_t* p = out + kHeaderSize;
    std::memcpy(p, &v.pts_us, 8); p += 8;
    std::memcpy(p, &v.frame_id, 4); p += 4;
    *p++ = v.slice;
    *p++ = v.slices;
    *p++ = v.frame_flags;
    std::memcpy(p, &v.encode_us, 2); p += 2;
    std::memcpy(p, &v.send_us, 2);
}

std::vector<uint8_t> encode_video(const VideoHeader& v, std::span<const uint8_t> data) {
    std::vector<uint8_t> out(kHeaderSize + VideoHeader::kSize + data.size());
    encode_video_prefix(v, static_cast<uint32_t>(data.size()), out.data());
    if (!data.empty()) std::memcpy(out.data() + kHeaderSize + VideoHeader::kSize, data.data(), data.size());
    return out;
}

std::vector<uint8_t> encode(const CursorPos& m) {
    Writer w;
    w.i16(m.x);
    w.i16(m.y);
    w.u8(m.visible);
    w.u8(m.buttons);
    return frame(MsgType::CursorPos, w);
}

std::vector<uint8_t> encode(const CursorShape& m) {
    Writer w;
    w.u16(m.width);
    w.u16(m.height);
    w.u16(m.hot_x);
    w.u16(m.hot_y);
    w.bytes(m.rgba.data(), m.rgba.size());
    return frame(MsgType::CursorShape, w);
}

std::vector<uint8_t> encode_blank(bool on) {
    Writer w;
    w.u8(on ? 1 : 0);
    return frame(MsgType::Blank, w);
}

std::vector<uint8_t> encode(const Vsync& m) {
    Writer w;
    w.u64(m.vsync_ns);
    w.u32(m.period_ns);
    return frame(MsgType::Vsync, w);
}

std::vector<uint8_t> encode(const Stats& m) {
    Writer w;
    w.u16(m.fps_centi);
    w.u32(m.decode_avg_us);
    w.u32(m.decode_p95_us);
    w.u16(m.dropped);
    w.u16(m.received);
    w.u32(m.present_avg_us);
    return frame(MsgType::Stats, w);
}

std::vector<uint8_t> encode_ping(uint64_t t_ns) {
    Writer w;
    w.u64(t_ns);
    return frame(MsgType::Ping, w);
}

std::vector<uint8_t> encode(const Pong& m) {
    Writer w;
    w.u64(m.orig_ns);
    w.u64(m.peer_ns);
    return frame(MsgType::Pong, w);
}

std::vector<uint8_t> encode_bye(ByeReason r) {
    Writer w;
    w.u8(static_cast<uint8_t>(r));
    return frame(MsgType::Bye, w);
}

std::vector<uint8_t> encode(const Notify& m) {
    Writer w;
    w.u8(static_cast<uint8_t>(m.level));
    w.str(m.text);
    return frame(MsgType::Notify, w);
}

std::vector<uint8_t> encode_command(CommandId c) {
    Writer w;
    w.u8(static_cast<uint8_t>(c));
    return frame(MsgType::Command, w);
}

std::vector<uint8_t> encode(const Touch& m) {
    Writer w;
    w.u8(m.action);
    w.u8(m.pointer_id);
    w.u16(m.x);
    w.u16(m.y);
    w.u16(m.pressure);
    return frame(MsgType::Touch, w);
}

// ---------------------------------------------------------------- decoders

template <class T>
static std::optional<T> done(const Reader& r, T v) {
    if (!r.ok()) return std::nullopt;
    return v;
}

std::optional<Hello> decode_hello(std::span<const uint8_t> b) {
    Reader r(b);
    Hello m;
    m.version = r.u16();
    m.serial = r.str();
    m.model = r.str();
    m.android_sdk = r.u16();
    m.screen_width = r.u16();
    m.screen_height = r.u16();
    m.refresh_centihz = r.u16();
    uint8_t n = r.u8();
    for (uint8_t i = 0; i < n && r.ok(); ++i) {
        DecoderInfo d;
        d.name = r.str();
        d.codec = static_cast<Codec>(r.u8());
        d.flags = r.u8();
        d.max_width = r.u16();
        d.max_height = r.u16();
        m.decoders.push_back(std::move(d));
    }
    return done(r, std::move(m));
}

std::optional<KeyValues> decode_kv(std::span<const uint8_t> b) {
    Reader r(b);
    KeyValues kv;
    uint16_t n = r.u16();
    for (uint16_t i = 0; i < n && r.ok(); ++i) {
        auto k = r.str();
        auto v = r.str();
        kv.emplace_back(std::move(k), std::move(v));
    }
    return done(r, std::move(kv));
}

std::optional<SpeedtestResult> decode_speedtest_result(std::span<const uint8_t> b) {
    Reader r(b);
    SpeedtestResult m;
    m.block_id = r.u8();
    m.bytes = r.u32();
    m.elapsed_us = r.u32();
    return done(r, m);
}

std::optional<SpeedtestData> decode_speedtest_data(std::span<const uint8_t> b) {
    Reader r(b);
    SpeedtestData m;
    m.block_id = r.u8();
    m.chunk = r.u8();
    m.chunk_count = r.u8();
    m.payload = r.rest();
    return done(r, m);
}

std::optional<DecodeTestResult> decode_decode_test_result(std::span<const uint8_t> b) {
    Reader r(b);
    DecodeTestResult m;
    m.profile_id = r.u8();
    m.avg_us = r.u32();
    m.p95_us = r.u32();
    m.frames = r.u16();
    m.errors = r.u16();
    return done(r, m);
}

std::optional<Config> decode_config(std::span<const uint8_t> b) {
    Reader r(b);
    Config m;
    m.codec = static_cast<Codec>(r.u8());
    m.width = r.u16();
    m.height = r.u16();
    m.fps = r.u8();
    m.bitrate_kbps = r.u32();
    m.decoder_flags = r.u8();
    uint32_t n = r.u32();
    auto csd = r.take(n);
    m.csd.assign(csd.begin(), csd.end());
    return done(r, std::move(m));
}

std::optional<VideoHeader> decode_video(std::span<const uint8_t> b, std::span<const uint8_t>* data) {
    Reader r(b);
    VideoHeader v;
    v.pts_us = r.u64();
    v.frame_id = r.u32();
    v.slice = r.u8();
    v.slices = r.u8();
    v.frame_flags = r.u8();
    v.encode_us = r.u16();
    v.send_us = r.u16();
    auto rest = r.rest();
    if (data) *data = rest;
    return done(r, v);
}

std::optional<CursorPos> decode_cursor_pos(std::span<const uint8_t> b) {
    Reader r(b);
    CursorPos m;
    m.x = r.i16();
    m.y = r.i16();
    m.visible = r.u8();
    m.buttons = r.u8();
    return done(r, m);
}

std::optional<CursorShape> decode_cursor_shape(std::span<const uint8_t> b) {
    Reader r(b);
    CursorShape m;
    m.width = r.u16();
    m.height = r.u16();
    m.hot_x = r.u16();
    m.hot_y = r.u16();
    auto px = r.take(size_t(m.width) * m.height * 4);
    m.rgba.assign(px.begin(), px.end());
    return done(r, std::move(m));
}

std::optional<Vsync> decode_vsync(std::span<const uint8_t> b) {
    Reader r(b);
    Vsync m;
    m.vsync_ns = r.u64();
    m.period_ns = r.u32();
    return done(r, m);
}

std::optional<Stats> decode_stats(std::span<const uint8_t> b) {
    Reader r(b);
    Stats m;
    m.fps_centi = r.u16();
    m.decode_avg_us = r.u32();
    m.decode_p95_us = r.u32();
    m.dropped = r.u16();
    m.received = r.u16();
    m.present_avg_us = r.u32();
    return done(r, m);
}

std::optional<uint64_t> decode_ping(std::span<const uint8_t> b) {
    Reader r(b);
    uint64_t t = r.u64();
    return done(r, t);
}

std::optional<Pong> decode_pong(std::span<const uint8_t> b) {
    Reader r(b);
    Pong m;
    m.orig_ns = r.u64();
    m.peer_ns = r.u64();
    return done(r, m);
}

std::optional<ByeReason> decode_bye(std::span<const uint8_t> b) {
    Reader r(b);
    auto v = static_cast<ByeReason>(r.u8());
    return done(r, v);
}

std::optional<bool> decode_blank(std::span<const uint8_t> b) {
    Reader r(b);
    bool on = r.u8() != 0;
    return done(r, on);
}

std::optional<Notify> decode_notify(std::span<const uint8_t> b) {
    Reader r(b);
    Notify m;
    m.level = static_cast<NotifyLevel>(r.u8());
    m.text = r.str();
    return done(r, std::move(m));
}

std::optional<CommandId> decode_command(std::span<const uint8_t> b) {
    Reader r(b);
    auto c = static_cast<CommandId>(r.u8());
    return done(r, c);
}

std::optional<Touch> decode_touch(std::span<const uint8_t> b) {
    Reader r(b);
    Touch m;
    m.action = r.u8();
    m.pointer_id = r.u8();
    m.x = r.u16();
    m.y = r.u16();
    m.pressure = r.u16();
    return done(r, m);
}

// ---------------------------------------------------------------- parser

void StreamParser::feed(const uint8_t* data, size_t n) {
    // compact occasionally to keep the buffer bounded
    if (pos_ > 0 && pos_ == buf_.size()) {
        buf_.clear();
        pos_ = 0;
    } else if (pos_ > (1u << 20)) {
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<ptrdiff_t>(pos_));
        pos_ = 0;
    }
    buf_.insert(buf_.end(), data, data + n);
}

bool StreamParser::next(Message& out) {
    if (error_) return false;
    if (buffered() < kHeaderSize) return false;
    Header h = read_header(buf_.data() + pos_);
    if (h.length > kMaxBodySize) {
        error_ = true;
        return false;
    }
    if (buffered() < kHeaderSize + h.length) return false;
    out.header = h;
    auto start = buf_.begin() + static_cast<ptrdiff_t>(pos_ + kHeaderSize);
    out.body.assign(start, start + h.length);
    pos_ += kHeaderSize + h.length;
    return true;
}

}  // namespace td::proto
