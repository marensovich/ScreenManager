// "Отчёт для отладки": zip with PC + tablet logs (adb pull), config.toml, test results, system info.
#pragma once

#include <filesystem>

namespace td::win {

class App;

// Returns the zip path, empty on failure. Blocking (adb pull + Compress-Archive): call off the UI thread.
std::filesystem::path make_debug_report(App& app);

}  // namespace td::win
