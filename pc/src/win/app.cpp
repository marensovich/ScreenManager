#include "app.h"

#include <shellapi.h>

#include <algorithm>
#include <cstdlib>

#include "capture.h"
#include "core/log.h"
#include "debug_report.h"
#include "latency_test_window.h"
#include "nv_profile.h"
#include "service.h"
#include "settings_window.h"
#include "util.h"

namespace td::win {

namespace {
constexpr UINT kTimerId = 1;
constexpr UINT WM_SESSION_ENDED = WM_APP + 10;
constexpr UINT WM_SESSION_CHANGED = WM_APP + 11;
constexpr UINT WM_NOTIFY_TEXT = WM_APP + 12;
constexpr UINT WM_DEVICE_DETACHED = WM_APP + 13;
constexpr UINT WM_LATENCY_TEST = WM_APP + 14;

enum MenuId : UINT {
    ID_OPEN = 100,
    ID_RETEST,
    ID_RESTART_STREAM,
    ID_RECREATE_MONITOR,
    ID_RECORD,
    ID_LATENCY,
    ID_REPORT,
    ID_LOGS,
    ID_EXIT,
};

struct NotifyText {
    std::wstring text;
    bool warning;
};
}  // namespace

App::App() {
    std::string err;
    cfg_ = AppConfig::from_toml(read_file(config_path()), &err);
    if (!err.empty()) TD_LOGW("config.toml: %s (defaults used where invalid)", err.c_str());
    log::set_level(log::parse_level(cfg_.log_level));
    // PING timeouts are detected by the Session itself; LinkState only runs the reconnect grace period.
    if (const wchar_t* e = _wgetenv(L"TD_IGNORE_LOCK"); e && *e == L'1') {
        ignore_lock_ = true;
        TD_LOGW("TD_IGNORE_LOCK=1: lock / display-off blanking disabled");
    }
    link_ = LinkState(std::chrono::milliseconds(cfg_.reconnect_wait_ms), std::chrono::hours(24 * 365));
}

App::~App() { stop_services(); }

// ------------------------------------------------------------------ config

AppConfig App::config_copy() const {
    std::lock_guard lk(cfg_mu_);
    return cfg_;
}

void App::save_config_locked() {
    std::error_code ec;
    std::filesystem::create_directories(config_path().parent_path(), ec);
    if (!write_file_atomic(config_path(), cfg_.to_toml())) TD_LOGE("cannot write %ls", config_path().c_str());
}

TabletConfig App::tablet_config(const std::string& serial, const std::string& model) {
    std::lock_guard lk(cfg_mu_);
    auto& t = cfg_.tablet(serial);
    if (!model.empty() && t.model != model) {
        t.model = model;
        save_config_locked();
    }
    return t;
}

void App::store_tablet(const std::string& serial, const std::string& model, const TabletSettings& s,
                       const SavedTest& t) {
    std::lock_guard lk(cfg_mu_);
    auto& tc = cfg_.tablet(serial);
    tc.model = model;
    tc.settings = s;
    tc.test = t;
    save_config_locked();
    log::set_level(s.debug_logs ? log::Level::Debug : log::parse_level(cfg_.log_level));
}

void App::save_pc_settings(const AppConfig& c) {
    bool restart = false;
    {
        std::lock_guard lk(cfg_mu_);
        restart = c.port != cfg_.port || c.adb_path != cfg_.adb_path;
        bool gpu_changed = c.gpu != cfg_.gpu;
        cfg_.autostart = c.autostart;
        cfg_.adb_path = c.adb_path;
        cfg_.gpu = c.gpu;
        cfg_.port = c.port;
        cfg_.reconnect_wait_ms = c.reconnect_wait_ms;
        cfg_.log_level = c.log_level;
        save_config_locked();
        log::set_level(log::parse_level(cfg_.log_level));
        {
            std::lock_guard ll(link_mu_);
            link_.set_reconnect_wait(std::chrono::milliseconds(cfg_.reconnect_wait_ms));
        }
        if (gpu_changed) post_to_session(SessionEvent::SettingsChanged);
    }
    if (service_is_installed()) service_set_autostart(c.autostart);
    if (restart) {
        stop_services();
        start_services();
    }
}

// ------------------------------------------------------------------ monitor

std::optional<MonitorHandle> App::acquire_monitor(const std::string& serial, uint32_t w, uint32_t h, uint32_t hz,
                                                  bool recreate, std::string* err) {
    std::lock_guard lk(mon_mu_);
    auto cfg = config_copy();
    if (!vd_) {
        if (cfg.vdisplay == "none") vd_ = make_existing_output(widen(cfg.dev_output));
        else vd_ = make_sudovda();
    }
    std::string why;
    if (!vd_->available(&why)) {
        if (err) *err = why;
        return std::nullopt;
    }
    bool same = vd_->exists() && monitor_serial_ == serial && mon_w_ == w && mon_h_ == h && mon_hz_ == hz;
    if (vd_->exists() && (!same || recreate)) {
        TD_LOGI("re-creating virtual monitor (%ux%u@%u -> %ux%u@%u)", mon_w_, mon_h_, mon_hz_, w, h, hz);
        vd_->destroy();
    }
    auto m = vd_->create(serial, w, h, hz, gpu_luid(cfg.gpu));
    if (!m) {
        if (err) *err = "драйвер виртуального монитора не создал монитор (см. лог)";
        return std::nullopt;
    }
    monitor_serial_ = serial;
    mon_gdi_ = m->gdi_name;
    mon_w_ = w;
    mon_h_ = h;
    mon_hz_ = hz;
    return m;
}

void App::destroy_monitor() {
    std::lock_guard lk(mon_mu_);
    if (vd_ && vd_->exists()) {
        TD_LOGI("removing virtual monitor");
        vd_->destroy();
    }
    monitor_serial_.clear();
    mon_gdi_.clear();
}

// ------------------------------------------------------------------ sessions

std::string App::guess_serial() const {
    if (!devices_) return {};
    auto d = devices_->devices();
    return d.size() == 1 ? d.front() : std::string();
}

void App::on_accept(SOCKET s) {
    auto ns = std::make_unique<Session>(*this, s);
    std::lock_guard lk(sess_mu_);
    if (session_) {
        // a new connection replaces the old one (app restarted on the tablet)
        TD_LOGI("new connection replaces the current session");
        session_->stop(proto::ByeReason::Unknown);
        retired_.push_back(std::move(session_));
    }
    session_ = std::move(ns);
    session_->start();
}

void App::on_session_started(Session*, const std::string& serial) {
    {
        std::lock_guard ll(link_mu_);
        link_.on_connected(Clock::now());
    }
    {
        std::lock_guard lk(msg_mu_);
        attention_.clear();
    }
    TD_LOGI("tablet %s connected", serial.c_str());
    on_session_changed();
}

void App::on_session_ended(Session* s, const std::string&, bool) {
    PostMessageW(hwnd_, WM_SESSION_ENDED, 0, reinterpret_cast<LPARAM>(s));
}

void App::on_session_changed() { PostMessageW(hwnd_, WM_SESSION_CHANGED, 0, 0); }

void App::post_to_session(SessionEvent e) {
    std::lock_guard lk(sess_mu_);
    if (session_) session_->post(e);
}

SessionSnapshot App::snapshot() const {
    std::lock_guard lk(sess_mu_);
    if (!session_) return {};
    return session_->snapshot();
}

TrayStatus App::status() const {
    if (error_) return TrayStatus::Error;
    auto s = snapshot();
    return s.active ? TrayStatus::Connected : TrayStatus::NoTablet;
}

std::string App::status_text() const {
    auto s = snapshot();
    std::string t;
    {
        std::lock_guard lk(msg_mu_);
        if (error_ && !last_error_.empty()) return "Ошибка: " + last_error_;
        if (!attention_.empty() && !s.active) return attention_;
    }
    if (!s.active) return "Нет планшета";
    t = (s.model.empty() ? s.serial : s.model) + ": " + s.phase;
    if (!s.profile.empty() && s.phase == "стрим") t += ", " + s.profile;
    if (s.blanked) t += " (чёрный экран)";
    return t;
}

void App::tray_notify(proto::NotifyLevel lvl, const std::string& text) {
    auto* n = new NotifyText{widen(text), lvl != proto::NotifyLevel::Info};
    if (lvl == proto::NotifyLevel::Error) {
        std::lock_guard lk(msg_mu_);
        last_error_ = text;
        error_ = true;
    }
    if (!PostMessageW(hwnd_, WM_NOTIFY_TEXT, 0, reinterpret_cast<LPARAM>(n))) delete n;
}

// ------------------------------------------------------------------ services

void App::start_services() {
    auto cfg = config_copy();
    winsock_init();
    if (!listener_.start(cfg.port, [this](SOCKET s) { on_accept(s); })) {
        tray_notify(proto::NotifyLevel::Error, "Порт " + std::to_string(cfg.port) + " занят: смените порт в настройках");
    }
    DeviceManager::Callbacks cb;
    cb.attached = [this](const std::string& serial) { TD_LOGI("tablet %s ready, app launched", serial.c_str()); };
    cb.detached = [this](const std::string& serial) {
        PostMessageW(hwnd_, WM_DEVICE_DETACHED, 0, reinterpret_cast<LPARAM>(new std::string(serial)));
    };
    cb.attention = [this](const std::string&, const std::string& state) {
        std::string text = state == "unauthorized"
                               ? "Разрешите отладку по USB: подтвердите запрос на планшете"
                               : "Планшет в состоянии «" + state + "»: переподключите кабель";
        {
            std::lock_guard lk(msg_mu_);
            attention_ = text;
        }
        tray_notify(proto::NotifyLevel::Warning, text);
    };
    cb.error = [this](const std::string& m) { tray_notify(proto::NotifyLevel::Error, m); };
    devices_ = std::make_unique<DeviceManager>(cfg.adb_path, cfg.apk_package, cfg.port, std::move(cb));
    devices_->start();
}

void App::stop_services() {
    {
        std::unique_ptr<Session> s;
        {
            std::lock_guard lk(sess_mu_);
            s = std::move(session_);
            retired_.clear();
        }
        if (s) s->stop(proto::ByeReason::ServiceStopped);
        s.reset();  // joins
    }
    if (devices_) {
        devices_->stop();
        devices_.reset();
    }
    listener_.stop();
}

// ------------------------------------------------------------------ UI actions

void App::retest() { post_to_session(SessionEvent::Retest); }
void App::restart_stream() { post_to_session(SessionEvent::RestartStream); }
void App::recreate_monitor() { post_to_session(SessionEvent::RecreateMonitor); }
void App::restart_adb() {
    if (devices_) devices_->restart_adb();
}

void App::reset_all() {
    {
        std::lock_guard lk(cfg_mu_);
        cfg_ = AppConfig{};
        save_config_locked();
    }
    stop_services();
    destroy_monitor();
    start_services();
    error_ = false;
}

void App::open_logs() { shell_open_as_user(log_dir().wstring()); }

void App::record_stream() {
    std::wstring base;
    {
        std::lock_guard lk(sess_mu_);
        if (session_) base = session_->record(10.0);
    }
    if (base.empty()) tray_.balloon(L"ScreenManager", L"Стрим не идёт: записывать нечего", true);
    else tray_.balloon(L"Запись потока", L"Пишутся следующие 10 с: " + base + L".h264 / .csv", false);
}

void App::debug_report() {
    tray_.balloon(L"Отчёт для отладки", L"Собираю логи ПК и планшета…", false);
    std::thread([this] {
        auto zip = make_debug_report(*this);
        if (zip.empty()) tray_notify(proto::NotifyLevel::Warning, "Не удалось собрать отчёт (см. лог)");
        else {
            tray_notify(proto::NotifyLevel::Info, "Отчёт сохранён: " + narrow(zip.wstring()));
            shell_open_as_user(zip.parent_path().wstring());
        }
    }).detach();
}

void App::post_latency_test() { PostMessageW(hwnd_, WM_LATENCY_TEST, 0, 0); }

void App::latency_test() {
    if (!latency_wnd_) latency_wnd_ = std::make_unique<LatencyTestWindow>();
    std::wstring tablet_gdi;
    {
        std::lock_guard lk(mon_mu_);
        if (vd_ && vd_->exists()) tablet_gdi = mon_gdi_;
    }
    latency_wnd_->toggle(tablet_gdi);
}

void App::open_settings() {
    if (!settings_wnd_) settings_wnd_ = std::make_unique<SettingsWindow>(*this);
    settings_wnd_->show();
}

std::vector<std::string> App::gpus() const { return list_gpus(); }

std::string App::adb_version() { return devices_ ? devices_->adb().version() : "adb не запущен"; }

void App::quit() { PostMessageW(hwnd_, WM_CLOSE, 0, 0); }

// ------------------------------------------------------------------ window / loop

void App::show_menu() {
    HMENU m = CreatePopupMenu();
    auto s = snapshot();
    std::wstring head = widen(status_text());
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, head.c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_OPEN, L"Открыть окно ScreenManager…");
    UINT live = s.active ? MF_STRING : MF_STRING | MF_GRAYED;
    AppendMenuW(m, live, ID_RETEST, L"Повторить тест кабеля и декодера");
    AppendMenuW(m, live, ID_RESTART_STREAM, L"Перезапустить стрим");
    AppendMenuW(m, live, ID_RECREATE_MONITOR, L"Пересоздать виртуальный монитор");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, live, ID_RECORD, L"Записать поток (10 с)");
    AppendMenuW(m, MF_STRING, ID_LATENCY, L"Тестовый режим: таймер задержки");
    AppendMenuW(m, MF_STRING, ID_REPORT, L"Отчёт для отладки…");
    AppendMenuW(m, MF_STRING, ID_LOGS, L"Открыть папку логов");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_EXIT, service_is_running() ? L"Скрыть значок (служба продолжит работу)" : L"Выход");
    SetMenuDefaultItem(m, ID_OPEN, FALSE);
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(m);
    switch (cmd) {
        case ID_OPEN: open_settings(); break;
        case ID_RETEST: retest(); break;
        case ID_RESTART_STREAM: restart_stream(); break;
        case ID_RECREATE_MONITOR: recreate_monitor(); break;
        case ID_RECORD: record_stream(); break;
        case ID_LATENCY: latency_test(); break;
        case ID_REPORT: debug_report(); break;
        case ID_LOGS: open_logs(); break;
        case ID_EXIT:
            if (service_is_running()) tray_.remove();
            else quit();
            break;
        default: break;
    }
}

