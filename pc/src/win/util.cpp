#include "util.h"

#include <avrt.h>
#include <psapi.h>
#include <shlobj.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

#pragma comment(lib, "avrt.lib")

namespace td::win {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string hr_str(HRESULT hr) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%08lX", static_cast<unsigned long>(hr));
    return buf;
}

std::string last_error_str(DWORD err) {
    wchar_t* msg = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   err, 0, reinterpret_cast<wchar_t*>(&msg), 0, nullptr);
    std::string s = std::to_string(err);
    if (msg) {
        std::wstring m(msg);
        while (!m.empty() && (m.back() == L'\n' || m.back() == L'\r')) m.pop_back();
        s += " (" + narrow(m) + ")";
        LocalFree(msg);
    }
    return s;
}

uint64_t now_ns() {
    static const LARGE_INTEGER freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    // split to avoid overflow
    uint64_t q = uint64_t(c.QuadPart) / uint64_t(freq.QuadPart);
    uint64_t r = uint64_t(c.QuadPart) % uint64_t(freq.QuadPart);
    return q * 1'000'000'000ull + r * 1'000'000'000ull / uint64_t(freq.QuadPart);
}

std::filesystem::path exe_dir() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
    return std::filesystem::path(std::wstring(buf, n)).parent_path();
}

std::filesystem::path data_dir() {
    PWSTR p = nullptr;
    std::filesystem::path out;
    // TD_DATA_DIR overrides %ProgramData%\ScreenManager (tests, portable runs)
    if (const wchar_t* env = _wgetenv(L"TD_DATA_DIR"); env && *env) {
        out = env;
    } else if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &p))) {
        out = std::filesystem::path(p) / L"ScreenManager";
        CoTaskMemFree(p);
    } else {
        out = exe_dir() / L"data";
    }
    std::error_code ec;
    std::filesystem::create_directories(out, ec);
    return out;
}

std::filesystem::path log_dir() { return data_dir() / L"logs"; }
std::filesystem::path config_path() { return data_dir() / L"config.toml"; }

ProcessResult run_process(const std::wstring& cmdline, DWORD timeout_ms) {
    ProcessResult r;
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return r;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    // Only the pipe is inherited. Without the list the child gets every inheritable handle of this process, and
    // `adb start-server` outlives us: it kept our listening socket, so the next start found port 27183 taken.
    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<char> attr_buf(attr_size);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
    bool have_list = InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size) &&
                     UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &wr, sizeof wr, nullptr,
                                               nullptr);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.StartupInfo.wShowWindow = SW_HIDE;
    si.StartupInfo.hStdOutput = wr;
    si.StartupInfo.hStdError = wr;
    si.StartupInfo.hStdInput = nullptr;
    si.lpAttributeList = have_list ? attrs : nullptr;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = cmdline;
    DWORD flags = CREATE_NO_WINDOW | (have_list ? EXTENDED_STARTUPINFO_PRESENT : 0);
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, flags, nullptr, nullptr, &si.StartupInfo, &pi);
    if (have_list) DeleteProcThreadAttributeList(attrs);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        r.output = "CreateProcess failed: " + last_error_str();
        return r;
    }
    // Reader thread so a chatty child can't deadlock on a full pipe.
    std::string out;
    std::thread reader([&] {
        char buf[4096];
        DWORD n = 0;
        while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n) out.append(buf, n);
    });
    DWORD w = WaitForSingleObject(pi.hProcess, timeout_ms);
    if (w == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        r.timed_out = true;
        WaitForSingleObject(pi.hProcess, 2000);
    }
    GetExitCodeProcess(pi.hProcess, &r.exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    reader.join();
    CloseHandle(rd);
    r.output = std::move(out);
    return r;
}

std::string read_file(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool write_file_atomic(const std::filesystem::path& p, const std::string& data) {
    auto tmp = p;
    tmp += L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(data.data(), std::streamsize(data.size()));
        if (!f) return false;
    }
    return MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

void boost_thread(const wchar_t* task) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    DWORD idx = 0;
    if (HANDLE h = AvSetMmThreadCharacteristicsW(task, &idx)) AvSetMmThreadPriority(h, AVRT_PRIORITY_HIGH);
}

GUID guid_from_string(const std::string& s) {
    auto fnv = [&](uint64_t seed) {
        uint64_t h = 1469598103934665603ull ^ seed;
        for (unsigned char c : s) {
            h ^= c;
            h *= 1099511628211ull;
        }
        return h;
    };
    uint64_t a = fnv(0x7464697370ull), b = fnv(0x6c61796eull);  // "tdisp", "layn"
    GUID g;
    g.Data1 = uint32_t(a >> 32);
    g.Data2 = uint16_t(a >> 16);
    g.Data3 = uint16_t((a & 0x0fff) | 0x4000);  // version-4 layout
    for (int i = 0; i < 8; ++i) g.Data4[i] = uint8_t(b >> (8 * i));
    g.Data4[0] = uint8_t((g.Data4[0] & 0x3f) | 0x80);
    return g;
}

MemInfo process_memory() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof pmc;
    MemInfo m;
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc)) {
        m.ws_mb = double(pmc.WorkingSetSize) / 1048576.0;
        m.private_mb = double(pmc.PrivateUsage) / 1048576.0;
        m.peak_ws_mb = double(pmc.PeakWorkingSetSize) / 1048576.0;
    }
    return m;
}

void trim_working_set() {
    HeapCompact(GetProcessHeap(), 0);
    SetProcessWorkingSetSize(GetCurrentProcess(), SIZE_T(-1), SIZE_T(-1));
}

}  // namespace td::win
