// Userspace interface of the SudoVDA IddCx virtual display driver (github.com/SudoMaker/SudoVDA,
// used by Apollo). Values mirror Common/Include/sudovda-ioctl.h (MIT / CC0 per the SudoVDA README).
// Driver protocol version this code was written against: 0.2.x.
#pragma once

#include <windows.h>
#include <winioctl.h>

#include <cstdint>

namespace sudovda {

inline constexpr DWORD IOCTL_ADD_VIRTUAL_DISPLAY = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS);
inline constexpr DWORD IOCTL_REMOVE_VIRTUAL_DISPLAY = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS);
inline constexpr DWORD IOCTL_SET_RENDER_ADAPTER = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS);
inline constexpr DWORD IOCTL_GET_WATCHDOG = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS);
inline constexpr DWORD IOCTL_DRIVER_PING = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x888, METHOD_BUFFERED, FILE_ANY_ACCESS);
inline constexpr DWORD IOCTL_GET_PROTOCOL_VERSION = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x8FF, METHOD_BUFFERED, FILE_ANY_ACCESS);

struct ProtocolVersion {
    uint8_t Major;
    uint8_t Minor;
    uint8_t Incremental;
    bool TestBuild;
};
inline constexpr ProtocolVersion kExpectedVersion = {0, 2, 1, true};

// {e5bcc234-1e0c-418a-a0d4-ef8b7501414d}
inline constexpr GUID kInterfaceGuid = {0xe5bcc234, 0x1e0c, 0x418a, {0xa0, 0xd4, 0xef, 0x8b, 0x75, 0x01, 0x41, 0x4d}};
inline constexpr const char* kHardwareId = "root\\sudomaker\\sudovda";

struct AddParams {
    UINT Width;
    UINT Height;
    UINT RefreshRate;
    GUID MonitorGuid;
    CHAR DeviceName[14];
    CHAR SerialNumber[14];
};

struct RemoveParams {
    GUID MonitorGuid;
};

struct AddOut {
    LUID AdapterLuid;
    UINT TargetId;
};

struct SetRenderAdapterParams {
    LUID AdapterLuid;
};

struct WatchdogOut {
    UINT Timeout;    // seconds; 0 = watchdog disabled
    UINT Countdown;
};

struct ProtocolVersionOut {
    ProtocolVersion Version;
};

}  // namespace sudovda
