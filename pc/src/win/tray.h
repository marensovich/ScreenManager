// Notification-area icon: status (no tablet / connected / error) drawn at runtime, balloons for problems.
#pragma once

#include <windows.h>

#include <string>

namespace td::win {

class Tray {
public:
    static constexpr UINT kCallbackMsg = WM_APP + 1;
    enum class State { Idle, Connected, Error };

    ~Tray();
    bool create(HWND owner);
    void recreate();  // explorer restarted (TaskbarCreated)
    void remove();
    void set_state(State s, const std::wstring& tooltip);
    void balloon(const std::wstring& title, const std::wstring& text, bool warning);
    static UINT taskbar_created_msg();

private:
    void apply(DWORD op);
    HWND owner_ = nullptr;
    HICON icons_[3] = {};
    State state_ = State::Idle;
    std::wstring tip_ = L"ScreenManager";
    bool added_ = false;
};

}  // namespace td::win
