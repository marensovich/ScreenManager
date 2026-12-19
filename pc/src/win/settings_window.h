// Small native window opened from the tray: status of the tablet, PC-side settings, actions.
// The HWND exists only while the window is open (ТЗ: no UI resources held in the background).
#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace td::win {

class App;

class SettingsWindow {
public:
    explicit SettingsWindow(App& app) : app_(app) {}
    ~SettingsWindow();
    void show();
    void close();
    void refresh();  // status text
    bool is_dialog_message(MSG* m);

private:
    static LRESULT CALLBACK wndproc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);
    void build();
    void load_values();
    void save();
    HWND add(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id = 0);
    int S(int v) const { return MulDiv(v, dpi_, 96); }

    App& app_;
    HWND hwnd_ = nullptr;
    HFONT font_ = nullptr, mono_ = nullptr;
    int dpi_ = 96;
    HWND status_ = nullptr, autostart_ = nullptr, adb_ = nullptr, gpu_ = nullptr, port_ = nullptr, wait_ = nullptr,
         level_ = nullptr;
    std::vector<std::string> gpu_names_;
};

}  // namespace td::win
