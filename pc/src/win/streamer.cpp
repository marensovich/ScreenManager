#include "streamer.h"

#include <d3d11_1.h>

#include <cmath>
#include <cstdlib>

#include <ctime>

#include "core/h264.h"
#include "core/log.h"

namespace td::win {

bool Streamer::start(const GpuContext& gpu, const StreamParams& p, std::string* err) {
    stop();
    stop_ = false;
    init_state_ = 0;
    thread_ = std::thread([this, gpu, p] { run(gpu, p); });
    std::unique_lock lk(init_mu_);
    init_cv_.wait(lk, [&] { return init_state_ != 0; });
    if (init_state_ < 0) {
        if (err) *err = init_err_;
        lk.unlock();
        stop();
        return false;
    }
    return true;
}

void Streamer::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    running_ = false;
}

std::vector<uint8_t> Streamer::sequence_header() const {
    std::lock_guard lk(seq_mu_);
    return seq_header_;
}

void Streamer::set_paused(bool p) {
    bool was = paused_.exchange(p);
    if (was && !p) unpaused_ = true;
}

void Streamer::on_vsync(const proto::Vsync& v, const ClockSync& clk) {
    std::lock_guard lk(vs_mu_);
    planner_.on_vsync(v.vsync_ns, v.period_ns);
    clock_ = clk;
}

void Streamer::set_tablet_pipeline_ms(double decode_ms) {
    std::lock_guard lk(vs_mu_);
    tablet_decode_ms_ = decode_ms;
}

StreamerStats Streamer::stats() const {
    std::lock_guard lk(stats_mu_);
    return stats_;
}

std::wstring Streamer::record(double seconds, const std::filesystem::path& dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    time_t t = time(nullptr);
    tm lt;
    localtime_s(&lt, &t);
    wchar_t name[64];
    wcsftime(name, 64, L"rec-%Y%m%d-%H%M%S", &lt);
    record_base_ = (dir / name).wstring();
    record_until_ns_ = now_ns() + uint64_t(seconds * 1e9);
    record_start_ = true;
    force_idr_ = true;
    return record_base_;
}

bool Streamer::init_capture(const GpuContext& gpu, const StreamParams& p) {
    // A just-created virtual monitor needs a moment before DWM duplicates it.
    for (int i = 0; i < 40 && !stop_; ++i) {
        switch_to_input_desktop();
        if (cap_.init(gpu, p.gdi_name)) return true;
        Sleep(100);
    }
    return false;
}

