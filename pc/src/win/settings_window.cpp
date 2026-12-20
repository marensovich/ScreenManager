#include "settings_window.h"

#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdio>
#include <ctime>

#pragma warning(push, 0)
#include <backends/imgui_impl_dx11.h>
#include <backends/imgui_impl_win32.h>
#include <imgui.h>
#pragma warning(pop)

#include "app.h"
#include "core/log.h"
#include "util.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace td::win {

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kTimer = 7;
const char* kLevels[] = {"error", "warn", "info", "debug"};
const char* kLevelNames[] = {"Только ошибки", "Предупреждения", "Информация", "Отладка"};

// ---- GPUI / Zed "One Dark" palette
ImU32 rgb(uint32_t hex, float a = 1.0f) {
    return IM_COL32((hex >> 16) & 0xFF, (hex >> 8) & 0xFF, hex & 0xFF, int(a * 255));
}
ImVec4 v4(uint32_t hex, float a = 1.0f) { return ImGui::ColorConvertU32ToFloat4(rgb(hex, a)); }

namespace col {
constexpr uint32_t bg = 0x282C33;          // editor background: main area
constexpr uint32_t panel = 0x2F343E;       // sidebar, cards
constexpr uint32_t elevated = 0x343A45;    // inputs, buttons
constexpr uint32_t hover = 0x3B414D;
constexpr uint32_t active = 0x454A56;
constexpr uint32_t border_var = 0x363C46;
constexpr uint32_t text = 0xDCE0E5;
constexpr uint32_t muted = 0xA9AFBC;
constexpr uint32_t placeholder = 0x878A98;
constexpr uint32_t accent = 0x74ADE8;
constexpr uint32_t success = 0xA1C181;
constexpr uint32_t warning = 0xDEC184;
constexpr uint32_t error = 0xD07277;
}  // namespace col

std::string fmt(const char* f, double a) {
    char b[64];
    snprintf(b, sizeof b, f, a);
    std::string s = b;
    for (auto& c : s)
        if (c == '.') c = ',';
    return s;
}

void apply_theme() {
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    s.WindowPadding = ImVec2(0, 0);
    s.WindowBorderSize = 0;
    s.ChildBorderSize = 1;
    s.FrameBorderSize = 1;
    s.PopupBorderSize = 1;
    s.WindowRounding = 0;
    s.ChildRounding = 8;
    s.FrameRounding = 6;
    s.PopupRounding = 8;
    s.GrabRounding = 6;
    s.ScrollbarRounding = 6;
    s.ScrollbarSize = 10;
    s.FramePadding = ImVec2(10, 6);
    s.ItemSpacing = ImVec2(8, 8);
    s.ItemInnerSpacing = ImVec2(8, 6);
    s.CellPadding = ImVec2(6, 6);
    s.SelectableTextAlign = ImVec2(0, 0.5f);
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = v4(col::text);
    c[ImGuiCol_TextDisabled] = v4(col::placeholder);
    c[ImGuiCol_WindowBg] = v4(col::bg);
    c[ImGuiCol_ChildBg] = v4(col::panel);
    c[ImGuiCol_PopupBg] = v4(col::panel);
    c[ImGuiCol_Border] = v4(col::border_var);
    c[ImGuiCol_BorderShadow] = v4(0, 0);
    c[ImGuiCol_FrameBg] = v4(col::elevated);
    c[ImGuiCol_FrameBgHovered] = v4(col::hover);
    c[ImGuiCol_FrameBgActive] = v4(col::active);
    c[ImGuiCol_Button] = v4(col::elevated);
    c[ImGuiCol_ButtonHovered] = v4(col::hover);
    c[ImGuiCol_ButtonActive] = v4(col::active);
    c[ImGuiCol_Header] = v4(col::active);
    c[ImGuiCol_HeaderHovered] = v4(col::hover);
    c[ImGuiCol_HeaderActive] = v4(col::active);
    c[ImGuiCol_CheckMark] = v4(col::accent);
    c[ImGuiCol_SliderGrab] = v4(col::accent);
    c[ImGuiCol_SliderGrabActive] = v4(col::accent);
    c[ImGuiCol_Separator] = v4(col::border_var);
    c[ImGuiCol_ScrollbarBg] = v4(0, 0);
    c[ImGuiCol_ScrollbarGrab] = v4(col::hover);
    c[ImGuiCol_ScrollbarGrabHovered] = v4(col::active);
    c[ImGuiCol_ScrollbarGrabActive] = v4(col::active);
    c[ImGuiCol_TableBorderLight] = v4(col::border_var);
    c[ImGuiCol_TableBorderStrong] = v4(col::border_var);
    c[ImGuiCol_TableRowBg] = v4(0, 0);
    c[ImGuiCol_TableRowBgAlt] = v4(0xFFFFFF, 0.02f);
    c[ImGuiCol_TextSelectedBg] = v4(col::accent, 0.3f);
    c[ImGuiCol_NavCursor] = v4(col::accent);
    c[ImGuiCol_ModalWindowDimBg] = v4(0x000000, 0.45f);
}

