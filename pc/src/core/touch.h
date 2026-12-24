// Contact bookkeeping for TOUCH: turns the tablet's per-pointer messages into complete frames.
// Windows wants every active contact in every injected frame, so contacts that did not change are repeated.
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

#include "protocol.h"

namespace td {

struct TouchContact {
    enum class Phase { Down, Update, Up, Cancel };
    uint8_t id = 0;
    bool pen = false;
    uint16_t x = 0, y = 0;  // 0..65535 across the image
    uint16_t pressure = 0;  // 0..1024
    Phase phase = Phase::Update;
};

class TouchTracker {
public:
    static constexpr size_t kMaxContacts = 10;

    // Adds one message. Returns true when the tablet's frame is complete: call take_frame().
    bool add(const proto::Touch& t) {
        const uint8_t action = t.action & proto::Touch::kActionMask;
        const bool pen = (t.action & proto::Touch::kPen) != 0;
        auto it = std::find_if(c_.begin(), c_.end(),
                               [&](const TouchContact& c) { return c.id == t.pointer_id && c.pen == pen; });
        const uint16_t pressure = std::min<uint16_t>(t.pressure, 1024);
        switch (action) {
            case proto::Touch::kDown:
                if (it == c_.end() && c_.size() < kMaxContacts)
                    c_.push_back({t.pointer_id, pen, t.x, t.y, pressure, TouchContact::Phase::Down});
                break;
            case proto::Touch::kMove:
                if (it != c_.end() && !ended(*it)) {
                    it->x = t.x;
                    it->y = t.y;
                    it->pressure = pressure;
                }
                break;
            case proto::Touch::kUp:
            case proto::Touch::kCancel:
                // the last position stays: Windows rejects an "up" that also moves
                if (it != c_.end())
                    it->phase = action == proto::Touch::kUp ? TouchContact::Phase::Up : TouchContact::Phase::Cancel;
                break;
            default: break;
        }
        return (t.action & proto::Touch::kMore) == 0;
    }

    // All contacts of the frame; afterwards ended ones are forgotten and new ones become updates.
    std::vector<TouchContact> take_frame() {
        auto out = c_;
        std::erase_if(c_, ended);
        for (auto& c : c_) c.phase = TouchContact::Phase::Update;
        return out;
    }

    // Forget a contact that must not reach Windows (its "down" was refused).
    void drop(uint8_t id, bool pen) {
        std::erase_if(c_, [&](const TouchContact& c) { return c.id == id && c.pen == pen; });
    }
    void cancel_all() {
        for (auto& c : c_) c.phase = TouchContact::Phase::Cancel;
    }
    void clear() { c_.clear(); }
    const std::vector<TouchContact>& contacts() const { return c_; }
    bool empty() const { return c_.empty(); }

private:
    static bool ended(const TouchContact& c) {
        return c.phase == TouchContact::Phase::Up || c.phase == TouchContact::Phase::Cancel;
    }
    std::vector<TouchContact> c_;
};

}  // namespace td
