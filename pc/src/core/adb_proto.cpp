#include "adb_proto.h"

#include <algorithm>
#include <cstdio>

namespace td::adb {

std::string request(std::string_view cmd) {
    char len[5];
    std::snprintf(len, sizeof len, "%04x", unsigned(cmd.size()));
    return std::string(len, 4) + std::string(cmd);
}

std::optional<unsigned> parse_hex4(std::string_view s) {
    if (s.size() < 4) return std::nullopt;
    unsigned v = 0;
    for (int i = 0; i < 4; ++i) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= unsigned(c - '0');
        else if (c >= 'a' && c <= 'f') v |= unsigned(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= unsigned(c - 'A' + 10);
        else return std::nullopt;
    }
    return v;
}

std::vector<DeviceEntry> parse_device_list(std::string_view p) {
    std::vector<DeviceEntry> out;
    size_t i = 0;
    while (i < p.size()) {
        size_t nl = p.find('\n', i);
        if (nl == std::string_view::npos) nl = p.size();
        auto line = p.substr(i, nl - i);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        size_t tab = line.find('\t');
        if (tab != std::string_view::npos && tab > 0) {
            auto state = line.substr(tab + 1);
            // "-l" long format may append properties after a space
            size_t sp = state.find(' ');
            if (sp != std::string_view::npos) state = state.substr(0, sp);
            out.push_back({std::string(line.substr(0, tab)), std::string(state)});
        }
        i = nl + 1;
    }
    return out;
}

std::optional<std::string> LengthPrefixedReader::next() {
    if (error_ || buf_.size() < 4) return std::nullopt;
    auto len = parse_hex4(buf_);
    if (!len) {
        error_ = true;
        return std::nullopt;
    }
    if (buf_.size() < 4 + *len) return std::nullopt;
    std::string payload = buf_.substr(4, *len);
    buf_.erase(0, 4 + *len);
    return payload;
}

DeviceDiff diff(const std::vector<DeviceEntry>& before, const std::vector<DeviceEntry>& after) {
    DeviceDiff d;
    auto ready = [](const std::vector<DeviceEntry>& v, const std::string& s) {
        return std::any_of(v.begin(), v.end(), [&](auto& e) { return e.serial == s && e.state == "device"; });
    };
    for (auto& e : after) {
        if (e.state == "device" && !ready(before, e.serial)) d.attached.push_back(e.serial);
        if (e.state == "unauthorized" || e.state == "offline") {
            bool was_same = std::any_of(before.begin(), before.end(), [&](auto& b) { return b == e; });
            if (!was_same) d.needs_attention.push_back(e);
        }
    }
    for (auto& e : before)
        if (e.state == "device" && !ready(after, e.serial)) d.detached.push_back(e.serial);
    return d;
}

}  // namespace td::adb
