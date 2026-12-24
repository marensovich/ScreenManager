// ScreenManager wire protocol (PC side). Spec: protocol/README.md
// Every message: 8-byte header {type:u8, flags:u8, reserved:u16, length:u32} little-endian + body.
#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace td::proto {

inline constexpr uint16_t kProtocolVersion = 1;
inline constexpr uint16_t kDefaultPort = 27183;
inline constexpr size_t kHeaderSize = 8;
inline constexpr uint32_t kMaxBodySize = 8u * 1024u * 1024u;  // sanity limit

enum class MsgType : uint8_t {
    Hello = 0x01,
    Settings = 0x02,
    SpeedtestData = 0x10,
    SpeedtestResult = 0x11,
    DecodeTest = 0x12,
    DecodeTestResult = 0x13,
    Config = 0x20,
    Video = 0x21,
    TestReport = 0x22,  // extension: results of cable/decoder test + recommendation
    CursorPos = 0x30,
    CursorShape = 0x31,
    Blank = 0x40,
    IdrRequest = 0x41,
    Vsync = 0x50,
    Stats = 0x51,
    Notify = 0x52,   // extension: PC -> tablet user-visible notification
    Command = 0x53,  // extension: tablet -> PC action (retest, reset profile...)
    Ping = 0x60,
    Pong = 0x61,
    Bye = 0x70,
    Touch = 0x80,  // since 1.1
};

const char* to_string(MsgType t);

enum class Codec : uint8_t { H264 = 0, HEVC = 1 };

enum class ByeReason : uint8_t {
    Unknown = 0,
    Cable = 1,
    AppClosed = 2,
    ScreenOff = 3,
    ServiceStopped = 4,
    ProtocolError = 5,
    Timeout = 6,
};

enum class CommandId : uint8_t {
    Retest = 1,
    ResetProfile = 2,
    RestartStream = 3,
    LatencyTest = 4,  // toggle the full-screen millisecond timer on the PC monitors (test mode)
};

enum class NotifyLevel : uint8_t { Info = 0, Warning = 1, Error = 2 };

// VIDEO frame flags
inline constexpr uint8_t kFrameKey = 0x01;        // IDR / contains SPS+PPS
inline constexpr uint8_t kFrameCursorBaked = 0x02; // cursor composited into video (hybrid mode while dragging)

// DECODE_TEST phases
enum class DecodePhase : uint8_t { Begin = 0, Frame = 1, End = 2 };

// ---------------------------------------------------------------- byte IO

class Writer {
public:
    std::vector<uint8_t> buf;

    void u8(uint8_t v) { buf.push_back(v); }
    void u16(uint16_t v) { put(&v, 2); }
    void i16(int16_t v) { put(&v, 2); }
    void u32(uint32_t v) { put(&v, 4); }
    void u64(uint64_t v) { put(&v, 8); }
    void str(std::string_view s) {
        u16(static_cast<uint16_t>(s.size()));
        bytes(s.data(), s.size());
    }
    void bytes(const void* p, size_t n) {
        auto b = static_cast<const uint8_t*>(p);
        buf.insert(buf.end(), b, b + n);
    }

private:
    // Windows / ARM / x86 are all little-endian; static_assert keeps us honest.
    void put(const void* p, size_t n) { bytes(p, n); }
};

class Reader {
public:
    explicit Reader(std::span<const uint8_t> d) : d_(d) {}
    bool ok() const { return ok_; }
    size_t remaining() const { return d_.size() - pos_; }

    uint8_t u8() { uint8_t v = 0; get(&v, 1); return v; }
    uint16_t u16() { uint16_t v = 0; get(&v, 2); return v; }
    int16_t i16() { int16_t v = 0; get(&v, 2); return v; }
    uint32_t u32() { uint32_t v = 0; get(&v, 4); return v; }
    uint64_t u64() { uint64_t v = 0; get(&v, 8); return v; }
    std::string str() {
        uint16_t n = u16();
        if (!need(n)) return {};
        std::string s(reinterpret_cast<const char*>(d_.data() + pos_), n);
        pos_ += n;
        return s;
    }
    std::span<const uint8_t> rest() {
        auto r = d_.subspan(pos_);
        pos_ = d_.size();
        return r;
    }
    std::span<const uint8_t> take(size_t n) {
        if (!need(n)) return {};
        auto r = d_.subspan(pos_, n);
        pos_ += n;
        return r;
    }

private:
    bool need(size_t n) {
        if (!ok_ || remaining() < n) { ok_ = false; return false; }
        return true;
    }
    void get(void* p, size_t n) {
        if (!need(n)) return;
        std::memcpy(p, d_.data() + pos_, n);
        pos_ += n;
    }
    std::span<const uint8_t> d_;
    size_t pos_ = 0;
    bool ok_ = true;
};

