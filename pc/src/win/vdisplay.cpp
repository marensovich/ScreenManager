#include "vdisplay.h"

#include <setupapi.h>

#include <vector>

#include "core/log.h"
#include "sudovda_ioctl.h"

namespace td::win {

// ---------------------------------------------------------------- helpers

std::optional<std::wstring> gdi_name_for_target(LUID adapter, UINT target_id) {
    UINT np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return std::nullopt;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS)
        return std::nullopt;
    for (UINT i = 0; i < np; ++i) {
        auto& p = paths[i];
        if (p.targetInfo.id != target_id) continue;
        // Unlike Apollo, also match the adapter: target ids are only unique per adapter.
        if (p.targetInfo.adapterId.LowPart != adapter.LowPart || p.targetInfo.adapterId.HighPart != adapter.HighPart)
            continue;
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof src;
        src.header.adapterId = p.sourceInfo.adapterId;
        src.header.id = p.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) == ERROR_SUCCESS) return std::wstring(src.viewGdiDeviceName);
    }
    return std::nullopt;
}

namespace {
struct FindMon {
    const std::wstring* name;
    bool primary = false;
    bool found = false;
    std::wstring primary_name;
};
BOOL CALLBACK enum_mon(HMONITOR m, HDC, LPRECT, LPARAM lp) {
    auto* f = reinterpret_cast<FindMon*>(lp);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(m, &mi)) return TRUE;
    if (mi.dwFlags & MONITORINFOF_PRIMARY) f->primary_name = mi.szDevice;
    if (f->name && _wcsicmp(mi.szDevice, f->name->c_str()) == 0) {
        f->found = true;
        f->primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    }
    return TRUE;
}
}  // namespace

bool is_primary_monitor(const std::wstring& gdi) {
    FindMon f{&gdi};
    EnumDisplayMonitors(nullptr, nullptr, enum_mon, reinterpret_cast<LPARAM>(&f));
    return f.found && f.primary;
}

std::wstring primary_gdi_name() {
    FindMon f{nullptr};
    EnumDisplayMonitors(nullptr, nullptr, enum_mon, reinterpret_cast<LPARAM>(&f));
    return f.primary_name;
}

// ---------------------------------------------------------------- SudoVDA

namespace {

class SudoVda final : public VirtualDisplay {
public:
    ~SudoVda() override {
        destroy();
        stop_watchdog();
    }

    std::string name() const override { return "SudoVDA"; }

    bool available(std::string* why) override {
        if (open()) return true;
        if (why) *why = why_;
        return false;
    }

