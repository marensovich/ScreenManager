// Test mode for latency measurement (ТЗ): a fullscreen millisecond timer on the primary monitor and on the tablet's
// monitor. Film both screens with a 240 FPS camera; the difference of the two numbers is the glass-to-glass latency.
// Redrawn once per DWM vsync (DwmFlush) so each displayed number is the time of that refresh.
#pragma once

#include <windows.h>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace td::win {

class LatencyTestWindow {
public:
    ~LatencyTestWindow() { close(); }
    // tablet_gdi: GDI name of the tablet's monitor ("" = only primary).
    void toggle(const std::wstring& tablet_gdi);
    void close();
    bool open() const { return !windows_.empty(); }

private:
    static LRESULT CALLBACK wndproc(HWND, UINT, WPARAM, LPARAM);
    void open_on(const RECT& r);

    std::vector<HWND> windows_;
    std::thread ticker_;
    std::atomic<bool> stop_{false};
};

}  // namespace td::win
