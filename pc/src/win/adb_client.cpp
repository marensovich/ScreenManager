#include "adb_client.h"

#include <ws2tcpip.h>

#include <cstdlib>
#include <cstring>

#include "core/log.h"
#include "util.h"

namespace td::win {
namespace fs = std::filesystem;

namespace {

bool send_all(SOCKET s, const std::string& d) {
    size_t off = 0;
    while (off < d.size()) {
        int n = ::send(s, d.data() + off, int(d.size() - off), 0);
        if (n <= 0) return false;
        off += size_t(n);
    }
    return true;
}

bool recv_exact(SOCKET s, char* buf, size_t n) {
    size_t off = 0;
    while (off < n) {
        int r = ::recv(s, buf + off, int(n - off), 0);
        if (r <= 0) return false;
        off += size_t(r);
    }
    return true;
}

// Reads "OKAY" or "FAIL"+len+msg.
bool read_status(SOCKET s, std::string* err) {
    char st[4];
    if (!recv_exact(s, st, 4)) {
        if (err) *err = "connection closed";
        return false;
    }
    if (std::memcmp(st, "OKAY", 4) == 0) return true;
    if (std::memcmp(st, "FAIL", 4) == 0) {
        char len[4];
        std::string msg;
        if (recv_exact(s, len, 4)) {
            if (auto n = adb::parse_hex4(std::string_view(len, 4))) {
                msg.resize(*n);
                if (*n) recv_exact(s, msg.data(), *n);
            }
        }
        if (err) *err = msg.empty() ? "FAIL" : msg;
        return false;
    }
    if (err) *err = "bad status";
    return false;
}

void set_timeout(SOCKET s, DWORD ms) {
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms);
}

std::wstring quote(const fs::path& p) { return L"\"" + p.wstring() + L"\""; }

}  // namespace

AdbClient::AdbClient(std::string configured) {
    std::vector<fs::path> cand;
    if (!configured.empty()) {
        fs::path p = widen(configured);
        cand.push_back(fs::is_directory(p) ? p / L"adb.exe" : p);
    }
    cand.push_back(exe_dir() / L"adb" / L"adb.exe");
    cand.push_back(exe_dir() / L"adb.exe");
    wchar_t buf[MAX_PATH];
    if (SearchPathW(nullptr, L"adb.exe", nullptr, MAX_PATH, buf, nullptr)) cand.push_back(buf);
    if (const wchar_t* la = _wgetenv(L"LOCALAPPDATA")) cand.push_back(fs::path(la) / L"Android/Sdk/platform-tools/adb.exe");
    if (const wchar_t* h = _wgetenv(L"ANDROID_HOME")) cand.push_back(fs::path(h) / L"platform-tools/adb.exe");
    if (const wchar_t* h = _wgetenv(L"ANDROID_SDK_ROOT")) cand.push_back(fs::path(h) / L"platform-tools/adb.exe");
    for (auto& c : cand) {
        std::error_code ec;
        if (fs::is_regular_file(c, ec)) {
            exe_ = c;
            break;
        }
    }
    if (exe_.empty()) TD_LOGW("adb.exe not found");
    else TD_LOGI("adb: %ls", exe_.c_str());
}

bool AdbClient::start_server() {
    if (exe_.empty()) return false;
    auto r = run_process(quote(exe_) + L" start-server", 20000);
    if (r.exit_code != 0) TD_LOGW("adb start-server: %s", r.output.c_str());
    return r.exit_code == 0;
}

bool AdbClient::kill_server() {
    if (exe_.empty()) return false;
    return run_process(quote(exe_) + L" kill-server", 10000).exit_code == 0;
}

std::string AdbClient::version() {
    if (exe_.empty()) return "adb not found";
    auto r = run_process(quote(exe_) + L" version", 10000);
    auto nl = r.output.find('\n');
    return nl == std::string::npos ? r.output : r.output.substr(0, nl);
}

SOCKET AdbClient::connect_server(DWORD timeout_ms) {
    SOCKET s = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) return s;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(5037);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    set_timeout(s, timeout_ms);
    return s;
}