void Streamer::run(GpuContext gpu, StreamParams p) {
    boost_thread(L"Capture");
    auto fail = [&](const std::string& e) {
        TD_LOGE("streamer: %s", e.c_str());
        std::lock_guard lk(init_mu_);
        init_err_ = e;
        init_state_ = -1;
        init_cv_.notify_all();
    };
    if (!init_capture(gpu, p)) return fail("не удалось начать захват монитора");

    EncoderParams ep = p.enc;
    if (cap_.width() != ep.width || cap_.height() != ep.height) {
        if (!p.allow_size_mismatch)
            TD_LOGW("output is %ux%u, profile %ux%u: streaming the output size", cap_.width(), cap_.height(), ep.width,
                    ep.height);
        ep.width = cap_.width() & ~1u;
        ep.height = cap_.height() & ~1u;
    }
    std::string err;
    if (!enc_.init(gpu.device.Get(), ep, &err)) return fail("NVENC: " + err);
    actual_ = enc_.params();
    {
        std::lock_guard lk(seq_mu_);
        seq_header_ = enc_.sequence_header();
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = cap_.width();
    td.Height = cap_.height();
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    if (FAILED(gpu.device->CreateTexture2D(&td, nullptr, &staging_))) return fail("staging texture");
    // Start from black so that the very first IDR is valid even before DWM delivers an image.
    {
        ComPtr<ID3D11RenderTargetView> v;
        if (SUCCEEDED(gpu.device->CreateRenderTargetView(enc_.input(), nullptr, &v))) {
            float black[4] = {0, 0, 0, 1};
            gpu.context->ClearRenderTargetView(v.Get(), black);
        }
    }
    // The captured image goes straight into the encoder's input (one copy per frame). staging_ keeps a clean copy
    // only while the cursor is baked into the video: re-encoding for a cursor move then needs the image without
    // the old cursor. Two full-frame copies per frame were ~9% of the 3D engine on an RTX 3070 at 1920x1200@60.
    bool enc_clean = false;     // enc_.input() holds the last captured image without a cursor drawn on it
    bool staging_valid = false; // staging_ holds it
    if (p.cursor != CursorMode::Local) compositor_.init(gpu.device.Get());

    // TD_SYNTHETIC=1: diagnostic source instead of the desktop (moving bars at the refresh rate). Lets the whole
    // chain be checked when DWM produces no frames (display off, locked PC, headless test machine).
    ComPtr<ID3D11RenderTargetView> syn_rtv;
    ComPtr<ID3D11DeviceContext1> syn_ctx;
    if (const wchar_t* e = _wgetenv(L"TD_SYNTHETIC"); e && *e == L'1') {
        gpu.device->CreateRenderTargetView(enc_.input(), nullptr, &syn_rtv);
        gpu.context.As(&syn_ctx);
        if (syn_rtv && syn_ctx) TD_LOGW("TD_SYNTHETIC=1: streaming a test pattern instead of the desktop");
        else syn_rtv.Reset();
    }
    uint64_t syn_next = now_ns();
    uint32_t syn_n = 0;

    running_ = true;
    paused_ = p.start_paused;
    {
        std::lock_guard lk(init_mu_);
        init_state_ = 1;
        init_cv_.notify_all();
    }

    const uint64_t interval_ns = 1'000'000'000ull / std::max<uint32_t>(p.refresh_hz, 1);
    // Cap the encode rate at the profile's fps: the profile may ask for fewer frames than the monitor runs at
    // (1920x1200@30 on a 60 Hz monitor), and DWM updates an IddCx monitor faster than its declared rate anyway
    // (SudoVDA 60 Hz next to a 144 Hz main display: up to ~140 captures/s, all of them encoded and sent while the
    // tablet shows 60). Fixed schedule: a frame is due every period from the previous due time, not from the
    // last encode, so captures at 144 Hz still give 60 encodes/s; a capture up to a quarter period early counts.
    const uint64_t enc_period_ns = p.enc.fps ? 1'000'000'000ull / p.enc.fps : 0;
    uint64_t enc_due_ns = 0;
    bool dirty = true;  // first frame
    force_idr_ = true;
    bool last_baked = false;
    uint64_t last_capture_ns = now_ns();
    uint64_t defer_until = 0;
    uint64_t last_encoded_capture = 0;
    // Goal: RAM <= 40 MB. ~60 MB of the working set at this point are pages touched only while the NVIDIA driver,
    // D3D11 and NVENC initialised; drop them once the stream runs (measured: 66 MB -> 6-8 MB steady state,
    // encode time unchanged). TD_NO_TRIM=1 disables it.
    uint64_t trim_at = 0;
    if (const wchar_t* e = _wgetenv(L"TD_NO_TRIM"); !(e && *e == L'1')) trim_at = now_ns() + 2'000'000'000ull;
    win_start_ns_ = now_ns();
    D3D11_BOX box{0, 0, 0, actual_.width, actual_.height, 1};
    int lost_ms = 0;

    while (!stop_) {
        if (uint32_t kb = new_bitrate_.exchange(0)) enc_.set_bitrate(kb);
        if (unpaused_.exchange(false)) {
            dirty = true;
            force_idr_ = true;
        }
        if (record_start_.exchange(false)) {
            if (rec_h264_) fclose(rec_h264_);
            if (rec_csv_) fclose(rec_csv_);
            rec_h264_ = _wfopen((record_base_ + L".h264").c_str(), L"wb");
            rec_csv_ = _wfopen((record_base_ + L".csv").c_str(), L"w");
            if (rec_csv_) fputs("frame_id,pts_us,bytes,idr,encode_us,slices,cursor_baked,backlog\n", rec_csv_);
            if (rec_h264_) fwrite(seq_header_.data(), 1, seq_header_.size(), rec_h264_);
            TD_LOGI("recording to %ls", record_base_.c_str());
        }

        UINT timeout = 100;
        if (dirty) timeout = 4;  // a frame is owed (backpressure / vsync deferral): retry soon
        DesktopCapture::Info info;
        DesktopCapture::Result r;
        uint64_t t;
        if (syn_rtv) {
            uint64_t now = now_ns();
            if (syn_next > now) Sleep(DWORD((syn_next - now) / 1'000'000));
            syn_next = std::max(syn_next + interval_ns, now_ns());
            t = now_ns();
            const float W = float(actual_.width), H = float(actual_.height);
            float bg[4] = {0.08f, 0.09f, 0.12f, 1};
            syn_ctx->ClearView(syn_rtv.Get(), bg, nullptr, 0);
            // a vertical bar sweeping once a second + a frame counter as 8 binary blocks
            float x = std::fmod(float(syn_n) / float(p.refresh_hz ? p.refresh_hz : 60), 1.0f) * (W - W / 16);
            D3D11_RECT bar{LONG(x), LONG(H / 4), LONG(x + W / 16), LONG(H * 3 / 4)};
            float c1[4] = {0.95f, 0.55f, 0.1f, 1};
            syn_ctx->ClearView(syn_rtv.Get(), c1, &bar, 1);
            for (int b = 0; b < 8; ++b) {
                D3D11_RECT blk{LONG(W / 16 * (b + 4)), LONG(H / 16), LONG(W / 16 * (b + 5) - 8), LONG(H / 8)};
                float on[4] = {1, 1, 1, 1}, off[4] = {0.25f, 0.25f, 0.25f, 1};
                syn_ctx->ClearView(syn_rtv.Get(), (syn_n >> (7 - b)) & 1 ? on : off, &blk, 1);
            }
            ++syn_n;
            // synthetic cursor (for local-cursor checks on the tablet): a 24x24 arrow circling the centre
            if (syn_n == 1 && p.cursor != CursorMode::Video) {
                proto::CursorShape cs;
                cs.width = cs.height = 24;
                cs.rgba.assign(24 * 24 * 4, 0);
                for (int yy = 0; yy < 24; ++yy)
                    for (int xx = 0; xx <= yy && xx < 16; ++xx) {
                        uint8_t* px = &cs.rgba[size_t(yy * 24 + xx) * 4];
                        bool edge = xx == 0 || xx == yy || xx == 15 || yy == 23;
                        px[0] = px[1] = px[2] = edge ? 0 : 255;
                        px[3] = 255;
                    }
                conn_.send_control(proto::encode(cs));
            }
            {
                double a = double(syn_n) * 0.05;
                proto::CursorPos cp;
                cp.x = int16_t(W / 2 + float(std::cos(a)) * H / 3);
                cp.y = int16_t(H / 2 + float(std::sin(a)) * H / 3);
                cp.visible = 1;
                cursor_ = cp;
                if (p.cursor != CursorMode::Video) conn_.send_control(proto::encode(cp));
            }
            r = DesktopCapture::Result::Timeout;
            last_capture_ns = t;
            dirty = true;
        } else {
            r = cap_.acquire(timeout, info);
            t = now_ns();
        }
        roll_stats(t);
        if (trim_at && t >= trim_at) {
            trim_at = 0;
            double before = process_memory().ws_mb;
            trim_working_set();
            TD_LOGI("memory: working set trimmed after start-up, %.1f MB -> %.1f MB", before, process_memory().ws_mb);
        }

        if (r == DesktopCapture::Result::AccessLost || r == DesktopCapture::Result::Error) {
            // Desktop switch (lock screen / UAC), mode change, or the monitor went away.
            switch_to_input_desktop();
            if (cap_.init(gpu, p.gdi_name)) {
                lost_ms = 0;
                dirty = true;
                force_idr_ = true;
                if (cap_.width() != td.Width || cap_.height() != td.Height) {
                    if (on_fatal) on_fatal("размер монитора изменился");
                    break;
                }
            } else {
                Sleep(50);
                lost_ms += 50;
                if (lost_ms > 10000) {
                    if (on_fatal) on_fatal("захват монитора потерян");
                    break;
                }
            }
            continue;
        }

        bool cursor_changed = false;
        if (r == DesktopCapture::Result::Frame) {
            uint8_t buttons = 0;
            if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) buttons |= 1;
            if (GetAsyncKeyState(VK_RBUTTON) & 0x8000) buttons |= 2;
            if (GetAsyncKeyState(VK_MBUTTON) & 0x8000) buttons |= 4;
            if (info.shape_changed) {
                conn_.send_control(proto::encode(info.shape));
                compositor_.set_shape(info.shape);
                cursor_changed = true;
            }
            proto::CursorPos np = cursor_;
            if (info.pointer_moved) {
                np.x = info.cursor.x;
                np.y = info.cursor.y;
                np.visible = info.cursor.visible;
            }
            np.buttons = buttons;
            if (np.visible != cursor_.visible || np.buttons != cursor_.buttons)
                TD_LOGD("cursor: visible %d buttons %d at %d,%d", np.visible, np.buttons, np.x, np.y);
            if (np.x != cursor_.x || np.y != cursor_.y || np.visible != cursor_.visible || np.buttons != cursor_.buttons) {
                cursor_ = np;
                conn_.send_control(proto::encode(cursor_));
                cursor_changed = true;
            }
            if (info.image_updated && cap_.texture()) {
                // NVENC encodes synchronously in this thread, so its input is free here
                gpu.context->CopySubresourceRegion(enc_.input(), 0, 0, 0, 0, cap_.texture(), 0, &box);
                enc_clean = true;
                staging_valid = false;
                last_capture_ns = t;
                dirty = true;
            }
            cap_.release();  // give the image back to DWM as early as possible
        }

        bool baked = p.cursor == CursorMode::Video ||
                     (p.cursor == CursorMode::Hybrid && cursor_.buttons != 0 && cursor_.visible);
        baked = baked && compositor_.has_shape() && cursor_.visible;
        if (baked != last_baked || (baked && cursor_changed)) dirty = true;

        if (!dirty || paused_) {
            if (paused_) dirty = false;
            continue;
        }
        if (conn_.video_backlog() > 1) {  // the link is behind: do not produce stale frames
            ++win_skipped_;
            continue;
        }
        if (p.vsync_sync && p.refresh_hz > 60 && !force_idr_) {
            std::lock_guard lk(vs_mu_);
            planner_.set_pipeline_ns(uint64_t((stats_.encode_avg_ms + 1.5 + tablet_decode_ms_) * 1e6));
            planner_.set_margin_ns(uint64_t(p.vsync_margin_us) * 1000);
            if (defer_until == 0 && !planner_.should_encode(last_capture_ns, interval_ns, clock_)) {
                defer_until = last_capture_ns + interval_ns + 2'000'000;  // next capture should arrive by then
            }
            if (defer_until && t < defer_until && t - last_capture_ns < interval_ns + 2'000'000) continue;
        }
        defer_until = 0;
        if (enc_period_ns && !force_idr_) {
            // Too early: skip this image (stays dirty). Once due, the next capture is encoded as soon as it
            // arrives; the skipped image is sent only if nothing newer comes within one refresh, so the last change
            // of a burst still reaches the tablet. Encoding the skipped image the moment it falls due would delay
            // every frame instead (30 of 60 Hz: +13 ms each).
            uint64_t now = now_ns();
            if (now + enc_period_ns / 4 < enc_due_ns) continue;
            if (last_capture_ns != t && now < enc_due_ns + interval_ns) continue;
        }
        if (enc_period_ns) enc_due_ns = std::max(enc_due_ns, now_ns() - enc_period_ns / 2) + enc_period_ns;

        if (baked) {
            if (enc_clean && !staging_valid) {
                gpu.context->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, enc_.input(), 0, &box);
                staging_valid = true;
            } else if (!enc_clean && staging_valid) {
                gpu.context->CopySubresourceRegion(enc_.input(), 0, 0, 0, 0, staging_.Get(), 0, &box);
            }
            compositor_.draw(gpu.context.Get(), enc_.input(), cursor_.x, cursor_.y);
            enc_clean = false;
        } else if (!enc_clean && staging_valid) {
            gpu.context->CopySubresourceRegion(enc_.input(), 0, 0, 0, 0, staging_.Get(), 0, &box);
            enc_clean = true;
        }
        last_baked = baked;
        // re-encoding an already sent image (unpause, cursor baking): its latency starts now
        uint64_t cap_ns = last_capture_ns == last_encoded_capture ? t : last_capture_ns;
        last_encoded_capture = last_capture_ns;
        encode_and_send(gpu, cap_ns, baked);
        dirty = false;
    }

    if (rec_h264_) fclose(rec_h264_);
    if (rec_csv_) fclose(rec_csv_);
    rec_h264_ = rec_csv_ = nullptr;
    record_until_ns_ = 0;
    cap_.shutdown();
    enc_.shutdown();
    running_ = false;
    if (trim_at == 0) trim_working_set();  // the driver frees the NVENC session; give its pages back too
}

