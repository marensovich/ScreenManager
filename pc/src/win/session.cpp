#include "session.h"

#include <algorithm>
#include <ctime>

#include "app.h"
#include "core/log.h"
#include "test_scene.h"
#include "usb_speed.h"

namespace td::win {

using proto::MsgType;
using Msg = proto::StreamParser::Message;

namespace {
constexpr uint8_t kSpeedBlocks = 3;
constexpr uint8_t kChunksPerBlock = 16;  // 16 x 1 MiB = 16 MiB per block
constexpr size_t kChunk = 1024 * 1024;
constexpr double kDecodeClipSeconds = 2.0;
constexpr uint64_t kPingTimeoutNs = 2'000'000'000ull;

std::span<const uint8_t> body(const Msg& m) { return {m.body.data(), m.body.size()}; }
}  // namespace

Session::Session(App& app, SOCKET s) : app_(app), conn_(s) {}

Session::~Session() {
    stop(proto::ByeReason::ServiceStopped);
    if (thread_.joinable()) thread_.join();
}

void Session::start() {
    last_rx_ns_ = now_ns();
    conn_.start([this](Msg&& m) { on_message(std::move(m)); },
                [this] {
                    std::lock_guard lk(mu_);
                    cv_.notify_all();
                });
    thread_ = std::thread([this] { run(); });
}

void Session::stop(proto::ByeReason why) {
    if (stop_.exchange(true)) return;
    bye_reason_ = why;
    std::lock_guard lk(mu_);
    inbox_.push_back(SessionEvent::Stop);
    cv_.notify_all();
}

void Session::post(SessionEvent e) {
    std::lock_guard lk(mu_);
    inbox_.push_back(e);
    cv_.notify_all();
}

std::string Session::serial() const {
    std::lock_guard lk(snap_mu_);
    return snap_.serial;
}

SessionSnapshot Session::snapshot() const {
    std::lock_guard lk(snap_mu_);
    return snap_;
}

std::wstring Session::record(double seconds) {
    std::lock_guard lk(snap_mu_);  // streamer_ is replaced only by the session thread under the same lock
    if (!streamer_ || !streamer_->running()) return {};
    return streamer_->record(seconds, data_dir() / L"recordings");
}

void Session::set_phase(const std::string& p) {
    {
        std::lock_guard lk(snap_mu_);
        snap_.phase = p;
    }
    app_.on_session_changed();
}

// Reader thread: answer PING immediately (RTT measurements must not wait behind the session thread).
void Session::on_message(Msg&& m) {
    last_rx_ns_ = now_ns();
    if (m.header.type == MsgType::Ping) {
        if (auto t = proto::decode_ping(body(m))) conn_.send_control(proto::encode(proto::Pong{*t, now_ns()}));
        return;
    }
    std::lock_guard lk(mu_);
    inbox_.push_back(std::move(m));
    cv_.notify_all();
}

void Session::pump(DWORD timeout_ms) {
    std::unique_lock lk(mu_);
    cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&] { return !inbox_.empty() || !conn_.open(); });
    while (!inbox_.empty()) {
        Item it = std::move(inbox_.front());
        inbox_.pop_front();
        lk.unlock();
        if (auto* m = std::get_if<Msg>(&it)) handle(*m);
        else handle_event(std::get<SessionEvent>(it));
        lk.lock();
    }
}

std::optional<Msg> Session::wait_for(MsgType type, DWORD timeout_ms) {
    uint64_t deadline = now_ns() + uint64_t(timeout_ms) * 1'000'000;
    std::unique_lock lk(mu_);
    while (!stop_ && conn_.open()) {
        for (auto it = inbox_.begin(); it != inbox_.end(); ++it) {
            if (auto* m = std::get_if<Msg>(&*it); m && m->header.type == type) {
                Msg r = std::move(*m);
                inbox_.erase(it);
                return r;
            }
        }
        // handle everything that is not awaited (STATS, VSYNC, BYE...) except deferred UI events
        for (auto it = inbox_.begin(); it != inbox_.end();) {
            if (auto* m = std::get_if<Msg>(&*it)) {
                Msg copy = std::move(*m);
                it = inbox_.erase(it);
                lk.unlock();
                handle(copy);
                lk.lock();
                it = inbox_.begin();
            } else if (std::get<SessionEvent>(*it) == SessionEvent::Stop) {
                return std::nullopt;
            } else {
                ++it;
            }
        }
        uint64_t now = now_ns();
        if (now >= deadline) return std::nullopt;
        cv_.wait_for(lk, std::chrono::nanoseconds(std::min<uint64_t>(deadline - now, 100'000'000)));
    }
    return std::nullopt;
}