    std::optional<MonitorHandle> create(const std::string& serial, uint32_t w, uint32_t h, uint32_t hz,
                                        LUID render) override {
        std::lock_guard lk(mu_);
        if (!open_locked()) return std::nullopt;
        if (current_) {
            if (cur_w_ == w && cur_h_ == h && cur_hz_ == hz) return current_;
            remove_locked();
        }
        // Render on the encoding GPU so Desktop Duplication + NVENC stay on one adapter (zero-copy).
        if (render.LowPart || render.HighPart) {
            sudovda::SetRenderAdapterParams rp{render};
            DWORD br = 0;
            if (!DeviceIoControl(dev_.get(), sudovda::IOCTL_SET_RENDER_ADAPTER, &rp, sizeof rp, nullptr, 0, &br, nullptr))
                TD_LOGW("SudoVDA: SET_RENDER_ADAPTER failed: %s", last_error_str().c_str());
        }
        sudovda::AddParams p{};
        p.Width = w;
        p.Height = h;
        p.RefreshRate = hz;
        p.MonitorGuid = guid_from_string("screenmanager:" + serial);
        strncpy_s(p.DeviceName, "ScreenManager", _TRUNCATE);
        // Serial shows up in the EDID; keep it short and stable.
        std::string sn = serial.size() > 13 ? serial.substr(serial.size() - 13) : serial;
        strncpy_s(p.SerialNumber, sn.c_str(), _TRUNCATE);
        if (!current_ && !cleared_leftover_) {
            // A previous service process that crashed or was killed may have left this monitor behind; the
            // driver's watchdog removes it within ~3 s. ADD with the same GUID would hand back that dying monitor
            // (capture then fails once the watchdog fires), so remove it first and wait for its path to go.
            cleared_leftover_ = true;
            sudovda::RemoveParams rp{p.MonitorGuid};
            DWORD rb = 0;
            if (DeviceIoControl(dev_.get(), sudovda::IOCTL_REMOVE_VIRTUAL_DISPLAY, &rp, sizeof rp, nullptr, 0, &rb, nullptr)) {
                TD_LOGI("SudoVDA: removed a monitor left by a previous run");
                Sleep(500);
            }
        }
        sudovda::AddOut out{};
        DWORD br = 0;
        if (!DeviceIoControl(dev_.get(), sudovda::IOCTL_ADD_VIRTUAL_DISPLAY, &p, sizeof p, &out, sizeof out, &br,
                             nullptr)) {
            TD_LOGE("SudoVDA: ADD_VIRTUAL_DISPLAY %ux%u@%u failed: %s", w, h, hz, last_error_str().c_str());
            return std::nullopt;
        }
        guid_ = p.MonitorGuid;
        has_guid_ = true;
        // Windows needs a moment to attach the new path.
        std::optional<std::wstring> gdi;
        for (int delay = 20, waited = 0; waited < 3000; waited += delay, delay = std::min(delay * 2, 250)) {
            gdi = gdi_name_for_target(out.AdapterLuid, out.TargetId);
            if (gdi) break;
            if (waited > 1000 && waited < 1300) {
                // Possibly in "duplicate" or "second screen only" topology: ask for extend (ТЗ: не зеркало).
                SetDisplayConfig(0, nullptr, 0, nullptr, SDC_TOPOLOGY_EXTEND | SDC_APPLY);
            }
            Sleep(DWORD(delay));
        }
        if (!gdi) {
            TD_LOGE("SudoVDA: display added but no active path appeared (target %u)", out.TargetId);
            remove_locked();
            return std::nullopt;
        }
        // Windows restores the mode it remembers for this monitor (same GUID -> same EDID serial), e.g. 1920x1200
        // after switching the profile to 2560x1600: set the requested mode explicitly.
        DEVMODEW dm{};
        dm.dmSize = sizeof dm;
        if (EnumDisplaySettingsW(gdi->c_str(), ENUM_CURRENT_SETTINGS, &dm) &&
            (dm.dmPelsWidth != w || dm.dmPelsHeight != h || dm.dmDisplayFrequency != hz)) {
            uint32_t ow = dm.dmPelsWidth, oh = dm.dmPelsHeight, ohz = dm.dmDisplayFrequency;
            dm.dmPelsWidth = w;
            dm.dmPelsHeight = h;
            dm.dmDisplayFrequency = hz;
            dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
            LONG rc = ChangeDisplaySettingsExW(gdi->c_str(), &dm, nullptr, CDS_UPDATEREGISTRY | CDS_NORESET, nullptr);
            if (rc == DISP_CHANGE_SUCCESSFUL) rc = ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr);
            if (rc == DISP_CHANGE_SUCCESSFUL)
                TD_LOGI("SudoVDA: %ls was %ux%u@%u, set to %ux%u@%u", gdi->c_str(), ow, oh, ohz, w, h, hz);
            else
                TD_LOGW("SudoVDA: %ls is %ux%u@%u, setting %ux%u@%u failed (%ld)", gdi->c_str(), ow, oh, ohz, w, h, hz, rc);
        }
        MonitorHandle m;
        m.gdi_name = *gdi;
        m.adapter_luid = out.AdapterLuid;
        m.target_id = out.TargetId;
        m.is_virtual = true;
        current_ = m;
        cur_w_ = w;
        cur_h_ = h;
        cur_hz_ = hz;
        TD_LOGI("SudoVDA: monitor %ls %ux%u@%u created", gdi->c_str(), w, h, hz);
        start_watchdog();
        return m;
    }

    void destroy() override {
        std::lock_guard lk(mu_);
        remove_locked();
    }

    bool exists() const override {
        std::lock_guard lk(mu_);
        return current_.has_value();
    }

private:
    bool open() {
        std::lock_guard lk(mu_);
        return open_locked();
    }