// The logo (assets/logo.svg) drawn with the draw list: no image loading for a 30 px glyph.
void draw_logo(ImDrawList* dl, ImVec2 p, float size) {
    float k = size / 256.0f;
    auto P = [&](float x, float y) { return ImVec2(p.x + x * k, p.y + y * k); };
    dl->AddRectFilled(P(0, 0), P(256, 256), rgb(0x2C313A), 56 * k);
    ImU32 grey = rgb(0x9AA3B2);
    dl->AddRect(P(34, 56), P(182, 156), grey, 14 * k, 10 * k);
    dl->AddRectFilled(P(92, 161), P(124, 181), grey);
    dl->AddRectFilled(P(70, 178), P(146, 188), grey, 5 * k);
    dl->AddRectFilled(P(122, 96), P(226, 224), rgb(0x1A1D22), 18 * k);
    dl->AddRectFilled(P(130, 104), P(218, 216), rgb(0x5A8FF0), 12 * k);
    dl->AddRectFilled(P(142, 118), P(206, 158), rgb(0xFFFFFF, 0.85f), 5 * k);
    dl->AddRectFilled(P(142, 166), P(182, 174), rgb(0xFFFFFF, 0.55f), 4 * k);
}

ImFont* g_semibold = nullptr;
constexpr float kBase = 15.0f;  // UI font size, px at 96 DPI

void heading(const char* t, float scale = 1.0f) {
    ImGui::PushFont(g_semibold, kBase * scale);
    ImGui::TextUnformatted(t);
    ImGui::PopFont();
}

// Toggle switch: label on the right, whole row clickable.
bool toggle(const char* id, const char* label, bool* v) {
    ImGuiStyle& st = ImGui::GetStyle();
    float h = ImGui::GetFontSize() + st.FramePadding.y;
    float w = h * 1.8f;
    ImVec2 p = ImGui::GetCursorScreenPos();
    float gap = st.ItemInnerSpacing.x * 1.5f;
    float label_w = ImGui::CalcTextSize(label).x;
    ImGui::InvisibleButton(id, ImVec2(w + gap + label_w, h));
    bool changed = false;
    if (ImGui::IsItemClicked()) {
        *v = !*v;
        changed = true;
    }
    bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), *v ? rgb(col::accent) : rgb(hov ? col::active : col::hover), h / 2);
    float r = h / 2 - 3;
    float cx = *v ? p.x + w - h / 2 : p.x + h / 2;
    dl->AddCircleFilled(ImVec2(cx, p.y + h / 2), r, *v ? rgb(0x1B1E23) : rgb(col::muted));
    dl->AddText(ImVec2(p.x + w + gap, p.y + (h - ImGui::GetFontSize()) / 2), rgb(col::text), label);
    return changed;
}

bool primary_button(const char* label, ImVec2 size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, v4(col::accent));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, v4(0x8DBDF0));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, v4(0x5E9AD8));
    ImGui::PushStyleColor(ImGuiCol_Text, v4(0x1B1E23));
    ImGui::PushStyleColor(ImGuiCol_Border, v4(col::accent));
    bool r = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    return r;
}

bool danger_button(const char* label, ImVec2 size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Text, v4(col::error));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, v4(col::error, 0.18f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, v4(col::error, 0.28f));
    bool r = ImGui::Button(label, size);
    ImGui::PopStyleColor(3);
    return r;
}

void muted_text(const char* t) {
    ImGui::PushStyleColor(ImGuiCol_Text, v4(col::muted));
    ImGui::TextWrapped("%s", t);
    ImGui::PopStyleColor();
}

// A flat card: panel colour, 1 px border, padding; height follows the content.
bool card_begin(const char* id, float scale) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * scale, 14 * scale));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, v4(col::panel));
    ImGui::PushStyleColor(ImGuiCol_Border, v4(col::border_var));
    return ImGui::BeginChild(id, ImVec2(0, 0),
                             ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                                 ImGuiChildFlags_AlwaysUseWindowPadding);
}
void card_end() {
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
}

