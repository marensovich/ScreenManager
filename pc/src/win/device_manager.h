// Plug-and-play: follows `adb track-devices`; for every tablet that becomes "device" it installs the APK if
// missing, sets up `adb reverse` and launches the activity. Reports attach/detach and states that need the user.
#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "adb_client.h"

namespace td::win {

class DeviceManager {
public:
    struct Callbacks {
        std::function<void(const std::string& serial)> attached;   // ready: reverse set, activity started
        std::function<void(const std::string& serial)> detached;   // cable pulled / adb lost it
        std::function<void(const std::string& serial, const std::string& state)> attention;  // unauthorized...
        std::function<void(const std::string& message)> error;     // adb missing, install failed...
    };

    DeviceManager(std::string adb_path, std::string package, uint16_t port, Callbacks cb);
    ~DeviceManager();

    void start();
    void stop();
    void restart_adb();  // kill + start server; tracking reconnects by itself

    // Re-run the launch sequence (reverse + am start) for a device, e.g. after the app was closed.
    void relaunch(const std::string& serial);

    std::vector<std::string> devices() const;
    AdbClient& adb() { return adb_; }
    uint16_t port() const { return port_; }

private:
    void track_loop();
    void prepare_loop();
    bool prepare(const std::string& serial);

    AdbClient adb_;
    std::string package_;
    uint16_t port_;
    Callbacks cb_;

    std::atomic<bool> stop_{false};
    std::thread tracker_, preparer_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::vector<adb::DeviceEntry> current_;
    std::vector<std::string> todo_;
};

}  // namespace td::win
