// Main window opened from the tray: status, tablet, PC settings, diagnostics. Drawn with Dear ImGui on D3D11
// in the style of GPUI / Zed (dark One theme, sidebar navigation, flat cards).
// Everything (HWND, D3D11 device, ImGui context, fonts) exists only while the window is open:
// ТЗ — no UI resources held in the background.
#pragma once

#include <windows.h>

#include <memory>
#include <string>
#include <vector>

#include "core/config.h"

namespace td::win {

class App;

class SettingsWindow {
public:
    explicit SettingsWindow(App& app);
    ~SettingsWindow();
    void show();
    void close();
    void refresh();  // new data: redraw soon
    bool is_dialog_message(MSG*) { return false; }

private:
    struct Gfx;
    enum class Page { Overview, Tablet, Settings, Diagnostics };

    static LRESULT CALLBACK wndproc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);
    bool init_gfx();
    void free_gfx();
    void apply_dpi(float scale);
    void render();
    void frame();
    void sidebar();
    void page_overview();
    void page_tablet();
    void page_settings();
    void page_diagnostics();
    void load_values();
    void save();
    void schedule();

    App& app_;
    HWND hwnd_ = nullptr;
    std::unique_ptr<Gfx> gfx_;
    Page page_ = Page::Overview;
    float dpi_scale_ = 1.0f;
    bool occluded_ = false;

    // settings form
    AppConfig form_;
    char adb_buf_[512] = {};
    int gpu_sel_ = 0, level_sel_ = 1, port_ = 0, wait_ = 0;
    std::vector<std::string> gpu_names_;
    std::string save_msg_;
    bool save_ok_ = true;
    ULONGLONG save_msg_at_ = 0;
};

}  // namespace td::win