void metric(const char* id, float scale, const char* label, const std::string& value, const char* unit) {
    if (card_begin(id, scale)) {
        ImGui::PushStyleColor(ImGuiCol_Text, v4(col::muted));
        ImGui::TextUnformatted(label);
        ImGui::PopStyleColor();
        ImGui::PushFont(g_semibold, kBase * 1.7f);
        ImGui::TextUnformatted(value.c_str());
        ImGui::PopFont();
        ImGui::SameLine();
        ImVec2 p = ImGui::GetCursorPos();
        ImGui::SetCursorPosY(p.y + ImGui::GetFontSize() * 0.55f);
        ImGui::PushStyleColor(ImGuiCol_Text, v4(col::muted));
        ImGui::TextUnformatted(unit);
        ImGui::PopStyleColor();
    }
    card_end();
}

void status_row(ImU32 dot, const char* text) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = ImGui::GetFontSize();
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + h * 0.3f, p.y + h * 0.55f), h * 0.28f, dot);
    ImGui::SetCursorScreenPos(ImVec2(p.x + h, p.y));
    ImGui::TextWrapped("%s", text);
}

void notice(uint32_t color, const std::string& text, float scale) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    float pad = 12 * scale;
    ImVec2 ts = ImGui::CalcTextSize(text.c_str(), nullptr, false, w - 2 * pad);
    float h = ts.y + pad * 1.4f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), rgb(color, 0.10f), 6 * scale);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), rgb(color, 0.40f), 6 * scale);
    dl->AddText(nullptr, 0, ImVec2(p.x + pad, p.y + pad * 0.7f), rgb(col::text), text.c_str(), nullptr, w - 2 * pad);
    ImGui::Dummy(ImVec2(w, h));
}

}  // namespace

struct SettingsWindow::Gfx {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGISwapChain1> swap;
    ComPtr<ID3D11RenderTargetView> rtv;
    ImGuiContext* imgui = nullptr;
    bool backends = false;
};

SettingsWindow::SettingsWindow(App& app) : app_(app) {}

SettingsWindow::~SettingsWindow() { close(); }

void SettingsWindow::show() {
    if (hwnd_) {
        if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
        SetForegroundWindow(hwnd_);
        return;
    }
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{sizeof wc};
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &SettingsWindow::wndproc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = CreateSolidBrush(RGB(0x28, 0x2C, 0x33));
        wc.lpszClassName = L"ScreenManagerWindow";
        wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
        wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        RegisterClassExW(&wc);
        registered = true;
    }
    float scale = float(GetDpiForSystem()) / 96.0f;
    int w = int(920 * scale), h = int(640 * scale);
    CreateWindowExW(0, L"ScreenManagerWindow", L"ScreenManager", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, w,
                    h, nullptr, nullptr, inst, this);
    if (!hwnd_) return;
    // dark title bar matching the sidebar (Windows 11; ignored elsewhere)
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark);
    COLORREF caption = RGB(0x2F, 0x34, 0x3E), border = RGB(0x36, 0x3C, 0x46), text = RGB(0xDC, 0xE0, 0xE5);
    DwmSetWindowAttribute(hwnd_, 35 /*DWMWA_CAPTION_COLOR*/, &caption, sizeof caption);
    DwmSetWindowAttribute(hwnd_, 34 /*DWMWA_BORDER_COLOR*/, &border, sizeof border);
    DwmSetWindowAttribute(hwnd_, 36 /*DWMWA_TEXT_COLOR*/, &text, sizeof text);
    if (!init_gfx()) {
        TD_LOGE("UI: D3D11 init failed");
        DestroyWindow(hwnd_);
        return;
    }
    load_values();
    // TD_UI_PAGE=0..3 opens on that page (screenshots for the docs)
    if (const char* pg = getenv("TD_UI_PAGE"); pg && *pg >= '0' && *pg <= '3') page_ = Page(*pg - '0');
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    SetForegroundWindow(hwnd_);
    render();
    schedule();
}

void SettingsWindow::close() {
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
}