void Session::notify(proto::NotifyLevel lvl, const std::string& text, bool tray) {
    conn_.send_control(proto::encode(proto::Notify{lvl, text}));
    if (tray) app_.tray_notify(lvl, text);
    if (lvl != proto::NotifyLevel::Info) TD_LOGW("notify: %s", text.c_str());
}

std::pair<uint16_t, uint16_t> Session::screen_size() const {
    uint16_t w = hello_.screen_width, h = hello_.screen_height;
    // profiles are landscape; the tablet reports its current natural (landscape) size
    if (w < h) std::swap(w, h);
    return {w, h};
}

// ------------------------------------------------------------------ main flow

void Session::run() {
    set_phase("подключение");
    auto hm = wait_for(MsgType::Hello, 5000);
    if (!hm) {
        TD_LOGW("session: no HELLO");
        conn_.send_control(proto::encode_bye(proto::ByeReason::Timeout));
        conn_.close();
        finished_ = true;
        app_.on_session_ended(this, serial_, false);
        return;
    }
    auto h = proto::decode_hello(body(*hm));
    if (!h || h->version != proto::kProtocolVersion) {
        notify(proto::NotifyLevel::Error, "Несовместимая версия приложения на планшете: обновите приложение", true);
        conn_.send_control(proto::encode_bye(proto::ByeReason::ProtocolError));
        conn_.close();
        finished_ = true;
        app_.on_session_ended(this, serial_, false);
        return;
    }
    hello_ = *h;
    serial_ = hello_.serial.empty() ? app_.guess_serial() : hello_.serial;
    TD_LOGI("HELLO from %s (%s), Android SDK %u, screen %ux%u @ %.2f Hz, %zu decoders", serial_.c_str(),
            hello_.model.c_str(), hello_.android_sdk, hello_.screen_width, hello_.screen_height,
            hello_.refresh_centihz / 100.0, hello_.decoders.size());
    {
        TabletConfig tc = app_.tablet_config(serial_, hello_.model);
        settings_ = tc.settings;
        test_ = tc.test;
        std::lock_guard lk(snap_mu_);
        snap_.active = true;
        snap_.serial = serial_;
        snap_.model = hello_.model;
        snap_.test = test_;
        for (auto& d : hello_.decoders)
            if (d.codec == proto::Codec::H264 && (d.flags & proto::DecoderInfo::kHardware)) {
                snap_.decoder = d.name;
                break;
            }
    }
    app_.on_session_started(this, serial_);

    gpu_ = create_gpu(app_.config_copy().gpu);
    if (!gpu_ || !NvEncoder::runtime_available(nullptr)) {
        notify(proto::NotifyLevel::Error, "NVENC недоступен: нужна видеокарта NVIDIA с актуальным драйвером", true);
    }

    send_settings();
    bool ok = true;
    if (!test_.valid) {
        ok = run_full_test();
    } else if (!quick_check()) {
        TD_LOGI("quick cable check differs from the saved result: full test");
        ok = run_full_test();
    } else {
        send_test_report();
    }

    if (ok && !stop_ && conn_.open()) start_stream(false);

    while (!stop_ && conn_.open()) {
        pump(100);
        if (streamer_ && streamer_->running()) {
            auto st = streamer_->stats();
            std::lock_guard lk(snap_mu_);
            snap_.pc = st;
        }
        uint64_t now = now_ns();
        if (now - last_ping_ns_ > 1'000'000'000ull) {
            last_ping_ns_ = now;
            conn_.send_control(proto::encode_ping(now));
        }
        if (now - last_rx_ns_.load() > kPingTimeoutNs) {
            TD_LOGW("session: no data from tablet for 2 s");
            bye_reason_ = proto::ByeReason::Timeout;
            break;
        }
    }
    stop_stream();
    if (conn_.open()) {
        conn_.send_control(proto::encode_bye(bye_reason_.load()));
        conn_.close();
    }
    {
        std::lock_guard lk(snap_mu_);
        snap_.active = false;
    }
    finished_ = true;
    TD_LOGI("session %s ended (reason %d)", serial_.c_str(), int(bye_reason_.load()));
    app_.on_session_ended(this, serial_, true);
}

