// Virtual monitor control. Backend: SudoVDA (IOCTL API, add/remove on demand, stable monitor GUID ->
// stable EDID so Windows remembers position and scale). Backend "none" streams an existing output
// (stage-1 prototype / development without the driver).
#pragma once

#include <windows.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "util.h"

namespace td::win {

struct MonitorHandle {
    std::wstring gdi_name;  // \\.\DISPLAYn – used to find the DXGI output
    LUID adapter_luid{};
    UINT target_id = 0;
    bool is_virtual = false;
};

class VirtualDisplay {
public:
    virtual ~VirtualDisplay() = default;
    virtual bool available(std::string* why) = 0;
    // Creates (or returns the already existing) monitor for this tablet.
    virtual std::optional<MonitorHandle> create(const std::string& serial, uint32_t w, uint32_t h, uint32_t hz,
                                                LUID render_adapter) = 0;
    virtual void destroy() = 0;
    virtual bool exists() const = 0;
    virtual std::string name() const = 0;
};

std::unique_ptr<VirtualDisplay> make_sudovda();
std::unique_ptr<VirtualDisplay> make_existing_output(const std::wstring& gdi_name);  // "" = primary

// Helpers
std::optional<std::wstring> gdi_name_for_target(LUID adapter, UINT target_id);
bool is_primary_monitor(const std::wstring& gdi_name);
std::wstring primary_gdi_name();

}  // namespace td::win