// ---------------------------------------------------------------- messages

struct DecoderInfo {
    std::string name;
    Codec codec = Codec::H264;
    uint8_t flags = 0;  // bit0 hardware, bit1 low-latency feature, bit2 partial-frame feature
    uint16_t max_width = 0;
    uint16_t max_height = 0;
    static constexpr uint8_t kHardware = 1, kLowLatency = 2, kPartialFrame = 4;
};

struct Hello {
    uint16_t version = kProtocolVersion;
    std::string serial;
    std::string model;
    uint16_t android_sdk = 0;
    uint16_t screen_width = 0;
    uint16_t screen_height = 0;
    uint16_t refresh_centihz = 6000;  // 60.00 Hz
    std::vector<DecoderInfo> decoders;
};

// Key/value list: used by SETTINGS and TEST_REPORT
using KeyValues = std::vector<std::pair<std::string, std::string>>;

struct SpeedtestData {
    uint8_t block_id = 0;
    uint8_t chunk = 0;       // index of 1 MiB chunk inside the block
    uint8_t chunk_count = 0; // chunks in the block (16 for 16 MiB)
    std::span<const uint8_t> payload;
};

struct SpeedtestResult {
    uint8_t block_id = 0;
    uint32_t bytes = 0;
    uint32_t elapsed_us = 0;
};

struct DecodeTestBegin {
    uint8_t profile_id = 0;
    Codec codec = Codec::H264;
    uint16_t width = 0, height = 0;
    uint8_t fps = 60;
    uint16_t frame_count = 0;
    std::vector<uint8_t> csd;  // SPS+PPS annex-b
};

struct DecodeTestResult {
    uint8_t profile_id = 0;
    uint32_t avg_us = 0;
    uint32_t p95_us = 0;
    uint16_t frames = 0;   // frames decoded
    uint16_t errors = 0;
};

struct Config {
    Codec codec = Codec::H264;
    uint16_t width = 1920, height = 1200;
    uint8_t fps = 60;
    uint32_t bitrate_kbps = 25000;
    uint8_t decoder_flags = 0;  // bit0 low-latency keys, bit1 qti low-latency ext, bit2 feed partial frames
    std::vector<uint8_t> csd;
    static constexpr uint8_t kLowLatency = 1, kVendorLowLatency = 2, kPartialFrames = 4;
};

struct VideoHeader {
    uint64_t pts_us = 0;       // capture time, PC clock (µs)
    uint32_t frame_id = 0;
    uint8_t slice = 0;
    uint8_t slices = 1;
    uint8_t frame_flags = 0;
    uint16_t encode_us = 0;    // capture -> bitstream ready
    uint16_t send_us = 0;      // bitstream ready -> handed to socket
    static constexpr size_t kSize = 8 + 4 + 1 + 1 + 1 + 2 + 2;
};

struct CursorPos {
    int16_t x = 0, y = 0;  // top-left of the cursor image, monitor coordinates (may be negative)
    uint8_t visible = 0;
    uint8_t buttons = 0;   // bit0 left, bit1 right, bit2 middle
};

struct CursorShape {
    uint16_t width = 0, height = 0, hot_x = 0, hot_y = 0;
    std::vector<uint8_t> rgba;
};

struct Vsync {
    uint64_t vsync_ns = 0;  // tablet clock
    uint32_t period_ns = 16666667;
};

struct Stats {
    uint16_t fps_centi = 0;
    uint32_t decode_avg_us = 0;
    uint32_t decode_p95_us = 0;
    uint16_t dropped = 0;
    uint16_t received = 0;
    uint32_t present_avg_us = 0;  // decode done -> rendered (OnFrameRenderedListener)
};

struct Pong {
    uint64_t orig_ns = 0;  // the PING's t_ns, echoed
    uint64_t peer_ns = 0;  // responder clock when answering
};

struct Notify {
    NotifyLevel level = NotifyLevel::Info;
    std::string text;
};

