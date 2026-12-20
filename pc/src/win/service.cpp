#include "service.h"

#include <sddl.h>
#include <shellapi.h>
#include <userenv.h>
#include <wtsapi32.h>

#include <string>

#include "core/log.h"
#include "util.h"

namespace td::win {

namespace {

SERVICE_STATUS_HANDLE g_status_handle = nullptr;
SERVICE_STATUS g_status{};
HANDLE g_service_stop = nullptr;
HANDLE g_session_changed = nullptr;

void report(DWORD state, DWORD exit_code = NO_ERROR, DWORD wait_hint = 0) {
    static DWORD checkpoint = 1;
    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwCurrentState = state;
    g_status.dwWin32ExitCode = exit_code;
    g_status.dwWaitHint = wait_hint;
    g_status.dwControlsAccepted =
        state == SERVICE_START_PENDING ? 0 : SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE;
    g_status.dwCheckPoint = (state == SERVICE_RUNNING || state == SERVICE_STOPPED) ? 0 : checkpoint++;
    SetServiceStatus(g_status_handle, &g_status);
}

DWORD WINAPI ctrl_handler(DWORD ctrl, DWORD type, LPVOID, LPVOID) {
    switch (ctrl) {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            report(SERVICE_STOP_PENDING, NO_ERROR, 10000);
            SetEvent(g_service_stop);
            return NO_ERROR;
        case SERVICE_CONTROL_SESSIONCHANGE:
            if (type == WTS_CONSOLE_CONNECT || type == WTS_SESSION_LOGON || type == WTS_CONSOLE_DISCONNECT)
                SetEvent(g_session_changed);
            return NO_ERROR;
        case SERVICE_CONTROL_INTERROGATE: return NO_ERROR;
        default: return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

// Start `ScreenManager --worker` as SYSTEM in `session` on winsta0\default.
HANDLE launch_worker(DWORD session) {
    HANDLE self = nullptr, dup = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT |
                                                   TOKEN_ADJUST_SESSIONID,
                          &self))
        return nullptr;
    BOOL ok = DuplicateTokenEx(self, MAXIMUM_ALLOWED, nullptr, SecurityIdentification, TokenPrimary, &dup);
    CloseHandle(self);
    if (!ok) return nullptr;
    if (!SetTokenInformation(dup, TokenSessionId, &session, sizeof session)) {
        TD_LOGE("SetTokenInformation(TokenSessionId): %s", last_error_str().c_str());
        CloseHandle(dup);
        return nullptr;
    }
    // Environment of the logged-on user if there is one (TEMP, LOCALAPPDATA for adb discovery)
    LPVOID env = nullptr;
    HANDLE user = nullptr;
    if (WTSQueryUserToken(session, &user)) {
        CreateEnvironmentBlock(&env, user, FALSE);
        CloseHandle(user);
    }
    std::wstring exe = (exe_dir() / L"ScreenManager.exe").wstring();
    wchar_t self_path[MAX_PATH];
    if (GetModuleFileNameW(nullptr, self_path, MAX_PATH)) exe = self_path;
    std::wstring cmd = L"\"" + exe + L"\" --worker";
    STARTUPINFOW si{sizeof si};
    wchar_t desktop[] = L"winsta0\\default";
    si.lpDesktop = desktop;
    PROCESS_INFORMATION pi{};
    ok = CreateProcessAsUserW(dup, nullptr, cmd.data(), nullptr, nullptr, FALSE,
                              CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW, env, exe_dir().c_str(), &si, &pi);
    if (env) DestroyEnvironmentBlock(env);
    CloseHandle(dup);
    if (!ok) {
        TD_LOGE("CreateProcessAsUser: %s", last_error_str().c_str());
        return nullptr;
    }
    CloseHandle(pi.hThread);
    TD_LOGI("worker started in session %lu (pid %lu)", session, pi.dwProcessId);
    return pi.hProcess;
}

void stop_worker(HANDLE proc, HANDLE stop_evt) {
    if (!proc) return;
    SetEvent(stop_evt);
    if (WaitForSingleObject(proc, 8000) == WAIT_TIMEOUT) {
        TD_LOGW("worker did not exit, terminating");
        TerminateProcess(proc, 1);
        WaitForSingleObject(proc, 2000);
    }
    CloseHandle(proc);
    ResetEvent(stop_evt);
}

void WINAPI service_main(DWORD, LPWSTR*) {
    g_status_handle = RegisterServiceCtrlHandlerExW(kServiceName, ctrl_handler, nullptr);
    if (!g_status_handle) return;
    report(SERVICE_START_PENDING, NO_ERROR, 3000);
    g_service_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_session_changed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE worker_stop = worker_stop_event(true);
    report(SERVICE_RUNNING);
    TD_LOGI("service running");

    HANDLE proc = nullptr;
    DWORD proc_session = 0xFFFFFFFF;
    int quick_restarts = 0;
    uint64_t last_start = 0;
    for (;;) {
        DWORD session = WTSGetActiveConsoleSessionId();
        if (!proc && session != 0xFFFFFFFF) {
            uint64_t now = now_ns();
            if (now - last_start < 30'000'000'000ull) ++quick_restarts;
            else quick_restarts = 0;
            if (quick_restarts > 5) {
                TD_LOGE("worker keeps crashing; waiting 60 s");
                if (WaitForSingleObject(g_service_stop, 60000) == WAIT_OBJECT_0) break;
                quick_restarts = 0;
            }
            last_start = now_ns();
            proc = launch_worker(session);
            proc_session = session;
        }
        HANDLE waits[3] = {g_service_stop, g_session_changed, proc};
        DWORD n = proc ? 3 : 2;
        DWORD r = WaitForMultipleObjects(n, waits, FALSE, proc ? INFINITE : 2000);
        if (r == WAIT_OBJECT_0) break;
        if (r == WAIT_OBJECT_0 + 1) {
            DWORD now_session = WTSGetActiveConsoleSessionId();
            if (proc && now_session != proc_session) {
                TD_LOGI("console session %lu -> %lu: moving worker", proc_session, now_session);
                stop_worker(proc, worker_stop);
                proc = nullptr;
            }
        } else if (proc && r == WAIT_OBJECT_0 + 2) {
            DWORD code = 0;
            GetExitCodeProcess(proc, &code);
            TD_LOGW("worker exited with %lu; restarting", code);
            CloseHandle(proc);
            proc = nullptr;
            Sleep(1000);
        }
    }
    stop_worker(proc, worker_stop);
    TD_LOGI("service stopped");
    log::flush();
    report(SERVICE_STOPPED);
}

std::wstring exe_path() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return p;
}

}  // namespace

int service_entry() {
    wchar_t name[64];
    wcscpy_s(name, kServiceName);
    SERVICE_TABLE_ENTRYW table[] = {{name, service_main}, {nullptr, nullptr}};
    if (!StartServiceCtrlDispatcherW(table)) {
        TD_LOGE("StartServiceCtrlDispatcher: %s", last_error_str().c_str());
        return 1;
    }
    return 0;
}

bool service_install(bool autostart, std::wstring* err) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        if (err) *err = L"нужны права администратора";
        return false;
    }
    std::wstring bin = L"\"" + exe_path() + L"\" --service";
    DWORD start_type = autostart ? SERVICE_AUTO_START : SERVICE_DEMAND_START;
    SC_HANDLE s = CreateServiceW(scm, kServiceName, L"ScreenManager (планшет как монитор)", SERVICE_ALL_ACCESS,
                                 SERVICE_WIN32_OWN_PROCESS, start_type, SERVICE_ERROR_NORMAL, bin.c_str(),
                                 nullptr, nullptr, nullptr, nullptr, nullptr);
    if (!s && GetLastError() == ERROR_SERVICE_EXISTS) {
        s = OpenServiceW(scm, kServiceName, SERVICE_ALL_ACCESS);
        if (s)
            ChangeServiceConfigW(s, SERVICE_NO_CHANGE, start_type, SERVICE_NO_CHANGE, bin.c_str(), nullptr,
                                 nullptr, nullptr, nullptr, nullptr, nullptr);
    }
    if (!s) {
        if (err) *err = widen(last_error_str());
        CloseServiceHandle(scm);
        return false;
    }
    wchar_t desc[] = L"Виртуальный монитор на планшете Android по USB: захват, NVENC, adb.";
    SERVICE_DESCRIPTIONW d{desc};
    ChangeServiceConfig2W(s, SERVICE_CONFIG_DESCRIPTION, &d);
    SC_ACTION actions[3] = {{SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 10000}, {SC_ACTION_NONE, 0}};
    SERVICE_FAILURE_ACTIONSW fa{};
    fa.dwResetPeriod = 3600;
    fa.cActions = 3;
    fa.lpsaActions = actions;
    ChangeServiceConfig2W(s, SERVICE_CONFIG_FAILURE_ACTIONS, &fa);
    // The default DACL plus start (RP) for interactive users: without autostart the Start-menu shortcut,
    // running unelevated, starts the service itself.
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;CCLCSWRPWPDTLOCRRC;;;SY)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;CCLCSWRPLOCRRC;;;IU)"
            L"(A;;CCLCSWLOCRRC;;;SU)",
            SDDL_REVISION_1, &sd, nullptr)) {
        if (!SetServiceObjectSecurity(s, DACL_SECURITY_INFORMATION, sd))
            TD_LOGW("service DACL: %s", last_error_str().c_str());
        LocalFree(sd);
    }
    bool ok = StartServiceW(s, 0, nullptr) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING;
    if (!ok && err) *err = widen(last_error_str());
    CloseServiceHandle(s);
    CloseServiceHandle(scm);
    return ok;
}

