// Windows service (session 0) that keeps a worker process running in the active console session as SYSTEM —
// needed to duplicate the Winlogon (sign-in) desktop when the tablet is the primary display.
#pragma once

#include <windows.h>

#include <string>

namespace td::win {

inline constexpr wchar_t kServiceName[] = L"TabDisplay";

int service_entry();  // `tabdisplayd --service` (started by the SCM)
bool service_install(std::wstring* err);
bool service_uninstall(std::wstring* err);
bool service_is_installed();
bool service_is_running();
bool service_set_autostart(bool on);

bool running_as_system();
// Opens a folder / file for the logged-on user (ShellExecute as SYSTEM would run Explorer as SYSTEM).
bool shell_open_as_user(const std::wstring& target);

// Named event the service sets to ask the worker for a clean exit (BYE to the tablet, monitor removed).
HANDLE worker_stop_event(bool create);

}  // namespace td::win