void Session::handle(const Msg& m) {
    switch (m.header.type) {
        case MsgType::Pong:
            if (auto p = proto::decode_pong(body(m))) {
                uint64_t now = now_ns();
                clock_.add(p->orig_ns, p->peer_ns, now);
                std::lock_guard lk(snap_mu_);
                snap_.rtt_ms = double(clock_.last_rtt_ns()) / 1e6;
            }
            break;
        case MsgType::Vsync:
            if (auto v = proto::decode_vsync(body(m)); v && streamer_) streamer_->on_vsync(*v, clock_);
            break;
        case MsgType::Stats:
            if (auto s = proto::decode_stats(body(m))) {
                {
                    std::lock_guard lk(snap_mu_);
                    snap_.tablet = *s;
                }
                if (streamer_) streamer_->set_tablet_pipeline_ms(s->decode_avg_us / 1000.0);
                // Low FPS counts only when the PC really produced (or wanted to produce) a full-rate stream:
                // a static desktop or a 30 FPS video is not a tablet problem. Skipped frames (backpressure)
                // mean the link or the decoder could not keep up.
                bool motion = false;
                if (streamer_) {
                    auto st = streamer_->stats();
                    motion = st.fps + st.skipped_backpressure >= 0.9 * profile_.fps;
                }
                // decode p95 is meaningful only for seconds in which frames arrived
                double p95 = s->received > 0 ? s->decode_p95_us / 1000.0 : 0.0;
                // the 55-FPS rule of the spec is for 60 FPS profiles: scale it for 30 FPS ones
                double fps60 = profile_.fps ? s->fps_centi / 100.0 * 60.0 / profile_.fps : s->fps_centi / 100.0;
                double frame_ms = 1000.0 / (profile_.fps ? profile_.fps : 60);
                if (!blanked_ && degradation_.on_stats(fps60, p95, motion, frame_ms)) {
                    notify(proto::NotifyLevel::Warning,
                           "Просадка FPS или медленное декодирование уже 10 с: проверьте кабель или выберите профиль "
                           "ниже",
                           true);
                }
                app_.on_session_changed();
            }
            break;
        case MsgType::IdrRequest:
            if (streamer_) streamer_->request_idr();
            break;
        case MsgType::Bye: {
            auto r = proto::decode_bye(body(m)).value_or(proto::ByeReason::Unknown);
            TD_LOGI("BYE from tablet (%d)", int(r));
            bye_reason_ = r;
            stop_ = true;
            break;
        }
        case MsgType::Settings:
            if (auto kv = proto::decode_kv(body(m))) {
                auto ch = apply_settings(settings_, *kv);
                for (auto& e : ch.errors) TD_LOGW("bad setting from tablet: %s", e.c_str());
                app_.store_tablet(serial_, hello_.model, settings_, test_);
                send_settings();
                if (streaming_ && (ch.profile_changed || ch.display_changed)) start_stream(true);
                else if (streaming_ && ch.encoder_changed) start_stream(false);
                update_blank();
                if (!settings_.touch) touch_.stop();
                else if (streaming_ && !blanked_ && ch.touch_changed) touch_.start(monitor_->gdi_name);
            }
            break;
        case MsgType::Command:
            if (auto c = proto::decode_command(body(m))) {
                switch (*c) {
                    case proto::CommandId::Retest: handle_event(SessionEvent::Retest); break;
                    case proto::CommandId::ResetProfile:
                        settings_.width = settings_.height = 0;
                        settings_.fps = 0;
                        settings_.bitrate_kbps = 0;
                        app_.store_tablet(serial_, hello_.model, settings_, test_);
                        send_settings();
                        if (streaming_) start_stream(true);
                        break;
                    case proto::CommandId::RestartStream: handle_event(SessionEvent::RestartStream); break;
                    case proto::CommandId::LatencyTest: app_.post_latency_test(); break;
                    default: TD_LOGW("unknown COMMAND %u", unsigned(*c)); break;
                }
            }
            break;
        case MsgType::Touch:
            if (settings_.touch && streaming_ && !blanked_) {
                if (auto t = proto::decode_touch(body(m))) touch_.push(*t);
            }
            break;
        default:
            TD_LOGD("unexpected %s", proto::to_string(m.header.type));
            break;
    }
}

