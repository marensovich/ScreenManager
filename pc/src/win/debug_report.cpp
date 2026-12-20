#include "debug_report.h"

#include <ctime>
#include <sstream>

#include "app.h"
#include "capture.h"
#include "core/log.h"
#include "nvenc.h"
#include "service.h"
#include "util.h"
#include "vdisplay.h"

namespace td::win {
namespace fs = std::filesystem;

namespace {

std::string windows_build() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOEXW*);
    OSVERSIONINFOEXW v{sizeof v};
    if (auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")))
        fn(&v);
    DWORD ubr = 0, sz = sizeof ubr;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", RRF_RT_REG_DWORD,
                 nullptr, &ubr, &sz);
    return std::to_string(v.dwMajorVersion) + "." + std::to_string(v.dwMinorVersion) + "." +
           std::to_string(v.dwBuildNumber) + "." + std::to_string(ubr);
}

std::string nvidia_driver() {
    // nvidia-smi is installed with the driver; fall back to the DXGI UMD version.
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    fs::path smi = fs::path(sys) / L"nvidia-smi.exe";
    std::error_code ec;
    if (fs::exists(smi, ec)) {
        auto r = run_process(L"\"" + smi.wstring() + L"\" --query-gpu=name,driver_version --format=csv,noheader",
                             10000);
        if (r.exit_code == 0) return r.output;
    }
    return "nvidia-smi not found";
}

}  // namespace

fs::path make_debug_report(App& app) {
    time_t t = time(nullptr);
    tm lt;
    localtime_s(&lt, &t);
    wchar_t name[64];
    wcsftime(name, 64, L"screenmanager-report-%Y%m%d-%H%M%S", &lt);
    fs::path reports = data_dir() / L"reports";
    fs::path dir = reports / name;
    std::error_code ec;
    fs::create_directories(dir / L"pc-logs", ec);
    log::flush();
    for (auto& e : fs::directory_iterator(log_dir(), ec))
        if (e.is_regular_file()) fs::copy_file(e.path(), dir / L"pc-logs" / e.path().filename(), ec);
    fs::copy_file(config_path(), dir / L"config.toml", fs::copy_options::overwrite_existing, ec);

    std::ostringstream si;
    si << "ScreenManager " << TD_VERSION << "\n";
    si << "Windows " << windows_build() << "\n";
    si << "Worker as SYSTEM: " << (running_as_system() ? "yes" : "no") << "\n";
    si << "GPUs:\n";
    for (auto& g : list_gpus()) si << "  " << g << "\n";
    si << "NVIDIA: " << nvidia_driver() << "\n";
    std::string why;
    si << "NVENC runtime: " << (NvEncoder::runtime_available(&why) ? "ok" : why) << "\n";
    auto vd = make_sudovda();
    si << "SudoVDA: " << (vd->available(&why) ? "ok" : why) << "\n";
    si << "Primary monitor: " << narrow(primary_gdi_name()) << "\n";
    si << "adb: " << app.adb_version() << "\n";

    auto snap = app.snapshot();
    std::string serial = snap.serial;
    if (serial.empty()) serial = app.guess_serial();
    if (!serial.empty() && app.devices()) {
        auto& adb = app.devices()->adb();
        si << "Tablet serial: " << serial << "\n";
        if (auto m = adb.shell(serial, "getprop ro.product.model")) si << "Tablet model: " << *m;
        if (auto m = adb.shell(serial, "getprop ro.build.version.release")) si << "Android: " << *m;
        if (auto m = adb.shell(serial, "getprop ro.build.version.sdk")) si << "SDK: " << *m;
        if (auto m = adb.shell(serial, "getprop ro.board.platform")) si << "SoC: " << *m;
        if (auto m = adb.shell(serial, "dumpsys package app.screenmanager | grep versionName")) si << "App: " << *m;
        fs::create_directories(dir / L"tablet-logs", ec);
        // the app keeps its logs in its external files dir (readable by adb without root)
        adb.pull(serial, "/sdcard/Android/data/app.screenmanager/files/logs/.", dir / L"tablet-logs");
        if (auto lc = adb.shell(serial, "logcat -d -t 2000 -s ScreenManager:* MediaCodec:W CCodec:W ACodec:W", 20000))
            write_file_atomic(dir / L"tablet-logs" / L"logcat.txt", *lc);
    } else {
        si << "Tablet: not connected\n";
    }
    if (snap.active) {
        si << "Session: " << snap.phase << ", profile " << snap.profile << "\n";
        si << "PC: fps " << snap.pc.fps << ", encode " << snap.pc.encode_avg_ms << " ms, " << snap.pc.kbps << " kbit/s\n";
        si << "Tablet: fps " << snap.tablet.fps_centi / 100.0 << ", decode avg " << snap.tablet.decode_avg_us
           << " us p95 " << snap.tablet.decode_p95_us << " us, dropped " << snap.tablet.dropped << "\n";
        si << "RTT: " << snap.rtt_ms << " ms\n";
    }
    write_file_atomic(dir / L"system.txt", si.str());

    fs::path zip = reports / (std::wstring(name) + L".zip");
    std::wstring cmd = L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \"Compress-Archive "
                       L"-Path '" + dir.wstring() + L"\\*' -DestinationPath '" + zip.wstring() + L"' -Force\"";
    auto r = run_process(cmd, 120000);
    if (r.exit_code != 0 || !fs::exists(zip, ec)) {
        TD_LOGW("Compress-Archive failed: %s", r.output.c_str());
        return dir;  // the folder itself is still useful
    }
    fs::remove_all(dir, ec);
    TD_LOGI("debug report: %ls", zip.c_str());
    return zip;
}

}  // namespace td::win
