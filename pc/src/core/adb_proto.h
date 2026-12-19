// adb host "smart socket" protocol helpers (talking to the adb server on 127.0.0.1:5037 directly,
// so the service keeps exactly one adb process – the server – and no extra CLI processes).
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace td::adb {

struct DeviceEntry {
    std::string serial;
    std::string state;  // "device", "offline", "unauthorized", "authorizing", "recovery", ...
    bool operator==(const DeviceEntry&) const = default;
};

// "000chost:version" framing
std::string request(std::string_view cmd);

// Body of a host:track-devices / host:devices update: "serial\tstate\n" lines.
std::vector<DeviceEntry> parse_device_list(std::string_view payload);

// Incremental reader for length-prefixed (4 hex digits) payloads.
class LengthPrefixedReader {
public:
    void feed(std::string_view data) { buf_.append(data); }
    // Returns a payload or nullopt if incomplete. Sets error on malformed prefix.
    std::optional<std::string> next();
    bool error() const { return error_; }

private:
    std::string buf_;
    bool error_ = false;
};

// Diff two device lists: which serials became "device" and which stopped being one.
struct DeviceDiff {
    std::vector<std::string> attached;
    std::vector<std::string> detached;
    std::vector<DeviceEntry> needs_attention;  // unauthorized / offline – show hint in tray
};
DeviceDiff diff(const std::vector<DeviceEntry>& before, const std::vector<DeviceEntry>& after);

std::optional<unsigned> parse_hex4(std::string_view s);

}  // namespace td::adb
