#include "tray.h"

#include <commctrl.h>
#include <shellapi.h>

#include <cwchar>

namespace td::win {

namespace {

// Logo with a status dot: grey (no tablet), green (connected), red (error). Icons 2-4 in ScreenManager.rc,
// made by tools/make-icons.py.
HICON load_icon(int id) {
    HICON h = nullptr;
    if (FAILED(LoadIconMetric(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(id), LIM_SMALL, &h))) h = nullptr;
    return h;
}

}  // namespace

Tray::~Tray() {
    remove();
    for (HICON& i : icons_)
        if (i) DestroyIcon(i);
}

UINT Tray::taskbar_created_msg() {
    static UINT m = RegisterWindowMessageW(L"TaskbarCreated");
    return m;
}

bool Tray::create(HWND owner) {
    owner_ = owner;
    icons_[0] = load_icon(2);
    icons_[1] = load_icon(3);
    icons_[2] = load_icon(4);
    apply(NIM_ADD);
    return added_;
}

void Tray::recreate() {
    added_ = false;
    apply(NIM_ADD);
}

void Tray::remove() {
    if (!added_) return;
    NOTIFYICONDATAW nid{sizeof nid};
    nid.hWnd = owner_;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    added_ = false;
}

void Tray::apply(DWORD op) {
    if (!owner_) return;
    NOTIFYICONDATAW nid{sizeof nid};
    nid.hWnd = owner_;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
    nid.uCallbackMessage = kCallbackMsg;
    nid.hIcon = icons_[int(state_)];
    wcsncpy_s(nid.szTip, tip_.c_str(), _TRUNCATE);
    if (op == NIM_ADD) {
        if (Shell_NotifyIconW(NIM_ADD, &nid)) {
            added_ = true;
            nid.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &nid);
        }
    } else if (added_) {
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }
}

void Tray::set_state(State s, const std::wstring& tooltip) {
    if (s == state_ && tooltip == tip_) return;
    state_ = s;
    tip_ = tooltip;
    apply(NIM_MODIFY);
}

void Tray::balloon(const std::wstring& title, const std::wstring& text, bool warning) {
    if (!added_) return;
    NOTIFYICONDATAW nid{sizeof nid};
    nid.hWnd = owner_;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = warning ? NIIF_WARNING : NIIF_INFO;
    wcsncpy_s(nid.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

}  // namespace td::win