void Streamer::encode_and_send(const GpuContext&, uint64_t capture_ns, bool baked) {
    bool idr = force_idr_.exchange(false);
    NvEncoder::Output out;
    if (frame_id_ < 3 || idr) TD_LOGD("encode frame %u force_idr=%d", frame_id_ + 1, idr);
    if (!enc_.encode(idr, out)) {
        TD_LOGW("encode failed");
        force_idr_ = true;
        return;
    }
    auto f = std::make_shared<EncodedFrame>();
    f->data = std::move(out.data);
    for (auto& g : h264::group_slices(f->data)) f->slices.emplace_back(g.offset, g.size);
    if (f->slices.empty()) return;
    if (f->slices.size() > 255) {  // protocol: u8 slice count; merge everything into one unit
        f->slices.assign(1, {0, f->data.size()});
    }
    f->ready_ns = now_ns();
    auto& h = f->header;
    h.pts_us = capture_ns / 1000;
    h.frame_id = ++frame_id_;
    h.frame_flags = uint8_t((out.idr ? proto::kFrameKey : 0) | (baked ? proto::kFrameCursorBaked : 0));
    uint64_t enc_us = (f->ready_ns - capture_ns) / 1000;
    h.encode_us = uint16_t(enc_us > 65535 ? 65535 : enc_us);
    if (out.idr) {
        // keep the CONFIG csd in sync with what the encoder emits
        std::lock_guard lk(seq_mu_);
        seq_header_ = enc_.sequence_header();
    }
    conn_.send_video(f);

    if (record_until_ns_.load()) write_record(*f, out.idr);

    win_frames_++;
    win_bytes_ += f->data.size();
    win_encode_ms_ += double(enc_us) / 1000.0;
    roll_stats(now_ns());
}