void SettingsWindow::refresh() {
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

// Redraw cadence: smooth while the user works with the window, once a second for the live numbers otherwise.
void SettingsWindow::schedule() {
    if (!hwnd_) return;
    bool active = GetForegroundWindow() == hwnd_;
    SetTimer(hwnd_, kTimer, active ? 33 : 1000, nullptr);
}

bool SettingsWindow::init_gfx() {
    gfx_ = std::make_unique<Gfx>();
    D3D_FEATURE_LEVEL fl[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, fl, 2,
                                   D3D11_SDK_VERSION, &gfx_->dev, nullptr, &gfx_->ctx);
    if (FAILED(hr))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, fl, 2,
                               D3D11_SDK_VERSION, &gfx_->dev, nullptr, &gfx_->ctx);
    if (FAILED(hr)) return false;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    gfx_->dev.As(&dxgi);
    if (!dxgi || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (FAILED(factory->CreateSwapChainForHwnd(gfx_->dev.Get(), hwnd_, &sd, nullptr, nullptr, &gfx_->swap)))
        return false;
    factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);

    IMGUI_CHECKVERSION();
    gfx_->imgui = ImGui::CreateContext();
    ImGui::SetCurrentContext(gfx_->imgui);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    wchar_t windir[MAX_PATH];
    GetWindowsDirectoryW(windir, MAX_PATH);
    std::string fonts = narrow(windir) + "\\Fonts\\";
    // Segoe UI: present on every Windows, has Cyrillic (ImGui 1.92+ rasterizes glyphs on demand)
    ImFont* regular = io.Fonts->AddFontFromFileTTF((fonts + "segoeui.ttf").c_str(), kBase);
    g_semibold = io.Fonts->AddFontFromFileTTF((fonts + "seguisb.ttf").c_str(), kBase);
    if (!regular) regular = io.Fonts->AddFontDefault();
    if (!g_semibold) g_semibold = regular;
    io.FontDefault = regular;
    ImGui_ImplWin32_Init(hwnd_);
    ImGui_ImplDX11_Init(gfx_->dev.Get(), gfx_->ctx.Get());
    gfx_->backends = true;
    apply_dpi(float(GetDpiForWindow(hwnd_)) / 96.0f);
    return true;
}

void SettingsWindow::free_gfx() {
    if (!gfx_) return;
    if (gfx_->imgui) {
        ImGui::SetCurrentContext(gfx_->imgui);
        if (gfx_->backends) {
            ImGui_ImplDX11_Shutdown();
            ImGui_ImplWin32_Shutdown();
        }
        ImGui::DestroyContext(gfx_->imgui);
        ImGui::SetCurrentContext(nullptr);
        g_semibold = nullptr;
    }
    gfx_.reset();
}

void SettingsWindow::apply_dpi(float scale) {
    dpi_scale_ = scale;
    apply_theme();
    ImGuiStyle& s = ImGui::GetStyle();
    s.ScaleAllSizes(scale);
    s.FontScaleDpi = scale;
}

void SettingsWindow::render() {
    if (!gfx_ || !gfx_->swap || occluded_) return;
    ImGui::SetCurrentContext(gfx_->imgui);
    RECT rc;
    GetClientRect(hwnd_, &rc);
    UINT w = UINT(rc.right - rc.left), h = UINT(rc.bottom - rc.top);
    if (w == 0 || h == 0) return;
    DXGI_SWAP_CHAIN_DESC1 sd{};
    gfx_->swap->GetDesc1(&sd);
    if (sd.Width != w || sd.Height != h || !gfx_->rtv) {
        gfx_->rtv.Reset();
        gfx_->swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
        ComPtr<ID3D11Texture2D> back;
        gfx_->swap->GetBuffer(0, IID_PPV_ARGS(&back));
        if (back) gfx_->dev->CreateRenderTargetView(back.Get(), nullptr, &gfx_->rtv);
    }
    if (!gfx_->rtv) return;
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    frame();
    ImGui::Render();
    const float clear[4] = {0x28 / 255.f, 0x2C / 255.f, 0x33 / 255.f, 1};
    ID3D11RenderTargetView* rtv = gfx_->rtv.Get();
    gfx_->ctx->OMSetRenderTargets(1, &rtv, nullptr);
    gfx_->ctx->ClearRenderTargetView(rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    HRESULT hr = gfx_->swap->Present(1, 0);
    occluded_ = hr == DXGI_STATUS_OCCLUDED;
}

void SettingsWindow::frame() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    float side = 214 * dpi_scale_;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, v4(col::panel));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12 * dpi_scale_, 16 * dpi_scale_));
    ImGui::BeginChild("##side", ImVec2(side, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
    sidebar();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    // 1 px divider like Zed's panel edge
    ImVec2 p = ImGui::GetWindowPos();
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x + side, p.y), ImVec2(p.x + side, p.y + vp->Size.y),
                                        rgb(col::border_var), 1);
    ImGui::SameLine(0, 0);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, v4(col::bg));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28 * dpi_scale_, 22 * dpi_scale_));
    ImGui::BeginChild("##main", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
    switch (page_) {
        case Page::Overview: page_overview(); break;
        case Page::Tablet: page_tablet(); break;
        case Page::Settings: page_settings(); break;
        case Page::Diagnostics: page_diagnostics(); break;
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::End();
}

void SettingsWindow::sidebar() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float logo = 30 * dpi_scale_;
    ImVec2 p = ImGui::GetCursorScreenPos();
    draw_logo(dl, ImVec2(p.x + 4 * dpi_scale_, p.y), logo);
    ImGui::SetCursorScreenPos(ImVec2(p.x + logo + 14 * dpi_scale_, p.y + (logo - ImGui::GetFontSize() * 1.15f) / 2));
    heading("ScreenManager", 1.15f);
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + logo + 22 * dpi_scale_));

    struct Item {
        Page page;
        const char* label;
    } items[] = {{Page::Overview, "Обзор"},
                 {Page::Tablet, "Планшет"},
                 {Page::Settings, "Настройки"},
                 {Page::Diagnostics, "Диагностика"}};
    float w = ImGui::GetContentRegionAvail().x;
    float h = ImGui::GetFontSize() + 14 * dpi_scale_;
    for (auto& it : items) {
        ImVec2 q = ImGui::GetCursorScreenPos();
        ImGui::PushID(it.label);
        if (ImGui::InvisibleButton("##nav", ImVec2(w, h))) page_ = it.page;
        bool sel = page_ == it.page, hov = ImGui::IsItemHovered();
        ImGui::PopID();
        if (sel || hov)
            dl->AddRectFilled(q, ImVec2(q.x + w, q.y + h), rgb(sel ? col::active : col::hover, sel ? 1.0f : 0.7f),
                              6 * dpi_scale_);
        dl->AddText(ImVec2(q.x + 12 * dpi_scale_, q.y + (h - ImGui::GetFontSize()) / 2),
                    rgb(sel ? col::text : col::muted), it.label);
        ImGui::Dummy(ImVec2(0, 1 * dpi_scale_));
    }

    // connection state at the bottom, like Zed's status bar
    auto st = app_.status();
    ImU32 dot = st == TrayStatus::Connected ? rgb(col::success)
                : st == TrayStatus::Error   ? rgb(col::error)
                                            : rgb(col::placeholder);
    const char* s = st == TrayStatus::Connected ? "Планшет подключён"
                    : st == TrayStatus::Error   ? "Ошибка"
                                                : "Нет планшета";
    float left = ImGui::GetWindowPos().x + 14 * dpi_scale_;
    float bottom = ImGui::GetWindowPos().y + ImGui::GetWindowHeight() - 16 * dpi_scale_;
    float line = ImGui::GetFontSize() + 6 * dpi_scale_;
    ImGui::SetCursorScreenPos(ImVec2(left, bottom - line * 2));
    ImGui::PushStyleColor(ImGuiCol_Text, v4(col::muted));
    status_row(dot, s);
    ImGui::PopStyleColor();
    ImGui::SetCursorScreenPos(ImVec2(left, bottom - line));
    ImGui::TextDisabled("Версия %s", TD_VERSION);
}

