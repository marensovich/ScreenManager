// adb access. Device tracking, shell, reverse go straight to the adb server socket (127.0.0.1:5037);
// adb.exe is only spawned to start the server and for install / pull.
#pragma once

#include <winsock2.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "core/adb_proto.h"

namespace td::win {

class AdbClient {
public:
    explicit AdbClient(std::string configured_path = {});

    // Locate adb.exe: configured path, next to the exe, PATH, %LOCALAPPDATA%\Android\Sdk\platform-tools.
    std::filesystem::path adb_exe() const { return exe_; }
    bool found() const { return !exe_.empty(); }

    bool start_server();
    bool kill_server();
    std::string version();  // "Android Debug Bridge version 1.0.41 ..." first line

    // Blocks: delivers every device list update until `stop` is set or the connection drops.
    // Returns false if the server could not be reached.
    bool track_devices(const std::function<void(const std::vector<adb::DeviceEntry>&)>& on_update,
                       const std::atomic<bool>& stop);

    std::optional<std::string> shell(const std::string& serial, const std::string& cmd, DWORD timeout_ms = 15000);
    bool reverse(const std::string& serial, uint16_t device_port, uint16_t host_port, std::string* err = nullptr);
    bool reverse_remove_all(const std::string& serial);

    bool install(const std::string& serial, const std::filesystem::path& apk, std::string* output = nullptr);
    bool uninstall(const std::string& serial, const std::string& package);
    bool pull(const std::string& serial, const std::string& remote, const std::filesystem::path& local);

private:
    SOCKET connect_server(DWORD timeout_ms);
    SOCKET open_service(const std::string& serial, const std::string& service, std::string* err, DWORD timeout_ms);

    std::filesystem::path exe_;
};

}  // namespace td::win
