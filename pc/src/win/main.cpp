// tabdisplayd.exe
//   --install / --uninstall   register / remove the Windows service (admin)
//   --service                 entry point used by the SCM
//   --worker                  the actual app (started by the service as SYSTEM in the console session)
//   --selftest [...]          capture + NVENC check without a tablet (see td_selftest)
//   (no arguments)            run the app in the current user session (no service; sign-in screen not captured)
#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <string>
#include <vector>

#include "core/log.h"
#include "win/app.h"
#include "win/selftest.h"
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
    MessageBoxW(nullptr, text.c_str(), L"TabDisplay", MB_OK | (error ? MB_ICONERROR : MB_ICONINFORMATION));
}

int run_app(HANDLE stop_event, const char* log_name) {
    std::error_code ec;
    std::filesystem::create_directories(log_dir(), ec);
    log::init(log_dir(), log_name, log::Level::Warn);
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Global\\TabDisplayWorker");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        TD_LOGW("another worker is already running");
        if (mutex) CloseHandle(mutex);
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
        std::printf("tabdisplayd %s\n", TD_VERSION);
        return 0;
    }
    if (has("--service")) {
        std::error_code ec;
        std::filesystem::create_directories(log_dir(), ec);
        log::init(log_dir(), "service", log::Level::Info);
        return service_entry();
    }
    if (has("--install")) {
        std::wstring err;
        bool ok = service_install(&err);
        say(ok ? L"Служба TabDisplay установлена и запущена." : L"Не удалось установить службу: " + err, !ok, quiet);
        return ok ? 0 : 1;
    }
    if (has("--uninstall")) {
        std::wstring err;
        bool ok = service_uninstall(&err);
        say(ok ? L"Служба TabDisplay удалена." : L"Не удалось удалить службу: " + err, !ok, quiet);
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
    if (service_is_running()) {
        say(L"TabDisplay уже работает как служба: значок — в области уведомлений.", false, quiet);
        return 0;
    }
    return run_app(nullptr, "app");
}