struct Touch {
    static constexpr uint8_t kDown = 0, kMove = 1, kUp = 2, kCancel = 3;
    static constexpr uint8_t kActionMask = 0x0F;
    static constexpr uint8_t kPen = 0x10;   // stylus, otherwise a finger
    static constexpr uint8_t kMore = 0x80;  // the next TOUCH belongs to the same frame
    uint8_t action = 0, pointer_id = 0;
    uint16_t x = 0, y = 0, pressure = 0;
};

// ---------------------------------------------------------------- framing

struct Header {
    MsgType type{};
    uint8_t flags = 0;
    uint32_t length = 0;
};

void write_header(uint8_t* out, MsgType t, uint32_t len, uint8_t flags = 0);
Header read_header(const uint8_t* in);

// Build a complete message (header + body).
std::vector<uint8_t> frame(MsgType t, const Writer& body, uint8_t flags = 0);
std::vector<uint8_t> frame_empty(MsgType t);

// Encoders (complete messages)
std::vector<uint8_t> encode(const Hello&);
std::vector<uint8_t> encode_settings(const KeyValues&);
std::vector<uint8_t> encode_test_report(const KeyValues&);
std::vector<uint8_t> encode(const SpeedtestData&);
std::vector<uint8_t> encode(const SpeedtestResult&);
std::vector<uint8_t> encode(const DecodeTestBegin&);
std::vector<uint8_t> encode_decode_frame(uint8_t profile_id, uint16_t frame_idx, std::span<const uint8_t> au);
std::vector<uint8_t> encode_decode_end(uint8_t profile_id);
std::vector<uint8_t> encode(const DecodeTestResult&);
std::vector<uint8_t> encode(const Config&);
// VIDEO: header bytes only; caller appends slice data (avoids copying the slice).
void encode_video_prefix(const VideoHeader&, uint32_t slice_len, uint8_t out[kHeaderSize + VideoHeader::kSize]);
std::vector<uint8_t> encode_video(const VideoHeader&, std::span<const uint8_t> data);
std::vector<uint8_t> encode(const CursorPos&);
std::vector<uint8_t> encode(const CursorShape&);
std::vector<uint8_t> encode_blank(bool on);
std::vector<uint8_t> encode(const Vsync&);
std::vector<uint8_t> encode(const Stats&);
std::vector<uint8_t> encode_ping(uint64_t t_ns);
std::vector<uint8_t> encode(const Pong&);
std::vector<uint8_t> encode_bye(ByeReason);
std::vector<uint8_t> encode(const Notify&);
std::vector<uint8_t> encode_command(CommandId);
std::vector<uint8_t> encode(const Touch&);

// Decoders (body only). Return nullopt on malformed input.
std::optional<Hello> decode_hello(std::span<const uint8_t>);
std::optional<KeyValues> decode_kv(std::span<const uint8_t>);
std::optional<SpeedtestResult> decode_speedtest_result(std::span<const uint8_t>);
std::optional<SpeedtestData> decode_speedtest_data(std::span<const uint8_t>);
std::optional<DecodeTestResult> decode_decode_test_result(std::span<const uint8_t>);
std::optional<Config> decode_config(std::span<const uint8_t>);
std::optional<VideoHeader> decode_video(std::span<const uint8_t>, std::span<const uint8_t>* data);
std::optional<CursorPos> decode_cursor_pos(std::span<const uint8_t>);
std::optional<CursorShape> decode_cursor_shape(std::span<const uint8_t>);
std::optional<Vsync> decode_vsync(std::span<const uint8_t>);
std::optional<Stats> decode_stats(std::span<const uint8_t>);
std::optional<uint64_t> decode_ping(std::span<const uint8_t>);
std::optional<Pong> decode_pong(std::span<const uint8_t>);
std::optional<ByeReason> decode_bye(std::span<const uint8_t>);
std::optional<bool> decode_blank(std::span<const uint8_t>);
std::optional<Notify> decode_notify(std::span<const uint8_t>);
std::optional<CommandId> decode_command(std::span<const uint8_t>);
std::optional<Touch> decode_touch(std::span<const uint8_t>);

// Incremental stream parser: feed bytes, pop complete messages.
class StreamParser {
public:
    struct Message {
        Header header;
        std::vector<uint8_t> body;
    };
    void feed(const uint8_t* data, size_t n);
    // Returns false when no complete message is buffered. Sets error() on garbage.
    bool next(Message& out);
    bool error() const { return error_; }
    size_t buffered() const { return buf_.size() - pos_; }

private:
    std::vector<uint8_t> buf_;
    size_t pos_ = 0;
    bool error_ = false;
};

}  // namespace td::proto