void Session::handle_event(SessionEvent e) {
    switch (e) {
        case SessionEvent::Retest: {
            bool was = streaming_;
            stop_stream();
            if (run_full_test() && was) start_stream(true);
            break;
        }
        case SessionEvent::RestartStream:
            if (hello_.version) start_stream(false);
            break;
        case SessionEvent::RecreateMonitor:
            if (hello_.version) start_stream(true);
            break;
        case SessionEvent::LockChanged: update_blank(); break;
        case SessionEvent::SettingsChanged:
            gpu_ = create_gpu(app_.config_copy().gpu);
            if (streaming_) start_stream(false);
            break;
        case SessionEvent::Stop: stop_ = true; break;
    }
}

void Session::send_settings() {
    conn_.send_control(proto::encode_settings(settings_to_kv(settings_, effective_profile(settings_, test_))));
}

void Session::send_test_report() {
    auto [w, h] = screen_size();
    conn_.send_control(proto::encode_test_report(test_to_kv(test_, w, h)));
    std::lock_guard lk(snap_mu_);
    snap_.test = test_;
}

// ------------------------------------------------------------------ cable / decoder test

std::optional<double> Session::speed_block(uint8_t id, uint8_t chunks) {
    static const std::vector<uint8_t> payload = [] {
        std::vector<uint8_t> p(kChunk);
        uint32_t x = 0x9E3779B9;
        for (auto& b : p) {  // incompressible
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            b = uint8_t(x);
        }
        return p;
    }();
    for (uint8_t c = 0; c < chunks; ++c) {
        proto::SpeedtestData d{id, c, chunks, payload};
        conn_.send_bulk(proto::encode(d));
    }
    auto r = wait_for(MsgType::SpeedtestResult, 30000);
    if (!r) return std::nullopt;
    auto res = proto::decode_speedtest_result(body(*r));
    if (!res || res->elapsed_us == 0) return std::nullopt;
    return double(res->bytes) * 8.0 / double(res->elapsed_us);  // bits/us == Mbit/s
}

bool Session::quick_check() {
    set_phase("быстрая проверка кабеля");
    auto mbps = speed_block(100, 16);  // one 16 MiB block
    if (!mbps) return false;
    TD_LOGI("quick check: %.1f Mbit/s (saved %.1f)", *mbps, test_.link.throughput_mbps);
    return quick_check_matches(test_.link.throughput_mbps, *mbps);
}

void Session::measure_rtt(LinkTest& t, int samples) {
    std::vector<double> rtts;
    for (int i = 0; i < samples && !stop_; ++i) {
        uint64_t t0 = now_ns();
        conn_.send_control(proto::encode_ping(t0));
        auto m = wait_for(MsgType::Pong, 1000);
        if (!m) continue;
        auto p = proto::decode_pong(body(*m));
        if (!p || p->orig_ns != t0) continue;
        uint64_t t2 = now_ns();
        clock_.add(t0, p->peer_ns, t2);
        rtts.push_back(double(t2 - t0) / 1e6);
        Sleep(2);  // 200 samples in ~0.5 s: the whole test must fit in 5 s
    }
    t.rtt_p50_ms = percentile(rtts, 50);
    t.rtt_p99_ms = percentile(rtts, 99);
}

