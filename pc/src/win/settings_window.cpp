#include "settings_window.h"

#include <commctrl.h>

#include <cstdio>
#include <ctime>

#include "app.h"
#include "core/log.h"
#include "util.h"

namespace td::win {

namespace {
enum : int {
    IDC_SAVE = 200,
    IDC_RESTART_STREAM,
    IDC_RECREATE,
    IDC_RESTART_ADB,
    IDC_RETEST,
    IDC_RESET,
    IDC_LOGS,
    IDC_LATENCY,
    IDC_REPORT,
    IDC_RECORD,
};
constexpr UINT kRefreshTimer = 7;
const char* kLevels[] = {"error", "warn", "info", "debug"};

std::string fmt(const char* f, double a) {
    char b[64];
    snprintf(b, sizeof b, f, a);
    std::string s = b;
    for (auto& c : s)
        if (c == '.') c = ',';
    return s;
}
}  // namespace

SettingsWindow::~SettingsWindow() {
    close();
    if (font_) DeleteObject(font_);
    if (mono_) DeleteObject(mono_);
}

void SettingsWindow::show() {
    if (hwnd_) {
        ShowWindow(hwnd_, SW_SHOWNORMAL);
        SetForegroundWindow(hwnd_);
        return;
    }
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        INITCOMMONCONTROLSEX icc{sizeof icc, ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&icc);
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = &SettingsWindow::wndproc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        wc.lpszClassName = L"TabDisplaySettings";
        wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
        RegisterClassExW(&wc);
        registered = true;
    }
    dpi_ = int(GetDpiForSystem());
    RECT rc{0, 0, S(640), S(560)};
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    CreateWindowExW(0, L"TabDisplaySettings", L"TabDisplay — планшет как монитор", style, CW_USEDEFAULT,
                    CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, inst, this);
    if (!hwnd_) return;
    build();
    load_values();
    refresh();
    SetTimer(hwnd_, kRefreshTimer, 1000, nullptr);
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    SetForegroundWindow(hwnd_);
}

void SettingsWindow::close() {
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
}

bool SettingsWindow::is_dialog_message(MSG* m) { return hwnd_ && IsDialogMessageW(hwnd_, m); }

HWND SettingsWindow::add(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), hwnd_,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    return c;
}

void SettingsWindow::build() {
    NONCLIENTMETRICSW ncm{sizeof ncm};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, UINT(dpi_));
    if (!font_) font_ = CreateFontIndirectW(&ncm.lfMessageFont);
    if (!mono_) {
        LOGFONTW lf = ncm.lfMessageFont;
        wcscpy_s(lf.lfFaceName, L"Consolas");
        mono_ = CreateFontIndirectW(&lf);
    }
    add(L"BUTTON", L"Планшет", BS_GROUPBOX, 10, 6, 620, 238);
    status_ = add(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 20, 24, 600, 210);
    SendMessageW(status_, WM_SETFONT, reinterpret_cast<WPARAM>(mono_), TRUE);

    add(L"BUTTON", L"Настройки ПК", BS_GROUPBOX, 10, 250, 620, 200);
    autostart_ = add(L"BUTTON", L"Запускать вместе с Windows (служба)", BS_AUTOCHECKBOX | WS_TABSTOP, 20, 270, 300, 20);
    add(L"STATIC", L"Путь к adb (пусто — найти автоматически):", 0, 20, 298, 300, 18);
    adb_ = add(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 20, 316, 600, 22);
    add(L"STATIC", L"GPU:", 0, 20, 348, 40, 18);
    gpu_ = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 60, 345, 560, 200);
    add(L"STATIC", L"Порт стрима:", 0, 20, 380, 90, 18);
    port_ = add(L"EDIT", L"", WS_BORDER | ES_NUMBER | WS_TABSTOP, 110, 377, 70, 22);
    add(L"STATIC", L"Ожидание переподключения, мс:", 0, 200, 380, 200, 18);
    wait_ = add(L"EDIT", L"", WS_BORDER | ES_NUMBER | WS_TABSTOP, 400, 377, 70, 22);
    add(L"STATIC", L"Уровень логов:", 0, 20, 414, 100, 18);
    level_ = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 120, 411, 120, 200);
    for (auto* l : kLevels) SendMessageW(level_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(widen(l).c_str()));
    add(L"BUTTON", L"Сохранить", BS_DEFPUSHBUTTON | WS_TABSTOP, 520, 410, 100, 26, IDC_SAVE);

    add(L"BUTTON", L"Действия", BS_GROUPBOX, 10, 456, 620, 96);
    int x = 20, y = 476;
    struct B {
        const wchar_t* t;
        int id;
    } bs[] = {{L"Перезапустить стрим", IDC_RESTART_STREAM}, {L"Пересоздать монитор", IDC_RECREATE},
              {L"Перезапустить adb", IDC_RESTART_ADB},      {L"Повторить тест", IDC_RETEST},
              {L"Тест задержки", IDC_LATENCY},              {L"Записать 10 с", IDC_RECORD},
              {L"Отчёт для отладки", IDC_REPORT},           {L"Папка логов", IDC_LOGS},
              {L"Сбросить всё", IDC_RESET}};
    int i = 0;
    for (auto& b : bs) {
        add(L"BUTTON", b.t, BS_PUSHBUTTON | WS_TABSTOP, x + (i % 5) * 120, y + (i / 5) * 34, 114, 28, b.id);
        ++i;
    }
}

