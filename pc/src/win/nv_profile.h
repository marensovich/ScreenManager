// NVIDIA driver profile for ScreenManager.exe: "Power management mode = Prefer maximum performance".
//
// Under a light load (one 1920x1200@60 encode) the GPU stays in P5 with the video clock at ~555 of 1950 MHz, and
// NVENC then takes 7-10 ms per frame instead of ~2-3. The driver raises clocks for an application whose profile
// prefers maximum performance (Sunshine does the same). The setting lives in the driver's settings store
// (%ProgramData%\NVIDIA Corporation\Drs), so writing it needs administrator rights: the installer runs
// `ScreenManager.exe --nv-profile on`, the uninstaller `--nv-profile off`.
//
// NVAPI is called through nvapi64.dll (part of the driver) by function id; no NVAPI library is linked.
#pragma once

#include <string>

namespace td::win {

enum class NvProfileState { NoNvidia, Off, On };

// Current state for ScreenManager.exe (read-only; works without admin rights).
NvProfileState nv_profile_state(std::string* why = nullptr);

// on: create (or update) the "ScreenManager" profile with ScreenManager.exe and PREFERRED_PSTATE = PREFER_MAX.
// off: delete the "ScreenManager" profile (or only our setting, if ScreenManager.exe belongs to another profile).
// Returns false with a reason; no NVIDIA driver is not an error for "off".
bool nv_profile_set(bool on, std::string* why);

}  // namespace td::win