void SettingsWindow::page_overview() {
    heading("Обзор", 1.5f);
    muted_text("Планшет по USB работает как второй монитор этого ПК.");
    ImGui::Dummy(ImVec2(0, 6 * dpi_scale_));

    auto s = app_.snapshot();
    auto st = app_.status();
    if (card_begin("##status", dpi_scale_)) {
        ImU32 dot = st == TrayStatus::Connected ? rgb(col::success)
                    : st == TrayStatus::Error   ? rgb(col::error)
                                                : rgb(col::placeholder);
        ImGui::PushFont(g_semibold, kBase * 1.15f);
        status_row(dot, app_.status_text().c_str());
        ImGui::PopFont();
        ImGui::PushStyleColor(ImGuiCol_Text, v4(col::muted));
        if (s.active) {
            std::string line = "Серийный номер " + s.serial;
            ImGui::TextUnformatted(line.c_str());
            if (!s.decoder.empty()) ImGui::Text("Декодер: %s", s.decoder.c_str());
        } else {
            ImGui::TextWrapped("Подключите планшет кабелем USB и включите на нём отладку по USB. Приложение на "
                               "планшет установится само, монитор появится автоматически.");
        }
        ImGui::PopStyleColor();
    }
    card_end();

    if (s.active) {
        ImGui::Dummy(ImVec2(0, 2 * dpi_scale_));
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(4 * dpi_scale_, 4 * dpi_scale_));
        if (ImGui::BeginTable("##metrics", 3, ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextColumn();
            metric("##m1", dpi_scale_, "Кадров на ПК", fmt("%.0f", s.pc.fps), "FPS");
            ImGui::TableNextColumn();
            metric("##m2", dpi_scale_, "Кодирование", fmt("%.1f", s.pc.encode_avg_ms), "мс");
            ImGui::TableNextColumn();
            metric("##m3", dpi_scale_, "Поток", fmt("%.1f", s.pc.kbps / 1000), "Мбит/с");
            ImGui::TableNextColumn();
            metric("##m4", dpi_scale_, "Кадров на планшете", fmt("%.0f", s.tablet.fps_centi / 100.0), "FPS");
            ImGui::TableNextColumn();
            metric("##m5", dpi_scale_, "Декодирование, p95", fmt("%.1f", s.tablet.decode_p95_us / 1000.0), "мс");
            ImGui::TableNextColumn();
            metric("##m6", dpi_scale_, "Задержка сети (RTT)", fmt("%.1f", s.rtt_ms), "мс");
            ImGui::EndTable();
        }
        ImGui::PopStyleVar();
    }
    if (!s.warnings.empty()) {
        ImGui::Dummy(ImVec2(0, 2 * dpi_scale_));
        for (auto& w : s.warnings) notice(col::warning, w, dpi_scale_);
    }
    ImGui::Dummy(ImVec2(0, 6 * dpi_scale_));
    ImGui::BeginDisabled(!s.active);
    if (ImGui::Button("Перезапустить стрим")) app_.restart_stream();
    ImGui::SameLine();
    if (ImGui::Button("Пересоздать монитор")) app_.recreate_monitor();
    ImGui::EndDisabled();
}

