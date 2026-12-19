#include "usb_speed.h"

#include <windows.h>
// clang-format off
#include <winioctl.h>
#include <initguid.h>
#include <usbiodef.h>
#include <cfgmgr32.h>
#include <setupapi.h>
#include <usbioctl.h>
#include <devpkey.h>
// clang-format on

#include <cwchar>
#include <vector>

#include "core/log.h"
#include "util.h"

namespace td::win {

namespace {

std::wstring instance_id(DEVINST d) {
    wchar_t buf[MAX_DEVICE_ID_LEN];
    if (CM_Get_Device_IDW(d, buf, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) return {};
    return buf;
}

// Device path of the hub interface for devinst `hub`.
std::wstring hub_path(DEVINST hub) {
    std::wstring id = instance_id(hub);
    if (id.empty()) return {};
    ULONG len = 0;
    if (CM_Get_Device_Interface_List_SizeW(&len, const_cast<GUID*>(&GUID_DEVINTERFACE_USB_HUB), id.data(),
                                           CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS ||
        len <= 1)
        return {};
    std::vector<wchar_t> buf(len);
    if (CM_Get_Device_Interface_ListW(const_cast<GUID*>(&GUID_DEVINTERFACE_USB_HUB), id.data(), buf.data(), len,
                                      CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS)
        return {};
    return buf.data();
}

ULONG port_number(DEVINST d) {
    // DEVPKEY_Device_Address is the port number for USB devices
    DEVPROPTYPE type;
    ULONG addr = 0, sz = sizeof addr;
    if (CM_Get_DevNode_PropertyW(d, &DEVPKEY_Device_Address, &type, reinterpret_cast<PBYTE>(&addr), &sz, 0) ==
            CR_SUCCESS &&
        type == DEVPROP_TYPE_UINT32)
        return addr;
    return 0;
}

}  // namespace

UsbMode usb_mode_for_serial(const std::string& serial) {
    if (serial.empty()) return UsbMode::Unknown;
    std::wstring wserial = widen(serial);
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_USB_DEVICE, nullptr, nullptr,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return UsbMode::Unknown;
    UsbMode result = UsbMode::Unknown;
    SP_DEVINFO_DATA dd{sizeof dd};
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dd); ++i) {
        std::wstring id = instance_id(dd.DevInst);
        // USB\VID_17EF&PID_7A3A\HA1ABCDE  (composite parent carries the serial; interfaces have &MI_xx)
        auto slash = id.rfind(L'\\');
        if (slash == std::wstring::npos || _wcsicmp(id.c_str() + slash + 1, wserial.c_str()) != 0) continue;
        DEVINST parent;
        if (CM_Get_Parent(&parent, dd.DevInst, 0) != CR_SUCCESS) break;
        ULONG port = port_number(dd.DevInst);
        std::wstring hp = hub_path(parent);
        if (hp.empty() || port == 0) {
            TD_LOGI("usb: no hub/port for %s", serial.c_str());
            break;
        }
        Handle hub(CreateFileW(hp.c_str(), GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
        if (!hub.valid()) break;
        // the struct ends in a zero-length PipeList array: use a buffer with room for the pipes
        alignas(USB_NODE_CONNECTION_INFORMATION_EX) BYTE cibuf[sizeof(USB_NODE_CONNECTION_INFORMATION_EX) +
                                                            32 * sizeof(USB_PIPE_INFO)] = {};
        auto& ci = *reinterpret_cast<USB_NODE_CONNECTION_INFORMATION_EX*>(cibuf);
        ci.ConnectionIndex = port;
        DWORD ret = 0;
        if (DeviceIoControl(hub.get(), IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX, cibuf, sizeof cibuf, cibuf,
                            sizeof cibuf, &ret, nullptr)) {
            switch (ci.Speed) {
                case UsbLowSpeed: result = UsbMode::Low; break;
                case UsbFullSpeed: result = UsbMode::Full; break;
                case UsbHighSpeed: result = UsbMode::High; break;
                case UsbSuperSpeed: result = UsbMode::Super; break;
                default: break;
            }
        }
        USB_NODE_CONNECTION_INFORMATION_EX_V2 v2{};
        v2.ConnectionIndex = port;
        v2.Length = sizeof v2;
        v2.SupportedUsbProtocols.Usb300 = 1;
        if (DeviceIoControl(hub.get(), IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX_V2, &v2, sizeof v2, &v2,
                            sizeof v2, &ret, nullptr)) {
            if (v2.Flags.DeviceIsOperatingAtSuperSpeedPlusOrHigher) result = UsbMode::SuperPlus;
            else if (v2.Flags.DeviceIsOperatingAtSuperSpeedOrHigher) result = UsbMode::Super;
        }
        break;
    }
    SetupDiDestroyDeviceInfoList(set);
    TD_LOGI("usb mode for %s: %s", serial.c_str(), to_string(result));
    return result;
}

}  // namespace td::win
