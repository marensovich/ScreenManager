// Injects the tablet's touches and stylus into Windows (synthetic pointer devices, Windows 10 1809+).
//
// The worker runs as SYSTEM, and anything on this PC or on the tablet could forge a TOUCH message. So a contact is
// accepted only over windows no more privileged than the user's own shell, and never on the secure desktop: a forged
// touch then gains nothing the sender could not already do. Elevated windows and UAC cannot be operated by touch.
#pragma once

#include <windows.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "core/touch.h"

namespace td::win {

class TouchInput {
public:
    TouchInput() = default;
    ~TouchInput() { stop(); }
    TouchInput(const TouchInput&) = delete;
    TouchInput& operator=(const TouchInput&) = delete;

    // `gdi_name`: the monitor shown on the tablet. Starts the thread on first use.
    void start(const std::wstring& gdi_name);
    void push(const proto::Touch& t);
    // Lifts every contact and stops the thread.
    void stop();

private:
    void run();
    void create_devices();
    void inject(std::vector<TouchContact> frame);
    bool send(bool pen, const std::vector<TouchContact>& contacts);
    bool update_monitor_rect();
    POINT to_screen(const TouchContact& c) const;
    static bool allowed_at(POINT p);

    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<proto::Touch> queue_;
    bool stop_ = false;
    std::wstring gdi_;
    std::thread thread_;

    // thread only
    TouchTracker tracker_;
    RECT rect_{};
    HSYNTHETICPOINTERDEVICE touch_ = nullptr, pen_ = nullptr;
    bool failed_logged_ = false;
};

}  // namespace td::win