void SettingsWindow::page_tablet() {
    heading("Планшет", 1.5f);
    muted_text("Приложение ScreenManager ставится и обновляется на планшете само, через ADB, как только планшет "
               "подключён по USB с включённой отладкой.");
    ImGui::Dummy(ImVec2(0, 6 * dpi_scale_));

    auto* dm = app_.devices();
    auto list = dm ? dm->device_info() : std::vector<DeviceManager::DeviceInfo>{};
    if (card_begin("##devices", dpi_scale_)) {
        heading("Устройства");
        if (list.empty()) {
            muted_text("ADB не видит ни одного устройства. Проверьте кабель и что на планшете включена отладка по "
                       "USB (Настройки → Для разработчиков).");
        }
        const char* reinstall = "Переустановить приложение";
        float bw = ImGui::CalcTextSize(reinstall).x + ImGui::GetStyle().FramePadding.x * 2;
        for (auto& d : list) {
            ImGui::Separator();
            ImGui::PushID(d.serial.c_str());
            bool ready = d.state == "device";
            bool failed = d.app.rfind("Ошибка", 0) == 0;
            ImU32 dot = !ready ? rgb(col::warning) : failed ? rgb(col::error) : rgb(col::success);
            float right = ImGui::GetContentRegionAvail().x;
            float x0 = ImGui::GetCursorPosX();
            ImGui::BeginGroup();
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + right - bw - 16 * dpi_scale_);
            ImGui::PushFont(g_semibold, 0);
            status_row(dot, d.serial.c_str());
            ImGui::PopFont();
            std::string info;
            if (d.state == "unauthorized") info = "Разрешите отладку по USB в окне на экране планшета";
            else if (d.state == "offline") info = "ADB: offline. Переподключите кабель";
            else if (!ready) info = "ADB: " + d.state;
            else info = d.app.empty() ? "Готов" : d.app;
            ImGui::PushStyleColor(ImGuiCol_Text, v4(failed ? col::error : col::muted));
            ImGui::TextWrapped("%s", info.c_str());
            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
            ImGui::EndGroup();
            if (ready) {
                ImGui::SameLine(x0 + right - bw);
                if (ImGui::Button(reinstall)) dm->reinstall(d.serial);
            }
            ImGui::PopID();
        }
    }
    card_end();

    auto s = app_.snapshot();
    ImGui::Dummy(ImVec2(0, 4 * dpi_scale_));
    if (card_begin("##test", dpi_scale_)) {
        heading("Проверка кабеля и декодера");
        if (!s.test.valid) {
            muted_text("Проверка запускается сама при первом подключении планшета.");
        } else {
            auto& l = s.test.link;
            char when[32] = "";
            time_t ts = time_t(s.test.timestamp);
            tm lt;
            if (localtime_s(&lt, &ts) == 0) strftime(when, sizeof when, "%d.%m.%Y %H:%M", &lt);
            ImGui::PushStyleColor(ImGuiCol_Text, v4(col::muted));
            ImGui::Text("Последняя проверка: %s", when);
            ImGui::PopStyleColor();
            if (ImGui::BeginTable("##t", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
                auto row = [](const std::string& k, const std::string& v) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::PushStyleColor(ImGuiCol_Text, v4(col::muted));
                    ImGui::TextUnformatted(k.c_str());
                    ImGui::PopStyleColor();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(v.c_str());
                };
                row("USB", to_string(l.usb));
                row("Скорость кабеля", fmt("%.0f", l.throughput_mbps) + " Мбит/с");
                row("RTT", "p50 " + fmt("%.2f", l.rtt_p50_ms) + " / p99 " + fmt("%.2f", l.rtt_p99_ms) + " мс");
                for (auto& d : l.decode)
                    if (auto* p = find_profile(d.profile_id))
                        row("Декодер " + p->name(), fmt("%.1f", d.avg_ms) + " / p95 " + fmt("%.1f", d.p95_ms) + " мс");
                if (auto* p = find_profile(s.test.recommended)) row("Рекомендуется", p->name());
                ImGui::EndTable();
            }
        }
        ImGui::Dummy(ImVec2(0, 2 * dpi_scale_));
        ImGui::BeginDisabled(!s.active);
        if (ImGui::Button("Повторить проверку")) app_.retest();
        ImGui::EndDisabled();
    }
    card_end();
}

