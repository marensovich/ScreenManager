#include "latency_test_window.h"

#include <dwmapi.h>

#include <cwchar>

#include "util.h"

#pragma comment(lib, "dwmapi.lib")

namespace td::win {

namespace {
const wchar_t kClass[] = L"ScreenManagerLatencyTest";
uint64_t g_origin_ns = 0;

struct MonInfo {
    std::wstring want;
    RECT primary{};
    RECT tablet{};
    bool found = false;
};

BOOL CALLBACK enum_mon(HMONITOR m, HDC, LPRECT, LPARAM lp) {
    auto* mi = reinterpret_cast<MonInfo*>(lp);
    MONITORINFOEXW info{};
    info.cbSize = sizeof info;
    GetMonitorInfoW(m, &info);
    if (info.dwFlags & MONITORINFOF_PRIMARY) mi->primary = info.rcMonitor;
    if (!mi->want.empty() && _wcsicmp(info.szDevice, mi->want.c_str()) == 0) {
        mi->tablet = info.rcMonitor;
        mi->found = true;
    }
    return TRUE;
}
}  // namespace

LRESULT CALLBACK LatencyTestWindow::wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
            HGDIOBJ old = SelectObject(mem, bmp);
            FillRect(mem, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            uint64_t ms = (now_ns() - g_origin_ns) / 1'000'000;
            wchar_t text[64];
            swprintf_s(text, L"%llu.%03llu", (unsigned long long)(ms / 1000), (unsigned long long)(ms % 1000));
            int hgt = rc.bottom / 4;
            HFONT f = CreateFontW(-hgt, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY,
                                  FIXED_PITCH, L"Consolas");
            HGDIOBJ of = SelectObject(mem, f);
            SetBkMode(mem, TRANSPARENT);
            SetTextColor(mem, RGB(255, 255, 255));
            DrawTextW(mem, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            // moving bar: a second, coarse visual reference (one step per frame)
            int frame = int(ms * 60 / 1000);
            RECT bar{(frame % 60) * rc.right / 60, rc.bottom - rc.bottom / 12, (frame % 60 + 1) * rc.right / 60, rc.bottom};
            HBRUSH g = CreateSolidBrush(RGB(0, 220, 80));
            FillRect(mem, &bar, g);
            DeleteObject(g);
            RECT hint{0, rc.bottom / 20, rc.right, rc.bottom / 20 + 40};
            HFONT sf = CreateFontW(-24, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0,
                                   L"Segoe UI");
            SelectObject(mem, sf);
            SetTextColor(mem, RGB(140, 140, 140));
            DrawTextW(mem, L"Тест задержки: снимите оба экрана камерой 240 FPS. Esc или щелчок — выход", -1, &hint,
                      DT_CENTER | DT_SINGLELINE);
            SelectObject(mem, of);
            DeleteObject(f);
            DeleteObject(sf);
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) PostMessageW(h, WM_APP + 50, 0, 0);
            return 0;
        case WM_LBUTTONUP:
            PostMessageW(h, WM_APP + 50, 0, 0);
            return 0;
        case WM_APP + 50: {
            auto* self = reinterpret_cast<LatencyTestWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
            if (self) self->close();
            return 0;
        }
        default: break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void LatencyTestWindow::open_on(const RECT& r) {
    HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClass, L"ScreenManager latency test", WS_POPUP | WS_VISIBLE,
                             r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    if (!h) return;
    SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    windows_.push_back(h);
}

void LatencyTestWindow::toggle(const std::wstring& tablet_gdi) {
    if (open()) {
        close();
        return;
    }
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = &LatencyTestWindow::wndproc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
        reg = true;
    }
    g_origin_ns = now_ns();
    MonInfo mi;
    mi.want = tablet_gdi;
    EnumDisplayMonitors(nullptr, nullptr, enum_mon, reinterpret_cast<LPARAM>(&mi));
    open_on(mi.primary);
    if (mi.found && !EqualRect(&mi.primary, &mi.tablet)) open_on(mi.tablet);
    if (!windows_.empty()) SetForegroundWindow(windows_.front());
    stop_ = false;
    std::vector<HWND> ws = windows_;
    ticker_ = std::thread([this, ws] {
        while (!stop_) {
            if (FAILED(DwmFlush())) Sleep(4);  // wait for the next composition
            for (HWND w : ws) {
                InvalidateRect(w, nullptr, FALSE);
                // paint synchronously-ish: the window thread repaints before the next vsync
            }
        }
    });
}

void LatencyTestWindow::close() {
    stop_ = true;
    if (ticker_.joinable()) ticker_.join();
    for (HWND w : windows_)
        if (IsWindow(w)) DestroyWindow(w);
    windows_.clear();
}

}  // namespace td::win
