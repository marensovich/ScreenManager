// One tablet connection: HELLO -> (cable + decoder test) -> SETTINGS / TEST_REPORT / CONFIG -> stream.
// Runs on its own thread; the App talks to it through post() (thread-safe events).
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <variant>

#include "core/config.h"
#include "core/profile.h"
#include "core/stats.h"
#include "streamer.h"
#include "touch_input.h"
#include "transport.h"
#include "vdisplay.h"

namespace td::win {

class App;

enum class SessionEvent {
    Retest,
    RestartStream,
    RecreateMonitor,
    LockChanged,     // App::lock_state() changed
    SettingsChanged, // PC-side settings changed (gpu, ...)
    Stop,
};

struct SessionSnapshot {
    bool active = false;
    std::string serial, model;
    std::string phase;  // "тест кабеля", "стрим", ...
    std::string profile;
    proto::Stats tablet{};
    StreamerStats pc{};
    double rtt_ms = 0;
    bool blanked = false;
    SavedTest test;
    std::vector<std::string> warnings;
    std::string decoder;
};

class Session {
public:
    Session(App& app, SOCKET s);
    ~Session();

    void start();
    void post(SessionEvent e);
    void stop(proto::ByeReason why);
    bool finished() const { return finished_; }
    std::string serial() const;
    SessionSnapshot snapshot() const;
    std::wstring record(double seconds);

private:
    using Item = std::variant<proto::StreamParser::Message, SessionEvent>;

    void run();
    void on_message(proto::StreamParser::Message&& m);
    // Waits for a message of `type`, handling everything else; nullopt on timeout/close/stop.
    std::optional<proto::StreamParser::Message> wait_for(proto::MsgType type, DWORD timeout_ms);
    void handle(const proto::StreamParser::Message& m);
    void handle_event(SessionEvent e);
    void pump(DWORD timeout_ms);

    bool run_full_test();
    bool quick_check();
    std::optional<double> speed_block(uint8_t id, uint8_t chunks);
    void measure_rtt(LinkTest& t, int samples);
    void send_test_report();
    void send_settings();

    bool start_stream(bool recreate_monitor);
    void stop_stream();
    void update_blank();
    void notify(proto::NotifyLevel lvl, const std::string& text, bool tray);
    std::pair<uint16_t, uint16_t> screen_size() const;  // in the orientation of the stream
    void set_phase(const std::string& p);

    App& app_;
    Connection conn_;
    std::thread thread_;
    std::atomic<bool> stop_{false}, finished_{false};
    std::atomic<proto::ByeReason> bye_reason_{proto::ByeReason::Unknown};

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Item> inbox_;

    // state (session thread)
    proto::Hello hello_;
    std::string serial_;
    TabletSettings settings_;
    SavedTest test_;
    std::optional<GpuContext> gpu_;
    std::unique_ptr<Streamer> streamer_;
    std::optional<MonitorHandle> monitor_;
    TouchInput touch_;
    Profile profile_{};
    ClockSync clock_;
    DegradationMonitor degradation_;
    std::atomic<uint64_t> last_rx_ns_{0};
    uint64_t last_ping_ns_ = 0;
    bool blanked_ = false;
    bool streaming_ = false;

    mutable std::mutex snap_mu_;
    SessionSnapshot snap_;
};

}  // namespace td::win
