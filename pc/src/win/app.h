// The worker process: owns config, adb device tracking, the listening socket, the current tablet session, the
// virtual monitor (with the reconnect grace period), the tray icon and system events. Main thread = message loop.
#pragma once

#include <windows.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/link_state.h"
#include "device_manager.h"
#include "session.h"
#include "system_events.h"
#include "transport.h"
#include "tray.h"
#include "vdisplay.h"

namespace td::win {

class SettingsWindow;
class LatencyTestWindow;

struct LockState {
    bool locked = false;
    bool display_off = false;
};

enum class TrayStatus { NoTablet, Connected, Error };

class App {
public:
    App();
    ~App();

    // Runs the message loop until quit / the service asks the worker to stop.
    int run(HANDLE stop_event);
    void quit();

    // ---- used by Session (any thread)
    AppConfig config_copy() const;
    TabletConfig tablet_config(const std::string& serial, const std::string& model);
    void store_tablet(const std::string& serial, const std::string& model, const TabletSettings& s, const SavedTest& t);
    std::optional<MonitorHandle> acquire_monitor(const std::string& serial, uint32_t w, uint32_t h, uint32_t hz,
                                                 bool recreate, std::string* err);
    LockState lock_state() const {
        if (ignore_lock_) return {};
        return {locked_.load(), display_off_.load()};
    }
    std::string guess_serial() const;
    void tray_notify(proto::NotifyLevel lvl, const std::string& text);
    void on_session_started(Session* s, const std::string& serial);
    void on_session_ended(Session* s, const std::string& serial, bool streamed);
    void on_session_changed();

    // ---- used by the UI (main thread)
    SessionSnapshot snapshot() const;
    TrayStatus status() const;
    std::string status_text() const;
    void save_pc_settings(const AppConfig& c);  // PC-side fields only
    void retest();
    void restart_stream();
    void recreate_monitor();
    void restart_adb();
    void reset_all();
    void open_logs();
    void record_stream();
    void debug_report();
    void latency_test();       // UI thread
    void post_latency_test();  // any thread
    void open_settings();
    std::vector<std::string> gpus() const;
    std::string adb_version();
    DeviceManager* devices() { return devices_.get(); }
    HWND hwnd() const { return hwnd_; }

private:
    static LRESULT CALLBACK wndproc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);
    void on_timer();
    void on_accept(SOCKET s);
    void show_menu();
    void save_config_locked();
    void start_services();
    void stop_services();
    void destroy_monitor();
    void post_to_session(SessionEvent e);

    HWND hwnd_ = nullptr;
    Tray tray_;
    SystemEvents sys_;
    std::unique_ptr<SettingsWindow> settings_wnd_;
    std::unique_ptr<LatencyTestWindow> latency_wnd_;

    mutable std::mutex cfg_mu_;
    AppConfig cfg_;

    std::unique_ptr<DeviceManager> devices_;
    Listener listener_;

    mutable std::mutex sess_mu_;
    std::unique_ptr<Session> session_;
    std::vector<std::unique_ptr<Session>> retired_;

    std::mutex mon_mu_;
    std::unique_ptr<VirtualDisplay> vd_;
    std::string monitor_serial_;
    std::wstring mon_gdi_;
    uint32_t mon_w_ = 0, mon_h_ = 0, mon_hz_ = 0;
    std::mutex link_mu_;
    LinkState link_;

    std::atomic<bool> locked_{false}, display_off_{false};
    std::atomic<bool> error_{false};
    bool ignore_lock_ = false;  // TD_IGNORE_LOCK=1: tests on a locked PC
    mutable std::mutex msg_mu_;
    std::string last_error_;
    std::string attention_;
};

}  // namespace td::win
