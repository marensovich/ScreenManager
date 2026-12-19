// The hot path: DXGI duplication -> (GPU copy) -> NVENC -> slices -> socket.
// Sleeps inside AcquireNextFrame; static screen = no encode, no send. Cursor position/shape go separately on the
// control queue. Never encodes a frame while more than one frame is still in the socket (no stale frames, and the
// reference chain is never broken, so no IDR is needed after congestion).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "capture.h"
#include "core/config.h"
#include "core/stats.h"
#include "core/vsync.h"
#include "cursor_compositor.h"
#include "nvenc.h"
#include "transport.h"

namespace td::win {

struct StreamParams {
    std::wstring gdi_name;
    EncoderParams enc;
    CursorMode cursor = CursorMode::Hybrid;
    bool vsync_sync = true;
    uint32_t vsync_margin_us = 2500;
    uint32_t refresh_hz = 60;
    bool allow_size_mismatch = false;  // dev mode: stream whatever size the output has
    bool start_paused = true;          // nothing is sent until set_paused(false) (CONFIG goes first)
};

struct StreamerStats {
    double fps = 0;           // encoded frames per second
    double encode_avg_ms = 0; // capture -> bitstream
    double kbps = 0;
    uint32_t skipped_backpressure = 0;
    uint32_t frames = 0;
};

class Streamer {
public:
    explicit Streamer(Connection& conn) : conn_(conn) {}
    ~Streamer() { stop(); }

    // Starts the capture thread and waits until capture + encoder are initialised.
    bool start(const GpuContext& gpu, const StreamParams& p, std::string* err);
    void stop();
    bool running() const { return running_; }

    // Actual encoder parameters (may differ from the request in dev mode) and the patched SPS/PPS.
    EncoderParams params() const { return actual_; }
    std::vector<uint8_t> sequence_header() const;

    void request_idr() { force_idr_ = true; }
    void set_paused(bool p);  // BLANK: keep capturing, stop encoding
    bool paused() const { return paused_; }
    void set_bitrate(uint32_t kbps) { new_bitrate_ = kbps; }
    void on_vsync(const proto::Vsync& v, const ClockSync& clk);
    void set_tablet_pipeline_ms(double decode_ms);

    // Records the next `seconds` of video to <dir>/rec-*.h264 + .csv. Returns the base path.
    std::wstring record(double seconds, const std::filesystem::path& dir);
    bool recording() const { return record_until_ns_.load() != 0; }

    StreamerStats stats() const;
    std::function<void(const std::string&)> on_fatal;  // capture could not be restored

private:
    void run(GpuContext gpu, StreamParams p);
    bool init_capture(const GpuContext& gpu, const StreamParams& p);
    void encode_and_send(const GpuContext& gpu, uint64_t capture_ns, bool baked);
    void roll_stats(uint64_t now);
    void write_record(const EncodedFrame& f, bool idr);

    Connection& conn_;
    std::thread thread_;
    std::atomic<bool> stop_{false}, running_{false};
    std::atomic<bool> force_idr_{false}, paused_{false}, unpaused_{false};
    std::atomic<uint32_t> new_bitrate_{0};

    // init handshake
    std::mutex init_mu_;
    std::condition_variable init_cv_;
    int init_state_ = 0;  // 0 pending, 1 ok, -1 failed
    std::string init_err_;

    DesktopCapture cap_;
    NvEncoder enc_;
    CursorCompositor compositor_;
    ComPtr<ID3D11Texture2D> staging_;
    uint32_t stats_log_n_ = 0;  // clean copy of the last captured image
    EncoderParams actual_;
    std::vector<uint8_t> seq_header_;
    mutable std::mutex seq_mu_;

    proto::CursorPos cursor_{};
    uint32_t frame_id_ = 0;

    mutable std::mutex vs_mu_;
    VsyncPlanner planner_;
    ClockSync clock_;
    double tablet_decode_ms_ = 6;

    // recording
    std::atomic<uint64_t> record_until_ns_{0};
    std::atomic<bool> record_start_{false};
    std::wstring record_base_;
    FILE* rec_h264_ = nullptr;
    FILE* rec_csv_ = nullptr;

    // stats (1 s window)
    mutable std::mutex stats_mu_;
    StreamerStats stats_;
    uint64_t win_start_ns_ = 0;
    uint32_t win_frames_ = 0;
    uint64_t win_bytes_ = 0;
    double win_encode_ms_ = 0;
    uint32_t win_skipped_ = 0;
};

}  // namespace td::win
