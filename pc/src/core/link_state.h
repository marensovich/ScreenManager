// Connection lifetime rules from the ТЗ ("Отключение планшета"):
//  * any disconnect event stops the stream immediately;
//  * the virtual monitor is removed only after `reconnect_wait` without a new connection;
//  * no PING from the tablet for > 2 s counts as a disconnect.
#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace td {

using Clock = std::chrono::steady_clock;

class LinkState {
public:
    enum class Phase { Idle, Streaming, Grace };  // Grace: stream stopped, monitor still present

    explicit LinkState(std::chrono::milliseconds reconnect_wait = std::chrono::milliseconds(3000),
                       std::chrono::milliseconds ping_timeout = std::chrono::milliseconds(2000))
        : wait_(reconnect_wait), ping_timeout_(ping_timeout) {}

    void set_reconnect_wait(std::chrono::milliseconds w) { wait_ = w; }

    // A tablet session became ready to stream (monitor exists or is about to be created).
    void on_connected(Clock::time_point now) {
        phase_ = Phase::Streaming;
        last_rx_ = now;
        grace_deadline_.reset();
    }
    void on_rx(Clock::time_point now) { last_rx_ = now; }

    // BYE, socket closed, adb detach. Returns true if this transitions Streaming -> Grace.
    bool on_disconnect(Clock::time_point now) {
        if (phase_ != Phase::Streaming) return false;
        phase_ = Phase::Grace;
        grace_deadline_ = now + wait_;
        return true;
    }

    enum class Action { None, StopStream, RemoveMonitor };
    // Call periodically (e.g. every 100 ms).
    Action poll(Clock::time_point now) {
        if (phase_ == Phase::Streaming && now - last_rx_ > ping_timeout_) {
            on_disconnect(now);
            return Action::StopStream;
        }
        if (phase_ == Phase::Grace && grace_deadline_ && now >= *grace_deadline_) {
            phase_ = Phase::Idle;
            grace_deadline_.reset();
            return Action::RemoveMonitor;
        }
        return Action::None;
    }

    Phase phase() const { return phase_; }

private:
    std::chrono::milliseconds wait_;
    std::chrono::milliseconds ping_timeout_;
    Phase phase_ = Phase::Idle;
    Clock::time_point last_rx_{};
    std::optional<Clock::time_point> grace_deadline_;
};

}  // namespace td
