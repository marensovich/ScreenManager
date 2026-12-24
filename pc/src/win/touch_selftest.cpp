// Checks TouchInput against real Windows pointer messages, in a small topmost window in the corner of the primary
// monitor that never takes the focus.
#include "touch_selftest.h"

#include <windows.h>
#include <windowsx.h>

#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include "core/log.h"
#include "touch_input.h"
#include "vdisplay.h"

namespace td::win {
namespace {

struct Ev { UINT msg; UINT32 id; POINTER_INPUT_TYPE type; POINT p; UINT32 pressure; };
std::vector<Ev> g_ev;
bool g_print = false;

LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_POINTERDOWN || m == WM_POINTERUPDATE || m == WM_POINTERUP) {
        Ev e{m, GET_POINTERID_WPARAM(w), PT_POINTER, {GET_X_LPARAM(l), GET_Y_LPARAM(l)}, 0};
        GetPointerType(e.id, &e.type);
        if (POINTER_PEN_INFO pi; e.type == PT_PEN && GetPointerPenInfo(e.id, &pi)) e.pressure = pi.pressure;
        g_ev.push_back(e);
        if (g_print && m != WM_POINTERUPDATE) {
            std::printf("%s id=%u type=%d at %ld,%ld pressure=%u\n", m == WM_POINTERDOWN ? "down" : "up", e.id,
                        int(e.type), e.p.x, e.p.y, e.pressure);
            std::fflush(stdout);
        }
        return 0;
    }
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(h, m, w, l);
}

void pump(int ms) {
    for (auto end = GetTickCount64() + ms; GetTickCount64() < end; Sleep(2))
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
}

}  // namespace

int run_touch_selftest(double watch) {
    log::set_level(log::Level::Debug);
    log::also_stderr(true);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"TdTouchTest";
    wc.hbrBackground = HBRUSH(COLOR_HIGHLIGHT + 1);
    RegisterClassW(&wc);
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN), size = 300, x0 = 20, y0 = 20;
    HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"touch test", WS_POPUP,
                             x0, y0, size, size, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(h, SW_SHOWNOACTIVATE);
    pump(150);
    SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    pump(100);
    // never inject into somebody else's window
    for (POINT p : {POINT{x0 + 50, y0 + 60}, POINT{x0 + 100, y0 + 100}, POINT{x0 + 210, y0 + 220}}) {
        if (HWND under = WindowFromPoint(p); under != h) {
            wchar_t cls[128] = L"";
            GetClassNameW(under, cls, 128);
            RECT r{};
            GetWindowRect(h, &r);
            std::printf("test window is covered at %ld,%ld by %ls (own rect %ld,%ld-%ld,%ld, visible %d): nothing injected\n",
                        p.x, p.y, cls, r.left, r.top, r.right, r.bottom, IsWindowVisible(h));
            DestroyWindow(h);
            return 3;
        }
    }
    if (watch > 0) {
        g_print = true;
        std::printf("window %d,%d size %d, screen %dx%d\n", x0, y0, size, sw, sh);
        std::fflush(stdout);
        pump(int(watch * 1000));
        size_t moves = 0;
        for (auto& e : g_ev) moves += e.msg == WM_POINTERUPDATE;
        std::printf("updates: %zu\n", moves);
        return 0;
    }

    using proto::Touch;
    int failed = 0;
    auto check = [&](bool ok, const char* what) { std::printf("[%s] %s\n", ok ? " ok " : "FAIL", what); failed += !ok; };
    auto count = [](UINT m) { size_t n = 0; for (auto& e : g_ev) n += e.msg == m; return n; };
    auto msg = [&](int action, int id, int px, int py, int pr = 512) {
        // rounded up: the injector rounds down
        return Touch{uint8_t(action), uint8_t(id), uint16_t((int64_t(px) * 65535 + sw - 2) / (sw - 1)),
                     uint16_t((int64_t(py) * 65535 + sh - 2) / (sh - 1)), uint16_t(pr)};
    };
    {
        TouchInput in;
        std::printf("monitor %ls\n", primary_gdi_name().c_str());
        in.start(primary_gdi_name());
        in.push(msg(Touch::kDown, 0, x0 + 100, y0 + 100));
        pump(600);  // a resting finger: must survive without messages from the tablet
        check(count(WM_POINTERDOWN) == 1 && count(WM_POINTERUP) == 0, "resting finger stays down for 600 ms");
        check(!g_ev.empty() && g_ev[0].type == PT_TOUCH && std::abs(g_ev[0].p.x - (x0 + 100)) <= 1 &&
                  std::abs(g_ev[0].p.y - (y0 + 100)) <= 1, "position and type of the finger");
        in.push(msg(Touch::kDown, 1, x0 + 200, y0 + 200));
        in.push(msg(Touch::kMove | Touch::kMore, 0, x0 + 110, y0 + 120));
        in.push(msg(Touch::kMove, 1, x0 + 210, y0 + 220));
        pump(120);
        check(count(WM_POINTERDOWN) == 2, "second finger");
        in.push(msg(Touch::kUp, 0, x0 + 110, y0 + 120));
        in.push(msg(Touch::kUp, 1, x0 + 210, y0 + 220));
        pump(150);
        check(count(WM_POINTERUP) == 2, "both fingers lifted");
        g_ev.clear();
        in.push(msg(Touch::kDown | Touch::kPen, 0, x0 + 50, y0 + 60, 300));
        in.push(msg(Touch::kMove | Touch::kPen, 0, x0 + 80, y0 + 90, 900));
        in.push(msg(Touch::kUp | Touch::kPen, 0, x0 + 80, y0 + 90, 0));
        pump(200);
        uint32_t max_p = 0;
        bool pen = !g_ev.empty();
        for (auto& e : g_ev) { max_p = std::max(max_p, e.pressure); pen = pen && e.type == PT_PEN; }
        check(pen && count(WM_POINTERDOWN) == 1 && count(WM_POINTERUP) >= 1, "pen stroke");
        check(max_p == 900, "pen pressure");
        g_ev.clear();
        in.push(msg(Touch::kDown, 5, x0 + 150, y0 + 150));
        pump(100);
    }  // the session ends with a finger down
    pump(100);
    check(count(WM_POINTERDOWN) == 1 && count(WM_POINTERUP) == 1, "finger lifted when the session ends");
    DestroyWindow(h);
    std::printf(failed ? "touch: %d FAILED\n" : "touch: all passed\n", failed);
    return failed ? 1 : 0;
}

}  // namespace td::win
