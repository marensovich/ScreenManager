#include "device_manager.h"

#include <algorithm>
#include <chrono>

#include "core/log.h"
#include "util.h"

namespace td::win {

DeviceManager::DeviceManager(std::string adb_path, std::string package, uint16_t port, Callbacks cb)
    : adb_(std::move(adb_path)), package_(std::move(package)), port_(port), cb_(std::move(cb)) {}

DeviceManager::~DeviceManager() { stop(); }

void DeviceManager::start() {
    stop_ = false;
    tracker_ = std::thread([this] { track_loop(); });
    preparer_ = std::thread([this] { prepare_loop(); });
}

void DeviceManager::stop() {
    stop_ = true;
    cv_.notify_all();
    if (tracker_.joinable()) tracker_.join();
    if (preparer_.joinable()) preparer_.join();
}

void DeviceManager::restart_adb() {
    TD_LOGI("restarting adb server");
    adb_.kill_server();
    adb_.start_server();
}

void DeviceManager::relaunch(const std::string& serial) {
    std::lock_guard lk(mu_);
    if (std::find(todo_.begin(), todo_.end(), serial) == todo_.end()) todo_.push_back(serial);
    cv_.notify_all();
}

void DeviceManager::reinstall(const std::string& serial) {
    std::lock_guard lk(mu_);
    force_install_.insert(serial);
    if (std::find(todo_.begin(), todo_.end(), serial) == todo_.end()) todo_.push_back(serial);
    cv_.notify_all();
}

void DeviceManager::set_app_state(const std::string& serial, std::string s) {
    std::lock_guard lk(mu_);
    app_state_[serial] = std::move(s);
}

std::vector<DeviceManager::DeviceInfo> DeviceManager::device_info() const {
    std::lock_guard lk(mu_);
    std::vector<DeviceInfo> r;
    for (auto& d : current_) {
        auto it = app_state_.find(d.serial);
        r.push_back({d.serial, d.state, it == app_state_.end() ? std::string() : it->second});
    }
    return r;
}

std::vector<std::string> DeviceManager::devices() const {
    std::lock_guard lk(mu_);
    std::vector<std::string> r;
    for (auto& d : current_)
        if (d.state == "device") r.push_back(d.serial);
    return r;
}

void DeviceManager::track_loop() {
    int failures = 0;
    bool reported_missing = false;
    while (!stop_) {
        bool connected = adb_.track_devices(
            [&](const std::vector<adb::DeviceEntry>& list) {
                failures = 0;
                adb::DeviceDiff d;
                {
                    std::lock_guard lk(mu_);
                    d = adb::diff(current_, list);
                    current_ = list;
                    for (auto& s : d.attached) todo_.push_back(s);
                }
                if (!d.attached.empty()) cv_.notify_all();
                for (auto& s : d.detached) {
                    TD_LOGI("adb: %s detached", s.c_str());
                    if (cb_.detached) cb_.detached(s);
                }
                for (auto& a : d.needs_attention) {
                    TD_LOGW("adb: %s is %s", a.serial.c_str(), a.state.c_str());
                    if (cb_.attention) cb_.attention(a.serial, a.state);
                }
            },
            stop_);
        if (stop_) break;
        // Server gone (or never started): every known device is detached.
        std::vector<adb::DeviceEntry> gone;
        {
            std::lock_guard lk(mu_);
            gone.swap(current_);
        }
        for (auto& g : gone)
            if (g.state == "device" && cb_.detached) cb_.detached(g.serial);
        if (!connected) {
            if (!adb_.found()) {
                if (!reported_missing && cb_.error) cb_.error("Не найден adb.exe: укажите путь в настройках ПК");
                reported_missing = true;
            } else if (failures++ % 5 == 0) {
                adb_.start_server();
            }
        }
        for (int i = 0; i < 20 && !stop_; ++i) Sleep(100);
    }
}

void DeviceManager::prepare_loop() {
    while (!stop_) {
        std::string serial;
        {
            std::unique_lock lk(mu_);
            cv_.wait(lk, [&] { return stop_ || !todo_.empty(); });
            if (stop_) break;
            serial = todo_.front();
            todo_.erase(todo_.begin());
        }
        bool ok = false;
        for (int attempt = 0; attempt < 3 && !stop_ && !ok; ++attempt) {
            ok = prepare(serial);
            if (!ok) Sleep(1000);
        }
        if (!ok && !stop_) {
            std::lock_guard lk(mu_);
            auto& st = app_state_[serial];
            if (st.rfind("Ошибка", 0) != 0) st = "Ошибка: не удалось запустить приложение (см. лог)";
        }
    }
}

bool DeviceManager::prepare(const std::string& serial) {
    TD_LOGI("adb: preparing %s", serial.c_str());
    set_app_state(serial, "Проверка приложения…");
    auto path = adb_.shell(serial, "pm path " + package_);
    if (!path) return false;
    bool installed = path->find("package:") != std::string::npos;
    bool force = false;
    {
        std::lock_guard lk(mu_);
        force = force_install_.erase(serial) > 0;
    }
    if (force) installed = false;
    auto apk = exe_dir() / L"ScreenManager.apk";
    std::error_code ec;
    bool have_apk = std::filesystem::exists(apk, ec);
    if (installed && have_apk) {
        // upgrade when the app on the tablet is not the one shipped with this service (versionName == TD_VERSION)
        auto dump = adb_.shell(serial, "dumpsys package " + package_ + " | grep versionName");
        if (dump && dump->find(std::string("versionName=") + TD_VERSION) == std::string::npos) {
            TD_LOGI("tablet app version differs (%s), updating", dump->c_str());
            installed = false;
        }
    }
    if (!installed) {
        if (!have_apk) {
            set_app_state(serial, "Ошибка: ScreenManager.apk не найден рядом со службой");
            if (cb_.error) cb_.error("Приложение не установлено на планшете, а ScreenManager.apk не найден рядом со службой");
            return true;  // nothing to retry
        }
        TD_LOGI("installing %ls on %s", apk.c_str(), serial.c_str());
        set_app_state(serial, "Установка приложения…");
        std::string out;
        bool ok = adb_.install(serial, apk, &out);
        if (!ok && out.find("INSTALL_FAILED_UPDATE_INCOMPATIBLE") != std::string::npos) {
            // Signed with another key (1.0.0 used the debug key): Android updates only over the same signature.
            // The app keeps nothing of value on the tablet, its settings live on the PC.
            TD_LOGW("app on %s has another signature, reinstalling", serial.c_str());
            adb_.uninstall(serial, package_);
            out.clear();
            ok = adb_.install(serial, apk, &out);
        }
        if (!ok) {
            set_app_state(serial, "Ошибка установки: " + out);
            if (cb_.error) cb_.error("Не удалось установить приложение на планшет: " + out);
            return false;
        }
    }
    set_app_state(serial, "Запуск приложения…");
    std::string err;
    if (!adb_.reverse(serial, port_, port_, &err)) {
        TD_LOGW("adb reverse failed: %s", err.c_str());
        return false;
    }
    adb_.shell(serial, "input keyevent KEYCODE_WAKEUP");
    // the app cannot read the serial itself on Android 10+, and the PC keys settings by it
    auto r = adb_.shell(serial, "am start -n " + package_ + "/.StreamActivity --ez fromPc true --es serial " + serial);
    if (!r || r->find("Error") != std::string::npos) {
        TD_LOGW("am start failed: %s", r ? r->c_str() : "(no output)");
        return false;
    }
    set_app_state(serial, std::string("Приложение ") + TD_VERSION + " запущено");
    if (cb_.attached) cb_.attached(serial);
    return true;
}

}  // namespace td::win