void SettingsWindow::load_values() {
    auto c = app_.config_copy();
    SendMessageW(autostart_, BM_SETCHECK, c.autostart ? BST_CHECKED : BST_UNCHECKED, 0);
    SetWindowTextW(adb_, widen(c.adb_path).c_str());
    SetWindowTextW(port_, std::to_wstring(c.port).c_str());
    SetWindowTextW(wait_, std::to_wstring(c.reconnect_wait_ms).c_str());
    SendMessageW(gpu_, CB_RESETCONTENT, 0, 0);
    SendMessageW(gpu_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Авто (первая NVIDIA)"));
    gpu_names_ = app_.gpus();
    int sel = 0;
    for (size_t i = 0; i < gpu_names_.size(); ++i) {
        SendMessageW(gpu_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(widen(gpu_names_[i]).c_str()));
        if (!c.gpu.empty() && gpu_names_[i] == c.gpu) sel = int(i) + 1;
    }
    SendMessageW(gpu_, CB_SETCURSEL, sel, 0);
    int lv = 1;
    for (int i = 0; i < 4; ++i)
        if (c.log_level == kLevels[i]) lv = i;
    SendMessageW(level_, CB_SETCURSEL, lv, 0);
}

void SettingsWindow::save() {
    auto c = app_.config_copy();
    c.autostart = SendMessageW(autostart_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    wchar_t buf[1024];
    GetWindowTextW(adb_, buf, 1024);
    c.adb_path = narrow(buf);
    GetWindowTextW(port_, buf, 1024);
    int port = _wtoi(buf);
    GetWindowTextW(wait_, buf, 1024);
    int wait = _wtoi(buf);
    if (port < 1024 || port > 65535 || wait < 0 || wait > 60000) {
        MessageBoxW(hwnd_, L"Порт: 1024–65535, ожидание: 0–60000 мс", L"TabDisplay", MB_ICONWARNING);
        return;
    }
    c.port = uint16_t(port);
    c.reconnect_wait_ms = uint32_t(wait);
    auto g = SendMessageW(gpu_, CB_GETCURSEL, 0, 0);
    c.gpu = g > 0 && size_t(g) <= gpu_names_.size() ? gpu_names_[size_t(g) - 1] : std::string();
    auto l = SendMessageW(level_, CB_GETCURSEL, 0, 0);
    c.log_level = kLevels[l >= 0 && l < 4 ? l : 1];
    app_.save_pc_settings(c);
}

void SettingsWindow::refresh() {
    if (!hwnd_) return;
    auto s = app_.snapshot();
    std::string t;
    auto line = [&](const std::string& l) { t += l + "\r\n"; };
    line("Статус:   " + app_.status_text());
    if (s.active) {
        line("Планшет:  " + s.model + "  (" + s.serial + ")");
        if (!s.decoder.empty()) line("Декодер:  " + s.decoder);
        line("Профиль:  " + s.profile);
        line("ПК:       " + fmt("%.1f", s.pc.fps) + " FPS, кодирование " + fmt("%.2f", s.pc.encode_avg_ms) + " мс, " +
             fmt("%.1f", s.pc.kbps / 1000) + " Мбит/с, пропущено из-за кабеля " +
             std::to_string(s.pc.skipped_backpressure));
        line("Планшет:  " + fmt("%.1f", s.tablet.fps_centi / 100.0) + " FPS, декодирование " +
             fmt("%.2f", s.tablet.decode_avg_us / 1000.0) + " / p95 " + fmt("%.2f", s.tablet.decode_p95_us / 1000.0) +
             " мс, вывод " + fmt("%.2f", s.tablet.present_avg_us / 1000.0) + " мс, выброшено " +
             std::to_string(s.tablet.dropped));
        line("RTT:      " + fmt("%.2f", s.rtt_ms) + " мс");
    }
    if (s.test.valid) {
        auto& l = s.test.link;
        char when[32] = "";
        time_t ts = time_t(s.test.timestamp);
        tm lt;
        if (localtime_s(&lt, &ts) == 0) strftime(when, sizeof when, "%d.%m.%Y %H:%M", &lt);
        line("");
        line(std::string("Тест (") + when + "): USB " + to_string(l.usb) + ", " + fmt("%.0f", l.throughput_mbps) +
             " Мбит/с, RTT p50 " + fmt("%.2f", l.rtt_p50_ms) + " / p99 " + fmt("%.2f", l.rtt_p99_ms) + " мс");
        for (auto& d : l.decode)
            if (auto* p = find_profile(d.profile_id))
                line("  декодер " + p->name() + ": " + fmt("%.2f", d.avg_ms) + " / p95 " + fmt("%.2f", d.p95_ms) + " мс");
        if (auto* p = find_profile(s.test.recommended)) line("Рекомендуется: " + p->name());
    }
    for (auto& w : s.warnings) line("⚠ " + w);
    std::wstring wt = widen(t);
    wchar_t cur[4096];
    GetWindowTextW(status_, cur, 4096);
    if (wt != cur) SetWindowTextW(status_, wt.c_str());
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
    switch (msg) {
        case WM_TIMER:
            if (wp == kRefreshTimer) refresh();
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_SAVE: save(); break;
                case IDC_RESTART_STREAM: app_.restart_stream(); break;
                case IDC_RECREATE: app_.recreate_monitor(); break;
                case IDC_RESTART_ADB: app_.restart_adb(); break;
                case IDC_RETEST: app_.retest(); break;
                case IDC_LATENCY: app_.latency_test(); break;
                case IDC_RECORD: app_.record_stream(); break;
                case IDC_REPORT: app_.debug_report(); break;
                case IDC_LOGS: app_.open_logs(); break;
                case IDC_RESET:
                    if (MessageBoxW(hwnd_,
                                    L"Сбросить все настройки ПК и всех планшетов, включая результаты тестов?",
                                    L"TabDisplay", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                        app_.reset_all();
                        load_values();
                    }
                    break;
                default: break;
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd_, kRefreshTimer);
            SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);  // later messages (WM_NCDESTROY) go to DefWindowProc
            hwnd_ = nullptr;
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

}  // namespace td::win