// Called from the capture loop too (it wakes at least every 100 ms), so a static desktop reads as 0 FPS
// instead of keeping the last busy second forever.
void Streamer::roll_stats(uint64_t now) {
    if (now - win_start_ns_ >= 1'000'000'000ull) {
        double sec = double(now - win_start_ns_) / 1e9;
        std::lock_guard lk(stats_mu_);
        stats_.fps = win_frames_ / sec;
        stats_.kbps = double(win_bytes_) * 8 / 1000 / sec;
        stats_.encode_avg_ms = win_frames_ ? win_encode_ms_ / win_frames_ : 0;
        if (win_frames_ && ++stats_log_n_ % 5 == 0)
            TD_LOGD("stats: %.1f fps, capture->sent %.1f ms, %.0f kbit/s", stats_.fps, stats_.encode_avg_ms, stats_.kbps);
        stats_.skipped_backpressure = win_skipped_;
        stats_.frames += win_frames_;
        win_start_ns_ = now;
        win_frames_ = 0;
        win_bytes_ = 0;
        win_encode_ms_ = 0;
        win_skipped_ = 0;
    }
}

void Streamer::write_record(const EncodedFrame& f, bool idr) {
    if (now_ns() > record_until_ns_.load()) {
        if (rec_h264_) fclose(rec_h264_);
        if (rec_csv_) fclose(rec_csv_);
        rec_h264_ = rec_csv_ = nullptr;
        record_until_ns_ = 0;
        TD_LOGI("recording finished");
        return;
    }
    if (rec_h264_) fwrite(f.data.data(), 1, f.data.size(), rec_h264_);
    if (rec_csv_)
        fprintf(rec_csv_, "%u,%llu,%zu,%d,%u,%zu,%d,%d\n", f.header.frame_id, (unsigned long long)f.header.pts_us,
                f.data.size(), idr ? 1 : 0, f.header.encode_us, f.slices.size(),
                (f.header.frame_flags & proto::kFrameCursorBaked) ? 1 : 0, conn_.video_backlog());
}

}  // namespace td::win
