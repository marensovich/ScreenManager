#include "system_events.h"

#include <wtsapi32.h>

#include "core/log.h"

namespace td::win {

bool SystemEvents::query_locked() {
    // WTSSessionInfoEx -> SessionFlags: WTS_SESSIONSTATE_LOCK (0) / UNLOCK (1). Note: flags are inverted on
    // Windows 7 / Server 2008 R2 only; this service targets Windows 10/11.
    DWORD sid = WTSGetActiveConsoleSessionId();
    if (sid == 0xFFFFFFFF) return false;
    LPWSTR buf = nullptr;
    DWORD bytes = 0;
    bool locked = false;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sid, WTSSessionInfoEx, &buf, &bytes) && buf) {
        auto* info = reinterpret_cast<WTSINFOEXW*>(buf);
        if (info->Level == 1) locked = info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK;
        WTSFreeMemory(buf);
    }
    return locked;
}

void SystemEvents::attach(HWND hwnd) {
    hwnd_ = hwnd;
    WTSRegisterSessionNotification(hwnd, NOTIFY_FOR_ALL_SESSIONS);
    power_ = RegisterPowerSettingNotification(hwnd, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);
    locked_ = query_locked();
}

void SystemEvents::detach() {
    if (hwnd_) WTSUnRegisterSessionNotification(hwnd_);
    if (power_) UnregisterPowerSettingNotification(power_);
    power_ = nullptr;
    hwnd_ = nullptr;
}

bool SystemEvents::handle(UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_WTSSESSION_CHANGE) {
        bool was = locked_;
        switch (wp) {
            case WTS_SESSION_LOCK: locked_ = true; break;
            case WTS_SESSION_UNLOCK: locked_ = false; break;
            case WTS_CONSOLE_CONNECT:
            case WTS_SESSION_LOGON: locked_ = query_locked(); break;
            default: break;
        }
        if (was != locked_) TD_LOGI("session %s", locked_ ? "locked" : "unlocked");
        return was != locked_;
    }
    if (msg == WM_POWERBROADCAST && wp == PBT_POWERSETTINGCHANGE) {
        auto* ps = reinterpret_cast<POWERBROADCAST_SETTING*>(lp);
        if (ps && IsEqualGUID(ps->PowerSetting, GUID_CONSOLE_DISPLAY_STATE) && ps->DataLength >= sizeof(DWORD)) {
            DWORD state = *reinterpret_cast<const DWORD*>(ps->Data);  // 0 off, 1 on, 2 dimmed
            bool was = display_off_;
            display_off_ = state == 0;
            if (was != display_off_) TD_LOGI("console display %s", display_off_ ? "off" : "on");
            return was != display_off_;
        }
    }
    return false;
}

}  // namespace td::win
