#pragma once

#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace td::win {

using Microsoft::WRL::ComPtr;

std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& s);
std::string hr_str(HRESULT hr);
std::string last_error_str(DWORD err = GetLastError());

// Monotonic clock (QueryPerformanceCounter)
uint64_t now_ns();
inline uint64_t now_us() { return now_ns() / 1000; }

std::filesystem::path exe_dir();
std::filesystem::path data_dir();  // %ProgramData%\ScreenManager
std::filesystem::path log_dir();   // data_dir()/logs
std::filesystem::path config_path();

struct ProcessResult {
    DWORD exit_code = DWORD(-1);
    std::string output;  // stdout+stderr
    bool timed_out = false;
};
// Run a console program hidden, capturing its output. `cmdline` must include the quoted exe path.
ProcessResult run_process(const std::wstring& cmdline, DWORD timeout_ms = 30000);

std::string read_file(const std::filesystem::path& p);
bool write_file_atomic(const std::filesystem::path& p, const std::string& data);

// RAII handle
class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE h) : h_(h) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& o) noexcept : h_(o.h_) { o.h_ = nullptr; }
    Handle& operator=(Handle&& o) noexcept {
        if (this != &o) {
            reset();
            h_ = o.h_;
            o.h_ = nullptr;
        }
        return *this;
    }
    void reset(HANDLE h = nullptr) {
        if (h_ && h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        h_ = h;
    }
    HANDLE get() const { return h_; }
    bool valid() const { return h_ && h_ != INVALID_HANDLE_VALUE; }

private:
    HANDLE h_ = nullptr;
};

// Raise the calling thread's scheduling priority / MMCSS class for the hot path.
void boost_thread(const wchar_t* mmcss_task = L"Capture");

// Stable 128-bit id derived from a string (FNV-1a based), used for the virtual monitor GUID so that
// Windows sees the same EDID/monitor for the same tablet serial and restores its position.
GUID guid_from_string(const std::string& s);

struct MemInfo {
    double ws_mb = 0;       // working set
    double private_mb = 0;  // private commit
    double peak_ws_mb = 0;
};
MemInfo process_memory();
// Drops pages touched only during start-up (driver/NVENC initialisation, shader setup, adb install) from the
// working set; pages in use come back on the next access.
void trim_working_set();

}  // namespace td::win
