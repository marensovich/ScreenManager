#include "driver_install.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <devguid.h>
#include <newdev.h>
#include <setupapi.h>

#include <vector>

#include "core/log.h"
#include "util.h"

namespace td::win {

namespace {

std::wstring err_text(const wchar_t* what) {
    DWORD e = GetLastError();
    return std::wstring(what) + L": " + widen(last_error_str(e)) + L" (" + std::to_wstring(e) + L")";
}

bool hwid_matches(HDEVINFO set, SP_DEVINFO_DATA& dev) {
    DWORD type = 0, size = 0;
    SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, &type, nullptr, 0, &size);
    if (size == 0) return false;
    std::vector<wchar_t> buf(size / sizeof(wchar_t) + 2, 0);
    if (!SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, &type, reinterpret_cast<BYTE*>(buf.data()),
                                           size, nullptr))
        return false;
    for (const wchar_t* p = buf.data(); *p; p += wcslen(p) + 1)
        if (_wcsicmp(p, kSudoVdaHwid) == 0) return true;
    return false;
}

template <class F>
int for_each_sudovda(F&& f) {
    // all Display-class devices, present or not (a node without a driver is "not present" for some APIs)
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, 0);
    if (set == INVALID_HANDLE_VALUE) return -1;
    int n = 0;
    SP_DEVINFO_DATA dev{sizeof dev};
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); ++i) {
        if (!hwid_matches(set, dev)) continue;
        ++n;
        if (!f(set, dev)) break;
    }
    SetupDiDestroyDeviceInfoList(set);
    return n;
}

}  // namespace

int sudovda_device_count() {
    return for_each_sudovda([](HDEVINFO, SP_DEVINFO_DATA&) { return true; });
}

bool sudovda_install(const std::filesystem::path& inf, bool* reboot, std::wstring* err) {
    if (reboot) *reboot = false;
    std::error_code ec;
    if (!std::filesystem::exists(inf, ec)) {
        if (err) *err = L"нет файла " + inf.wstring();
        return false;
    }
    std::wstring inf_abs = std::filesystem::absolute(inf, ec).wstring();

    // INF must be for the Display class (sanity check that this is the right package)
    GUID cls{};
    wchar_t cls_name[MAX_CLASS_NAME_LEN]{};
    if (!SetupDiGetINFClassW(inf_abs.c_str(), &cls, cls_name, MAX_CLASS_NAME_LEN, nullptr)) {
        if (err) *err = err_text(L"SetupDiGetINFClass");
        return false;
    }
    if (cls != GUID_DEVCLASS_DISPLAY) {
        if (err) *err = L"INF не для класса Display: " + std::wstring(cls_name);
        return false;
    }

    if (sudovda_device_count() <= 0) {
        HDEVINFO set = SetupDiCreateDeviceInfoList(&GUID_DEVCLASS_DISPLAY, nullptr);
        if (set == INVALID_HANDLE_VALUE) {
            if (err) *err = err_text(L"SetupDiCreateDeviceInfoList");
            return false;
        }
        SP_DEVINFO_DATA dev{sizeof dev};
        bool ok = SetupDiCreateDeviceInfoW(set, cls_name, &GUID_DEVCLASS_DISPLAY, nullptr, nullptr,
                                           DICD_GENERATE_ID, &dev);
        if (ok) {
            // REG_MULTI_SZ: id\0\0
            std::wstring ids = std::wstring(kSudoVdaHwid) + L'\0' + L'\0';
            ok = SetupDiSetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, reinterpret_cast<const BYTE*>(ids.data()),
                                                   DWORD(ids.size() * sizeof(wchar_t)));
            if (!ok && err) *err = err_text(L"SPDRP_HARDWAREID");
        } else if (err) {
            *err = err_text(L"SetupDiCreateDeviceInfo");
        }
        if (ok) {
            ok = SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, &dev);
            if (!ok && err) *err = err_text(L"DIF_REGISTERDEVICE");
        }
        SetupDiDestroyDeviceInfoList(set);
        if (!ok) return false;
        TD_LOGI("SudoVDA: device node created");
    }

    BOOL rb = FALSE;
    if (!UpdateDriverForPlugAndPlayDevicesW(nullptr, kSudoVdaHwid, inf_abs.c_str(), INSTALLFLAG_FORCE, &rb)) {
        if (err) *err = err_text(L"UpdateDriverForPlugAndPlayDevices");
        return false;
    }
    if (reboot) *reboot = rb != FALSE;
    TD_LOGI("SudoVDA: driver installed from %s%s", narrow(inf_abs).c_str(), rb ? " (reboot required)" : "");
    return true;
}

bool sudovda_remove(std::wstring* err) {
    bool all = true;
    int n = for_each_sudovda([&](HDEVINFO set, SP_DEVINFO_DATA& dev) {
        if (!SetupDiCallClassInstaller(DIF_REMOVE, set, &dev)) {
            all = false;
            if (err) *err = err_text(L"DIF_REMOVE");
        }
        return true;
    });
    if (n < 0) {
        if (err) *err = err_text(L"SetupDiGetClassDevs");
        return false;
    }
    if (n > 0 && all) TD_LOGI("SudoVDA: %d device node(s) removed", n);
    return all;
}

}  // namespace td::win
