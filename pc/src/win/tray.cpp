#include "tray.h"

#include <shellapi.h>

#include <cwchar>

namespace td::win {

namespace {

// A small "tablet" glyph with a status dot: grey (no tablet), green (connected), red (error).
HICON make_icon(COLORREF dot) {
    const int S = GetSystemMetrics(SM_CXSMICON) > 0 ? GetSystemMetrics(SM_CXSMICON) : 16;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof bi;
    bi.bV5Width = S;
    bi.bV5Height = -S;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    auto* px = static_cast<uint32_t*>(bits);
    auto put = [&](int x, int y, uint32_t argb) {
        if (x >= 0 && y >= 0 && x < S && y < S) px[y * S + x] = argb;
    };
    for (int i = 0; i < S * S; ++i) px[i] = 0;
    // tablet frame
    int x0 = S / 8, y0 = S / 5, x1 = S - S / 8 - 1, y1 = S - S / 5 - 1;
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) {
            bool edge = x == x0 || x == x1 || y == y0 || y == y1 || x == x0 + 1 || x == x1 - 1 || y == y0 + 1 ||
                        y == y1 - 1;
            put(x, y, edge ? 0xFFE8E8E8 : 0xFF3A6EA5);
        }
    // status dot bottom-right
    int r = S / 4, cx = S - r - 1, cy = S - r - 1;
    uint32_t c = 0xFF000000u | (uint32_t(GetRValue(dot)) << 16) | (uint32_t(GetGValue(dot)) << 8) | GetBValue(dot);
    for (int y = -r; y <= r; ++y)
        for (int x = -r; x <= r; ++x) {
            int d = x * x + y * y;
            if (d <= r * r) put(cx + x, cy + y, d >= (r - 1) * (r - 1) ? 0xFF202020 : c);
        }
    HBITMAP mask = CreateBitmap(S, S, 1, 1, nullptr);
    ICONINFO ii{TRUE, 0, 0, mask, color};
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(color);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return icon;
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
    icons_[0] = make_icon(RGB(150, 150, 150));
    icons_[1] = make_icon(RGB(40, 200, 70));
    icons_[2] = make_icon(RGB(230, 50, 40));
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
