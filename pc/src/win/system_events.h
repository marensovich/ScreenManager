// Lock / unlock (WTS session notifications) and console display on/off (GUID_CONSOLE_DISPLAY_STATE).
#pragma once

#include <windows.h>

namespace td::win {

class SystemEvents {
public:
    void attach(HWND hwnd);
    void detach();
    // Feed window messages; returns true if lock/display state changed.
    bool handle(UINT msg, WPARAM wp, LPARAM lp);
    bool locked() const { return locked_; }
    bool display_off() const { return display_off_; }

    static bool query_locked();

private:
    HWND hwnd_ = nullptr;
    HPOWERNOTIFY power_ = nullptr;
    bool locked_ = false;
    bool display_off_ = false;
};

}  // namespace td::win