bool service_uninstall(std::wstring* err) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        if (err) *err = L"нужны права администратора";
        return false;
    }
    SC_HANDLE s = OpenServiceW(scm, kServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (!s) {
        CloseServiceHandle(scm);
        if (err) *err = L"служба не установлена";
        return GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST;
    }
    SERVICE_STATUS st{};
    if (ControlService(s, SERVICE_CONTROL_STOP, &st)) {
        for (int i = 0; i < 100 && QueryServiceStatus(s, &st) && st.dwCurrentState != SERVICE_STOPPED; ++i) Sleep(100);
    }
    bool ok = DeleteService(s) != 0;
    if (!ok && err) *err = widen(last_error_str());
    CloseServiceHandle(s);
    CloseServiceHandle(scm);
    return ok;
}

bool service_is_installed() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE s = OpenServiceW(scm, kServiceName, SERVICE_QUERY_STATUS);
    bool r = s != nullptr;
    if (s) CloseServiceHandle(s);
    CloseServiceHandle(scm);
    return r;
}

bool service_is_running() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE s = OpenServiceW(scm, kServiceName, SERVICE_QUERY_STATUS);
    bool r = false;
    if (s) {
        SERVICE_STATUS st{};
        r = QueryServiceStatus(s, &st) && st.dwCurrentState == SERVICE_RUNNING;
        CloseServiceHandle(s);
    }
    CloseServiceHandle(scm);
    return r;
}

