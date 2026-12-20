// ScreenManager.exe
//   --install / --uninstall   register / remove the Windows service (admin)
//   --service                 entry point used by the SCM
//   --worker                  the actual app (started by the service as SYSTEM in the console session)
//   --driver-status           exit code 0 if a SudoVDA device node exists, 2 if not
//   --driver-install <inf>    create the SudoVDA device node and install the driver from the INF (admin)
//   --driver-remove           remove the SudoVDA device node(s) (admin)
//   --nv-profile on|off|status NVIDIA driver profile "prefer maximum performance" for ScreenManager.exe (admin)
//   --selftest [...]          capture + NVENC check without a tablet (see td_selftest)
//   (no arguments)            run the app in the current user session (no service; sign-in screen not captured)
#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/log.h"
#include "win/app.h"
#include "win/driver_install.h"
#include "win/nv_profile.h"
#include "win/selftest.h"
#include "win/tray.h"
#include "win/service.h"
#include "win/util.h"

using namespace td;
using namespace td::win;

namespace {

void attach_console() {
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) AllocConsole();
    FILE* f;
    freopen_s(&f, "CONOUT$", "w", stdout);
    freopen_s(&f, "CONOUT$", "w", stderr);
    SetConsoleOutputCP(CP_UTF8);
}

void say(const std::wstring& text, bool error, bool quiet) {
    if (quiet) return;
    MessageBoxW(nullptr, text.c_str(), L"ScreenManager", MB_OK | (error ? MB_ICONERROR : MB_ICONINFORMATION));
}

// A second start (the Start-menu shortcut) opens the window of the copy already running, service worker included:
// the worker's hidden window accepts the tray callback message from the user's processes (UIPI filter in App).
bool open_running_window() {
    HWND h = FindWindowW(L"ScreenManagerWorker", nullptr);
    if (!h) return false;
    AllowSetForegroundWindow(ASFW_ANY);
    return PostMessageW(h, Tray::kCallbackMsg, 0, WM_LBUTTONDBLCLK) != FALSE;
}

