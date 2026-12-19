// Capture-phase planning against the tablet's vsync (ТЗ: "Подстройка под vsync").
//
// The virtual monitor's DWM cadence is driven by the IddCx driver, so at 60 Hz the PC cannot move
// the moment DWM composes. What it can do:
//   * measure the phase error (when a frame would finish decoding relative to the tablet's vsync)
//     and report it in stats / graphs;
//   * at 120 Hz virtual refresh, pick for each tablet vsync the one capture that lands decode-done
//     closest to `vsync - margin` and skip the other (halves encoder work, minimises vsync wait).
#pragma once

#include <cstdint>

#include "stats.h"

namespace td {

class VsyncPlanner {
public:
    void on_vsync(uint64_t tablet_vsync_ns, uint32_t period_ns) {
        vsync_ns_ = tablet_vsync_ns;
        period_ns_ = period_ns ? period_ns : 16666667;
        have_ = true;
    }
    // Pipeline estimate: capture -> decode done (encode + transfer + decode), ns.
    void set_pipeline_ns(uint64_t ns) { pipeline_ns_ = ns; }
    void set_margin_ns(uint64_t ns) { margin_ns_ = ns; }
    bool ready() const { return have_; }
    uint32_t period_ns() const { return period_ns_; }

    // Time (ns, local clock) from "decode done" to the next tablet vsync for a capture at local_ns.
    // Positive = frame waits that long for vsync.
    int64_t slack_ns(uint64_t local_capture_ns, const ClockSync& clk) const {
        if (!have_ || !clk.valid()) return 0;
        uint64_t done_tablet = clk.to_peer(local_capture_ns) + pipeline_ns_;
        int64_t rel = int64_t(done_tablet) - int64_t(vsync_ns_);
        int64_t p = int64_t(period_ns_);
        int64_t phase = ((rel % p) + p) % p;  // time since previous vsync
        return p - phase;
    }

    // For refresh rates above the tablet's: should this capture be encoded?
    // Encodes when the frame is the last one that still makes `vsync - margin`.
    bool should_encode(uint64_t local_capture_ns, uint64_t capture_interval_ns, const ClockSync& clk) const {
        if (!have_ || !clk.valid() || capture_interval_ns >= period_ns_) return true;
        int64_t slack = slack_ns(local_capture_ns, clk) - int64_t(margin_ns_);
        // if the next capture would still make it (slack >= interval) skip this one
        return slack < int64_t(capture_interval_ns) || slack < 0;
    }

private:
    uint64_t vsync_ns_ = 0;
    uint32_t period_ns_ = 16666667;
    uint64_t pipeline_ns_ = 10'000'000;
    uint64_t margin_ns_ = 2'500'000;
    bool have_ = false;
};

}  // namespace td
