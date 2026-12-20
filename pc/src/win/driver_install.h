// SudoVDA driver installation without extra tools (what Apollo does with nefconc / devcon):
// a root-enumerated device node with hardware id root\sudomaker\sudovda in the Display class, then the driver
// package from the INF bound to it. Needs administrator rights. The driver files are not shipped with ScreenManager.
#pragma once

#include <filesystem>
#include <string>

namespace td::win {

inline constexpr wchar_t kSudoVdaHwid[] = L"root\\sudomaker\\sudovda";

// Number of SudoVDA device nodes present (installed or not started), -1 on error.
int sudovda_device_count();

// Creates the device node if missing and installs the INF on it. reboot is set if Windows asks for a restart.
bool sudovda_install(const std::filesystem::path& inf, bool* reboot, std::wstring* err);

// Removes every SudoVDA device node (the driver package stays in the driver store, as with nefconc).
bool sudovda_remove(std::wstring* err);

}  // namespace td::win