void SettingsWindow::page_settings() {
    heading("Настройки", 1.5f);
    muted_text("Настройки ПК. Разрешение, частота и качество картинки меняются в приложении на планшете.");
    ImGui::Dummy(ImVec2(0, 6 * dpi_scale_));
    float field = 340 * dpi_scale_;

    if (card_begin("##general", dpi_scale_)) {
        heading("Запуск");
        toggle("##autostart", "Запускать вместе с Windows", &form_.autostart);
        muted_text("Служба стартует вместе с системой и сама подхватывает планшет. Без автозапуска откройте "
                   "ScreenManager из меню «Пуск», когда понадобится.");
    }
    card_end();
    ImGui::Dummy(ImVec2(0, 2 * dpi_scale_));

    if (card_begin("##stream", dpi_scale_)) {
        heading("Подключение");
        ImGui::TextUnformatted("Видеокарта для кодирования");
        ImGui::SetNextItemWidth(field);
        std::vector<const char*> names{"Авто (первая NVIDIA)"};
        for (auto& g : gpu_names_) names.push_back(g.c_str());
        ImGui::Combo("##gpu", &gpu_sel_, names.data(), int(names.size()));

        if (ImGui::BeginTable("##pw", 2, ImGuiTableFlags_SizingFixedFit, ImVec2(field, 0))) {
            ImGui::TableSetupColumn("a", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("b", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted("Порт стрима");
            ImGui::TableNextColumn();
            ImGui::TextUnformatted("Ожидание, мс");
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputInt("##port", &port_, 0, 0);
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputInt("##wait", &wait_, 0, 0);
            ImGui::EndTable();
        }
        muted_text("Ожидание: сколько держать виртуальный монитор после отключения планшета, чтобы окна не переезжали.");

        ImGui::TextUnformatted("Путь к adb.exe");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##adb", "пусто — найти автоматически", adb_buf_, sizeof adb_buf_);

        ImGui::TextUnformatted("Подробность логов");
        ImGui::SetNextItemWidth(field);
        ImGui::Combo("##level", &level_sel_, kLevelNames, 4);
    }
    card_end();
    ImGui::Dummy(ImVec2(0, 6 * dpi_scale_));
    if (primary_button("Сохранить")) save();
    ImGui::SameLine();
    if (ImGui::Button("Отменить")) load_values();
    if (!save_msg_.empty() && GetTickCount64() - save_msg_at_ < 4000) {
        ImGui::SameLine(0, 16 * dpi_scale_);
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, v4(save_ok_ ? col::success : col::error));
        ImGui::TextUnformatted(save_msg_.c_str());
        ImGui::PopStyleColor();
    }
}

void SettingsWindow::page_diagnostics() {
    heading("Диагностика", 1.5f);
    muted_text("Инструменты на случай, если что-то работает не так.");
    ImGui::Dummy(ImVec2(0, 6 * dpi_scale_));
    bool live = app_.snapshot().active;
    float bw = 200 * dpi_scale_;
    auto tool = [&](const char* id, const char* button, const char* text, bool enabled, auto&& action) {
        if (card_begin(id, dpi_scale_)) {
            ImGui::BeginDisabled(!enabled);
            if (ImGui::Button(button, ImVec2(bw, 0))) action();
            ImGui::EndDisabled();
            ImGui::SameLine(0, 16 * dpi_scale_);
            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, v4(col::muted));
            ImGui::TextWrapped("%s", text);
            ImGui::PopStyleColor();
        }
        card_end();
        ImGui::Dummy(ImVec2(0, 1 * dpi_scale_));
    };
    tool("##lat", "Тест задержки", "Таймер на весь экран: сфотографируйте оба экрана и сравните время.", live,
         [&] { app_.latency_test(); });
    tool("##rec", "Записать 10 с", "Следующие 10 секунд потока (.h264) и тайминги кадров (.csv) в папку логов.", live,
         [&] { app_.record_stream(); });
    tool("##rep", "Отчёт для отладки", "Zip с логами ПК и планшета, настройками и сведениями о системе.", true,
         [&] { app_.debug_report(); });
    tool("##logs", "Папка логов", "Открыть папку с логами службы.", true, [&] { app_.open_logs(); });
    tool("##adb", "Перезапустить adb", "Если планшет подключён, но не определяется.", true,
         [&] { app_.restart_adb(); });

    ImGui::Dummy(ImVec2(0, 6 * dpi_scale_));
    if (danger_button("Сбросить все настройки…")) ImGui::OpenPopup("##reset");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20 * dpi_scale_, 18 * dpi_scale_));
    if (ImGui::BeginPopupModal("##reset", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        heading("Сбросить все настройки?", 1.15f);
        ImGui::PushStyleColor(ImGuiCol_Text, v4(col::muted));
        ImGui::TextUnformatted("Настройки ПК и всех планшетов, включая результаты проверок.");
        ImGui::PopStyleColor();
        ImGui::Dummy(ImVec2(0, 6 * dpi_scale_));
        ImGui::PushStyleColor(ImGuiCol_Button, v4(col::error));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, v4(0xDA8A8E));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, v4(0xC0646A));
        ImGui::PushStyleColor(ImGuiCol_Text, v4(0x1B1E23));
        if (ImGui::Button("Сбросить")) {
            app_.reset_all();
            load_values();
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(4);
        ImGui::SameLine();
        if (ImGui::Button("Отмена")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
}

void SettingsWindow::load_values() {
    form_ = app_.config_copy();
    snprintf(adb_buf_, sizeof adb_buf_, "%s", form_.adb_path.c_str());
    port_ = form_.port;
    wait_ = int(form_.reconnect_wait_ms);
    gpu_names_ = app_.gpus();
    gpu_sel_ = 0;
    for (size_t i = 0; i < gpu_names_.size(); ++i)
        if (!form_.gpu.empty() && gpu_names_[i] == form_.gpu) gpu_sel_ = int(i) + 1;
    level_sel_ = 1;
    for (int i = 0; i < 4; ++i)
        if (form_.log_level == kLevels[i]) level_sel_ = i;
}

void SettingsWindow::save() {
    save_msg_at_ = GetTickCount64();
    if (port_ < 1024 || port_ > 65535 || wait_ < 0 || wait_ > 60000) {
        save_msg_ = "Порт: 1024–65535, ожидание: 0–60000 мс";
        save_ok_ = false;
        return;
    }
    auto c = app_.config_copy();
    c.autostart = form_.autostart;
    c.adb_path = adb_buf_;
    c.port = uint16_t(port_);
    c.reconnect_wait_ms = uint32_t(wait_);
    c.gpu = gpu_sel_ > 0 && size_t(gpu_sel_) <= gpu_names_.size() ? gpu_names_[size_t(gpu_sel_) - 1] : std::string();
    c.log_level = kLevels[level_sel_ >= 0 && level_sel_ < 4 ? level_sel_ : 1];
    app_.save_pc_settings(c);
    save_msg_ = "Сохранено";
    save_ok_ = true;
}

LRESULT CALLBACK SettingsWindow::wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        static_cast<SettingsWindow*>(cs->lpCreateParams)->hwnd_ = h;
    }
    auto* self = reinterpret_cast<SettingsWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (self) return self->handle(msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT SettingsWindow::handle(UINT msg, WPARAM wp, LPARAM lp) {
    if (gfx_ && gfx_->imgui && gfx_->backends) {
        ImGui::SetCurrentContext(gfx_->imgui);
        if (ImGui_ImplWin32_WndProcHandler(hwnd_, msg, wp, lp)) return 1;
        // Input is answered at once, not on the next timer tick (1 s while the window is in the background).
        // ImGui spreads a press and release that arrive together over two frames, hence the second one.
        bool input = (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_MOUSELEAVE ||
                     (msg >= WM_KEYFIRST && msg <= WM_KEYLAST);
        if (input) {
            occluded_ = false;
            render();
            if (msg != WM_MOUSEMOVE) render();
        }
    }
    switch (msg) {
        case WM_TIMER:
            if (wp == kTimer) {
                occluded_ = false;
                render();
            }
            return 0;
        case WM_ACTIVATE:
            schedule();
            break;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd_, &ps);
            EndPaint(hwnd_, &ps);
            occluded_ = false;
            render();
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                occluded_ = false;
                render();
            }
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
            mm->ptMinTrackSize = {LONG(760 * dpi_scale_), LONG(520 * dpi_scale_)};
            return 0;
        }
        case WM_DPICHANGED: {
            if (gfx_ && gfx_->imgui) {
                ImGui::SetCurrentContext(gfx_->imgui);
                apply_dpi(float(HIWORD(wp)) / 96.0f);
            }
            auto* r = reinterpret_cast<RECT*>(lp);
            SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd_, kTimer);
            free_gfx();
            SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);  // later messages (WM_NCDESTROY) go to DefWindowProc
            hwnd_ = nullptr;
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

}  // namespace td::win