int run_app(HANDLE stop_event, const char* log_name) {
    std::error_code ec;
    std::filesystem::create_directories(log_dir(), ec);
    log::init(log_dir(), log_name, log::Level::Warn);
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Global\\ScreenManagerWorker");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        TD_LOGW("another worker is already running");
        if (mutex) CloseHandle(mutex);
        if (!stop_event) open_running_window();
        return 2;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int rc;
    {
        App app;
        rc = app.run(stop_event);
    }
    if (mutex) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
    }
    return rc;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(narrow(wargv[i]));
    LocalFree(wargv);
    auto has = [&](const char* a) {
        for (auto& s : args)
            if (s == a) return true;
        return false;
    };
    bool quiet = has("--quiet");

    if (has("--version")) {
        attach_console();
        std::printf("ScreenManager %s\n", TD_VERSION);
        return 0;
    }
    if (has("--service")) {
        std::error_code ec;
        std::filesystem::create_directories(log_dir(), ec);
        log::init(log_dir(), "service", log::Level::Info);
        return service_entry();
    }
    if (has("--install")) {
        // --no-autostart: the installer's "start with Windows" box was cleared. Kept in config.toml too, where the
        // settings window reads it.
        bool autostart = !has("--no-autostart");
        {
            std::string cerr;
            AppConfig cfg = AppConfig::from_toml(read_file(config_path()), &cerr);
            cfg.autostart = autostart;
            std::error_code ec;
            std::filesystem::create_directories(config_path().parent_path(), ec);
            write_file_atomic(config_path(), cfg.to_toml());
        }
        std::wstring err;
        bool ok = service_install(autostart, &err);
        say(ok ? L"Служба ScreenManager установлена и запущена." : L"Не удалось установить службу: " + err, !ok, quiet);
        return ok ? 0 : 1;
    }
    if (has("--uninstall")) {
        std::wstring err;
        bool ok = service_uninstall(&err);
        say(ok ? L"Служба ScreenManager удалена." : L"Не удалось удалить службу: " + err, !ok, quiet);
        return ok ? 0 : 1;
    }
    if (has("--driver-status")) {
        attach_console();
        int n = sudovda_device_count();
        std::printf("SudoVDA device nodes: %d\n", n);
        return n > 0 ? 0 : 2;
    }
    if (has("--driver-install")) {
        std::wstring inf;
        for (size_t i = 0; i + 1 < args.size(); ++i)
            if (args[i] == "--driver-install") inf = widen(args[i + 1]);
        std::error_code ec;
        std::filesystem::create_directories(log_dir(), ec);
        log::init(log_dir(), "driver", log::Level::Info);
        if (inf.empty()) {
            say(L"Укажите путь к SudoVDA.inf: --driver-install <путь>", true, quiet);
            return 1;
        }
        std::wstring err;
        bool reboot = false;
        bool ok = sudovda_install(inf, &reboot, &err);
        if (!ok) TD_LOGE("SudoVDA install failed: %s", narrow(err).c_str());
        say(ok ? (reboot ? L"Драйвер SudoVDA установлен. Нужна перезагрузка." : L"Драйвер SudoVDA установлен.")
               : L"Не удалось установить драйвер SudoVDA: " + err,
            !ok, quiet);
        return ok ? (reboot ? 3 : 0) : 1;
    }
    if (has("--driver-remove")) {
        std::wstring err;
        bool ok = sudovda_remove(&err);
        say(ok ? L"Драйвер SudoVDA удалён." : L"Не удалось удалить драйвер SudoVDA: " + err, !ok, quiet);
        return ok ? 0 : 1;
    }
    if (has("--nv-profile")) {
        std::string mode;
        for (size_t i = 0; i + 1 < args.size(); ++i)
            if (args[i] == "--nv-profile") mode = args[i + 1];
        if (mode == "status") {
            attach_console();
            std::string why;
            auto st = nv_profile_state(&why);
            std::printf("NVIDIA profile: %s%s%s\n",
                        st == NvProfileState::On ? "on" : st == NvProfileState::Off ? "off" : "no NVIDIA driver",
                        why.empty() ? "" : " - ", why.c_str());
            return st == NvProfileState::On ? 0 : 2;
        }
        if (mode != "on" && mode != "off") {
            say(L"Использование: --nv-profile on|off|status", true, quiet);
            return 1;
        }
        std::error_code ec;
        std::filesystem::create_directories(log_dir(), ec);
        log::init(log_dir(), "driver", log::Level::Info);
        std::string why;
        bool ok = nv_profile_set(mode == "on", &why);
        if (!ok) TD_LOGE("NVIDIA profile %s failed: %s", mode.c_str(), why.c_str());
        say(ok ? (mode == "on" ? L"Профиль NVIDIA: максимальная производительность для ScreenManager."
                               : L"Профиль NVIDIA для ScreenManager удалён.")
               : L"Не удалось изменить профиль NVIDIA: " + widen(why),
            !ok, quiet);
        return ok ? 0 : 1;
    }
    if (has("--selftest")) {
        attach_console();
        log::also_stderr(true);
        SelftestOptions o;
        for (size_t i = 0; i < args.size(); ++i) {
            auto next = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
            if (args[i] == "--output") o.output = widen(next());
            else if (args[i] == "--seconds") o.seconds = std::atof(next().c_str());
            else if (args[i] == "--out") o.out_file = widen(next());
            else if (args[i] == "--motion") o.synthetic_motion = true;
        }
        return run_selftest(o);
    }
    if (has("--worker")) {
        HANDLE stop = worker_stop_event(false);
        return run_app(stop, "worker");
    }
    if (open_running_window()) return 0;
    if (service_is_installed()) {
        // Installed without autostart, or the worker is still starting: start the service (users may) and open
        // the window of its worker once it is up.
        if (!service_is_running() && !service_start()) {
            say(L"Не удалось запустить службу ScreenManager.", true, quiet);
            return 1;
        }
        for (int i = 0; i < 60 && !open_running_window(); ++i) Sleep(250);
        return 0;
    }
    return run_app(nullptr, "app");
}
