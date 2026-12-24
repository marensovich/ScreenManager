#pragma once
namespace td::win {
// watch_seconds == 0: inject and check (exit code 0 = passed); otherwise only print the input the window receives.
int run_touch_selftest(double watch_seconds);
}