bool Session::run_full_test() {
    LinkTest link;
    set_phase("тест кабеля: режим USB");
    link.usb = usb_mode_for_serial(serial_);

    set_phase("тест кабеля: скорость");
    std::vector<double> speeds;
    for (uint8_t b = 0; b < kSpeedBlocks && !stop_; ++b) {
        auto s = speed_block(b, kChunksPerBlock);
        if (!s) {
            TD_LOGW("speed test block %u failed", b);
            if (!conn_.open() || stop_) return false;
            continue;
        }
        speeds.push_back(*s);
        TD_LOGI("speed block %u: %.1f Mbit/s", b, *s);
    }
    if (speeds.empty()) {
        notify(proto::NotifyLevel::Error, "Тест кабеля не удался: планшет не ответил", true);
        return false;
    }
    link.throughput_mbps = median(speeds);

    set_phase("тест кабеля: задержка");
    measure_rtt(link, 200);  // 200 PINGs (8-byte body + 8-byte header; padding to 64 B would break strict decoders)
    TD_LOGI("link: usb=%s %.1f Mbit/s rtt p50 %.2f p99 %.2f ms", to_string(link.usb), link.throughput_mbps,
            link.rtt_p50_ms, link.rtt_p99_ms);

    auto [sw, sh] = screen_size();
    if (gpu_ && NvEncoder::runtime_available(nullptr)) {
        EncoderParams base;
        base.preset = settings_.nvenc_preset;
        base.slices = settings_.slices;
        base.intra_refresh = settings_.intra_refresh;
        base.vbv_frames = settings_.vbv_frames;
        for (uint8_t pid : decode_candidates(link, sw, sh)) {
            if (stop_ || !conn_.open()) return false;
            const Profile* p = find_profile(pid);
            if (!p) continue;
            set_phase("тест декодера: " + p->name());
            std::string err;
            auto clip = encode_test_clip(*gpu_, *p, base, kDecodeClipSeconds, &err);
            if (!clip) {
                TD_LOGW("test clip %s: %s", p->name().c_str(), err.c_str());
                continue;
            }
            proto::DecodeTestBegin b;
            b.profile_id = pid;
            b.codec = proto::Codec::H264;
            b.width = p->width;
            b.height = p->height;
            b.fps = p->fps;
            b.frame_count = uint16_t(clip->frames.size());
            b.csd = clip->csd;
            conn_.send_bulk(proto::encode(b));
            for (size_t i = 0; i < clip->frames.size(); ++i)
                conn_.send_bulk(proto::encode_decode_frame(pid, uint16_t(i), clip->frames[i]));
            conn_.send_bulk(proto::encode_decode_end(pid));
            auto r = wait_for(MsgType::DecodeTestResult, 30000);
            if (!r) {
                TD_LOGW("no decode result for %s", p->name().c_str());
                continue;
            }
            auto dr = proto::decode_decode_test_result(body(*r));
            if (!dr) continue;
            DecodeResult res{pid, dr->avg_us / 1000.0, dr->p95_us / 1000.0, dr->frames};
            TD_LOGI("decode %s: avg %.2f p95 %.2f ms, %u frames, %u errors", p->name().c_str(), res.avg_ms, res.p95_ms,
                    res.frames, dr->errors);
            if (dr->errors > 0 || dr->frames < b.frame_count / 2) res.p95_ms = std::max(res.p95_ms, 1000.0);
            link.decode.push_back(res);
            // the first profile (from the top) that decodes in time is the answer, lower ones are not needed
            if (res.p95_ms <= kDecodeP95LimitMs) break;
        }
    }
    test_.valid = true;
    test_.link = link;
    test_.recommended = recommend(link, sw, sh).value_or(0);
    test_.timestamp = int64_t(time(nullptr));
    app_.store_tablet(serial_, hello_.model, settings_, test_);
    send_test_report();
    send_settings();

    Profile eff = effective_profile(settings_, test_);
    auto warns = evaluate(eff, link);
    {
        std::lock_guard lk(snap_mu_);
        snap_.warnings.clear();
        for (auto& w : warns) snap_.warnings.push_back(w.text);
    }
    for (auto& w : warns) notify(proto::NotifyLevel::Warning, w.text, true);
    return true;
}

// ------------------------------------------------------------------ streaming