    bool open_locked() {
        if (dev_.valid()) return true;
        HDEVINFO set = SetupDiGetClassDevsW(&sudovda::kInterfaceGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (set == INVALID_HANDLE_VALUE) {
            why_ = "SetupDiGetClassDevs failed";
            return false;
        }
        SP_DEVICE_INTERFACE_DATA did{sizeof did};
        for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &sudovda::kInterfaceGuid, i, &did); ++i) {
            DWORD need = 0;
            SetupDiGetDeviceInterfaceDetailW(set, &did, nullptr, 0, &need, nullptr);
            std::vector<uint8_t> buf(need);
            auto* det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
            det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (!SetupDiGetDeviceInterfaceDetailW(set, &did, det, need, &need, nullptr)) continue;
            HANDLE h = CreateFileW(det->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                dev_.reset(h);
                break;
            }
        }
        SetupDiDestroyDeviceInfoList(set);
        if (!dev_.valid()) {
            why_ = "Драйвер SudoVDA не установлен или не запущен";
            return false;
        }
        sudovda::ProtocolVersionOut v{};
        DWORD br = 0;
        if (DeviceIoControl(dev_.get(), sudovda::IOCTL_GET_PROTOCOL_VERSION, nullptr, 0, &v, sizeof v, &br, nullptr)) {
            TD_LOGI("SudoVDA protocol %u.%u.%u", v.Version.Major, v.Version.Minor, v.Version.Incremental);
            if (v.Version.Major != sudovda::kExpectedVersion.Major || v.Version.Minor < sudovda::kExpectedVersion.Minor) {
                why_ = "Несовместимая версия драйвера SudoVDA";
                dev_.reset();
                return false;
            }
        }
        return true;
    }

    bool cleared_leftover_ = false;

    void remove_locked() {
        if (!current_ || !has_guid_ || !dev_.valid()) {
            current_.reset();
            return;
        }
        sudovda::RemoveParams rp{guid_};
        DWORD br = 0;
        if (!DeviceIoControl(dev_.get(), sudovda::IOCTL_REMOVE_VIRTUAL_DISPLAY, &rp, sizeof rp, nullptr, 0, &br, nullptr))
            TD_LOGW("SudoVDA: REMOVE failed: %s", last_error_str().c_str());
        else
            TD_LOGI("SudoVDA: monitor removed");
        current_.reset();
    }

    // The driver removes its displays when not pinged (watchdog) – protects against a crashed service
    // leaving a phantom monitor behind.
    void start_watchdog() {
        if (watchdog_.joinable()) return;
        sudovda::WatchdogOut wd{};
        DWORD br = 0;
        if (!DeviceIoControl(dev_.get(), sudovda::IOCTL_GET_WATCHDOG, nullptr, 0, &wd, sizeof wd, &br, nullptr) ||
            wd.Timeout == 0)
            return;
        DWORD interval = std::max<DWORD>(200, wd.Timeout * 1000 / 3);
        stop_ = false;
        watchdog_ = std::thread([this, interval] {
            int consecutive_fail = 0;
            while (!stop_.load()) {
                {
                    std::lock_guard lk(mu_);
                    DWORD b2 = 0;
                    if (dev_.valid() &&
                        !DeviceIoControl(dev_.get(), sudovda::IOCTL_DRIVER_PING, nullptr, 0, nullptr, 0, &b2, nullptr)) {
                        if (++consecutive_fail == 3) TD_LOGE("SudoVDA: watchdog ping failing");
                    } else {
                        consecutive_fail = 0;
                    }
                }
                for (DWORD t = 0; t < interval && !stop_.load(); t += 50) Sleep(50);
            }
        });
    }

    void stop_watchdog() {
        stop_ = true;
        if (watchdog_.joinable()) watchdog_.join();
    }

    mutable std::mutex mu_;
    Handle dev_;
    std::string why_;
    GUID guid_{};
    bool has_guid_ = false;
    std::optional<MonitorHandle> current_;
    uint32_t cur_w_ = 0, cur_h_ = 0, cur_hz_ = 0;
    std::thread watchdog_;
    std::atomic<bool> stop_{false};
};

// ---------------------------------------------------------------- existing output (dev)

class ExistingOutput final : public VirtualDisplay {
public:
    explicit ExistingOutput(std::wstring n) : name_(std::move(n)) {}
    std::string name() const override { return "existing output"; }
    bool available(std::string*) override { return true; }
    std::optional<MonitorHandle> create(const std::string&, uint32_t, uint32_t, uint32_t, LUID) override {
        MonitorHandle m;
        m.gdi_name = name_.empty() ? primary_gdi_name() : name_;
        m.is_virtual = false;
        exists_ = true;
        return m;
    }
    void destroy() override { exists_ = false; }
    bool exists() const override { return exists_; }

private:
    std::wstring name_;
    bool exists_ = false;
};

}  // namespace

std::unique_ptr<VirtualDisplay> make_sudovda() { return std::make_unique<SudoVda>(); }
std::unique_ptr<VirtualDisplay> make_existing_output(const std::wstring& n) { return std::make_unique<ExistingOutput>(n); }

}  // namespace td::win