void App::on_timer() {
    LinkState::Action act;
    {
        std::lock_guard ll(link_mu_);
        act = link_.poll(Clock::now());
    }
    switch (act) {
        case LinkState::Action::RemoveMonitor:
            TD_LOGI("no reconnect within %u ms: removing the monitor", config_copy().reconnect_wait_ms);
            destroy_monitor();
            break;
        default: break;
    }
    {
        std::lock_guard lk(sess_mu_);
        retired_.erase(std::remove_if(retired_.begin(), retired_.end(), [](auto& s) { return s->finished(); }),
                       retired_.end());
    }
    TrayStatus st = status();
    tray_.set_state(st == TrayStatus::Error       ? Tray::State::Error
                    : st == TrayStatus::Connected ? Tray::State::Connected
                                                  : Tray::State::Idle,
                    L"ScreenManager — " + widen(status_text()));
}

LRESULT CALLBACK App::wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (self) {
        if (!self->hwnd_) self->hwnd_ = h;
        return self->handle(msg, wp, lp);
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT App::handle(UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == Tray::taskbar_created_msg()) {
        tray_.recreate();
        return 0;
    }
    if (sys_.handle(msg, wp, lp)) {
        locked_ = sys_.locked();
        display_off_ = sys_.display_off();
        post_to_session(SessionEvent::LockChanged);
        if (msg == WM_POWERBROADCAST) return TRUE;
        return 0;
    }
    switch (msg) {
        case Tray::kCallbackMsg:
            switch (LOWORD(lp)) {
                case WM_CONTEXTMENU:
                case WM_RBUTTONUP: show_menu(); break;
                case NIN_SELECT:
                case NIN_KEYSELECT:
                case WM_LBUTTONDBLCLK: open_settings(); break;
                default: break;
            }
            return 0;
        case WM_TIMER:
            if (wp == kTimerId) on_timer();
            return 0;
        case WM_SESSION_ENDED: {
            auto* s = reinterpret_cast<Session*>(lp);
            std::unique_ptr<Session> dead;
            {
                std::lock_guard lk(sess_mu_);
                if (session_.get() == s) dead = std::move(session_);
            }
            if (dead) {
                // stream stopped immediately; the monitor waits reconnect_wait_ms for the tablet to come back
                {
                    std::lock_guard ll(link_mu_);
                    link_.on_disconnect(Clock::now());
                }
                std::lock_guard lk(sess_mu_);
                retired_.push_back(std::move(dead));
            }
            on_timer();
            if (settings_wnd_) settings_wnd_->refresh();
            return 0;
        }
        case WM_SESSION_CHANGED:
            if (settings_wnd_) settings_wnd_->refresh();
            return 0;
        case WM_NOTIFY_TEXT: {
            std::unique_ptr<NotifyText> n(reinterpret_cast<NotifyText*>(lp));
            tray_.balloon(L"ScreenManager", n->text, n->warning);
            on_timer();
            return 0;
        }
        case WM_LATENCY_TEST:
            latency_test();
            return 0;
        case WM_DEVICE_DETACHED: {
            std::unique_ptr<std::string> serial(reinterpret_cast<std::string*>(lp));
            std::lock_guard lk(sess_mu_);
            if (session_ && (session_->serial() == *serial || session_->serial().empty())) {
                TD_LOGI("cable unplugged: stopping stream");
                session_->stop(proto::ByeReason::Cable);
            }
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

int App::run(HANDLE stop_event) {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = &App::wndproc;
    wc.hInstance = inst;
    wc.lpszClassName = L"ScreenManagerWorker";
    RegisterClassExW(&wc);
    // A hidden top-level window (not HWND_MESSAGE): session and power broadcasts are not sent to message-only windows.
    CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"ScreenManager", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst,
                    this);
    if (!hwnd_) {
        TD_LOGE("cannot create window: %s", last_error_str().c_str());
        return 1;
    }
    // Running as SYSTEM: UIPI drops messages from the user's Explorer unless explicitly allowed.
    ChangeWindowMessageFilterEx(hwnd_, Tray::kCallbackMsg, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(hwnd_, Tray::taskbar_created_msg(), MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(hwnd_, WM_COMMAND, MSGFLT_ALLOW, nullptr);
    sys_.attach(hwnd_);
    locked_ = sys_.locked();
    tray_.create(hwnd_);
    SetTimer(hwnd_, kTimerId, 200, nullptr);
    start_services();
    TD_LOGI("worker running (SYSTEM=%d)", running_as_system());
    {
        // Without "prefer maximum performance" NVENC runs at idle clocks: 7-10 ms per frame instead of ~2-3.
        // The installer sets it; here only reported, so that `--nv-profile off` stays off.
        std::string why;
        auto st = nv_profile_state(&why);
        if (st == NvProfileState::On) TD_LOGI("NVIDIA profile: prefer maximum performance");
        else if (st == NvProfileState::Off)
            TD_LOGW("NVIDIA profile: power management is adaptive, encoding is slower (ScreenManager.exe --nv-profile on "
                    "as administrator)%s%s", why.empty() ? "" : ": ", why.c_str());
    }

    MSG m;
    for (;;) {
        DWORD n = stop_event ? 1 : 0;
        DWORD r = MsgWaitForMultipleObjects(n, &stop_event, FALSE, INFINITE, QS_ALLINPUT);
        if (n && r == WAIT_OBJECT_0) {
            TD_LOGI("stop requested by the service");
            break;
        }
        bool quit_now = false;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) {
                quit_now = true;
                break;
            }
            if (settings_wnd_ && settings_wnd_->is_dialog_message(&m)) continue;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (quit_now) break;
    }
    KillTimer(hwnd_, kTimerId);
    if (latency_wnd_) latency_wnd_->close();
    settings_wnd_.reset();
    stop_services();
    destroy_monitor();
    tray_.remove();
    sys_.detach();
    if (IsWindow(hwnd_)) DestroyWindow(hwnd_);
    log::flush();
    return 0;
}

}  // namespace td::win