bool Session::start_stream(bool recreate_monitor) {
    stop_stream();
    if (!gpu_ || !NvEncoder::runtime_available(nullptr)) return false;
    profile_ = effective_profile(settings_, test_);
    uint16_t w = profile_.width, h = profile_.height;
    if (settings_.portrait) std::swap(w, h);
    std::string err;
    set_phase("создание монитора");
    monitor_ = app_.acquire_monitor(serial_, w, h, settings_.refresh_hz, recreate_monitor, &err);
    if (!monitor_) {
        notify(proto::NotifyLevel::Error, "Не удалось создать виртуальный монитор: " + err, true);
        set_phase("ошибка");
        return false;
    }
    auto cfg = app_.config_copy();
    auto gpu = create_gpu_for_output(monitor_->gdi_name, cfg.gpu);
    if (!gpu) {
        notify(proto::NotifyLevel::Error, "Не найден GPU для монитора", true);
        return false;
    }
    gpu_ = gpu;

    StreamParams sp;
    sp.gdi_name = monitor_->gdi_name;
    sp.enc.codec = settings_.codec;
    // HEVC only if the tablet has a hardware HEVC decoder
    if (sp.enc.codec == proto::Codec::HEVC) {
        bool has = std::any_of(hello_.decoders.begin(), hello_.decoders.end(), [](const proto::DecoderInfo& d) {
            return d.codec == proto::Codec::HEVC && (d.flags & proto::DecoderInfo::kHardware);
        });
        if (!has) sp.enc.codec = proto::Codec::H264;
    }
    sp.enc.width = w;
    sp.enc.height = h;
    sp.enc.fps = profile_.fps;
    sp.enc.bitrate_kbps = profile_.bitrate_kbps;
    sp.enc.preset = settings_.nvenc_preset;
    sp.enc.slices = settings_.slices;
    sp.enc.intra_refresh = settings_.intra_refresh;
    sp.enc.vbv_frames = settings_.vbv_frames;
    sp.cursor = settings_.cursor;
    sp.vsync_sync = settings_.vsync_sync;
    sp.vsync_margin_us = settings_.vsync_margin_us;
    sp.refresh_hz = settings_.refresh_hz;
    sp.allow_size_mismatch = !monitor_->is_virtual;
    sp.start_paused = true;

    {
        std::lock_guard lk(snap_mu_);
        streamer_ = std::make_unique<Streamer>(conn_);
    }
    streamer_->on_fatal = [this](const std::string& why) {
        TD_LOGW("stream fatal: %s", why.c_str());
        post(SessionEvent::RestartStream);
    };
    set_phase("запуск стрима");
    if (!streamer_->start(*gpu_, sp, &err)) {
        notify(proto::NotifyLevel::Error, "Не удалось запустить стрим: " + err, true);
        {
            std::lock_guard lk(snap_mu_);
            streamer_.reset();
        }
        set_phase("ошибка");
        return false;
    }
    auto ep = streamer_->params();
    proto::Config c;
    c.codec = ep.codec;
    c.width = uint16_t(ep.width);
    c.height = uint16_t(ep.height);
    c.fps = uint8_t(ep.fps);
    c.bitrate_kbps = ep.bitrate_kbps;
    c.decoder_flags = uint8_t((settings_.dec_low_latency ? proto::Config::kLowLatency : 0) |
                              (settings_.dec_vendor_ext ? proto::Config::kVendorLowLatency : 0) |
                              (settings_.dec_partial_frames ? proto::Config::kPartialFrames : 0));
    c.csd = streamer_->sequence_header();
    conn_.send_control(proto::encode(c));
    streaming_ = true;
    if (settings_.touch) touch_.start(monitor_->gdi_name);
    degradation_.reset();
    {
        std::lock_guard lk(snap_mu_);
        snap_.profile = profile_.name() + (settings_.portrait ? " (портрет)" : "");
    }
    blanked_ = false;
    update_blank();
    if (!blanked_) {
        conn_.send_control(proto::encode_blank(false));
        streamer_->set_paused(false);
    }
    set_phase("стрим");
    TD_LOGI("streaming %ux%u@%u %u kbit/s to %s via %ls", ep.width, ep.height, ep.fps, ep.bitrate_kbps,
            serial_.c_str(), monitor_->gdi_name.c_str());
    return true;
}

void Session::stop_stream() {
    touch_.stop();
    if (streamer_) {
        streamer_->stop();
        std::lock_guard lk(snap_mu_);
        streamer_.reset();
    }
    streaming_ = false;
}

void Session::update_blank() {
    if (!streamer_) return;
    auto ls = app_.lock_state();
    bool primary = monitor_ && is_primary_monitor(monitor_->gdi_name);
    // Locked PC -> black tablet, unless the tablet is the primary display (then it shows the sign-in screen)
    bool blank = ls.display_off || (ls.locked && (settings_.lock == LockBehavior::AlwaysBlack || !primary));
    if (blank == blanked_) return;
    blanked_ = blank;
    conn_.send_control(proto::encode_blank(blank));
    streamer_->set_paused(blank);
    // a finger that was down when the screen went black must not stay pressed
    if (blank) touch_.stop();
    else if (settings_.touch && streaming_) touch_.start(monitor_->gdi_name);
    {
        std::lock_guard lk(snap_mu_);
        snap_.blanked = blank;
    }
    TD_LOGI("blank %s (locked=%d display_off=%d primary=%d)", blank ? "on" : "off", ls.locked, ls.display_off, primary);
    app_.on_session_changed();
}

}  // namespace td::win