bool service_start() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE s = OpenServiceW(scm, kServiceName, SERVICE_START);
    bool r = false;
    if (s) {
        r = StartServiceW(s, 0, nullptr) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING;
        CloseServiceHandle(s);
    }
    CloseServiceHandle(scm);
    return r;
}

bool service_set_autostart(bool on) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE s = OpenServiceW(scm, kServiceName, SERVICE_CHANGE_CONFIG);
    bool r = false;
    if (s) {
        r = ChangeServiceConfigW(s, SERVICE_NO_CHANGE, on ? SERVICE_AUTO_START : SERVICE_DEMAND_START,
                                 SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) != 0;
        CloseServiceHandle(s);
    }
    CloseServiceHandle(scm);
    return r;
}

bool running_as_system() {
    static int cached = -1;
    if (cached >= 0) return cached == 1;
    HANDLE tok;
    cached = 0;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        alignas(TOKEN_USER) BYTE buf[256];
        DWORD len = 0;
        if (GetTokenInformation(tok, TokenUser, buf, sizeof buf, &len)) {
            auto* tu = reinterpret_cast<TOKEN_USER*>(buf);
            BYTE sid[SECURITY_MAX_SID_SIZE];
            DWORD sl = sizeof sid;
            if (CreateWellKnownSid(WinLocalSystemSid, nullptr, sid, &sl) && EqualSid(tu->User.Sid, sid)) cached = 1;
        }
        CloseHandle(tok);
    }
    return cached == 1;
}

bool shell_open_as_user(const std::wstring& target) {
    if (!running_as_system()) {
        return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
    }
    HANDLE user = nullptr;
    if (!WTSQueryUserToken(WTSGetActiveConsoleSessionId(), &user)) return false;
    LPVOID env = nullptr;
    CreateEnvironmentBlock(&env, user, FALSE);
    wchar_t win[MAX_PATH];
    GetWindowsDirectoryW(win, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(win) + L"\\explorer.exe\" \"" + target + L"\"";
    STARTUPINFOW si{sizeof si};
    wchar_t desktop[] = L"winsta0\\default";
    si.lpDesktop = desktop;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessAsUserW(user, nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT, env,
                                   nullptr, &si, &pi);
    if (env) DestroyEnvironmentBlock(env);
    CloseHandle(user);
    if (ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return ok != 0;
}

HANDLE worker_stop_event(bool create) {
    const wchar_t* name = L"Global\\ScreenManagerWorkerStop";
    if (create) return CreateEventW(nullptr, TRUE, FALSE, name);
    return OpenEventW(SYNCHRONIZE, FALSE, name);
}

}  // namespace td::win