SOCKET AdbClient::open_service(const std::string& serial, const std::string& service, std::string* err,
                               DWORD timeout_ms) {
    SOCKET s = connect_server(timeout_ms);
    if (s == INVALID_SOCKET) {
        if (err) *err = "adb server not reachable";
        return s;
    }
    if (!send_all(s, adb::request("host:transport:" + serial)) || !read_status(s, err) ||
        !send_all(s, adb::request(service)) || !read_status(s, err)) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

bool AdbClient::track_devices(const std::function<void(const std::vector<adb::DeviceEntry>&)>& on_update,
                              const std::atomic<bool>& stop) {
    SOCKET s = connect_server(500);
    if (s == INVALID_SOCKET) return false;
    std::string err;
    if (!send_all(s, adb::request("host:track-devices")) || !read_status(s, &err)) {
        TD_LOGW("track-devices: %s", err.c_str());
        closesocket(s);
        return false;
    }
    // Updates arrive only on change; wake up every 500 ms to check `stop`.
    adb::LengthPrefixedReader rd;
    char buf[4096];
    while (!stop) {
        int n = ::recv(s, buf, sizeof buf, 0);
        if (n == 0) break;
        if (n < 0) {
            if (WSAGetLastError() == WSAETIMEDOUT) continue;
            break;
        }
        rd.feed(std::string_view(buf, size_t(n)));
        while (auto p = rd.next()) on_update(adb::parse_device_list(*p));
        if (rd.error()) break;
    }
    closesocket(s);
    return true;
}

std::optional<std::string> AdbClient::shell(const std::string& serial, const std::string& cmd, DWORD timeout_ms) {
    std::string err;
    SOCKET s = open_service(serial, "shell:" + cmd, &err, timeout_ms);
    if (s == INVALID_SOCKET) {
        TD_LOGW("adb shell '%s': %s", cmd.c_str(), err.c_str());
        return std::nullopt;
    }
    std::string out;
    char buf[4096];
    for (;;) {
        int n = ::recv(s, buf, sizeof buf, 0);
        if (n <= 0) break;
        out.append(buf, size_t(n));
    }
    closesocket(s);
    return out;
}

bool AdbClient::reverse(const std::string& serial, uint16_t device_port, uint16_t host_port, std::string* err) {
    std::string e;
    std::string svc = "reverse:forward:tcp:" + std::to_string(device_port) + ";tcp:" + std::to_string(host_port);
    SOCKET s = open_service(serial, svc, &e, 5000);
    if (s == INVALID_SOCKET) {
        if (err) *err = e;
        return false;
    }
    // The device answers with a second status for forward/reverse requests.
    bool ok = read_status(s, &e);
    closesocket(s);
    if (!ok && err) *err = e;
    return ok;
}

bool AdbClient::reverse_remove_all(const std::string& serial) {
    std::string e;
    SOCKET s = open_service(serial, "reverse:killforward-all", &e, 5000);
    if (s == INVALID_SOCKET) return false;
    read_status(s, &e);
    closesocket(s);
    return true;
}

bool AdbClient::install(const std::string& serial, const fs::path& apk, std::string* output) {
    if (exe_.empty()) return false;
    auto r = run_process(quote(exe_) + L" -s " + widen(serial) + L" install -r -g " + quote(apk), 180000);
    if (output) *output = r.output;
    bool ok = r.exit_code == 0 && r.output.find("Success") != std::string::npos;
    if (!ok) TD_LOGW("adb install failed: %s", r.output.c_str());
    return ok;
}

bool AdbClient::uninstall(const std::string& serial, const std::string& package) {
    if (exe_.empty()) return false;
    auto r = run_process(quote(exe_) + L" -s " + widen(serial) + L" uninstall " + widen(package), 60000);
    bool ok = r.exit_code == 0 && r.output.find("Success") != std::string::npos;
    if (!ok) TD_LOGW("adb uninstall failed: %s", r.output.c_str());
    return ok;
}

bool AdbClient::pull(const std::string& serial, const std::string& remote, const fs::path& local) {
    if (exe_.empty()) return false;
    auto r = run_process(quote(exe_) + L" -s " + widen(serial) + L" pull " + widen(remote) + L" " + quote(local), 60000);
    return r.exit_code == 0;
}

}  // namespace td::win
